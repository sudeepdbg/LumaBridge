// SPDX-License-Identifier: MIT
// LumaBridge — classical DSP backend (always available, zero dependencies).
//
// denoise(): deblocking of 8x8 compression grids + edge-aware bilateral
//            smoothing. The strength knob maps to bilateral range sigma and
//            blend weight; noise sigma is estimated from the source (MAD of
//            the Laplacian) so clean sources pass through nearly untouched.
//
// upscale(): gradient-steered upsampling — for every output pixel the local
//            edge orientation in the source is estimated and the bilinear
//            footprint is sampled along that orientation, blended back to
//            plain bilinear where the gradient is weak. Crisper diagonal
//            edges than bilinear, no ringing like Lanczos.
#include "backend.hpp"
#include "color.hpp"
#include "enhance.hpp"
#include "util.hpp"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>

namespace lumabridge {

namespace {

inline float clamp01(float v) { return v < 0.f ? 0.f : (v > 1.f ? 1.f : v); }
inline float smoothstepf(float a, float b, float x) {
    float t = std::clamp((x - a) / (b - a), 0.f, 1.f);
    return t * t * (3.f - 2.f * t);
}

// MAD-of-Laplacian noise estimate in [0,1] signal units.
double estimateNoise(const ImageF& im) {
    const int w = im.width, h = im.height;
    if (w < 3 || h < 3) return 0.0;
    double sum = 0.0;
    int count = 0;
    for (int y = 1; y < h - 1; y += 2) {
        for (int x = 1; x < w - 1; x += 2) {
            for (int c = 0; c < 3; ++c) {
                float lap = 4.f * im.at(x, y, c)
                          - im.at(x - 1, y, c) - im.at(x + 1, y, c)
                          - im.at(x, y - 1, c) - im.at(x, y + 1, c);
                sum += std::fabs(double(lap));
                ++count;
            }
        }
    }
    if (!count) return 0.0;
    // E|lap| for a Laplacian-distributed noise ~ 1.206*sigma; fold in the MAD
    // consistency factor 1.4826.
    return sum / count * (1.4826 / 1.206);
}

// ------------------------------------------------------------ deblocking
ImageF deblock(const ImageF& in, double strength) {
    ImageF out = in;
    const int w = in.width, h = in.height;
    const int step = 8;
    parallelFor(1, h - 1, [&](int lb_b, int lb_e) {
    for (int y = lb_b; y < lb_e; ++y) {
        bool onRowSeam = (y % step) == 0;
        for (int x = 1; x < w - 1; ++x) {
            bool onColSeam = (x % step) == 0;
            if (!onRowSeam && !onColSeam) continue;
            for (int c = 0; c < 3; ++c) {
                float seamDiff, sideDiff;
                if (onColSeam) {
                    seamDiff = std::fabs(in.at(x, y, c) - in.at(x - 1, y, c));
                    float g0 = std::fabs(in.at(std::min(w - 1, x + 1), y, c) - in.at(x - 1, y, c));
                    float g1 = std::fabs(in.at(x, y, c) - in.at(std::max(0, x - 2), y, c));
                    sideDiff = std::min(g0, g1) + 0.5f * std::max(g0, g1);
                } else {
                    seamDiff = std::fabs(in.at(x, y, c) - in.at(x, y - 1, c));
                    float g0 = std::fabs(in.at(x, std::min(h - 1, y + 1), c) - in.at(x, y - 1, c));
                    float g1 = std::fabs(in.at(x, y, c) - in.at(x, std::max(0, y - 2), c));
                    sideDiff = std::min(g0, g1) + 0.5f * std::max(g0, g1);
                }
                // Blocking signature: the seam discontinuity is much larger
                // than the texture energy on either side.
                if (seamDiff > 0.02f && seamDiff > sideDiff * 1.6f) {
                    float avg = onColSeam ? 0.5f * (in.at(x, y, c) + in.at(x - 1, y, c))
                                          : 0.5f * (in.at(x, y, c) + in.at(x, y - 1, c));
                    float wgt = float(strength) * clamp01((seamDiff - sideDiff * 1.6f) * 12.f);
                    out.at(x, y, c) = in.at(x, y, c) * (1.f - wgt) + avg * wgt;
                }
            }
        }
    }
    });
    return out;
}

// ------------------------------------------------- separable bilateral
ImageF bilateral(const ImageF& in, float spatialSigma, float rangeSigma) {
    const int w = in.width, h = in.height;
    const int radius = std::max(1, int(std::ceil(spatialSigma * 2.0f)));
    std::vector<float> kernel(size_t(radius) * 2 + 1);
    for (int i = -radius; i <= radius; ++i)
        kernel[size_t(i + radius)] = std::exp(-float(i * i) / (2.f * spatialSigma * spatialSigma));

    ImageF tmp(w, h), out(w, h);
    // horizontal pass
    parallelFor(0, h, [&](int lb_b, int lb_e) {
    for (int y = lb_b; y < lb_e; ++y) {
        for (int x = 0; x < w; ++x) {
            const float* p = in.row(y) + size_t(x) * 3;
            float acc[3] = {0.f, 0.f, 0.f}, ws = 0.f;
            for (int k = -radius; k <= radius; ++k) {
                int xx = std::clamp(x + k, 0, w - 1);
                const float* q = in.row(y) + size_t(xx) * 3;
                float d = std::fabs(q[0]-p[0]) + std::fabs(q[1]-p[1]) + std::fabs(q[2]-p[2]);
                float wt = kernel[size_t(k + radius)] * std::exp(-d * d / (2.f * rangeSigma * rangeSigma));
                acc[0] += wt * q[0]; acc[1] += wt * q[1]; acc[2] += wt * q[2];
                ws += wt;
            }
            float* t = tmp.row(y) + size_t(x) * 3;
            t[0] = acc[0]/ws; t[1] = acc[1]/ws; t[2] = acc[2]/ws;
        }
    }
    });
    // vertical pass (range weights against the original center value)
    parallelFor(0, h, [&](int lb_b, int lb_e) {
    for (int y = lb_b; y < lb_e; ++y) {
        for (int x = 0; x < w; ++x) {
            const float* p = in.row(y) + size_t(x) * 3;
            float acc[3] = {0.f, 0.f, 0.f}, ws = 0.f;
            for (int k = -radius; k <= radius; ++k) {
                int yy = std::clamp(y + k, 0, h - 1);
                const float* q = tmp.row(yy) + size_t(x) * 3;
                const float* q0 = in.row(yy) + size_t(x) * 3;
                float d = std::fabs(q0[0]-p[0]) + std::fabs(q0[1]-p[1]) + std::fabs(q0[2]-p[2]);
                float wt = kernel[size_t(k + radius)] * std::exp(-d * d / (2.f * rangeSigma * rangeSigma));
                acc[0] += wt * q[0]; acc[1] += wt * q[1]; acc[2] += wt * q[2];
                ws += wt;
            }
            float* o = out.row(y) + size_t(x) * 3;
            o[0] = acc[0]/ws; o[1] = acc[1]/ws; o[2] = acc[2]/ws;
        }
    }
    });
    return out;
}

// ------------------------------------------- gradient-steered upsampling x2
ImageF upscaleX2EdgeDirected(const ImageF& in) {
    const int w = in.width, h = in.height;
    const int dw = w * 2, dh = h * 2;
    ImageF out(dw, dh);
    auto src = [&](int x, int y) {
        x = std::clamp(x, 0, w - 1); y = std::clamp(y, 0, h - 1);
        return in.row(y) + size_t(x) * 3;
    };
    parallelFor(0, dh, [&](int lb_b, int lb_e) {
    for (int oy = lb_b; oy < lb_e; ++oy) {
        float* o = out.row(oy);
        for (int ox = 0; ox < dw; ++ox) {
            float sx = (ox + 0.5f) * 0.5f - 0.5f;
            float sy = (oy + 0.5f) * 0.5f - 0.5f;
            int x0 = int(std::floor(sx)), y0 = int(std::floor(sy));
            float fx = sx - x0, fy = sy - y0;
            float w00 = (1.f - fx) * (1.f - fy), w10 = fx * (1.f - fy);
            float w01 = (1.f - fx) * fy, w11 = fx * fy;
            const float* q00 = src(x0, y0);     const float* q10 = src(x0 + 1, y0);
            const float* q01 = src(x0, y0 + 1); const float* q11 = src(x0 + 1, y0 + 1);
            float bl[3];
            for (int c = 0; c < 3; ++c)
                bl[c] = w00 * q00[c] + w10 * q10[c] + w01 * q01[c] + w11 * q11[c];
            // local gradient (on luma) at the base pixel
            float gx = 0.3333f * ((q10[0] - q00[0]) + (q10[1] - q00[1]) + (q10[2] - q00[2]));
            float gy = 0.3333f * ((q01[0] - q00[0]) + (q01[1] - q00[1]) + (q01[2] - q00[2]));
            float gm = std::sqrt(gx * gx + gy * gy);
            float trust = smoothstepf(0.015f, 0.06f, gm);
            if (trust > 0.01f) {
                // unit edge direction is perpendicular to the gradient
                float ex = -gy / std::max(gm, 1e-6f), ey = gx / std::max(gm, 1e-6f);
                const float* pa = src(int(std::lround(sx + ex * 0.7f)), int(std::lround(sy + ey * 0.7f)));
                const float* pb = src(int(std::lround(sx - ex * 0.7f)), int(std::lround(sy - ey * 0.7f)));
                float st[3];
                for (int c = 0; c < 3; ++c)
                    st[c] = w00 * q00[c] + w10 * pa[c] + w01 * pb[c] + w11 * q11[c];
                for (int c = 0; c < 3; ++c)
                    bl[c] = bl[c] * (1.f - trust) + st[c] * trust;
            }
            o[0] = clamp01(bl[0]); o[1] = clamp01(bl[1]); o[2] = clamp01(bl[2]);
            o += 3;
        }
    }
    });
    return out;
}

}  // anonymous namespace

// ------------------------------------------------------------ backend impl
namespace {

class ClassicalBackend final : public EnhanceBackend {
    // atomics: one backend instance is shared by all video worker threads
    std::atomic<bool> useDct_{true}, useLanczos_{true};

public:
    void setOptions(const EnhanceOptions& o) override {
        useDct_ = o.denoiser != "bilateral";
        useLanczos_ = o.upscaler != "edge";
    }

    ImageF denoise(const ImageF& in, double strength, int bits, bool doDeblock,
                   const CompressionPrior* prior) override {
        if (strength <= 0.0) return in;
        if (useDct_) return dctDenoise(in, strength, doDeblock, bits, prior);
        ImageF cur = doDeblock ? deblock(in, strength) : in;
        double n = estimateNoise(in);
        double rs = std::clamp(0.004 + strength * 0.018 + n * 2.0, 0.004, 0.06);
        float spatial = n > 0.01f ? 3.0f : 2.0f;
        ImageF smooth = bilateral(cur, spatial, float(rs));
        // blend stronger where local detail is low (protect texture/edges)
        ImageF out(in.width, in.height);
        parallelFor(0, in.height, [&](int lb_b, int lb_e) {
    for (int y = lb_b; y < lb_e; ++y) {
            for (int x = 0; x < in.width; ++x) {
                const float* a = cur.row(y) + size_t(x) * 3;
                const float* b = smooth.row(y) + size_t(x) * 3;
                float* o = out.row(y) + size_t(x) * 3;
                float d = std::fabs(a[0]-b[0]) + std::fabs(a[1]-b[1]) + std::fabs(a[2]-b[2]);
                float flat = std::clamp(1.f - d * 14.f, 0.f, 1.f);
                float wgt = float(strength) * (0.35f + 0.65f * flat);
                o[0] = a[0]*(1.f-wgt) + b[0]*wgt;
                o[1] = a[1]*(1.f-wgt) + b[1]*wgt;
                o[2] = a[2]*(1.f-wgt) + b[2]*wgt;
            }
        }
    });
        return out;
    }

    ImageF upscale(const ImageF& in, int step) override {
        if (step != 2) return in;
        if (useLanczos_) return upscaleLanczos(in, in.width * 2, in.height * 2);
        return upscaleX2EdgeDirected(in);
    }

    std::string name() const override { return "classical"; }
};

}  // anonymous namespace

std::unique_ptr<EnhanceBackend> makeClassicalBackend() {
    return std::make_unique<ClassicalBackend>();
}

}  // namespace lumabridge
