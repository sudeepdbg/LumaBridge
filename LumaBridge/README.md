# LumaBridge

**LumaBridge** converts SDR stills and clips into HDR masters for media supply
chains: restoration, inverse tone mapping, gamut fitting, **HDR10 / ProRes 4444 XQ /
DNxHR HQX / ACES2065-1** deliverables, and a **checksummed manifest with automated QC**
for every output.

Single C++17 binary, runs on-prem (no cloud, no telemetry), MIT licensed.
Linux and macOS (POSIX). Video needs **ffmpeg >= 5.1** with libx265 and prores_ks.

> Formerly "HDRForge". v1.1/v1.2 fix correctness defects and replace the restoration and ACES stages;
> read [CHANGELOG.md](CHANGELOG.md) before comparing output with older versions.
> Measured results and their limits: [docs/QUALITY.md](docs/QUALITY.md). How to read the analytics page: [docs/ANALYTICS.md](docs/ANALYTICS.md).

## The four jobs

| job | how (v1.2) | evidence |
| --- | --- | --- |
| Remove compression artifacts, upscale to 4K | sliding-window DCT shrinkage driven by the file's own JPEG tables (blind estimate for video), constrained to stay consistent with the JPEG data; anti-ringing Lanczos-3 | +0.5 dB at JPEG q30; at/above bicubic (v1.0 was 1.7 dB below it) |
| 8-bit to 16-bit | constrained de-contouring: rebuilds gradients, never leaves the source's +/-0.5 LSB cell | 6x closer to the true signal; banding in the PQ master 8 codes -> ~1 |
| Expand dynamic range and gamut | continuous inverse tone map (or BT.2408), hue-preserving gamut fit into P3-D65 / BT.2020 | gamut use measured per job; curve self-tested |
| Scene-referred ACES2065-1 | inverse ACES 2.0 tone scale at the target peak, Bradford to ACES white, AP0 half EXR | reads in reference OpenEXR; round-trips to the master within 0.05% |

Classical upscaling is bicubic-class; learned super-resolution needs an ONNX model (backend untested in this release).

## Why it fits a supply chain

| need | what LumaBridge does |
| --- | --- |
| **Traceability** | `<name>.manifest.json` per delivery: tool version, host, UTC time, profile, full settings, SHA-256 + size of source and every output, colour spec, MaxCLL/MaxFALL |
| **Automated QC** | pass / warn / fail checks; the finished file is read back with ffprobe to prove colour tags, frame count, frame rate, resolution, audio and HDR10 SEI |
| **Integrity** | `lumabridge verify` re-hashes deliverables after any copy, transfer or archive |
| **Reproducibility** | same input + settings give bit-identical pixels on any thread count |
| **Orchestration** | stable exit codes, `--json`, `batch`, `watch` hot folder, REST API with job queue |
| **Safety** | refuses already-HDR or wide-gamut sources; rejects bad settings instead of clamping; atomic output files |

## Build

```bash
sudo apt install build-essential cmake zlib1g-dev ffmpeg
cmake -S engine -B engine/build -DCMAKE_BUILD_TYPE=Release
cmake --build engine/build -j
./engine/build/lumabridge selftest        # 54 colour-science, I/O, restoration, analytics and regression checks
```

### Optional: ONNX Runtime backend (learned super-resolution / denoise)

The classical backend (deblock, DCT denoise, Lanczos upscale) always works and needs nothing extra. The ONNX
backend lets a trained model do denoising/upscaling instead, if you have one.

```bash
# macOS (Apple Silicon or Intel) — Homebrew installs headers + library, CMake finds them automatically:
brew install onnxruntime
cmake -S engine -B engine/build -DCMAKE_BUILD_TYPE=Release -DLUMABRIDGE_WITH_ONNX=ON
cmake --build engine/build -j

# Linux / manual install elsewhere: point CMake at a distribution containing include/ and lib/
cmake -S engine -B engine/build -DLUMABRIDGE_WITH_ONNX=ON -DONNXRUNTIME_DIR=/path/to/onnxruntime
```

Check the install without running a job:

```bash
./engine/build/lumabridge models --dir models
#   ONNX Runtime compiled in: yes
#   Looking in: models
#     denoiser.onnx    not found
#     upscaler.onnx    not found
#   --backend onnx would FAIL (no usable model found)
```

**Building with ONNX does not by itself improve anything — you also need actual model files.** The repository
ships none. Drop `denoiser.onnx` and/or `upscaler.onnx` into `models/` (either one alone is fine; the missing
one just leaves that stage on the classical path). Contract, read by `lumabridge models`:

* input/output: float32 RGB, `[1,3,H,W]` (NCHW) or `[1,H,W,3]` (NHWC), values in a fixed range (default 0..1)
* optional sidecar `denoiser.json` / `upscaler.json`: `{"layout":"NCHW","range":[0,1],"scale":4,"tile":512}`
* any Real-ESRGAN/ESPCN-style network exported to ONNX fits this; `scale` is the upscaler's spatial factor

Then: `--backend onnx` (fails loudly if unavailable — see `lumabridge models`) or `--backend auto` (uses ONNX
when a model loads, classical otherwise, silently). **Not verified in this repository's test passes:** I cannot link against a real onnxruntime library in this sandbox (network access to the project is
blocked here), so this path is reviewed and fixed reactively as real build errors surface, not pre-verified
end-to-end. Treat it as implemented-but-unverified until `cmake --build` succeeds for you and a model has
actually run through it.


## Use

```bash
lumabridge convert --in master.mp4 --out deliver/ --profile default          # still or video
lumabridge video   --in clip.mov --out clip_hdr.mov --codec prores4444xq --scale 1
lumabridge batch   --in ingest/ --out deliver/ --recursive --jobs 2 --skip-existing --report report.json
lumabridge watch   --in /mnt/ingest --out /mnt/deliver --profile archive-safe   # --once for cron
lumabridge restore --in frame.jpg --out frame_restored.png --scale 2          # SDR restoration only (16-bit PNG)
lumabridge probe   --in clip.mp4                                              # HDR? wide gamut? interlaced? artifact levels
lumabridge verify  --manifest deliver/clip/clip.manifest.json                 # prove files are intact
```

**Exit codes:** `0` ok (QC pass/warn) | `1` runtime error | `2` usage error | `3` QC failure.

### Profiles

`lumabridge profiles` lists them; custom: `--profile spec.json`
(`{"name": "...", "settings": {"nits": 1000, "itm": "bt2408"}}`). Explicit flags override the profile.

| profile | intent |
| --- | --- |
| `default` | look-oriented upconversion, 1000 nits P3-D65, 4K restore |
| `archive-safe` | BT.2408 mapping: **SDR white = 203 nits**, no look change, no resize |
| `hdr10-4000` | 4000-nit BT.2020 grading master |
| `proxy-fast` | review proxy: no upscale, light denoise, fast x265 |

> **Decide per title.** The default `expand` mode stretches SDR 100% white up to the
> target peak (1000 nits), so graphics, logos and subtitles become very bright. For
> compliance-sensitive or legacy work use `--itm bt2408` / `archive-safe`.

### Deliverables

| source | outputs |
| --- | --- |
| still | 16-bit PQ PNG (valid cICP), **scene-referred** ACES2065-1 half EXR, optional ACEScct EXR (of the scene-linear data), analytics JSON, manifest |
| video | HEVC Main10 HDR10 (BT.2020 / PQ / limited, ST 2086 + **measured** CTA-861.3 MaxCLL/MaxFALL) **or** ProRes 4444 XQ **or** DNxHR HQX; exact frame rate; audio and timecode carried; manifest |

ProRes/DNxHR carry colour tags only (no HDR10 SEI; MOV cannot signal range);
MaxCLL/MaxFALL are recorded in the manifest instead.

## Server

```bash
export LUMABRIDGE_TOKEN=$(openssl rand -hex 24)
lumabridge serve --bind 0.0.0.0 --port 8099 --jobs 2 --data-dir /var/lib/lumabridge --retention-hours 168
```

* Binds to **127.0.0.1 by default**; a non-loopback bind **refuses to start without a token** (`--insecure` overrides).
* Auth: `Authorization: Bearer`, `X-API-Key`, or `?token=` (for `<img>`/download links). Use a TLS reverse
  proxy for shared deployments; tokens in URLs can appear in proxy logs.
* Uploads stream to disk; bounded queue (`--queue`, 429 when full); jobs persist across restarts
  (interrupted jobs are marked, not lost); `SIGTERM` cancels running jobs and exits cleanly.
* `models`, `threads`, `workers` are operator-only and cannot be set over the API.

```
POST   /api/process?name=a.mov&profile=archive-safe&nits=1000   raw bytes -> 202 {job_id}
GET    /api/jobs | /api/job/{id} | /api/job/{id}/analytics | /api/job/{id}/manifest
GET    /api/job/{id}/file/{result.png|result.exr|result.mp4|result.mov|manifest.json|...}[?download=1]
DELETE /api/job/{id}      GET /api/health (no auth)      GET /api/system      GET /api/profiles
```

Docker: `LUMABRIDGE_TOKEN=... docker compose -f docker/docker-compose.yml up --build`
(runs `selftest` at build time, healthcheck, read-only root, non-root user).

## Settings

Accepted as CLI flags, profile keys and API query parameters. Out-of-range values are rejected.

```
  gamut p3d65|bt2020      target gamut (default p3d65)
  nits 480..4000          target peak luminance (default 1000)
  white 100..400          reference white in nits (default 203)
  itm expand|bt2408       expand: look-oriented expansion;
                          bt2408: SDR white -> reference white, no expansion
  scale 1|2|3|4           upscale factor (1 = keep resolution)
  long-edge N             cap for the long edge in pixels (default 3840)
  denoise 0..1            compression-artifact / noise removal strength
  deblock 0|1             8x8 block-grid removal
  shadow 0..1             shadow lift          sat 1..1.4  chroma expansion
  hldesat 0..1            highlight desaturation
  transfer srgb|bt709     assumed SDR source transfer
  backend auto|classical|onnx   models DIR
  aces 0|1  acescct 0|1  png 0|1  pfm 0|1   still deliverables
  aces-mode scene|display scene: scene-referred via inverse ACES 2.0 tone scale (default)
                          display: display-linear / reference white (legacy)
  denoiser dct|bilateral  upscaler lanczos|edge  dequant 0|1  sharpen 0..1
  fidelity 0|1            CIEDE2000 round-trip metric (stills)
  threads N               pixel threads (0 = all cores)
video: codec hevc|prores4444xq|prores422hq|dnxhr-hqx  crf N  preset NAME
       bitrate KBPS  workers N  audio copy|none  force-source 0|1  max-frames N
```

## Known limitations

* **Source assumptions:** stills are treated as sRGB/BT.709; embedded ICC profiles (Display P3, Adobe RGB) are
  **ignored**. Video must be BT.709-class SDR (BT.601 for untagged SD). Wide-gamut/HDR video is refused.
* **No per-shot or temporal analysis:** each frame is converted independently (deterministic, but no
  scene-adaptive grading, no Dolby Vision / HDR10+ dynamic metadata).
* **Formats:** stills PNG/JPEG/BMP/TGA only (no TIFF/EXR/DPX input); no image-sequence input yet.
* **Classical upscaler cost:** UHD upscaling is CPU-heavy; plan roughly one core-second per megapixel-frame
  per stage, and use `proxy-fast` for review. Memory per in-flight 4K frame is about 1 GB (the engine caps
  workers to ~60% of available RAM).
* **MaxCLL/MaxFALL patching:** the HEVC content-light-level SEI is written as a placeholder at encode start
  and patched in place once all frames are measured; QC reads it back and fails the delivery if it differs.
* ONNX super-resolution backend is optional and has **never been built or run** in these test passes; treat it as unverified code.
* Scene-referred ACES uses the ACES 2.0 tone scale only (no chroma/gamut compression inverse) and is not yet checked against the official reference implementation; see docs/QUALITY.md.
* ACES EXR is produced for stills only; video outputs are display-referred HDR masters.
* Not a substitute for a colourist's eye: see [docs/PIPELINE.md](docs/PIPELINE.md) for what is and is not measured.

## License

MIT, see [LICENSE](LICENSE). Bundled libraries: [docs/THIRD_PARTY.md](docs/THIRD_PARTY.md).

*Created using Anthropic Claude. Keep on internal versions until a human has reviewed and verified the content.*
