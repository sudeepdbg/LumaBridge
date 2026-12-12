# AI models (optional)

LumaBridge works fully without any model files — the built-in classical DSP
backend (deblocking, adaptive bilateral denoise, gradient-steered edge-directed
upscaling) is always compiled in and is the default.

To add neural enhancement:

1. Build the engine with ONNX Runtime:

   ```bash
   cmake -S engine -B engine/build -DLUMABRIDGE_WITH_ONNX=ON \
         -DONNXRUNTIME_DIR=/path/to/onnxruntime   # include/ + lib/
   cmake --build engine/build
   ```

   (or `apt install libonnxruntime-dev` on Debian/Ubuntu)

2. Place models here:

   | file            | stage      | contract                                                     |
   | --------------- | ---------- | ------------------------------------------------------------ |
   | `denoiser.onnx` | artifact removal | float32 RGB, `[1,3,H,W]` (NCHW) or `[1,H,W,3]` (NHWC), values 0..1, same shape on output |
   | `upscaler.onnx` | upscaling  | same contract; spatial output = `scale ×` input (e.g. Real-ESRGAN ×2/×4) |

3. Optional per-model sidecar JSON (`denoiser.json` / `upscaler.json`):

   ```json
   { "layout": "NCHW", "range": [0, 1], "scale": 4, "tile": 512 }
   ```

   * `layout`  — NCHW (default) or NHWC
   * `range`   — input value range the model expects
   * `scale`   — spatial scale factor of the upscaler
   * `tile`    — inference tile size (with feathered overlap blending)

Notes:

* Tiling makes arbitrary resolutions work with fixed-input models.
* If a model fails to load, the engine logs a warning and falls back to the
  classical backend per stage — a broken model can never crash a render.
* Any compatible Real-ESRGAN / ESPCN-style network works; export with
  dynamic H/W axes for best results. Point the UI at these files with
  `--backend onnx` or the Backend selector.
