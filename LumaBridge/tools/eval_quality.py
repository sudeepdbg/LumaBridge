#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Objective quality evaluation for LumaBridge restoration stages.

Ground-truth tests (needs: numpy, opencv-python, scikit-image):
  A. artifact removal   GT -> JPEG(q)                  -> restore --scale 1 -> PSNR/SSIM vs GT
  B. restore + upscale  GT -> downscale x2 -> JPEG(q)  -> restore --scale 2 -> PSNR/SSIM vs GT
  C. bit depth          smooth 16-bit GT -> 8-bit      -> restore --scale 1 -> error in 8-bit LSB

usage: tools/eval_quality.py path/to/lumabridge [--configs v10,new] [--extra "--sharpen 0.2"]
"""
import argparse, os, subprocess, sys, tempfile
import numpy as np, cv2
from skimage import data
from skimage.metrics import peak_signal_noise_ratio as psnr, structural_similarity as ssim

CONFIGS = {
    "v10": ["--denoiser", "bilateral", "--upscaler", "edge", "--dequant", "0"],
    "new": ["--denoiser", "dct", "--upscaler", "lanczos", "--dequant", "1"],
}

def images():
    out = {}
    for name in ["astronaut", "coffee", "chelsea", "rocket"]:
        im = getattr(data, name)()
        h, w = (im.shape[0] // 16) * 16, (im.shape[1] // 16) * 16
        out[name] = np.ascontiguousarray(im[:h, :w, :3])
    return out

def run(binary, src_png, scale, cfg, extra, tmp):
    if BLIND and src_png.endswith(".jpg"):   # hide the JPEG tables (what a video frame looks like)
        png = src_png[:-4] + "_blind.png"
        cv2.imwrite(png, cv2.imread(src_png)); src_png = png
    dst = os.path.join(tmp, "out.png")
    cmd = [binary, "restore", "--in", src_png, "--out", dst, "--scale", str(scale),
           "--long-edge", "16384", "--quiet"] + cfg + extra
    subprocess.run(cmd, check=True, stdout=subprocess.DEVNULL)
    im = cv2.imread(dst, cv2.IMREAD_UNCHANGED)
    return cv2.cvtColor(im, cv2.COLOR_BGR2RGB).astype(np.float64) / 65535.0

def score(gt8, est):
    g = gt8.astype(np.float64) / 255.0
    return psnr(g, np.clip(est, 0, 1), data_range=1.0), ssim(g, np.clip(est, 0, 1), channel_axis=2, data_range=1.0)

BLIND = False
JPG = None
def jpeg(im, q):
    """Writes the degraded file to JPG (what the engine is given) and returns its pixels."""
    cv2.imwrite(JPG, cv2.cvtColor(im, cv2.COLOR_RGB2BGR), [cv2.IMWRITE_JPEG_QUALITY, q])
    return cv2.cvtColor(cv2.imread(JPG), cv2.COLOR_BGR2RGB)

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("binary")
    ap.add_argument("--configs", default="v10,new")
    ap.add_argument("--extra", default="")
    ap.add_argument("--qualities", default="30,60,90")
    ap.add_argument("--blind", action="store_true", help="hide JPEG tables from the engine")
    ap.add_argument("--tests", default="ABC")
    a = ap.parse_args()
    cfgs = a.configs.split(",")
    extra = a.extra.split() if a.extra else []
    qs = [int(q) for q in a.qualities.split(",")]
    imgs = images()
    tmp = tempfile.mkdtemp()
    src = os.path.join(tmp, "in.png")
    global BLIND, JPG
    BLIND = a.blind; JPG = os.path.join(tmp, "in.jpg")

    def save(im):
        cv2.imwrite(src, cv2.cvtColor(im, cv2.COLOR_RGB2BGR))

    if "A" in a.tests: print("A. ARTIFACT REMOVAL (JPEG -> restore, same resolution)   mean over %d photos   PSNR dB / SSIM" % len(imgs))
    if "A" in a.tests: print("   %-8s %-16s" % ("JPEG q", "input (no fix)") + "".join("%-16s" % c for c in cfgs))
    for q in (qs if "A" in a.tests else []):
        rows = {"in": []}; rows.update({c: [] for c in cfgs})
        for gt in imgs.values():
            deg = jpeg(gt, q)
            rows["in"].append(score(gt, deg / 255.0))
            for c in cfgs: rows[c].append(score(gt, run(a.binary, JPG, 1, CONFIGS[c], extra, tmp)))
        print("   %-8d " % q + "".join("%5.2f / %.4f  " % tuple(np.mean(rows[k], axis=0)) for k in ["in"] + cfgs))

    if "B" in a.tests: print("\nB. RESTORE + UPSCALE x2 (downscale x2 -> JPEG -> restore)   PSNR dB / SSIM")
    if "B" in a.tests: print("   %-8s %-16s" % ("JPEG q", "bicubic") + "".join("%-16s" % c for c in cfgs))
    for q in ((qs + [None]) if "B" in a.tests else []):
        rows = {"bic": []}; rows.update({c: [] for c in cfgs})
        for gt in imgs.values():
            lr = cv2.resize(gt, (gt.shape[1] // 2, gt.shape[0] // 2), interpolation=cv2.INTER_AREA)
            if q: deg = jpeg(lr, q); inp = JPG
            else: deg = lr; save(deg); inp = src
            bic = cv2.resize(deg, (gt.shape[1], gt.shape[0]), interpolation=cv2.INTER_CUBIC)
            rows["bic"].append(score(gt, bic / 255.0))
            for c in cfgs: rows[c].append(score(gt, run(a.binary, inp, 2, CONFIGS[c], extra, tmp)))
        print("   %-8s " % (q if q else "lossless") + "".join("%5.2f / %.4f  " % tuple(np.mean(rows[k], axis=0)) for k in ["bic"] + cfgs))

    if "C" not in a.tests: return
    print("\nC. BIT DEPTH (smooth 16-bit signal -> 8-bit -> restore)   error in 8-bit LSB")
    h, w = 512, 768
    yy, xx = np.mgrid[0:h, 0:w].astype(np.float64)
    base = 0.30 + 0.10 * xx / w + 0.05 * yy / h + 0.04 * np.exp(-((xx - 500) ** 2 + (yy - 200) ** 2) / (2 * 140 ** 2))
    gt = np.stack([base, base * 0.92 + 0.02, base * 1.05 + 0.01 * np.sin(xx / 90)], axis=2)
    q8 = np.round(gt * 255).astype(np.uint8); save(q8)
    def band(est):
        e = (est - gt) * 255
        step = np.abs(np.diff(est, axis=1)).max() * 255
        return np.sqrt((e ** 2).mean()), np.abs(e).max(), step
    print("   %-22s rmse   max|err|  largest adjacent step" % "")
    print("   %-22s %.3f  %.3f     %.3f   (ideal quantizer rmse = 0.289)" % (("8-bit input",) + band(q8 / 255.0)))
    for c in cfgs:
        for label, ex in [("denoise off", ["--denoise", "0"]), ("default", [])]:
            est = run(a.binary, src, 1, CONFIGS[c], extra + ex, tmp)
            print("   %-22s %.3f  %.3f     %.3f" % ((c + " / " + label,) + band(est)))
            if c == "new" and label == "denoise off":
                viol = np.abs(est * 255 - q8).max()
                print("   %-22s max deviation from 8-bit source = %.3f LSB (guarantee: <= 0.5)" % ("", viol))

if __name__ == "__main__":
    main()
