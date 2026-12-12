#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Generate synthetic SDR test media for LumaBridge.

Creates low-fidelity, compression-stressed 8-bit sources that exercise every
pipeline stage:
  samples/synthetic_scene.jpg   960x540 scene with gradients, patches,
                                specular highlights, simulated 8x8 JPEG
                                blocking, ringing and noise
  samples/color_patches.png     Macbeth-like patch grid (good for analytics)
  samples/testclip.mp4          2s 24fps 480x270 synthetic clip (needs ffmpeg)
"""
import math
import os
import struct
import subprocess
import sys
import zlib

W, H = 960, 540
OUT = os.path.join(os.path.dirname(__file__), "..", "samples")


def srgb_to_linear(v):
    return v / 12.92 if v <= 0.04045 else ((v + 0.055) / 1.055) ** 2.4


def make_scene():
    px = bytearray(W * H * 3)
    # Macbeth-like reference patches (sRGB 0..1)
    patches = [
        (0.455, 0.300, 0.255), (0.750, 0.560, 0.400), (0.360, 0.480, 0.620),
        (0.335, 0.405, 0.375), (0.540, 0.430, 0.545), (0.620, 0.790, 0.720),
        (0.855, 0.455, 0.310), (0.375, 0.340, 0.590), (0.700, 0.480, 0.215),
        (0.860, 0.670, 0.540), (0.435, 0.520, 0.320), (0.790, 0.690, 0.335),
    ]
    for y in range(H):
        for x in range(W):
            u, v = x / W, y / H
            # sky gradient (bright, near highlight clipping)
            r = 0.55 + 0.35 * u
            g = 0.62 + 0.30 * u
            b = 0.78 + 0.20 * (1 - v)
            # sun / specular blob -> will hit 1.0
            d = math.hypot(u - 0.72, (v - 0.25) * 1.4)
            if d < 0.10:
                t = 1.0 - d / 0.10
                r += 0.5 * t; g += 0.5 * t; b += 0.45 * t
            # ground
            if v > 0.62:
                t = (v - 0.62) / 0.38
                r = 0.32 * (1 - t) + 0.42 * t * (0.6 + 0.4 * math.sin(u * 40))
                g = 0.30 * (1 - t) + 0.34 * t
                b = 0.24 * (1 - t) + 0.22 * t
            # color checker in the foreground
            if 0.08 < u < 0.52 and 0.30 < v < 0.58:
                pi = int((u - 0.08) / 0.44 * 4) % 4
                pj = int((v - 0.30) / 0.28 * 3) % 3
                r, g, b = patches[pj * 4 + pi]
                # thin gap between patches -> high-frequency edges
                fx = ((u - 0.08) / 0.44 * 4) % 1
                fy = ((v - 0.30) / 0.28 * 3) % 1
                if fx < 0.03 or fy < 0.03:
                    r *= 0.6; g *= 0.6; b *= 0.6
            # saturated test stripes (gamut expansion stress)
            if 0.62 < u < 0.94 and 0.55 < v < 0.90:
                k = int((u - 0.62) / 0.32 * 6)
                sat = [(.9, .05, .05), (.05, .9, .05), (.05, .05, .9),
                       (.9, .9, .05), (.9, .05, .9), (.05, .9, .9)][k]
                r, g, b = sat
            # 8-bit quantization + simulated sensor noise
            n = 0.012 * math.sin((x * 7 + y * 13) % 97) + 0.008 * math.sin((x * 3 - y * 5) % 53)
            for i, c in enumerate((r, g, b)):
                val = min(1.0, max(0.0, c + n))
                px[(y * W + x) * 3 + i] = int(val * 255 + 0.5)
    return bytes(px)


def jpeg_artifacts(px, quality_blocks=True):
    """Simulate 8x8 DCT blocking + ringing by quantizing block AC energy and
    adding halo steps at block boundaries."""
    out = bytearray(px)
    for by in range(0, H, 8):
        for bx in range(0, W, 8):
            for c in range(3):
                vals = []
                for yy in range(by, min(by + 8, H)):
                    for xx in range(bx, min(bx + 8, W)):
                        vals.append(px[(yy * W + xx) * 3 + c])
                mean = sum(vals) / len(vals)
                # quantize intra-block variation (DC survives, AC crushed)
                q = 10 if quality_blocks else 4
                for yy in range(by, min(by + 8, H)):
                    for xx in range(bx, min(bx + 8, W)):
                        i = (yy * W + xx) * 3 + c
                        d = px[i] - mean
                        d = int(d / q) * q  # coarse AC quantization
                        out[i] = max(0, min(255, int(mean) + d))
    # block-boundary ringing: add a half-step halo on one side of each seam
    for by in range(8, H, 8):
        for x in range(0, W, 2):
            for c in range(3):
                i = (by * W + x) * 3 + c
                out[i] = max(0, min(255, out[i] + 3))
    for bx in range(8, W, 8):
        for y in range(0, H, 2):
            for c in range(3):
                i = (y * W + bx) * 3 + c
                out[i] = max(0, min(255, out[i] + 3))
    return bytes(out)


def png_chunk(typ, data):
    c = struct.pack(">I", len(data)) + typ + data
    return c + struct.pack(">I", zlib.crc32(typ + data) & 0xFFFFFFFF)


def write_png(path, w, h, rgb8):
    raw = b"".join(b"\x00" + rgb8[y * w * 3:(y + 1) * w * 3] for y in range(h))
    data = (b"\x89PNG\r\n\x1a\n"
            + png_chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 2, 0, 0, 0))
            + png_chunk(b"IDAT", zlib.compress(raw, 6))
            + png_chunk(b"IEND", b""))
    with open(path, "wb") as f:
        f.write(data)


def write_jpeg(path, w, h, rgb8, quality=28):
    """Write a genuinely low-quality JPEG via ffmpeg if available, else PNG."""
    tmp = path + ".tmp.png"
    write_png(tmp, w, h, rgb8)
    try:
        subprocess.run(
            ["ffmpeg", "-y", "-v", "error", "-i", tmp, "-q:v", str(quality), path],
            check=True)
        os.remove(tmp)
        return True
    except Exception as e:
        print(f"  ffmpeg unavailable ({e}); writing PNG instead of JPEG")
        os.replace(tmp, path)
        return False


def main():
    os.makedirs(OUT, exist_ok=True)
    print("generating synthetic scene ...")
    scene = jpeg_artifacts(make_scene(), quality_blocks=True)
    ok = write_jpeg(os.path.join(OUT, "synthetic_scene.jpg"), W, H, scene, quality=28)
    print(f"  samples/synthetic_scene.jpg ({'ffmpeg jpeg q=28' if ok else 'png fallback'})")
    write_png(os.path.join(OUT, "synthetic_scene.png"), W, H, scene)

    print("generating color patches ...")
    px = bytearray(W * H * 3)
    patches = [
        (0.455, 0.300, 0.255), (0.750, 0.560, 0.400), (0.360, 0.480, 0.620),
        (0.335, 0.405, 0.375), (0.540, 0.430, 0.545), (0.620, 0.790, 0.720),
        (0.855, 0.455, 0.310), (0.375, 0.340, 0.590), (0.700, 0.480, 0.215),
        (0.860, 0.670, 0.540), (0.435, 0.520, 0.320), (0.790, 0.690, 0.335),
        (0.05, 0.05, 0.05), (0.95, 0.95, 0.95), (0.9, 0.1, 0.1),
        (0.1, 0.9, 0.1), (0.1, 0.1, 0.9), (0.9, 0.9, 0.1),
    ]
    cols, rows = 6, 3
    for y in range(H):
        for x in range(W):
            gx = min(cols - 1, int(x / W * cols))
            gy = min(rows - 1, int(y / H * rows))
            r, g, b = patches[gy * cols + gx]
            for i, c in enumerate((r, g, b)):
                px[(y * W + x) * 3 + i] = int(c * 255 + 0.5)
    write_png(os.path.join(OUT, "color_patches.png"), W, H, bytes(px))
    print("  samples/color_patches.png")

    print("generating test clip (ffmpeg testsrc + our synthetic scene) ...")
    try:
        subprocess.run(["ffmpeg", "-y", "-v", "error", "-f", "lavfi",
                        "-i", f"testsrc2=size=480x270:rate=24:duration=2",
                        "-pix_fmt", "yuv420p",
                        os.path.join(OUT, "testclip.mp4")], check=True)
        print("  samples/testclip.mp4 (2s, 24fps, 480x270)")
    except Exception as e:
        print(f"  ffmpeg failed ({e}); skipping clip")
    print("done.")


if __name__ == "__main__":
    sys.exit(main())
