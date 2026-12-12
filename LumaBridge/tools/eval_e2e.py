#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""End-to-end checks of the four LumaBridge jobs on the full pipeline.

  D. sensor-noise removal vs ground truth                      (restore)
  E1. banding in the final PQ master from an 8-bit gradient    (process)
  E2. scene-referred ACES2065-1 EXR, read with the reference OpenEXR library,
      and "viewed" through the forward ACES 2.0 tone scale vs the PQ master
  E3. measured gamut usage / dynamic range                     (analytics)

needs: numpy, opencv-python, scikit-image, OpenEXR      usage: tools/eval_e2e.py path/to/lumabridge
"""
import os, sys, json, subprocess, tempfile, math
import numpy as np, cv2, OpenEXR
from skimage import data
from skimage.metrics import peak_signal_noise_ratio as psnr

L = sys.argv[1]
T = tempfile.mkdtemp()
def sh(*a): subprocess.run([L, *a], check=True, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
def process(src, out, *a): sh('process', '--in', src, '--out', out, '--quiet', *a)
def readexr(p):
    f = OpenEXR.File(p); ch = f.channels()
    px = ch["RGB"].pixels if "RGB" in ch else np.stack([ch[c].pixels for c in "RGB"], 2)
    return np.asarray(px, dtype=np.float64), f.header()
def pq_to_nits(e):
    m1, m2, c1, c2, c3 = 2610/16384, 2523/4096*128, 3424/4096, 2413/4096*32, 2392/4096*32
    p = np.power(np.clip(e, 0, 1), 1/m2)
    return 10000*np.power(np.maximum(p-c1, 0)/(c2-c3*p), 1/m1)
def aces2_forward(x, n):   # independent Python implementation of the ACES 2.0 tone scale
    g, t1, nr, c, cd, wg = 1.15, 0.04, 100.0, 0.18, 10.013, 0.14
    rhit = 128+(896-128)*(math.log(n/nr)/math.log(100)); m0 = n/nr
    m1 = 0.5*(m0+math.sqrt(m0*(m0+4*t1))); u = ((rhit/m1)/((rhit/m1)+1))**g; m = m1/u
    ct = cd/nr*(1+math.log2(n/100)*wg); gip = 0.5*(ct+math.sqrt(ct*(ct+4*t1)))
    r = (gip/m)**(1/g); w2 = c/(-(m1*r)/(r-1)); s2 = w2*m1
    m2 = m1/(((rhit/m1)/((rhit/m1)+w2))**g)
    f = m2*np.power(np.maximum(x, 0)/(np.maximum(x, 0)+s2), g)
    return np.maximum(f*f/(f+t1), 0)*nr

print("D. SENSOR NOISE (Gaussian, 4 photos, restore at 1:1)   PSNR dB vs clean original")
rng = np.random.default_rng(1)
for sig in (0, 3, 8):
    a, b = [], []
    for n in ["astronaut", "coffee", "chelsea", "rocket"]:
        gt = getattr(data, n)()[:, :, :3]; h, w = (gt.shape[0]//16)*16, (gt.shape[1]//16)*16; gt = np.ascontiguousarray(gt[:h, :w])
        noisy = np.clip(gt+rng.normal(0, sig, gt.shape), 0, 255).round().astype(np.uint8) if sig else gt
        cv2.imwrite(T+'/n.png', cv2.cvtColor(noisy, cv2.COLOR_RGB2BGR))
        sh('restore', '--in', T+'/n.png', '--out', T+'/no.png', '--scale', '1', '--quiet')
        o = cv2.cvtColor(cv2.imread(T+'/no.png', cv2.IMREAD_UNCHANGED), cv2.COLOR_BGR2RGB)/65535.
        a.append(99.0 if sig == 0 else psnr(gt/255., noisy/255., data_range=1)); b.append(psnr(gt/255., o, data_range=1))
    print("   sigma=%d/255: input %s -> output %.2f dB" % (sig, "clean " if sig == 0 else "%.2f" % np.mean(a), np.mean(b)))

h, w = 256, 1024; yy, xx = np.mgrid[0:h, 0:w].astype(float); sky = 0.74+0.20*xx/w+0.03*yy/h
img = np.stack([sky*0.97, sky, np.minimum(sky*1.03, 1)], 2); cv2.imwrite(T+'/sky.png', np.round(img[:, :, ::-1]*255).astype(np.uint8))
print("\nE1. BANDING IN THE FINAL PQ MASTER (8-bit sky gradient; steps in 10-bit PQ code values)")
for label, args in [("v1.0 chain (no bit-depth stage)", ["--dequant", "0", "--denoiser", "bilateral", "--denoise", "0"]),
                    ("bit-depth reconstruction only", ["--denoise", "0"]), ("defaults", [])]:
    process(T+'/sky.png', T+'/e1', '--scale', '1', *args)
    pq = cv2.imread(T+'/e1/sky_pq.png', cv2.IMREAD_UNCHANGED).astype(float)/65535*1023
    d = np.abs(np.diff(pq[:, :, 1], axis=1))
    print("   %-32s largest step %.2f | p99.9 %.2f | %4.1f%% of pixels in flat runs" % (label, d.max(), np.percentile(d, 99.9), (d < 1e-3).mean()*100))

g = np.zeros((64, 256, 3), np.uint8)
for i, v in enumerate([20, 60, 118, 180, 235, 255]): g[:, i*40:(i+1)*40] = v
g[:, 240:] = (40, 40, 220); cv2.imwrite(T+'/patch.png', g)
print("\nE2. SCENE-REFERRED ACES2065-1 EXR (reference OpenEXR reader)")
AP0_Y = np.array([0.3439664498, 0.7281660966, -0.0721325464])
for mode in ("expand", "bt2408"):
    process(T+'/patch.png', T+'/e2', '--scale', '1', '--denoise', '0', '--dequant', '0', '--itm', mode, '--shadow', '0', '--sat', '1', '--hldesat', '0')
    ex, hd = readexr(T+'/e2/patch_aces2065-1.exr')
    vals = [ex[32, i*40+20] for i in range(6)]
    print("   itm=%-7s grey 20/60/118/180/235/255 -> scene-linear: %s" % (mode, " ".join("%.3f" % v[1] for v in vals)))
    pq = cv2.imread(T+'/e2/patch_pq.png', cv2.IMREAD_UNCHANGED)[:, :, ::-1].astype(float)/65535
    master = pq_to_nits(pq)[32, [i*40+20 for i in range(6)], 1]            # neutral: G == luminance
    viewed = aces2_forward(np.array([v @ AP0_Y for v in vals]), 1000.0)
    print("   %-11s viewed through ACES 2.0 tone scale (nits): %s" % ("", " ".join("%.1f" % v for v in viewed)))
    print("   %-11s PQ master (nits):                           %s   max rel. diff %.2e" % ("", " ".join("%.1f" % v for v in master), np.max(np.abs(viewed-master)/master)))
    print("   %-11s neutral: %s | finite: %s | min %.4f | max %.1f" % ("", all(abs(v[0]-v[1]) < 1e-3*v[1] and abs(v[1]-v[2]) < 1e-3*v[1] for v in vals), bool(np.isfinite(ex).all()), ex.min(), ex.max()))
print("   header: chromaticities", tuple(round(c, 5) for c in hd["chromaticities"]), "|", hd.get("LumaBridge_aces_encoding"))

print("\nE3. GAMUT / DYNAMIC RANGE (measured by analytics on sampled pixels)")
im = cv2.resize(data.astronaut(), (960, 540), interpolation=cv2.INTER_AREA); cv2.imwrite(T+'/photo.png', cv2.cvtColor(im, cv2.COLOR_RGB2BGR))
for src, args in [(T+'/photo.png', []), (T+'/photo.png', ['--gamut', 'bt2020', '--sat', '1.3']), (T+'/patch.png', [])]:
    process(src, T+'/e3', '--scale', '1', *args)
    a = json.load(open(T+'/e3/'+os.path.splitext(os.path.basename(src))[0]+'_analytics.json'))
    gm, st = a['output']['gamut'], a['output']['stats']
    print("   %-10s %-28s in target %.1f%% | beyond BT.709 %.1f%% | MaxCLL %.0f | MaxFALL %.0f nits" % (os.path.basename(src), " ".join(args) or "(defaults, P3-D65)", gm['in_target'], gm['beyond_bt709'], st['maxcll'], st['maxfall']))
