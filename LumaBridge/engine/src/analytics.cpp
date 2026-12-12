// SPDX-License-Identifier: MIT
// LumaBridge — analytics implementation.
#include "analytics.hpp"

#include "color.hpp"
#include "enhance.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cmath>
#include <numeric>
#include <vector>

namespace lumabridge {
namespace analytics {

namespace {

inline double clampd(double v, double lo, double hi) { return v < lo ? lo : (v > hi ? hi : v); }

// Log nits bucket for PQ scopes: 0.005 .. 10000 nits over kWfY bins.
inline int nitsBucket(double nits, int bins) {
    if (nits <= 0.0) return 0;
    double t = std::log10(nits / 0.005) / std::log10(10000.0 / 0.005);
    return int(clampd(t, 0.0, 1.0) * double(bins - 1));
}

double percentile(std::vector<double>& v, double p) {
    if (v.empty()) return 0.0;
    std::sort(v.begin(), v.end());
    return v[std::min(v.size() - 1, size_t(p * double(v.size() - 1)))];
}

}  // anonymous namespace

Scopes computeScopes(const ImageF& img, bool isPqEncoded, Gamut gamut,
                     const color::Primaries& prim) {
    Scopes sc;
    sc.waveformY.assign(size_t(kWfX) * kWfY, 0);
    sc.paradeR = sc.paradeG = sc.paradeB = sc.waveformY;
    sc.vectorscope.assign(size_t(kUv) * kUv, 0);
    sc.cie.assign(size_t(kCieXY) * kCieXY, 0);
    sc.histR.assign(kHistIn, 0);
    sc.histG.assign(kHistIn, 0);
    sc.histB.assign(kHistIn, 0);
    sc.histY.assign(kHistIn, 0);
    std::vector<uint64_t> histNits(kHistPq, 0);

    const color::Mat3 mToX = color::rgbToXyz(prim);
    const color::Mat3 mXTo709 = color::xyzToRgb(color::kBT709);
    const color::Mat3 mTo709 = color::mul(mXTo709, mToX);

    const int stride = std::max(1, int(std::sqrt(double(img.width) * img.height / 400000.0)));
    for (int y = 0; y < img.height; y += stride) {
        for (int x = 0; x < img.width; x += stride) {
            const float* p = img.row(y) + size_t(x) * 3;
            const int bx = std::min(kWfX - 1, x * kWfX / std::max(1, img.width));

            double r = p[0], g = p[1], b = p[2];

            if (isPqEncoded) {
                double nr = color::xf::pqEotf(clampd(r, 0, 1));
                double ng = color::xf::pqEotf(clampd(g, 0, 1));
                double nb = color::xf::pqEotf(clampd(b, 0, 1));
                // luminance in the target gamut
                double Yt = nr * (0.2627) + ng * (0.6780) + nb * (0.0593);  // BT.2020 weights
                if (gamut == Gamut::P3D65)
                    Yt = nr * 0.209475 + ng * 0.721590 + nb * 0.068935;
                const int wfY = nitsBucket(Yt, kWfY);
                sc.waveformY[size_t(bx) * kWfY + wfY]++;
                const int hb = nitsBucket(Yt, kHistPq);
                histNits[hb]++;
                const int hr = nitsBucket(nr, kHistPq);
                const int hg = nitsBucket(ng, kHistPq);
                const int hbb = nitsBucket(nb, kHistPq);
                (void)hr; (void)hg; (void)hbb;
                // waveform buckets per channel in nits space
                sc.paradeR[size_t(bx) * kWfY + nitsBucket(nr, kWfY)]++;
                sc.paradeG[size_t(bx) * kWfY + nitsBucket(ng, kWfY)]++;
                sc.paradeB[size_t(bx) * kWfY + nitsBucket(nb, kWfY)]++;
                // per-channel nits histograms folded into R/G/B hists (log)
                sc.histR[std::min(kHistIn - 1, int(clampd(r, 0, 1) * 255.0))]++;
                sc.histG[std::min(kHistIn - 1, int(clampd(g, 0, 1) * 255.0))]++;
                sc.histB[std::min(kHistIn - 1, int(clampd(b, 0, 1) * 255.0))]++;
                sc.histY[std::min(kHistIn - 1, int(clampd(color::xf::pqOetf(std::min(Yt, 10000.0)), 0, 1) * 255.0))]++;
            } else {
                const int hr = std::min(255, int(clampd(r, 0, 1) * 255.0));
                const int hg = std::min(255, int(clampd(g, 0, 1) * 255.0));
                const int hbb = std::min(255, int(clampd(b, 0, 1) * 255.0));
                sc.histR[hr]++; sc.histG[hg]++; sc.histB[hbb]++;
                double Yl = 0.2126 * r + 0.7152 * g + 0.0722 * b;
                sc.histY[std::min(255, int(clampd(Yl, 0, 1) * 255.0))]++;
                const int wfY = std::min(kWfY - 1, int(clampd(Yl, 0, 1) * float(kWfY)));
                sc.waveformY[size_t(bx) * kWfY + wfY]++;
                sc.paradeR[size_t(bx) * kWfY + std::min(kWfY - 1, std::max(0, int(r * float(kWfY))))]++;
                sc.paradeG[size_t(bx) * kWfY + std::min(kWfY - 1, std::max(0, int(g * float(kWfY))))]++;
                sc.paradeB[size_t(bx) * kWfY + std::min(kWfY - 1, std::max(0, int(b * float(kWfY))))]++;
            }

            // vectorscope (BT.709 YCbCr on the display-referred signal)
            {
                double lr, lg, lb;
                if (isPqEncoded) {
                    color::Vec3 lin709 = color::mul(mTo709, color::Vec3{
                        color::xf::pqEotf(clampd(r, 0, 1)) / 100.0,
                        color::xf::pqEotf(clampd(g, 0, 1)) / 100.0,
                        color::xf::pqEotf(clampd(b, 0, 1)) / 100.0});
                    lr = color::xf::linearToSrgb(clampd(lin709[0], 0, 1));
                    lg = color::xf::linearToSrgb(clampd(lin709[1], 0, 1));
                    lb = color::xf::linearToSrgb(clampd(lin709[2], 0, 1));
                } else {
                    lr = r; lg = g; lb = b;
                }
                double yy = 0.2126 * lr + 0.7152 * lg + 0.0722 * lb;
                double cb = -0.1146 * lr - 0.3854 * lg + 0.5 * lb;
                double cr = 0.5 * lr - 0.4542 * lg - 0.0458 * lb;
                int ui = std::min(kUv - 1, std::max(0, int((cb + 0.5) * double(kUv))));
                int vi = std::min(kUv - 1, std::max(0, int((cr + 0.5) * double(kUv))));
                sc.vectorscope[size_t(ui) * kUv + vi]++;
            }

            // CIE xy scatter + gamut membership
            {
                double X, Y2, Z;
                if (isPqEncoded) {
                    color::Vec3 lin = color::mul(mToX, color::Vec3{
                        color::xf::pqEotf(clampd(r, 0, 1)) / 100.0,
                        color::xf::pqEotf(clampd(g, 0, 1)) / 100.0,
                        color::xf::pqEotf(clampd(b, 0, 1)) / 100.0});
                    X = lin[0]; Y2 = lin[1]; Z = lin[2];
                } else {
                    // input: encoded sRGB/BT.709
                    double linR = color::xf::srgbToLinear(clampd(r, 0, 1));
                    double linG = color::xf::srgbToLinear(clampd(g, 0, 1));
                    double linB = color::xf::srgbToLinear(clampd(b, 0, 1));
                    X = linR * 0.4124564 + linG * 0.3575761 + linB * 0.1804375;
                    Y2 = linR * 0.2126729 + linG * 0.7151522 + linB * 0.0721750;
                    Z = linR * 0.0193339 + linG * 0.1191920 + linB * 0.9503041;
                }
                double cx, cy;
                color::xyzToXyY(X, Y2, Z, cx, cy);
                int xi = std::min(kCieXY - 1, std::max(0, int(cx / 0.8 * double(kCieXY))));
                int yi = std::min(kCieXY - 1, std::max(0, int(cy / 0.8 * double(kCieXY))));
                sc.cie[size_t(xi) * kCieXY + yi]++;
                sc.cieSamples++;
                if (color::xyInGamut(cx, cy, color::kP3D65)) sc.covP3++;
                if (color::xyInGamut(cx, cy, color::kBT2020)) sc.covBT2020++;
                if (color::xyInGamut(cx, cy, color::kBT709)) sc.covBT709++;
            }
            sc.scopeSamples++;
        }
    }
    sc.histNits = std::move(histNits);
    return sc;
}

std::string buildJson(const SdrImage& src,
                      const PipelineResult& result,
                      const PipelineSettings& settings,
                      const std::vector<StageTrace>& trace) {
    using nlohmann::json;
    json j;
    j["schema"] = "lumabridge.analytics/2";

    // ------------------------------------------------------------- input
    // encoded-domain float of the ORIGINAL source
    ImageF enc(src.width, src.height);
    for (size_t i = 0; i < enc.px.size(); ++i) enc.px[i] = float(src.px[i]) / 65535.0f;

    json in;
    in["width"] = src.width;
    in["height"] = src.height;
    in["bits"] = src.bits;
    in["codec"] = src.codec;
    in["transfer"] = settings.sourceTransfer == Transfer::SRGB ? "sRGB (IEC 61966-2-1)"
                                                               : "BT.709 OETF";
    in["colorimetry"] = "BT.709 primaries / D65";

    // luma statistics + quality metrics (on the display-referred signal)
    std::vector<double> lumaSamples;
    lumaSamples.reserve(enc.pixelCount() / 4);
    double satSum = 0.0;
    size_t satN = 0;
    double lapVarSum = 0.0;
    size_t lapN = 0;
    for (int y = 0; y < src.height; ++y) {
        for (int x = 0; x < src.width; ++x) {
            const float* p = enc.row(y) + size_t(x) * 3;
            double Y = 0.2126 * p[0] + 0.7152 * p[1] + 0.0722 * p[2];
            if (((x + y) & 3) == 0) lumaSamples.push_back(Y);
            // colourfulness = BT.709 chroma magnitude, 1.0 ~ a fully saturated primary.
            // (HSV saturation was used before; it reports near-black colours as
            // highly saturated, which overstated dark footage.)
            {
                double cb = -0.1146 * p[0] - 0.3854 * p[1] + 0.5 * p[2];
                double cr = 0.5 * p[0] - 0.4542 * p[1] - 0.0458 * p[2];
                satSum += std::min(1.0, 2.0 * std::sqrt(cb * cb + cr * cr));
            }
            ++satN;
            if (x > 0 && x < src.width - 1 && y > 0 && y < src.height - 1) {
                const float* pl = enc.row(y) + size_t(x - 1) * 3;
                const float* pr = enc.row(y) + size_t(x + 1) * 3;
                const float* pu = enc.row(y - 1) + size_t(x) * 3;
                const float* pd = enc.row(y + 1) + size_t(x) * 3;
                double lap = 0.0;
                for (int c = 0; c < 3; ++c)
                    lap += 4 * p[c] - pl[c] - pr[c] - pu[c] - pd[c];
                lap /= 3.0;
                lapVarSum += lap * lap;
                ++lapN;
            }
        }
    }
    double sharpness = lapN ? lapVarSum / lapN : 0.0;

    // Measured artifact levels: the SAME estimators the restoration stage uses to
    // set its strength (enhance.cpp), so what is reported is what is acted upon.
    //   noise       : texture-robust noise floor (25th percentile of per-block
    //                 median |HH|), in [0,1] signal units
    //   compression : RMS quantization level from the file's own JPEG tables when
    //                 present, otherwise the measured excess gradient on the 8x8 grid
    const ArtifactEstimate ae = estimateArtifacts(enc);
    const bool hasTables = src.prior.sigmaLuma > 0.0;
    const double compressionSigma = hasTables ? src.prior.sigmaLuma : ae.compressionSigma;
    const double sigmaEff = std::sqrt(ae.noiseSigma * ae.noiseSigma + compressionSigma * compressionSigma);
    // 0 = clean, 100 = combined noise+compression level of 4% of full scale or more
    const double artifactScore = clampd(sigmaEff / 0.04, 0.0, 1.0);

    in["stats"]["luma"] = {
        {"min", lumaSamples.empty() ? 0.0 : *std::min_element(lumaSamples.begin(), lumaSamples.end())},
        {"max", lumaSamples.empty() ? 0.0 : *std::max_element(lumaSamples.begin(), lumaSamples.end())},
        {"mean", lumaSamples.empty() ? 0.0 : std::accumulate(lumaSamples.begin(), lumaSamples.end(), 0.0) / lumaSamples.size()},
        {"median", percentile(lumaSamples, 0.5)},
        {"p95", percentile(lumaSamples, 0.95)}};
    in["stats"]["saturation_mean"] = satN ? satSum / satN : 0.0;
    in["quality"] = {
        {"noise_sigma", ae.noiseSigma},
        {"blockiness_8x8", ae.blockiness},
        {"compression_sigma", compressionSigma},
        {"compression_source", hasTables ? "jpeg quantization tables" : "measured 8x8 blockiness"},
        {"sharpness_lapvar", sharpness},
        {"artifact_score", artifactScore * 100.0},
        {"definitions",
         {{"noise_sigma", "texture-robust noise floor, fraction of full scale"},
          {"blockiness_8x8", "median excess step on the 8x8 grid vs off-grid control phases, fraction of full scale"},
          {"compression_sigma", "RMS compression error level, fraction of full scale"},
          {"artifact_score", "100 * min(1, sqrt(noise^2 + compression^2) / 0.04)"}}}};
    // Real JPEG quality (IJG scale) recovered from the quantization table, only
    // when the source actually is a JPEG. Never guessed for other formats.
    if (src.prior.hasLumaTable) {
        static const int base[64] = {16, 11, 10, 16, 24, 40, 51, 61, 12, 12, 14, 19, 26, 58, 60, 55,
                                     14, 13, 16, 24, 40, 57, 69, 56, 14, 17, 22, 29, 51, 87, 80, 62,
                                     18, 22, 37, 56, 68, 109, 103, 77, 24, 35, 55, 64, 81, 104, 113, 92,
                                     49, 64, 78, 87, 103, 121, 120, 101, 72, 92, 95, 98, 112, 100, 103, 99};
        double sc = 0.0;
        for (int k = 0; k < 64; ++k) sc += 100.0 * double(src.prior.lumaQ[k]) / double(base[k]);
        sc /= 64.0;
        in["quality"]["jpeg_quality"] = clampd(sc <= 100.0 ? (200.0 - sc) / 2.0 : 5000.0 / sc, 1.0, 100.0);
    } else {
        in["quality"]["jpeg_quality"] = nullptr;
    }

    // input scopes (display-referred encoded domain, BT.709)
    Scopes inScopes = computeScopes(enc, false, settings.gamut, color::kBT709);
    auto scopesJson = [](const Scopes& s) {
        json o;
        o["waveform"] = s.waveformY;
        o["parade_r"] = s.paradeR;
        o["parade_g"] = s.paradeG;
        o["parade_b"] = s.paradeB;
        o["vectorscope"] = s.vectorscope;
        o["cie"] = s.cie;
        o["wf_x"] = kWfX; o["wf_y"] = kWfY;
        o["uv"] = kUv; o["cie_xy"] = kCieXY;
        o["samples"] = s.scopeSamples;
        // Explicit storage contract (a UI once read these row-major and drew garbage).
        o["layout"] = {
            {"waveform", "column-major: index = x * wf_y + level; level 0 = darkest"},
            {"parade", "column-major: index = x * wf_y + level; level 0 = darkest"},
            {"vectorscope", "index = cb_bin * uv + cr_bin; bin = (value + 0.5) * uv"},
            {"cie", "index = x_bin * cie_xy + y_bin; bin = value / 0.8 * cie_xy"}};
        return o;
    };
    in["scopes"] = scopesJson(inScopes);
    in["histogram"] = {
        {"r", inScopes.histR}, {"g", inScopes.histG}, {"b", inScopes.histB}, {"y", inScopes.histY}};
    in["gamut"] = {
        {"in_srgb", inScopes.scopeSamples ? 100.0 * inScopes.covBT709 / inScopes.scopeSamples : 0.0},
        {"in_p3", inScopes.scopeSamples ? 100.0 * inScopes.covP3 / inScopes.scopeSamples : 0.0},
        {"in_bt2020", inScopes.scopeSamples ? 100.0 * inScopes.covBT2020 / inScopes.scopeSamples : 0.0}};
    j["input"] = std::move(in);

    // ------------------------------------------------------------ output
    json out;
    out["width"] = result.outputWidth;
    out["height"] = result.outputHeight;
    out["bit_depth"] = "16-bit (half-float EXR / 16-bit PNG)";
    out["target"] = {
        {"peak_nits", settings.targetPeakNits},
        {"reference_white_nits", settings.referenceWhiteNits},
        {"gamut", settings.gamutName()},
        {"transfer", "PQ (SMPTE ST 2084 / BT.2100)"}};
    out["aces"] = {
        {"container", "ACES2065-1 (linear AP0, half EXR)"},
        {"normalization", "reference white = 1.0"},
        {"acescct_copy", settings.writeAcescct}};

    // nits statistics from the linear target raster
    const color::Primaries tp = settings.gamut == Gamut::P3D65 ? color::kP3D65 : color::kBT2020;
    const color::Vec3 wT = color::lumaWeights(tp);
    std::vector<double> nits;
    nits.reserve(result.targetLinear.pixelCount() / 4);
    for (int y = 0; y < result.targetLinear.height; y += 2) {
        for (int x = 0; x < result.targetLinear.width; x += 2) {
            const float* p = result.targetLinear.row(y) + size_t(x) * 3;
            nits.push_back(p[0] * wT[0] + p[1] * wT[1] + p[2] * wT[2]);
        }
    }
    double p1 = percentile(nits, 0.01), p50 = percentile(nits, 0.5),
           p95 = percentile(nits, 0.95), p99 = percentile(nits, 0.99);
    double nmax = nits.empty() ? 0.0 : *std::max_element(nits.begin(), nits.end());
    out["stats"]["nits"] = {{"p1", p1}, {"p50", p50}, {"p95", p95}, {"p99", p99}, {"max", nmax}};
    out["stats"]["maxcll"] = result.maxCLL;
    out["stats"]["maxfall"] = result.maxFALL;
    out["stats"]["contrast_ratio"] = p1 > 1e-4 ? nmax / p1 : 0.0;

    Scopes outScopes = computeScopes(result.pqEncoded, true, settings.gamut, tp);
    out["scopes"] = scopesJson(outScopes);
    out["histogram"] = {
        {"r", outScopes.histR}, {"g", outScopes.histG}, {"b", outScopes.histB},
        {"y", outScopes.histY}, {"nits_log", outScopes.histNits},
        {"nits_log_min", 0.005}, {"nits_log_max", 10000.0}};
    out["gamut"] = {
        // measured, not assumed: share of sampled pixels whose chromaticity lies inside
        // the target gamut, and how much of the picture now uses colours beyond BT.709
        {"in_target", outScopes.scopeSamples
                          ? 100.0 * double(settings.gamut == Gamut::BT2020 ? outScopes.covBT2020 : outScopes.covP3) /
                                double(outScopes.scopeSamples)
                          : 0.0},
        {"in_bt709", outScopes.scopeSamples ? 100.0 * outScopes.covBT709 / outScopes.scopeSamples : 0.0},
        {"beyond_bt709", outScopes.scopeSamples
                             ? 100.0 * double(outScopes.scopeSamples - outScopes.covBT709) / double(outScopes.scopeSamples)
                             : 0.0},
        {"in_p3", outScopes.scopeSamples ? 100.0 * outScopes.covP3 / outScopes.scopeSamples : 0.0},
        {"in_bt2020", outScopes.scopeSamples ? 100.0 * outScopes.covBT2020 / outScopes.scopeSamples : 0.0}};
    out["fidelity"] = {
        {"metric", "CIEDE2000 (HDR result tone-mapped back vs original source)"},
        {"deltaE_mean", result.fidelity.deltaEMean},
        {"deltaE_p95", result.fidelity.deltaEP95},
        {"deltaE_max", result.fidelity.deltaEMax}};
    j["output"] = std::move(out);

    // ------------------------------------------------------------ process
    json pr;
    pr["backend"] = result.backendUsed;
    double total = 0.0;
    json stages = json::array();
    for (const auto& t : trace) {
        stages.push_back({{"name", t.name}, {"backend", t.backend}, {"ms", t.ms}});
        total += t.ms;
    }
    pr["stages"] = std::move(stages);
    pr["total_ms"] = total;
    pr["upscale_factor"] = result.inputWidth
        ? double(result.outputWidth) / double(result.inputWidth) : 1.0;
    j["process"] = std::move(pr);

    return j.dump(2);
}

}  // namespace analytics
}  // namespace lumabridge
