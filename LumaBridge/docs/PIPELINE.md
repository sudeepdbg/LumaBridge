# The LumaBridge pipeline

This document explains every stage, the exact color science behind it, and the
design choices that make the output *gradeable* rather than merely *bright*.

```
SDR source (8/16-bit, JPEG/PNG/video frame)
  │
  ├─ 1. artifact removal        deblock (8×8 grid) + noise-adaptive bilateral
  ├─ 2. upscale                 gradient-steered ×2/×4 (or ONNX SR model)
  ├─ 3. linearize               sRGB / BT.709 EOTF → float32 display light
  │                             (this is the 8-bit → 16-bit depth expansion:
  │                              everything downstream is fp32, deliverables
  │                              are 16-bit)
  ├─ 4. inverse tone map        SDR-relative Y → absolute nits
  ├─ 5. chroma expansion        saturation boost + hue-preserving gamut fit
  ├─ 6. deliverables            16-bit PQ PNG (cICP-tagged)
  │                             ACES2065-1 linear AP0 half EXR
  │                             optional ACEScct AP1 half EXR
  │                             HDR10 HEVC 10-bit master (video)
  └─ 7. analytics               scopes, MaxCLL/MaxFALL, CIEDE2000 fidelity
```

## 4. Inverse tone mapping (the heart)

Input is display-referred linear light, `Y in [0,1]` with 1.0 = SDR 100% white.
Output is absolute luminance in cd/m2. Two regions, joined at the knee `k = 0.8`:

```
Y <= k :  L(Y) = W * Y * (1 + s * exp(-Y^2 / 0.02))                 W = reference white
Y >  k :  L(Y) = L0 + (P - L0) * (a*u + (1-a)*u^2.4)                u = (Y-k)/(1-k)
          L0 = L(k)                                                  (value continuity)
          a  = L'(k) * (1-k) / (P - L0)                              (slope continuity)
```

* **P** = target peak (default 1000 nits), **W** = reference white (default 203, BT.2408).
* The shoulder **starts at L0**, the value of the lower segment at the knee, and `a` is solved so the
  slopes also match. *(v1.0 matched only the slope and started the shoulder at W, which created a
  40-nit step at the knee, a visible contour in every gradient crossing it. The self-test now guards
  this with a step-to-neighbour ratio on a 16-bit ramp: smooth curves give ~1, v1.0 gave ~400.)*
* **Shadow lift** `s` is an exponentially decaying gain; monotone for all `s <= 1`.
* **Bt2408 mode** (`--itm bt2408`) keeps the lower segment for the whole range: SDR 100% white lands on
  reference white (203 nits), no expansion. Use for graphics-safe / legacy conversions.
* Per pixel the gain `g = L(Y)/Y` is applied to all channels (hue-preserving). Highlights above 85% of peak
  are progressively desaturated toward white, then any pixel still above the peak is **scaled as a whole**
  (v1.0 clipped channels independently, which rotates hue on saturated highlights).

## 5. Chroma expansion and gamut fit

* Saturation expansion scales RGB away from its own achromatic axis
  (`RGB' = Y + (RGB − Y) · k`), damped to zero as luminance approaches
  reference white — whites must stay white. Default k = 1.10 for P3, more for
  BT.2020.
* The result is converted to the target gamut and **fitted exactly**: any
  channel falling below zero means the color is outside the target triangle.
  Chroma is scaled toward the pixel's achromatic projection with a closed-form
  factor `k_c = L_c/(L_c − V_c)` — one pass, hue-preserving, guaranteed
  in-gamut (verified: analytics report 100% in-target on every run).

## 6. Deliverables

| output | container | encoding | notes |
| --- | --- | --- | --- |
| display master | 16-bit PNG | PQ (ST 2084), target gamut | cICP chunk (exactly 4 bytes: primaries, transfer 16, matrix 0, full range) |
| grading/VFX interchange | half EXR | linear ACES AP0, **Bradford-adapted from D65 to the ACES white** (v1.0 skipped the adaptation, so neutrals were not neutral) | `chromaticities` attribute = AP0; custom attrs carry target/nits; normalization: reference white = 1.0 |
| grading copy (optional) | half EXR | ACEScct, AP1 | log-encoded per Academy S-2014-004 |
| video master | HEVC Main10 / ProRes 4444 XQ / DNxHR HQX | PQ, **BT.2020 container primaries**, BT.2020nc matrix, limited range | HEVC: ST 2086 mastering display (P3 or BT.2020 volume) + CTA-861.3 MaxCLL/MaxFALL (max of R,G,B per pixel) measured over all frames |

All RGB↔XYZ matrices are **derived at runtime from the primaries** and the
self-test (`lumabridge selftest`) proves the solver against published constants:
BT.709→XYZ (IEC/SMPTE), the Academy AP0→AP1 matrix, PQ anchor points (100 nits
→ 0.5081), ACEScct anchors, and the Sharma et al. CIEDE2000 reference pair.

## 7. Fidelity metric

`lumabridge analytics` reports a round-trip deviation: the finished HDR frame is
tone-mapped *back* through the inverse of the ITM curve and compared against
the original source in CIEDE2000. With expansion knobs neutralized the
round-trip is exact (ΔE00 mean ≈ 2e-6 in the shipped self-test); with the
default artistic settings the number quantifies the total intentional
expansion plus any processing deviation — useful for A/B-ing engine changes.

## On the evaluation claim

The design goal — and the reason for the shoulder-continuity, hue-preserving
fit and measured metadata choices above — is that a colorist gets a *clean,
stable, in-gamut* canvas instead of a clipped, gamut-violating one, which in
practice means fewer rejection cycles and faster grading. Those are the
mechanisms; the outcome still deserves a real blind study. The repository
ships the objective infrastructure for it:

* `lumabridge analyze` — reproducible per-file metrics (artifact scores on input,
  nits statistics, gamut coverage, round-trip ΔE on output) so candidate
  builds can be compared without a human panel;
* `samples/` + `tools/gen_samples.py` — controlled, artifact-stressed sources
  for those comparisons.

If you run a formal colorist evaluation with LumaBridge, the maintainers would
gladly link the results from this README.


## v1.1 video pipeline

`ffmpeg (decode, rgb48le) -> worker pool (this pipeline) -> ffmpeg (encode)`, streamed over pipes; no
intermediate frame files. Frame rate is passed as the exact rational; audio is stream-copied; timecode and
container metadata are carried; interlaced sources are deinterlaced with `bwdif`. YCbCr->RGB uses the
source's tagged matrix and range (untagged: HD = BT.709, SD = BT.601). The HDR frames are converted to
BT.2020 container primaries (P3 content is carried inside it) before the BT.2020nc RGB->YCbCr conversion.
Sources that are already HDR (PQ/HLG) or wide-gamut are refused unless `--force-source`.

## What is and is not measured

The self-test proves the colour-science core and the regressions listed in CHANGELOG.md. QC proves the
file is structurally and technically what was requested. Neither measures *creative* quality; whether a
conversion is "easier to grade" or lowers rejection rates needs a blind colourist study, which this
repository does not claim to have run.


## v1.2 restoration and ACES stages

**Artifact removal.** RGB is rotated into an orthonormal opponent space; each plane is denoised by 8x8 DCT hard
thresholding over overlapping blocks (step 2) with sparsity-weighted aggregation. The threshold is
`7 * strength * sigma`, where sigma combines (a) the JPEG table level when the file provides it (RMS of the ten
lowest-frequency quantizer steps / sqrt(12)), else 2x the measured 8x8 blockiness (capped steps, median over grid lines, minus the strongest off-grid
phase, so content edges and periodic textures do not count), (b) a texture-robust noise floor
(25th percentile of per-block median |HH|, capped at 0.02, weight 0.55) and (c) the source's own quantization
noise. With a JPEG luma table the result is projected so every aligned 8x8 luma DCT coefficient stays within the
quantization interval the file encodes.

**Bit-depth reconstruction.** A range-gated a-trous B3 filter (dilations 1..16) averages only neighbours within
~1 source LSB, in symmetric pairs, and after every level the result is clamped to the source value +/-0.5 LSB.

**Upscale.** Separable Lanczos-3 with 80% anti-ringing clamp to the two nearest source samples per axis.

**Scene-referred ACES.** For each pixel the display luminance Y (nits, clamped to the peak) is mapped to scene
luminance with the inverse ACES 2.0 tone scale for the target peak; RGB is scaled by scene/Y (hue and
chromaticity unchanged) and converted to AP0 with Bradford adaptation. See docs/QUALITY.md for verification
status and caveats.
