// SPDX-License-Identifier: MIT
#include "resize.hpp"
#include "util.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace lumabridge {

namespace {

inline float lanczos3(float x) {
    if (x == 0.f) return 1.f;
    x = std::fabs(x);
    if (x >= 3.f) return 0.f;
    constexpr float pi = 3.14159265358979f;
    float a = 3.f * std::sin(pi * x) * std::sin(pi * x / 3.f);
    return a / (pi * pi * x * x);
}

inline float clamp01f(float v) { return v < 0.f ? 0.f : (v > 1.f ? 1.f : v); }

}  // anonymous namespace

ImageF resizeLanczos(const ImageF& in, int dw, int dh) {
    if (in.width == dw && in.height == dh) return in;
    const int w = in.width, h = in.height;
    const float sx = float(w) / dw, sy = float(h) / dh;
    constexpr int R = 3;
    ImageF out(dw, dh);
    std::vector<float> xs(size_t(dw) * (2 * R + 1)), fx(size_t(dw) * (2 * R + 1));
    std::vector<float> ys(size_t(dh) * (2 * R + 1)), fy(size_t(dh) * (2 * R + 1));
    for (int x = 0; x < dw; ++x) {
        float cx = (x + 0.5f) * sx - 0.5f;
        int bx = int(std::floor(cx));
        for (int k = -R; k <= R; ++k) {
            int sp = std::clamp(bx + k, 0, w - 1);
            xs[size_t(x) * (2 * R + 1) + k + R] = float(sp);
            fx[size_t(x) * (2 * R + 1) + k + R] = lanczos3(cx - float(bx + k));
        }
    }
    for (int y = 0; y < dh; ++y) {
        float cy = (y + 0.5f) * sy - 0.5f;
        int by = int(std::floor(cy));
        for (int k = -R; k <= R; ++k) {
            ys[size_t(y) * (2 * R + 1) + k + R] = float(std::clamp(by + k, 0, h - 1));
            fy[size_t(y) * (2 * R + 1) + k + R] = lanczos3(cy - float(by + k));
        }
    }
    parallelFor(0, dh, [&](int lb_b, int lb_e) {
    for (int y = lb_b; y < lb_e; ++y) {
        float* o = out.row(y);
        for (int x = 0; x < dw; ++x) {
            float acc[3] = {0.f, 0.f, 0.f}, ws = 0.f;
            for (int ky = -R; ky <= R; ++ky) {
                float wy = fy[size_t(y) * (2 * R + 1) + ky + R];
                if (wy == 0.f) continue;
                const float* row = in.row(int(ys[size_t(y) * (2 * R + 1) + ky + R]));
                for (int kx = -R; kx <= R; ++kx) {
                    float wx = fx[size_t(x) * (2 * R + 1) + kx + R];
                    if (wx == 0.f) continue;
                    const float* q = row + size_t(xs[size_t(x) * (2 * R + 1) + kx + R]) * 3;
                    acc[0] += wx * wy * q[0];
                    acc[1] += wx * wy * q[1];
                    acc[2] += wx * wy * q[2];
                    ws += wx * wy;
                }
            }
            if (ws > 1e-8f) {
                o[0] = acc[0] / ws; o[1] = acc[1] / ws; o[2] = acc[2] / ws;
            } else {
                int nx = std::min(w - 1, std::max(0, int((x + 0.5f) * sx - 0.5f)));
                int ny = std::min(h - 1, std::max(0, int((y + 0.5f) * sy - 0.5f)));
                std::memcpy(o, in.row(ny) + size_t(nx) * 3, 3 * sizeof(float));
            }
            o += 3;
        }
    }
    });
    return out;
}

ImageF downsampleBox(const ImageF& in, int dw, int dh) {
    if (in.width == dw && in.height == dh) return in;
    ImageF out(dw, dh);
    const float rx = float(in.width) / dw, ry = float(in.height) / dh;
    for (int y = 0; y < dh; ++y) {
        int y0 = int(y * ry), y1 = std::max(y0 + 1, int(std::ceil((y + 1) * ry)));
        y1 = std::min(y1, in.height);
        for (int x = 0; x < dw; ++x) {
            int x0 = int(x * rx), x1 = std::max(x0 + 1, int(std::ceil((x + 1) * rx)));
            x1 = std::min(x1, in.width);
            float acc[3] = {0.f, 0.f, 0.f};
            for (int yy = y0; yy < y1; ++yy) {
                const float* r = in.row(yy);
                for (int xx = x0; xx < x1; ++xx) {
                    acc[0] += r[0]; acc[1] += r[1]; acc[2] += r[2];
                    r += 3;
                }
            }
            float n = float((y1 - y0) * (x1 - x0));
            float* o = out.row(y) + size_t(x) * 3;
            o[0] = acc[0] / n; o[1] = acc[1] / n; o[2] = acc[2] / n;
        }
    }
    return out;
}

}  // namespace lumabridge
