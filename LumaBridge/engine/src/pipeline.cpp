// SPDX-License-Identifier: MIT
// LumaBridge — pipeline implementation (stages 3..7 of the contract in
// pipeline.hpp; stages 1-2 live in the enhancement backends).
//
// All per-pixel stages are row-parallel and write disjoint output, and every
// reduction (MaxCLL/MaxFALL, QC counters) is accumulated per row and folded
// serially, so results are bit-identical for any thread count.
#include "pipeline.hpp"

#include "backend.hpp"
#include "color.hpp"
#include "enhance.hpp"
#include "resize.hpp"
#include "util.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>

namespace lumabridge {

namespace {

constexpr double kKneeY = 0.8;           // SDR luminance where highlight rolloff starts
constexpr double kShadowWidth = 0.02;    // shadow-lift gaussian width (y^2 / w)
constexpr uint64_t kMaxOutputPixels = 120ull * 1000 * 1000;  // ~15K x 8K guard

inline double smoothstep(double a, double b, double x) {
    if (b <= a) return x >= b ? 1.0 : 0.0;
    double t = std::clamp((x - a) / (b - a), 0.0, 1.0);
    return t * t * (3.0 - 2.0 * t);
}

// ---- inverse tone map ----------------------------------------------------
// SDR display-linear luminance y (1.0 = 100% white) -> absolute nits.
//
//   y <= knee : L = W * y * (1 + s * exp(-y^2/w))              shadow lift
//   y >  knee : L = L0 + (P - L0) * (a*u + (1-a)*u^2.4)        shoulder
//               u = (y-knee)/(1-knee),  L0 = L(knee)
//
// The shoulder STARTS at L0 (value continuity) and `a` is solved so that its
// slope equals the slope of the lower segment at the knee (C1 continuity).
// Both matter: a value step is a visible contour in every smooth gradient
// that crosses the knee; a slope kink shows up as a Mach band.
// Bt2408 mode keeps the lower segment for the whole range (SDR 100% -> W).
struct Itm {
    double P, W, shadow, a = 0.0, L0 = 0.0;
    bool bt2408;
    explicit Itm(const PipelineSettings& s)
        : P(s.targetPeakNits), W(s.referenceWhiteNits), shadow(s.shadowLift),
          bt2408(s.itmMode == ItmMode::Bt2408) {
        const double k = kKneeY;
        const double e = std::exp(-(k * k) / kShadowWidth);
        L0 = W * k * (1.0 + shadow * e);
        const double slope = W * (1.0 + shadow * e * (1.0 - 2.0 * k * k / kShadowWidth));
        a = std::clamp(slope * (1.0 - k) / std::max(1e-6, P - L0), 0.0, 1.0);
    }
    double operator()(double y) const {
        if (bt2408 || y <= kKneeY)
            return W * y * (1.0 + shadow * std::exp(-(y * y) / kShadowWidth));
        const double u = (y - kKneeY) / (1.0 - kKneeY);
        const double f = a * u + (1.0 - a) * std::pow(u, 2.4);
        return L0 + (P - L0) * f;
    }
    // Monotone -> bisection inverse (fidelity metric only). Domain y in [0,1].
    double inverse(double L) const {
        double lo = 0.0, hi = 1.0;
        for (int i = 0; i < 36; ++i) {
            double mid = 0.5 * (lo + hi);
            if ((*this)(mid) < L) lo = mid; else hi = mid;
        }
        return 0.5 * (lo + hi);
    }
};

struct ScopedTrace {
    std::vector<StageTrace>& trace;
    const char* name;
    std::string backend;
    std::chrono::steady_clock::time_point t0;
    ScopedTrace(std::vector<StageTrace>& tr, const char* n, std::string b)
        : trace(tr), name(n), backend(std::move(b)), t0(std::chrono::steady_clock::now()) {}
    ~ScopedTrace() {
        double ms = std::chrono::duration<double, std::milli>(
                        std::chrono::steady_clock::now() - t0).count();
        trace.push_back({name, backend, ms});
    }
};

}  // anonymous namespace

void computeOutputSize(int srcW, int srcH, const PipelineSettings& s, int& outW, int& outH) {
    int factor = s.upscaleFactor <= 1 ? 1 : s.upscaleFactor;
    double scale = double(factor);
    const double capScale = double(s.targetLongEdge) / double(std::max(srcW, srcH));
    if (capScale < scale) scale = std::max(1.0, capScale);
    outW = int(std::lround(srcW * scale));
    outH = int(std::lround(srcH * scale));
}

ImageF enhanceSdr(const SdrImage& src, const PipelineSettings& s, EnhanceBackend* backend,
                  std::vector<StageTrace>& trace, const ProgressFn& progress,
                  const CancelFn& cancel, ImageF* encOut) {
    auto prog = [&](const char* stage, float f) { if (progress) progress({stage, f, ""}); };
    auto checkCancel = [&] { if (cancel && cancel()) throw Cancelled(); };
    if (src.width <= 0 || src.height <= 0 ||
        src.px.size() != size_t(src.width) * size_t(src.height) * 3)
        throw Error("invalid source raster");
    int tw = 0, th = 0;
    computeOutputSize(src.width, src.height, s, tw, th);
    EnhanceOptions eo;
    eo.denoiser = s.denoiser;
    eo.upscaler = s.upscaler;
    backend->setOptions(eo);

    checkCancel();
    prog("denoise", 0.02f);
    ImageF enc(src.width, src.height);
    parallelFor(0, src.height, [&](int y0, int y1) {
        for (size_t i = size_t(y0) * src.width * 3; i < size_t(y1) * src.width * 3; ++i)
            enc.px[i] = float(src.px[i]) / 65535.0f;
    });
    ImageF enhanced;
    {
        ScopedTrace t(trace, "artifact-removal", backend->name());
        enhanced = backend->denoise(enc, s.denoiseStrength, src.bits, s.deblock,
                                    &src.prior);
    }
    if (encOut) *encOut = std::move(enc);
    enc = ImageF();

    // Bit-depth reconstruction: turn the 8-bit staircase into a continuous signal
    // BEFORE it is magnified by upscaling and by the inverse tone map.
    if (s.dequantize && src.bits <= 8) {
        checkCancel();
        prog("bit-depth", 0.10f);
        ScopedTrace t(trace, "bit-depth-reconstruction", "cpu");
        enhanced = dequantize(enhanced, 1.0f / 255.0f);
    }

    checkCancel();
    prog("upscale", 0.15f);
    {
        ScopedTrace t(trace, "upscale", backend->name());
        if (tw > enhanced.width || th > enhanced.height) {
            ImageF up = std::move(enhanced);
            while (up.width * 2 <= tw && up.height * 2 <= th) {
                up = backend->upscale(up, 2);
                prog("upscale", 0.15f + 0.25f * float(up.width) / float(tw));
                checkCancel();
            }
            if (up.width != tw || up.height != th) up = resizeLanczos(up, tw, th);
            enhanced = std::move(up);
        }
        if (s.sharpen > 0.0) enhanced = sharpenLimited(enhanced, float(s.sharpen));
    }
    return enhanced;
}

PipelineResult runPipeline(const SdrImage& src, const PipelineSettings& s,
                           const ProgressFn& progress, const CancelFn& cancel,
                           EnhanceBackend* sharedBackend) {
    auto prog = [&](const char* stage, float f) {
        if (progress) progress({stage, f, ""});
    };
    auto checkCancel = [&] {
        if (cancel && cancel()) throw Cancelled();
    };
    ScopedThreads threadScope(s.threads);  // 0 keeps the global default

    if (src.width <= 0 || src.height <= 0 ||
        src.px.size() != size_t(src.width) * size_t(src.height) * 3)
        throw Error("invalid source raster");

    PipelineResult result;
    result.inputWidth = src.width;
    result.inputHeight = src.height;
    result.inputBits = src.bits;

    const color::Vec3 w709 = color::lumaWeights(color::kBT709);
    const Itm itm(s);

    // ---------------------------------------------------------- stage 1+2
    std::unique_ptr<EnhanceBackend> ownedBackend;
    EnhanceBackend* backend = sharedBackend;
    if (!backend) {
        ownedBackend = selectBackend(s.backend, s.modelsDir);
        if (!ownedBackend) {
            // "auto" falls back to classical silently by design. An EXPLICIT
            // request for a backend that isn't available is a misconfiguration,
            // not a fallback case: fail loudly instead of quietly substituting
            // classical DSP, which would look like ONNX worked when it didn't.
            if (s.backend == "onnx")
                throw Error("backend=onnx was requested but is not available: either this binary "
                            "was not built with -DLUMABRIDGE_WITH_ONNX=ON, or no usable model was "
                            "found in '" + s.modelsDir + "' (expected denoiser.onnx and/or "
                            "upscaler.onnx). Run 'lumabridge models --dir " + s.modelsDir +
                            "' to see why.");
            ownedBackend = makeClassicalBackend();
        }
        backend = ownedBackend.get();
    }
    result.backendUsed = backend->name();

    // target size (checked before any big allocation)
    int tw = 0, th = 0;
    computeOutputSize(src.width, src.height, s, tw, th);
    if (uint64_t(tw) * uint64_t(th) > kMaxOutputPixels)
        throw Error("output raster " + std::to_string(tw) + "x" + std::to_string(th) +
                    " exceeds the supported size; lower --scale or --long-edge");

    ImageF enc;
    ImageF enhanced = enhanceSdr(src, s, backend, result.trace, progress, cancel,
                                 s.computeFidelity ? &enc : nullptr);
    result.outputWidth = tw;
    result.outputHeight = th;

    // ---------------------------------------------------------- stage 3
    // Linearize: encoded 8/16-bit -> fp32 linear display light in nits
    // (SDR white = 100 nits). This is the bit-depth expansion point.
    checkCancel();
    prog("linearize", 0.45f);
    ImageF lin;  // nits, BT.709 chromaticities
    {
        ScopedTrace t(result.trace, "linearize", "cpu");
        lin.allocate(enhanced.width, enhanced.height);
        const bool srgb = s.sourceTransfer == Transfer::SRGB;
        parallelFor(0, lin.height, [&](int y0, int y1) {
            for (size_t i = size_t(y0) * lin.width * 3; i < size_t(y1) * lin.width * 3; ++i) {
                double e = enhanced.px[i];
                double v = srgb ? color::xf::srgbToLinear(e) : color::xf::bt709ToLinear(e);
                lin.px[i] = float(v * 100.0);
            }
        });
    }
    enhanced = ImageF();  // free encoded-domain raster

    // ---------------------------------------------------------- stage 4
    checkCancel();
    prog("tone-map", 0.55f);
    {
        ScopedTrace t(result.trace, "inverse-tone-map", "cpu");
        const double peak = s.targetPeakNits;
        const double t0 = 0.85 * peak;
        parallelFor(0, lin.height, [&](int y0, int y1) {
            for (int y = y0; y < y1; ++y) {
                float* p = lin.row(y);
                for (int x = 0; x < lin.width; ++x, p += 3) {
                    double Y = w709[0] * p[0] + w709[1] * p[1] + w709[2] * p[2];
                    double yn = std::clamp(Y / 100.0, 0.0, 1.0);  // SDR-relative
                    double L = itm(yn);
                    double g = Y > 1e-6 ? L / Y : 0.0;
                    double out[3] = {p[0] * g, p[1] * g, p[2] * g};
                    double Yout = out[0] * w709[0] + out[1] * w709[1] + out[2] * w709[2];
                    // highlight desaturation toward white above 85% of peak
                    if (Yout > t0 && s.highlightDesat > 0.0) {
                        double wgt = smoothstep(t0, 0.97 * peak, Yout) * s.highlightDesat;
                        for (int c = 0; c < 3; ++c) out[c] = out[c] * (1.0 - wgt) + Yout * wgt;
                    }
                    // Peak limit by scaling the whole pixel: per-channel clipping
                    // would rotate hue on saturated highlights.
                    double m = std::max(out[0], std::max(out[1], out[2]));
                    double k = m > peak ? peak / m : 1.0;
                    for (int c = 0; c < 3; ++c) p[c] = float(out[c] * k);
                }
            }
        });
    }

    // ---------------------------------------------------------- stage 5
    checkCancel();
    prog("gamut", 0.65f);
    const color::Primaries targetPrim = s.gamut == Gamut::P3D65 ? color::kP3D65 : color::kBT2020;
    const color::Mat3 m709ToTarget = color::rgbToRgb(color::kBT709, targetPrim);
    {
        ScopedTrace t(result.trace, "chroma-expansion", "cpu");
        parallelFor(0, lin.height, [&](int y0, int y1) {
            for (int y = y0; y < y1; ++y) {
                float* p = lin.row(y);
                for (int x = 0; x < lin.width; ++x, p += 3) {
                    double Y = p[0] * w709[0] + p[1] * w709[1] + p[2] * w709[2];
                    // saturation expansion, damped toward reference white
                    double damp = 1.0 - 0.8 * smoothstep(0.75, 1.15, Y / s.referenceWhiteNits);
                    double se = 1.0 + (s.satExpand - 1.0) * damp;
                    color::Vec3 rgb = {Y + (p[0] - Y) * se, Y + (p[1] - Y) * se, Y + (p[2] - Y) * se};
                    color::Vec3 tgt = color::mul(m709ToTarget, rgb);
                    // hue-preserving gamut fit: scale chroma toward the achromatic
                    // projection until inside the target triangle (closed form).
                    // Neutral axis is identical in both gamuts (shared D65 white).
                    color::Vec3 ach = color::mul(m709ToTarget, color::Vec3{Y, Y, Y});
                    double k = 1.0;
                    for (int c = 0; c < 3; ++c) {
                        if (tgt[c] < 0.0) {
                            double kc = ach[c] > 1e-9 ? ach[c] / (ach[c] - tgt[c]) : 1.0;
                            k = std::min(k, std::clamp(kc, 0.0, 1.0));
                        }
                    }
                    for (int c = 0; c < 3; ++c) p[c] = float(ach[c] + (tgt[c] - ach[c]) * k);
                }
            }
        });
    }
    result.targetLinear = std::move(lin);

    // ---------------------------------------------------------- deliverables
    checkCancel();
    prog("encode", 0.75f);
    {
        ScopedTrace t(result.trace, "deliverables", "cpu");
        const color::Vec3 wT = color::lumaWeights(targetPrim);
        const bool toContainer = s.pqInBt2020Container && s.gamut == Gamut::P3D65;
        const color::Mat3 mContainer = toContainer
            ? color::rgbToRgb(color::kP3D65, color::kBT2020)
            : color::Mat3{{{{1, 0, 0}}, {{0, 1, 0}}, {{0, 0, 1}}}};
        const color::Mat3 mToAP0 = color::rgbToRgb(targetPrim, color::kAP0);  // Bradford D65->ACES
        const color::Mat3 mAP0ToAP1 = color::mul(color::xyzToRgb(color::kAP1),
                                                 color::rgbToXyz(color::kAP0));
        const double invW = 1.0 / s.referenceWhiteNits;
        const bool wantAP0 = s.writeAces2065_1, wantCct = s.writeAcescct;
        const bool sceneAces = s.acesMode == AcesMode::Scene;
        const color::AcesToneScale toneScale(double(s.targetPeakNits));
        const double peak = s.targetPeakNits;

        result.pqEncoded.allocate(tw, th);
        if (wantAP0) result.acesAP0.allocate(tw, th);
        if (wantCct) result.acescctAP1.allocate(tw, th);

        std::vector<double> rowMaxRGB(size_t(th), 0.0), rowSumRGB(size_t(th), 0.0),
                            rowMaxY(size_t(th), 0.0);
        std::vector<uint64_t> rowBad(size_t(th), 0), rowAtPeak(size_t(th), 0);

        parallelFor(0, th, [&](int y0, int y1) {
            for (int y = y0; y < y1; ++y) {
                float* p = result.targetLinear.row(y);
                float* pq = result.pqEncoded.row(y);
                double mx = 0.0, sum = 0.0, my = 0.0;
                uint64_t bad = 0, atPeak = 0;
                for (int x = 0; x < tw; ++x, p += 3, pq += 3) {
                    for (int c = 0; c < 3; ++c)
                        if (!std::isfinite(p[c])) { p[c] = 0.0f; ++bad; }
                    double Y = p[0] * wT[0] + p[1] * wT[1] + p[2] * wT[2];
                    my = std::max(my, Y);
                    color::Vec3 cont = color::mul(mContainer, color::Vec3{p[0], p[1], p[2]});
                    double m = 0.0;
                    for (int c = 0; c < 3; ++c) {
                        double v = std::max(cont[c], 0.0);
                        m = std::max(m, v);
                        pq[c] = float(color::xf::pqOetf(std::min(v, 10000.0)));
                    }
                    mx = std::max(mx, m);
                    sum += m;
                    if (m >= 0.999 * peak) ++atPeak;
                    if (wantAP0 || wantCct) {
                        // scene mode: undo the output tone scale on luminance (hue and
                        // chromaticity preserved), so the EXR is scene-linear.
                        double k = invW;
                        if (sceneAces) {
                            const double Yc = std::min(std::max(Y, 0.0), peak);
                            k = Yc > 1e-7 ? toneScale.inverse(Yc) / Yc : 0.0;
                        }
                        color::Vec3 ap0 = color::mul(mToAP0, color::Vec3{p[0] * k, p[1] * k, p[2] * k});
                        if (wantAP0) {
                            float* o = result.acesAP0.row(y) + size_t(x) * 3;
                            for (int c = 0; c < 3; ++c) o[c] = float(ap0[c]);
                        }
                        if (wantCct) {
                            color::Vec3 ap1 = color::mul(mAP0ToAP1, ap0);
                            float* o = result.acescctAP1.row(y) + size_t(x) * 3;
                            for (int c = 0; c < 3; ++c)
                                o[c] = float(color::xf::linearToAcescct(std::max(ap1[c], 0.0)));
                        }
                    }
                }
                rowMaxRGB[size_t(y)] = mx; rowSumRGB[size_t(y)] = sum; rowMaxY[size_t(y)] = my;
                rowBad[size_t(y)] = bad; rowAtPeak[size_t(y)] = atPeak;
            }
        });
        // serial, fixed-order fold -> deterministic regardless of thread count
        double maxCll = 0.0, fallSum = 0.0, maxY = 0.0;
        uint64_t bad = 0, atPeak = 0;
        for (int y = 0; y < th; ++y) {
            maxCll = std::max(maxCll, rowMaxRGB[size_t(y)]);
            maxY = std::max(maxY, rowMaxY[size_t(y)]);
            fallSum += rowSumRGB[size_t(y)];
            bad += rowBad[size_t(y)];
            atPeak += rowAtPeak[size_t(y)];
        }
        const double px = double(result.targetLinear.pixelCount());
        result.maxCLL = maxCll;
        result.maxLumaNits = maxY;
        result.maxFALL = px > 0 ? fallSum / px : 0.0;
        result.nonFiniteSamples = bad;
        result.pctAtPeak = px > 0 ? 100.0 * double(atPeak) / px : 0.0;
    }

    // ---------------------------------------------------------- fidelity
    if (s.computeFidelity) {
        checkCancel();
        prog("analytics", 0.85f);
        ScopedTrace t(result.trace, "fidelity", "cpu");
        // Downscale the HDR result to source resolution, tone-map it back into
        // SDR, and compare against the original source in CIEDE2000.
        ImageF small = downsampleBox(result.targetLinear, src.width, src.height);
        const color::Mat3 mTto709 = color::rgbToRgb(targetPrim, color::kBT709);
        std::vector<double> des;
        int stride = std::max(1, int(std::sqrt(double(src.width) * src.height / 100000.0)));
        for (int y = 0; y < src.height; y += stride) {
            for (int x = 0; x < src.width; x += stride) {
                const float* hdr = small.row(y) + size_t(x) * 3;
                color::Vec3 rgb709 = color::mul(mTto709, color::Vec3{hdr[0], hdr[1], hdr[2]});
                double Y = rgb709[0] * w709[0] + rgb709[1] * w709[1] + rgb709[2] * w709[2];
                double yBack = itm.inverse(std::max(Y, 0.0));  // 0..1 SDR
                double g = Y > 1e-6 ? yBack / Y : 1.0;         // luma-match back
                double o[3];
                for (int c = 0; c < 3; ++c) o[c] = std::max(0.0, rgb709[c] * g);
                double X = o[0] * 0.4124564 + o[1] * 0.3575761 + o[2] * 0.1804375;
                double Yz = o[0] * 0.2126729 + o[1] * 0.7151522 + o[2] * 0.0721750;
                double Z = o[0] * 0.0193339 + o[1] * 0.1191920 + o[2] * 0.9503041;
                double L2, a2, b2;
                color::xyzToLab(X, Yz, Z, L2, a2, b2);
                size_t idx = (size_t(y) * src.width + x) * 3;
                double s0[3];
                for (int c = 0; c < 3; ++c) {
                    double e = enc.px[idx + c];
                    s0[c] = s.sourceTransfer == Transfer::SRGB ? color::xf::srgbToLinear(e)
                                                               : color::xf::bt709ToLinear(e);
                }
                X = s0[0] * 0.4124564 + s0[1] * 0.3575761 + s0[2] * 0.1804375;
                Yz = s0[0] * 0.2126729 + s0[1] * 0.7151522 + s0[2] * 0.0721750;
                Z = s0[0] * 0.0193339 + s0[1] * 0.1191920 + s0[2] * 0.9503041;
                double L1, a1, b1;
                color::xyzToLab(X, Yz, Z, L1, a1, b1);
                des.push_back(color::ciede2000(L1, a1, b1, L2, a2, b2));
            }
        }
        if (!des.empty()) {
            std::sort(des.begin(), des.end());
            double sum = 0.0;
            for (double d : des) sum += d;
            result.fidelity.deltaEMean = sum / double(des.size());
            result.fidelity.deltaEP95 = des[size_t(0.95 * double(des.size() - 1))];
            result.fidelity.deltaEMax = des.back();
        }
    }

    prog("done", 1.0f);
    return result;
}

}  // namespace lumabridge
