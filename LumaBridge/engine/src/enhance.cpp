// SPDX-License-Identifier: MIT
#include "enhance.hpp"

#include "util.hpp"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

namespace lumabridge {

// Tunables (chosen on the evaluation set in tools/eval_quality.py; see docs/QUALITY.md)
namespace tune {
float lambda = 7.0f;        // threshold = lambda * strength * sigma_eff
float blockGain = 2.0f;     // weight of the blockiness term in sigma_eff
float chromaGain = 1.5f;    // chroma planes are shrunk harder (JPEG chroma is coarser)
int   dctStep = 2;          // block step (1 = best, 2 = 4x faster, visually equal)
float priorGain = 1.0f;     // scale applied to the JPEG-table noise prior
float antiRing = 0.8f;
float qcsWidth = 1.0f;
float noiseGain = 0.55f;
int   maxDil = 16;          // de-contouring reach (larger biases curved gradients)    // weight of the blind high-frequency noise estimate      // fraction of the quantization half-interval allowed
// Developer-only overrides for tools/eval_quality.py parameter sweeps.
void load() {
    static bool done = false;
    if (done) return;
    done = true;
    // only honoured when explicitly enabled, so a stray variable can never change
    // production output
    const char* dev = std::getenv("LUMABRIDGE_DEV_TUNING");
    if (!dev || std::string(dev) != "1") return;
    auto f = [](const char* n, float& v) { if (const char* e = std::getenv(n)) v = float(std::atof(e)); };
    f("LB_LAMBDA", lambda); f("LB_BLOCKGAIN", blockGain); f("LB_CHROMAGAIN", chromaGain);
    f("LB_PRIORGAIN", priorGain); f("LB_QCS", qcsWidth); f("LB_NOISEGAIN", noiseGain); f("LB_ANTIRING", antiRing);
    if (const char* e = std::getenv("LB_MAXDIL")) maxDil = std::max(1, std::atoi(e));
    if (const char* e = std::getenv("LB_DCTSTEP")) dctStep = std::max(1, std::atoi(e));
}
}  // namespace tune

namespace {

// ---- opponent colour transform (orthonormal: noise variance is preserved) ----
const float kS3 = 0.57735027f, kS2 = 0.70710678f, kS6 = 0.40824829f;

struct Planes {
    int w = 0, h = 0;
    std::vector<float> p[3];
};

Planes toOpponent(const ImageF& in) {
    Planes o;
    o.w = in.width; o.h = in.height;
    for (auto& v : o.p) v.resize(size_t(o.w) * o.h);
    parallelFor(0, o.h, [&](int y0, int y1) {
        for (int y = y0; y < y1; ++y) {
            const float* s = in.row(y);
            size_t i = size_t(y) * o.w;
            for (int x = 0; x < o.w; ++x, s += 3, ++i) {
                o.p[0][i] = (s[0] + s[1] + s[2]) * kS3;
                o.p[1][i] = (s[0] - s[2]) * kS2;
                o.p[2][i] = (s[0] - 2.f * s[1] + s[2]) * kS6;
            }
        }
    });
    return o;
}

ImageF fromOpponent(const Planes& o) {
    ImageF out(o.w, o.h);
    parallelFor(0, o.h, [&](int y0, int y1) {
        for (int y = y0; y < y1; ++y) {
            float* d = out.row(y);
            size_t i = size_t(y) * o.w;
            for (int x = 0; x < o.w; ++x, d += 3, ++i) {
                float a = o.p[0][i] * kS3, b = o.p[1][i] * kS2, c = o.p[2][i] * kS6;
                d[0] = a + b + c;
                d[1] = a - 2.f * c;
                d[2] = a - b + c;
            }
        }
    });
    return out;
}

// ---- 8x8 orthonormal DCT-II ----
struct Dct8 {
    float c[8][8];
    Dct8() {
        for (int k = 0; k < 8; ++k)
            for (int n = 0; n < 8; ++n)
                c[k][n] = float((k == 0 ? std::sqrt(1.0 / 8.0) : std::sqrt(2.0 / 8.0)) *
                                std::cos(3.14159265358979323846 * (2 * n + 1) * k / 16.0));
    }
    void forward(const float* in, float* out) const {  // in/out: 64 row-major
        float t[64];
        for (int y = 0; y < 8; ++y)
            for (int k = 0; k < 8; ++k) {
                float a = 0.f;
                for (int n = 0; n < 8; ++n) a += c[k][n] * in[y * 8 + n];
                t[y * 8 + k] = a;
            }
        for (int x = 0; x < 8; ++x)
            for (int k = 0; k < 8; ++k) {
                float a = 0.f;
                for (int n = 0; n < 8; ++n) a += c[k][n] * t[n * 8 + x];
                out[k * 8 + x] = a;
            }
    }
    void inverse(const float* in, float* out) const {
        float t[64];
        for (int x = 0; x < 8; ++x)
            for (int n = 0; n < 8; ++n) {
                float a = 0.f;
                for (int k = 0; k < 8; ++k) a += c[k][n] * in[k * 8 + x];
                t[n * 8 + x] = a;
            }
        for (int y = 0; y < 8; ++y)
            for (int n = 0; n < 8; ++n) {
                float a = 0.f;
                for (int k = 0; k < 8; ++k) a += c[k][n] * t[y * 8 + k];
                out[y * 8 + n] = a;
            }
    }
};
const Dct8& dct8() { static const Dct8 d; return d; }

double estimateNoisePlane(const std::vector<float>& p, int w, int h) {
    // Noise is a FLOOR present everywhere; texture is local. So: robust
    // (median |HH| / 0.6745) estimate per 16x16 block, then a low percentile
    // across blocks. A frame that is texture edge-to-edge would still fool any
    // blind estimator, hence the plausibility cap (~5 code values of 8-bit).
    const int B = 16;
    std::vector<float> blockSigma, v;
    for (int by = 0; by + B <= h; by += B)
        for (int bx = 0; bx + B <= w; bx += B) {
            v.clear();
            for (int y = by; y + 1 < by + B; y += 2)
                for (int x = bx; x + 1 < bx + B; x += 2) {
                    size_t i = size_t(y) * w + x;
                    v.push_back(std::fabs(0.5f * (p[i] - p[i + 1] - p[i + w] + p[i + w + 1])));
                }
            std::nth_element(v.begin(), v.begin() + v.size() / 2, v.end());
            blockSigma.push_back(v[v.size() / 2] / 0.6745f);
        }
    if (blockSigma.empty()) return 0.0;
    size_t k = blockSigma.size() / 4;  // 25th percentile
    std::nth_element(blockSigma.begin(), blockSigma.begin() + k, blockSigma.end());
    return std::min(double(blockSigma[k]), 0.02);
}

double estimateBlockinessPlane(const std::vector<float>& p, int w, int h) {
    if (w < 32 || h < 32) return 0.0;
    // Compression blocking = a small extra step on EVERY 8x8 grid line.
    //  * each difference is capped: a large step is picture content, not blocking
    //  * each grid line is scored against its own neighbours (lines +/-1..3)
    //  * the MEDIAN over grid lines is used, so content that happens to sit on one
    //    or a few grid lines (pillarbox/letterbox bars, titles) cannot move it
    const double cap = 0.06;
    std::vector<double> col(size_t(w), 0.0), row(size_t(h), 0.0);
    for (int y = 0; y < h; ++y)
        for (int x = 1; x < w; ++x)
            col[size_t(x)] += std::min(cap, std::fabs(double(p[size_t(y) * w + x]) - double(p[size_t(y) * w + x - 1])));
    for (int y = 1; y < h; ++y)
        for (int x = 0; x < w; ++x)
            row[size_t(y)] += std::min(cap, std::fabs(double(p[size_t(y) * w + x]) - double(p[size_t(y - 1) * w + x])));
    for (auto& v : col) v /= double(h);
    for (auto& v : row) v /= double(w);
    // Excess of the lines at `phase` (mod 8) over their neighbours, median over lines.
    auto medianExcess = [](const std::vector<double>& line, int phase) {
        std::vector<double> ex;
        const int n = int(line.size());
        for (int k = 8 + phase; k + 3 < n; k += 8) {
            double nb = (line[size_t(k) - 3] + line[size_t(k) - 2] + line[size_t(k) - 1] +
                         line[size_t(k) + 1] + line[size_t(k) + 2] + line[size_t(k) + 3]) / 6.0;
            ex.push_back(line[size_t(k)] - nb);
        }
        if (ex.empty()) return 0.0;
        std::nth_element(ex.begin(), ex.begin() + ex.size() / 2, ex.end());
        return ex[ex.size() / 2];
    };
    // Control: real blocking exists only at phase 0. A periodic texture (fabric,
    // grilles, screens) beating against the grid shows the same excess at other
    // phases, so the strongest off-grid phase is subtracted.
    auto gridOnly = [&](const std::vector<double>& line) {
        double control = 0.0;
        for (int ph = 1; ph < 8; ++ph) control = std::max(control, medianExcess(line, ph));
        return std::max(0.0, medianExcess(line, 0) - control);
    };
    return 0.5 * (gridOnly(col) + gridOnly(row));
}

// One plane of sliding-window DCT hard-threshold shrinkage, adaptive aggregation.
void dctShrinkPlane(std::vector<float>& plane, int w, int h, float tau, int step) {
    std::vector<float> acc(plane.size(), 0.f), wgt(plane.size(), 0.f);
    std::vector<int> ys, xs;
    for (int y = 0; y + 8 <= h; y += step) ys.push_back(y);
    if (ys.back() != h - 8) ys.push_back(h - 8);
    for (int x = 0; x + 8 <= w; x += step) xs.push_back(x);
    if (xs.back() != w - 8) xs.push_back(w - 8);

    // Rows of blocks are grouped into bands; even bands never touch the same
    // pixels as other even bands, so they run in parallel, then the odd ones.
    // The accumulation order per pixel is fixed -> deterministic output.
    const int rowsPerBand = std::max(1, 16 / step);
    const int bands = int((ys.size() + size_t(rowsPerBand) - 1) / size_t(rowsPerBand));
    const Dct8& D = dct8();
    for (int parity = 0; parity < 2; ++parity) {
        const int count = (bands - parity + 1) / 2;
        parallelFor(0, count, [&](int b0, int b1) {
            float blk[64], co[64], rec[64];
            for (int bi = b0; bi < b1; ++bi) {
                const int band = bi * 2 + parity;
                const size_t r0 = size_t(band) * rowsPerBand;
                const size_t r1 = std::min(ys.size(), r0 + size_t(rowsPerBand));
                for (size_t r = r0; r < r1; ++r) {
                    const int by = ys[r];
                    for (int bx : xs) {
                        for (int y = 0; y < 8; ++y)
                            std::memcpy(blk + y * 8, &plane[size_t(by + y) * w + bx], 8 * sizeof(float));
                        D.forward(blk, co);
                        int nz = 1;
                        for (int i = 1; i < 64; ++i) {
                            if (std::fabs(co[i]) < tau) co[i] = 0.f; else ++nz;
                        }
                        D.inverse(co, rec);
                        const float wt = 1.f / float(nz);
                        for (int y = 0; y < 8; ++y) {
                            size_t o = size_t(by + y) * w + bx;
                            for (int x = 0; x < 8; ++x) {
                                acc[o + x] += rec[y * 8 + x] * wt;
                                wgt[o + x] += wt;
                            }
                        }
                    }
                }
            }
        });
    }
    parallelFor(0, h, [&](int y0, int y1) {
        for (size_t i = size_t(y0) * w; i < size_t(y1) * w; ++i)
            if (wgt[i] > 0.f) plane[i] = acc[i] / wgt[i];
    });
}

// Quantization-constraint projection (luma). JPEG stores round(C/Q) per aligned
// 8x8 block, so the true coefficient lies in [C0 - Q/2, C0 + Q/2] around the
// decoded one. Clamp the restored coefficients into that interval and apply the
// luma correction to all three channels.
void projectToJpegConstraint(const ImageF& orig, ImageF& est, const uint16_t* q) {
    const int w = orig.width, h = orig.height;
    const Dct8& D = dct8();
    const int bw = w / 8, bh = h / 8;  // partial edge blocks are left untouched
    parallelFor(0, bh, [&](int b0, int b1) {
        float yo[64], ye[64], co[64], ce[64], rec[64];
        for (int by = b0; by < b1; ++by)
            for (int bx = 0; bx < bw; ++bx) {
                for (int y = 0; y < 8; ++y) {
                    const float* so = orig.row(by * 8 + y) + size_t(bx) * 8 * 3;
                    const float* se = est.row(by * 8 + y) + size_t(bx) * 8 * 3;
                    for (int x = 0; x < 8; ++x) {
                        yo[y * 8 + x] = 255.f * (0.299f * so[x * 3] + 0.587f * so[x * 3 + 1] + 0.114f * so[x * 3 + 2]);
                        ye[y * 8 + x] = 255.f * (0.299f * se[x * 3] + 0.587f * se[x * 3 + 1] + 0.114f * se[x * 3 + 2]);
                    }
                }
                D.forward(yo, co);
                D.forward(ye, ce);
                bool changed = false;
                for (int i = 0; i < 64; ++i) {
                    // +0.5 slack: the decoder rounds/clips pixels, so C0 is itself approximate
                    const float half = 0.5f * float(q[i]) * tune::qcsWidth + 0.5f;
                    float c = std::clamp(ce[i], co[i] - half, co[i] + half);
                    if (c != ce[i]) { ce[i] = c; changed = true; }
                }
                if (!changed) continue;
                D.inverse(ce, rec);
                for (int y = 0; y < 8; ++y) {
                    float* de = est.row(by * 8 + y) + size_t(bx) * 8 * 3;
                    for (int x = 0; x < 8; ++x) {
                        const float d = (rec[y * 8 + x] - ye[y * 8 + x]) / 255.f;
                        de[x * 3] += d; de[x * 3 + 1] += d; de[x * 3 + 2] += d;
                    }
                }
            }
    });
}

inline float lanczos3(float x) {
    x = std::fabs(x);
    if (x < 1e-6f) return 1.f;
    if (x >= 3.f) return 0.f;
    const float pi = 3.14159265358979f;
    return 3.f * std::sin(pi * x) * std::sin(pi * x / 3.f) / (pi * pi * x * x);
}

}  // namespace


ArtifactEstimate estimateArtifacts(const ImageF& im) {
    ArtifactEstimate e;
    if (im.width < 16 || im.height < 16) return e;
    Planes o = toOpponent(im);
    e.noiseSigma = estimateNoisePlane(o.p[0], o.w, o.h);
    e.blockiness = estimateBlockinessPlane(o.p[0], o.w, o.h);
    e.compressionSigma = double(tune::blockGain) * e.blockiness;
    return e;
}

ImageF dctDenoise(const ImageF& in, double strength, bool useBlockiness, int sourceBits,
                  const CompressionPrior* prior) {
    const double priorLuma = prior ? prior->sigmaLuma : 0.0;
    const double priorChroma = prior ? prior->sigmaChroma : 0.0;
    if (strength <= 0.0 || in.width < 16 || in.height < 16) return in;
    tune::load();
    Planes o = toOpponent(in);
    const double sn = double(tune::noiseGain) * estimateNoisePlane(o.p[0], o.w, o.h);
    const double bl = useBlockiness ? estimateBlockinessPlane(o.p[0], o.w, o.h) : 0.0;
    // quantization noise of the source container is always present
    const double sq = sourceBits <= 8 ? (1.0 / 255.0) / std::sqrt(12.0) : 0.0;
    double sigY, sigC;
    if (priorLuma > 0.0) {
        // exact knowledge from the JPEG quantization tables (opponent planes are
        // orthonormal mixes of RGB, so the per-channel std carries over)
        sigY = std::sqrt(double(tune::priorGain * tune::priorGain) * priorLuma * priorLuma + sn * sn + sq * sq);
        sigC = std::sqrt(double(tune::priorGain * tune::priorGain) * priorChroma * priorChroma + sq * sq);
    } else {
        sigY = std::sqrt(sn * sn + double(tune::blockGain * tune::blockGain) * bl * bl + sq * sq);
        sigC = sigY * tune::chromaGain;
    }
    const double k = double(tune::lambda) * strength;
    dctShrinkPlane(o.p[0], o.w, o.h, float(k * sigY), tune::dctStep);
    dctShrinkPlane(o.p[1], o.w, o.h, float(k * sigC), tune::dctStep);
    dctShrinkPlane(o.p[2], o.w, o.h, float(k * sigC), tune::dctStep);
    ImageF out = fromOpponent(o);
    if (prior && prior->hasLumaTable) projectToJpegConstraint(in, out, prior->lumaQ);
    for (auto& v : out.px) v = v < 0.f ? 0.f : (v > 1.f ? 1.f : v);
    return out;
}

ImageF dequantize(const ImageF& in, float lsb) {
    const int w = in.width, h = in.height;
    if (w < 4 || h < 4) return in;
    const float gate = 1.05f * lsb, half = 0.5f * lsb;
    int maxDil = 1;
    tune::load();
    while (maxDil * 2 <= std::min(tune::maxDil, std::max(w, h) / 12)) maxDil *= 2;
    ImageF cur = in, tmp(w, h);
    static const float kw[3] = {6.f, 4.f, 1.f};  // B3-spline taps 1 4 6 4 1
    for (int dil = 1; dil <= maxDil; dil *= 2) {
        // horizontal, range-gated: only neighbours within ~1 LSB are averaged, so
        // two adjacent quantization levels blend but real edges are left alone
        parallelFor(0, h, [&](int y0, int y1) {
            for (int y = y0; y < y1; ++y) {
                const float* s = cur.row(y);
                float* d = tmp.row(y);
                for (int x = 0; x < w; ++x)
                    for (int c = 0; c < 3; ++c) {
                        const float ctr = s[x * 3 + c];
                        float acc = kw[0] * ctr, ws = kw[0];
                        // taps are taken in +/- PAIRS only: a symmetric kernel reproduces a
                        // ramp exactly, a one-sided one would bias toward a neighbour band
                        for (int k = 1; k <= 2; ++k) {
                            int xa = x - k * dil, xb = x + k * dil;
                            if (xa < 0 || xb >= w) continue;
                            float qa = s[xa * 3 + c], qb = s[xb * 3 + c];
                            if (std::fabs(qa - ctr) <= gate && std::fabs(qb - ctr) <= gate) {
                                acc += kw[k] * (qa + qb); ws += 2.f * kw[k];
                            }
                        }
                        d[x * 3 + c] = acc / ws;
                    }
            }
        });
        parallelFor(0, h, [&](int y0, int y1) {
            for (int y = y0; y < y1; ++y) {
                float* d = cur.row(y);
                const float* o = in.row(y);
                for (int x = 0; x < w; ++x)
                    for (int c = 0; c < 3; ++c) {
                        const float ctr = tmp.row(y)[x * 3 + c];
                        float acc = kw[0] * ctr, ws = kw[0];
                        for (int k = 1; k <= 2; ++k) {
                            int ya = y - k * dil, yb = y + k * dil;
                            if (ya < 0 || yb >= h) continue;
                            float qa = tmp.row(ya)[x * 3 + c], qb = tmp.row(yb)[x * 3 + c];
                            if (std::fabs(qa - ctr) <= gate && std::fabs(qb - ctr) <= gate) {
                                acc += kw[k] * (qa + qb); ws += 2.f * kw[k];
                            }
                        }
                        // the guarantee: never leave the source's quantization cell
                        float v = acc / ws, ref = o[x * 3 + c];
                        d[x * 3 + c] = std::clamp(v, ref - half, ref + half);
                    }
            }
        });
    }
    return cur;
}

ImageF upscaleLanczos(const ImageF& in, int dw, int dh, float antiRing) {
    tune::load();
    if (antiRing < 0.f) antiRing = tune::antiRing;
    const int w = in.width, h = in.height;
    if (w == dw && h == dh) return in;
    // separable: horizontal pass into (dw x h), then vertical
    ImageF mid(dw, h), out(dw, dh);
    const float sx = float(w) / dw, sy = float(h) / dh;
    parallelFor(0, h, [&](int y0, int y1) {
        for (int y = y0; y < y1; ++y) {
            const float* s = in.row(y);
            float* d = mid.row(y);
            for (int x = 0; x < dw; ++x) {
                float cx = (x + 0.5f) * sx - 0.5f;
                int bx = int(std::floor(cx));
                float acc[3] = {0, 0, 0}, ws = 0.f;
                for (int k = -2; k <= 3; ++k) {
                    float wt = lanczos3(cx - float(bx + k));
                    const float* q = s + size_t(std::clamp(bx + k, 0, w - 1)) * 3;
                    acc[0] += wt * q[0]; acc[1] += wt * q[1]; acc[2] += wt * q[2];
                    ws += wt;
                }
                const float* a = s + size_t(std::clamp(bx, 0, w - 1)) * 3;
                const float* b = s + size_t(std::clamp(bx + 1, 0, w - 1)) * 3;
                for (int c = 0; c < 3; ++c) {
                    float v = acc[c] / ws;
                    float lo = std::min(a[c], b[c]), hi = std::max(a[c], b[c]);
                    d[x * 3 + c] = v + (std::clamp(v, lo, hi) - v) * antiRing;
                }
            }
        }
    });
    parallelFor(0, dh, [&](int y0, int y1) {
        for (int y = y0; y < y1; ++y) {
            float cy = (y + 0.5f) * sy - 0.5f;
            int by = int(std::floor(cy));
            float wt[6], ws = 0.f;
            const float* rows[6];
            for (int k = -2; k <= 3; ++k) {
                wt[k + 2] = lanczos3(cy - float(by + k));
                ws += wt[k + 2];
                rows[k + 2] = mid.row(std::clamp(by + k, 0, h - 1));
            }
            const float* a = mid.row(std::clamp(by, 0, h - 1));
            const float* b = mid.row(std::clamp(by + 1, 0, h - 1));
            float* d = out.row(y);
            for (int i = 0; i < dw * 3; ++i) {
                float v = 0.f;
                for (int k = 0; k < 6; ++k) v += wt[k] * rows[k][i];
                v /= ws;
                float lo = std::min(a[i], b[i]), hi = std::max(a[i], b[i]);
                v = v + (std::clamp(v, lo, hi) - v) * antiRing;
                d[i] = v < 0.f ? 0.f : (v > 1.f ? 1.f : v);
            }
        }
    });
    return out;
}

ImageF sharpenLimited(const ImageF& in, float amount) {
    const int w = in.width, h = in.height;
    if (amount <= 0.f || w < 3 || h < 3) return in;
    ImageF out(w, h);
    parallelFor(0, h, [&](int y0, int y1) {
        for (int y = y0; y < y1; ++y) {
            const float* r0 = in.row(std::max(0, y - 1));
            const float* r1 = in.row(y);
            const float* r2 = in.row(std::min(h - 1, y + 1));
            float* d = out.row(y);
            for (int x = 0; x < w; ++x) {
                int xl = std::max(0, x - 1) * 3, xc = x * 3, xr = std::min(w - 1, x + 1) * 3;
                for (int c = 0; c < 3; ++c) {
                    float n[9] = {r0[xl + c], r0[xc + c], r0[xr + c], r1[xl + c], r1[xc + c],
                                  r1[xr + c], r2[xl + c], r2[xc + c], r2[xr + c]};
                    float blur = (n[0] + n[2] + n[6] + n[8] + 2.f * (n[1] + n[3] + n[5] + n[7]) + 4.f * n[4]) / 16.f;
                    float lo = n[0], hi = n[0];
                    for (int i = 1; i < 9; ++i) { lo = std::min(lo, n[i]); hi = std::max(hi, n[i]); }
                    d[xc + c] = std::clamp(n[4] + 2.f * amount * (n[4] - blur), lo, hi);
                }
            }
        }
    });
    return out;
}

}  // namespace lumabridge
