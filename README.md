# LumaBridge

LumaBridge is an offline C++17 command-line and local-server tool for turning
SDR still images and video into HDR-oriented deliverables. It combines image
restoration, inverse tone mapping, gamut fitting, encoding, quality checks, and
checksummed delivery manifests. It does not upload media or send telemetry.

The buildable project lives in [`LumaBridge/`](LumaBridge/). Its detailed
project README, quality notes, pipeline description, and third-party notices
are in that directory.

## What it does

- Converts SDR stills and clips to PQ/HDR outputs, including HEVC HDR10, ProRes,
  and DNxHR video, and still-image PNG/EXR deliverables.
- Provides classical deblocking, denoising, de-contouring, and Lanczos-based
  resizing. An optional ONNX Runtime backend can use user-supplied models.
- Writes per-delivery manifests with settings and file hashes, and verifies
  those files later; conversion includes output QC.
- Supports CLI conversion, batch and watch-folder jobs, probing, and a local
  REST API with a browser interface.

This is a technical conversion tool, not a replacement for a colourist or
title-by-title review. Inputs are assumed to be SDR; wide-gamut or HDR sources
are refused. Embedded still-image ICC profiles are not interpreted, and
scene-adaptive grading and dynamic HDR metadata are not supported. See the
[quality report](LumaBridge/docs/QUALITY.md) and
[pipeline notes](LumaBridge/docs/PIPELINE.md) for measured behavior and
limitations.

## Requirements

- CMake 3.16+, a C++17 compiler, zlib, and POSIX threads.
- For video operations: FFmpeg 5.1+ with the required encoders (including
  `libx265` and `prores_ks` for the documented video formats), plus `ffprobe`.
- Optional ONNX Runtime for learned-model inference. The repository does not
  include model files; ONNX support is off by default.

The documented and tested target environments are Linux and macOS. The code
uses POSIX facilities and is not documented as Windows-compatible.

## Build and test

From the repository root:

```bash
# Linux package example; on macOS install CMake, zlib, and FFmpeg with Homebrew.
sudo apt install build-essential cmake zlib1g-dev ffmpeg
cmake -S LumaBridge/engine -B LumaBridge/engine/build -DCMAKE_BUILD_TYPE=Release
cmake --build LumaBridge/engine/build -j
ctest --test-dir LumaBridge/engine/build --output-on-failure
```

`ctest` runs the `lumabridge selftest` suite. The resulting executable is
`LumaBridge/engine/build/lumabridge`.

## Quick use

```bash
LumaBridge/engine/build/lumabridge selftest
LumaBridge/engine/build/lumabridge profiles
LumaBridge/engine/build/lumabridge convert --in clip.mp4 --out deliver/ --profile default
LumaBridge/engine/build/lumabridge restore --in frame.jpg --out restored.png --scale 2
LumaBridge/engine/build/lumabridge probe --in clip.mp4
LumaBridge/engine/build/lumabridge verify --manifest deliver/clip/clip.manifest.json
```

Run `lumabridge --help` or consult [`LumaBridge/README.md`](LumaBridge/README.md)
for the complete CLI, profiles, settings, API, Docker, and ONNX instructions.
Exit codes are stable for automation: `0` success (QC pass or warning), `1`
runtime error, `2` usage error, and `3` QC failure.

## Local server

The server binds to loopback by default. For a shared deployment, set a token
and put the service behind a TLS reverse proxy:

```bash
export LUMABRIDGE_TOKEN="$(openssl rand -hex 24)"
LumaBridge/engine/build/lumabridge serve --bind 0.0.0.0 --port 8099
```

Docker instructions and the Compose file are under
[`LumaBridge/docker/`](LumaBridge/docker/).

## License

MIT; see [`LumaBridge/LICENSE`](LumaBridge/LICENSE). Third-party components are
listed in [`LumaBridge/docs/THIRD_PARTY.md`](LumaBridge/docs/THIRD_PARTY.md).
