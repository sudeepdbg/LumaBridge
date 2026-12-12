# Changelog

## 1.3.3

Found on the first real build against an installed ONNX Runtime (Homebrew, macOS) — this backend had
never actually been compiled before, only reviewed.

* **Fixed a wrong API name:** `backend_onnx.cpp` called `Session::GetInputNameAlloc` /
  `GetOutputNameAlloc`, which do not exist. The real methods are `GetInputNameAllocated` /
  `GetOutputNameAllocated`. Four call sites (two in model loading, two in `lumabridge models`
  diagnostics). Everything else in the file — session/tensor/shape calls — compiled clean against the
  real header on the first try, so this looks like an isolated mistake rather than a wider mismatch.
* **Still not verified end-to-end:** I have no way to link against a real onnxruntime library in this
  sandbox (network access to the project is blocked here), so this fix is based on the exact method the
  compiler flagged plus confidence in the real API surface, not a sandbox compile+run. If `cmake --build`
  still fails, paste the new error — each one narrows this down further.

## 1.3.2

Found while answering "how do I install ONNX" for a macOS build.

* **Silent backend fallback fixed.** `--backend onnx` (CLI, API, or settings) with no ONNX support compiled in,
  or no usable model file, used to quietly run the classical DSP backend instead and report success — there
  was no way to tell ONNX wasn't actually used short of reading `backendUsed` in the manifest. It now fails
  immediately with an explicit error naming the cause and pointing at the new `models` command. `--backend auto`
  is unaffected: it still falls back to classical silently, as intended.
* **New `lumabridge models [--dir DIR] [--json]` command.** Reports whether this binary was compiled with ONNX
  Runtime, and for each expected file (`denoiser.onnx`, `upscaler.onnx`) whether it is present, loads, and its
  input/output tensor shape and layout — so an ONNX install can be checked without running a full job.
* **CMake now finds Homebrew's onnxruntime automatically on macOS** (`/opt/homebrew/opt/onnxruntime` on Apple
  Silicon, `/usr/local/opt/onnxruntime` on Intel, or via `brew --prefix onnxruntime` if `brew` is on PATH), and
  bakes the library's real location into the binary (`rpath`) so it runs without `DYLD_LIBRARY_PATH`.
* 3 new self-test checks (54 total).

## 1.3.1

Found from a real job's QC failure (`audio_preserved`), reproduced, fixed, regression-tested.

* **`audio_preserved` could fail even when the output DOES have audio.** `probeOutput`'s main ffprobe call
  carried `-select_streams v:0` (meant only for packet counting) onto the whole stream listing, so the audio
  stream was invisible to the check regardless of whether it was actually in the file. Packet counting is now a
  separate, still-filtered call; stream listing is unfiltered.
* **A full-length video run could silently drop one video frame.** `-shortest` was always passed with
  `-c:a copy`, intended to stop a `--max-frames` test run's audio trailing past a deliberately truncated video.
  It also triggers whenever the audio and video stream lengths do not land on exactly the same sample, dropping
  a full frame even on a normal, non-truncated run. `-shortest` now applies only when `--max-frames` is set.
* 2 new self-test checks (51 total) build a real audio+video clip and assert both facts.

## 1.3.0

Analytics and UI correctness, found by reviewing a real job's analytics page and then rendering the UI in a
headless browser. Guide to every tile and scope: docs/ANALYTICS.md.

### Fixed
* **Waveforms were scrambled** in both UIs (engine stores column-major, UI read row-major). Redrawn correctly with
  labelled scales; the layout is now published in the JSON and pinned by self-tests.
* **Vectorscope** used a non-standard orientation with a ~9% graticule mismatch; now Cb right / Cr up with 75%
  targets computed from the BT.709 matrix.
* **Fabricated metrics removed:** `ringing`, `jpeg_quality_estimate`, ratio-based `blocking`, and a noise figure that
  measured texture. Replaced by the estimators the restoration stage actually uses (`noise_sigma`,
  `compression_sigma`, `blockiness_8x8`) and a real `jpeg_quality` read from the file's tables (JPEG sources only).
* **Blockiness estimator** no longer mistakes grid-aligned content edges (pillarbox bars, titles) or periodic
  textures for compression: median over grid lines with off-grid control phases. This also stops the restoration
  stage over-smoothing such frames. Gain recalibrated; blind restoration matches the table-driven path.
* **Gamut membership** counted colours exactly on a gamut edge as outside (an sRGB test clip read "55% in sRGB").
* **Colourfulness** replaces HSV saturation, which overstated dark footage.
* **Video analytics** are labelled as one frame of the clip and carry clip-wide MaxCLL/MaxFALL; frame and clip light
  levels now use the same (container) signal, so a frame cannot exceed the clip.
* Histogram and parade no longer flattened by clipped bins; PQ histogram labels no longer overlap; "upscal" typo.
* **Next.js UI did not compile** (React 19 ref-callback types). It now type-checks and `next build` succeeds.
* A deleted-helper regression in the embedded UI was caught by the browser test before release.

### Changed
* Analytics schema `lumabridge.analytics/2` (keys above). 9 new self-test checks (49 total).

## 1.2.0

Driven by measurement (`tools/eval_quality.py`, `tools/eval_e2e.py`; results in docs/QUALITY.md).

### Output changes
* **ACES2065-1 EXR is now scene-referred** (inverse ACES 2.0 tone scale at the target peak). v1.x wrote
  display-referred light divided by reference white in AP0 primaries, which is not scene-referred.
  `--aces-mode display` keeps the old behaviour. ACEScct is derived from the scene-linear data.
* **Artifact removal:** sliding-window DCT shrinkage replaces the bilateral filter; uses the JPEG quantization
  tables when present, with projection onto the quantization constraint set; calibrated blind estimate otherwise.
  Noise estimation is texture-robust (clean masters are not softened).
* **Bit depth:** new constrained de-contouring stage (`--dequant`, on by default for 8-bit sources).
* **Upscaler:** anti-ringing Lanczos-3 replaces the v1.0 "edge-directed" filter, which measured up to 1.7 dB
  *below* bicubic. `--upscaler edge` / `--denoiser bilateral` keep the old algorithms for comparison.
* Analytics: `gamut.in_target` is measured (it was hard-coded to 100); added `in_bt709`, `beyond_bt709`.

### New
* `restore` command (SDR restoration only, 16-bit PNG); `probe` reports artifact estimates and JPEG table levels.
* Settings: `aces-mode`, `denoiser`, `upscaler`, `dequant`, `sharpen`. 9 new self-test checks (40 total).

### Not done
* ONNX backend still unbuilt/untested. ACES tone scale not compared against the official CTL/OCIO reference.

## 1.1.0 (renamed from HDRForge 1.0.0 to LumaBridge)

### Correctness (output changes)
* **Tone curve:** removed a 40-nit step at the highlight knee (shoulder now starts at the lower segment's value; slope still matched). Output differs from v1.0 in the 0.8-1.0 SDR range.
* **ACES2065-1 / ACEScct:** added Bradford D65->ACES adaptation. v1.0 EXRs had a colour cast (P3 white = 0.998 / 1.009 / 1.080 instead of neutral).
* **PNG cICP chunk:** was 6 bytes with invalid code points (range 16), rejected by strict decoders such as ffmpeg; now 4 bytes with valid values. This also broke the v1.0 `video` command, which re-read its own PNG frames.
* **HDR10 video:** BT.2020 container primaries (v1.0 signalled P3 primaries); BT.2020nc matrix and limited range applied during RGB->YCbCr (v1.0 left swscale at its BT.601 default while tagging BT.2020nc); MaxCLL/MaxFALL passed as `max-cll=cll,fall` and defined per CTA-861.3 (max of R,G,B).
* Peak limiting scales the pixel instead of clipping channels independently (no hue rotation).
* Video decode honours the source matrix/range; fps is the exact source rational (v1.0 forced <=30 fps and <=1280 px).

### Security / robustness
* No shell: `popen()` with string-built commands replaced by argv-based spawn; `file:` protocol and protocol whitelist for ffmpeg.
* Server: loopback default, token auth, no wildcard CORS, bounded queue + worker pool, mutex-protected job state (v1.0 had data races), streamed upload/download, persisted jobs, graceful shutdown, retention, health endpoint, allowlisted files, operator-only `models/threads/workers`.
* UI: fixed stored XSS (job names/errors were inserted into `innerHTML` unescaped); token support.
* Settings are validated and rejected, not silently clamped.
* Unsupported input types (tif, webp) are rejected up front (the bundled decoder never supported them).

### New
* `convert`, `batch`, `watch`, `probe`, `verify`, `profiles`; exit codes 0/1/2/3.
* Manifest (SHA-256, settings, colour spec) + QC with file read-back; ProRes 4444 XQ, DNxHR HQX, HEVC HDR10 outputs.
* `--itm bt2408` mode and `archive-safe` profile.
* Row-parallel pipeline, bit-identical for any thread count; cancellation; memory-aware video workers.
* 18 new self-test checks (31 total) covering each defect above.

### Breaking changes
* Binary, namespace, env and metadata names: `hdrforge` -> `lumabridge`. Server binds 127.0.0.1 by default. Video outputs keep source resolution/fps unless scaled. Windows is not supported (POSIX process APIs).

*Created using Anthropic Claude. Keep on internal versions until a human has reviewed and verified the content.*
