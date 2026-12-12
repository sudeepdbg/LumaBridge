# Measured quality (v1.3)

Every number here is reproducible: `tools/eval_quality.py <binary>` and `tools/eval_e2e.py <binary>`
(needs numpy, opencv-python, scikit-image, OpenEXR). Test photos are the four colour images bundled with
scikit-image; "v10" runs the v1.0 algorithms (`--denoiser bilateral --upscaler edge --dequant 0`), "new" the
v1.2 defaults. **Four photos is a small set: treat these as regression evidence, not a benchmark, and
re-run on your own material.**

## 1. Artifact removal and upscaling

```
A. ARTIFACT REMOVAL (JPEG -> restore, same resolution)   mean over 4 photos   PSNR dB / SSIM
   JPEG q   input (no fix)  v10             new             
   30       30.37 / 0.8704  30.55 / 0.8788  30.85 / 0.8879  
   60       32.32 / 0.9094  32.55 / 0.9160  32.66 / 0.9204  
   90       36.30 / 0.9554  36.55 / 0.9590  36.47 / 0.9585  

B. RESTORE + UPSCALE x2 (downscale x2 -> JPEG -> restore)   PSNR dB / SSIM
   JPEG q   bicubic         v10             new             
   30       27.07 / 0.7711  26.89 / 0.7746  27.24 / 0.7868  
   60       28.16 / 0.8151  27.72 / 0.8109  28.26 / 0.8253  
   90       29.70 / 0.8693  28.66 / 0.8505  29.74 / 0.8736  
   lossless 31.03 / 0.9147  29.36 / 0.8779  30.93 / 0.9085  
```

* Artifact removal (sliding-window DCT shrinkage + JPEG quantization-constraint projection): about +0.5 dB /
  +0.018 SSIM over the untouched JPEG at q30, roughly 2.5x the v1.0 gain. With the tables hidden (video
  frames) the blind estimate performs the same within 0.05 dB (30.84 / 32.68 / 36.47 dB), and it now ignores
  grid-aligned content edges and periodic textures (see CHANGELOG 1.3).
* **The v1.0 upscaler was worse than plain bicubic** (up to -1.7 dB). The v1.2 Lanczos path is at or slightly
  above bicubic on compressed sources. On a perfectly clean source the default artifact removal costs ~0.1 dB;
  use `--denoise 0` for pristine masters (then +0.13 dB over bicubic).
* Sensor noise (`eval_e2e.py` D): sigma 3/255: 38.7 -> 41.8 dB; sigma 8/255: 30.2 -> 35.8 dB; clean input is
  returned at 46 dB (visually transparent).
* **Limit of the classical path:** interpolation cannot invent detail. This is bicubic-class resolution, cleaned
  up. Learned super-resolution (typically +1-2 dB and visibly more detail) requires an ONNX model through the
  optional backend, which **was not built or tested** in this pass (ONNX Runtime headers were unreachable).
* Speed: HD JPEG -> UHD restoration takes ~1.8 s on one core (artifact removal 1.0 s, bit depth 0.4 s,
  upscale 0.4 s); the full still pipeline with all deliverables ~9 s. Stages are row-parallel.

## 2. Bit depth (8 -> 16 bit)

```
C. BIT DEPTH (smooth 16-bit signal -> 8-bit -> restore)   error in 8-bit LSB
                          rmse   max|err|  largest adjacent step
   8-bit input            0.288  0.500     1.000   (ideal quantizer rmse = 0.289)
   v10 / denoise off      0.288  0.500     1.000
   v10 / default          0.234  0.494     0.584
   new / denoise off      0.049  0.494     0.716
                          max deviation from 8-bit source = 0.502 LSB (guarantee: <= 0.5)
   new / default          0.051  0.541     0.198
```

* The reconstruction is ~6x closer to the true high-bit-depth signal than the 8-bit input (0.288 -> 0.049 LSB)
  and **never leaves the +/-0.5 LSB quantization cell of the source** (hard guarantee, self-tested), so it
  cannot remove real detail: the result re-quantizes to the same 8-bit image.
* Through the whole chain (`eval_e2e.py` E1), an 8-bit sky gradient reached the PQ master with 8-code-value
  steps (10-bit) and 88% of pixels in flat runs in v1.0; v1.2: largest step ~1 code value, no flat runs.
* Limits: reach is +/-~60 px, so extremely shallow gradients (bands wider than that) are only partly smoothed;
  noisy/dithered sources are left alone by design (noise already masks banding).

## 3. Dynamic range and gamut

* Tone curve continuity, peak and BT.2408 mapping are self-tested (see PIPELINE.md).
* Gamut is now **measured** (v1.0 reported a hard-coded 100%): 100% of sampled pixels inside the target; a typical
  photo has 6.5% of pixels beyond BT.709 at defaults (P3, sat 1.10) and 21.7% with `--gamut bt2020 --sat 1.3`.
* Limits: one global curve per frame; no highlight reconstruction (clipped SDR white becomes a flat peak), no
  per-shot or temporal adaptation, no dynamic metadata.

## 4. Scene-referred ACES2065-1

* The EXR is produced by the inverse ACES 2.0 tone scale at the target peak (luminance-only, hue preserved),
  Bradford-adapted to the ACES white, AP0 primaries, half float, ZIP.
* Verified with the **reference OpenEXR library**: AP0 chromaticities attribute, neutral greys exactly neutral,
  all values finite, saturated colours non-negative in AP0.
* Round trip (`eval_e2e.py` E2): EXR luminance pushed through a separately written forward tone scale matches the
  PQ master within 0.05% at every grey level, in both `expand` and `bt2408` modes.
* What to expect in the grade: SDR mid grey sits near 0.38 scene-linear (about one stop above 0.18) because an
  HDR master built around 203-nit reference white is brighter than the ACES rendering of 0.18; clipped SDR
  white in `expand` mode maps to the tone scale's clip point (512 at 1000 nits). Pull exposure or use
  `--itm bt2408` (peak ~2.0) if that is unwanted.
* **Not verified:** agreement with the official ACES 2.0 reference implementation (CTL/OCIO). The curve is
  validated through its design anchors (10 nits mid grey at 100 nits, exact peak at the clip point, exact
  inverse); only the tone scale is inverted, not ACES 2.0's chroma/gamut compression, so saturated colours will
  differ slightly from a full ACES 2.0 view. The file is ACES2065-1 *encoded* OpenEXR, not an ST 2065-4
  container (which requires uncompressed data and a container flag). `--aces-mode display` restores the old
  display-referred output.

*Created using Anthropic Claude. Keep on internal versions until a human has reviewed and verified the content.*
