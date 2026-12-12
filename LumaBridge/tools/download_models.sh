#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# Optional helper: install a community ONNX upscaler into models/.
#
# LumaBridge does NOT require any model — the classical DSP backend is the
# default and always compiled in. This script is a convenience for people who
# want to try the ONNX path.
#
# Usage:
#   tools/download_models.sh <url-or-path-to-model.onnx> [upscaler|denoiser]
#
# Where to get weights:
#   * official Real-ESRGAN repo (PyTorch .pth, needs a one-line ONNX export):
#       https://github.com/xinntao/Real-ESRGAN
#   * community ONNX conversions exist in various release mirrors; check the
#     Real-ESRGAN ecosystem. Export contract: float32 RGB, [1,3,H,W],
#     values 0..1, spatial output = scale x input.
set -euo pipefail
SRC="${1:-}"
KIND="${2:-upscaler}"
DIR="$(cd "$(dirname "$0")/.." && pwd)/models"
mkdir -p "$DIR"

if [[ -z "$SRC" ]]; then
  cat <<EOF
Usage: $0 <url-or-path-to-model.onnx> [upscaler|denoiser]

No bundled download URL: community mirrors change frequently, so point this
script at the ONNX file you want (see header comment for the official sources).
EOF
  exit 1
fi

TMP="$DIR/.tmp_model.onnx"
if [[ -f "$SRC" ]]; then cp "$SRC" "$TMP"; else curl -fL --retry 2 -o "$TMP" "$SRC"; fi

# validate ONNX container magic (protobuf field 1, wire type 0 -> 0x08)
if [[ "$(head -c 1 "$TMP" | xxd -p)" != "08" ]]; then
  echo "ERROR: file does not look like an ONNX model (bad magic byte)"; rm -f "$TMP"; exit 1
fi
mv "$TMP" "$DIR/$KIND.onnx"
echo "installed: models/$KIND.onnx ($(du -h "$DIR/$KIND.onnx" | cut -f1))"

if [[ "$KIND" == "upscaler" ]]; then
  cat > "$DIR/upscaler.json" <<'EOF'
{"layout":"NCHW","range":[0,1],"scale":4,"tile":512}
EOF
  echo "wrote default sidecar models/upscaler.json (edit 'scale' if your model is x2)"
fi

cat <<'EOF'

Next steps:
  1. rebuild the engine with -DLUMABRIDGE_WITH_ONNX=ON -DONNXRUNTIME_DIR=...
     (or: apt install libonnxruntime-dev)
  2. run with --backend auto — the engine uses the model when present and
     falls back to the classical DSP per stage if anything fails to load.
EOF
