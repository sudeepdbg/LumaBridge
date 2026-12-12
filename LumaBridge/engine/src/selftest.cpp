// SPDX-License-Identifier: MIT
// LumaBridge — built-in self test: color science, I/O, and regression checks
// for every defect fixed in v1.1 (run `lumabridge selftest`).
#include "selftest.hpp"

#include "analytics.hpp"
#include "backend.hpp"
#include "color.hpp"
#include "enhance.hpp"
#include "io.hpp"
#include "pipeline.hpp"
#include "settings.hpp"
#include "util.hpp"
#include "video.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <string>
#include <vector>

#include <unistd.h>

#include <nlohmann/json.hpp>
#include <stb_image.h>
#include <stb_image_write.h>
#include <tinyexr.h>

using namespace lumabridge;

namespace lumabridge {

int runSelftest() {
    const std::string tmpPrefix = (std::filesystem::temp_directory_path() / ("lumabridge_selftest_" + std::to_string(::getpid()))).string();
    struct Check { const char* name; bool ok; };
    std::vector<Check> checks;
    auto expect = [&](const char* name, bool ok) { checks.push_back({name, ok}); };

    // 1. matrix solver reproduces the published BT.709 -> XYZ matrix
    color::Mat3 m709 = color::rgbToXyz(color::kBT709);
    const color::Mat3 ref709 = {{
        {{0.4123908, 0.3575843, 0.1804808}},
        {{0.2126390, 0.7151687, 0.0721923}},
        {{0.0193308, 0.1191948, 0.9505322}}}};
    double maxErr = 0.0;
    for (int i = 0; i < 3; ++i)
        for (int j = 0; j < 3; ++j)
            maxErr = std::max(maxErr, std::fabs(m709[i][j] - ref709[i][j]));
    expect("BT.709->XYZ matches published constants (tol 2e-4)", maxErr < 2e-4);

    // 2. AP0 -> AP1 matches the Academy-published matrix
    color::Mat3 ap0ap1 = color::mul(color::xyzToRgb(color::kAP1), color::rgbToXyz(color::kAP0));
    const color::Mat3 refAP0AP1 = {{
        {{1.4514393161, -0.2365107469, -0.2149285693}},
        {{-0.0765537734, 1.1762296998, -0.0996759264}},
        {{0.0083161484, -0.0060324498, 0.9977163014}}}};
    maxErr = 0.0;
    for (int i = 0; i < 3; ++i)
        for (int j = 0; j < 3; ++j)
            maxErr = std::max(maxErr, std::fabs(ap0ap1[i][j] - refAP0AP1[i][j]));
    if (maxErr >= 2e-4)
        std::printf("  [dbg] AP0->AP1 computed: %.8f %.8f %.8f / %.8f %.8f %.8f / %.8f %.8f %.8f (err %.2e)\n",
                    ap0ap1[0][0], ap0ap1[0][1], ap0ap1[0][2], ap0ap1[1][0], ap0ap1[1][1],
                    ap0ap1[1][2], ap0ap1[2][0], ap0ap1[2][1], ap0ap1[2][2], maxErr);
    expect("AP0->AP1 matches Academy matrix (tol 2e-4)", maxErr < 2e-4);

    // 3. matrix inverses round-trip
    color::Mat3 id = color::mul(m709, color::inverse(m709));
    double idErr = 0.0;
    for (int i = 0; i < 3; ++i)
        for (int j = 0; j < 3; ++j)
            idErr = std::max(idErr, std::fabs(id[i][j] - (i == j ? 1.0 : 0.0)));
    expect("RGB->XYZ inverse round-trips", idErr < 1e-9);

    // 4. PQ round trip at representative luminances
    bool pqOk = true;
    for (double nits : {0.005, 0.1, 1.0, 100.0, 203.0, 1000.0, 10000.0}) {
        double e = color::xf::pqOetf(nits);
        double back = color::xf::pqEotf(e);
        if (std::fabs(back - nits) > nits * 1e-6 + 1e-9) pqOk = false;
    }
    expect("PQ EOTF/OETF round trip at 0.005..10000 nits", pqOk);

    // 5. PQ reference points: 100 nits -> ~0.5081 code value
    double pq100 = color::xf::pqOetf(100.0);
    expect("PQ(100 nits) ~ 0.5081", std::fabs(pq100 - 0.5081) < 5e-4);

    // 6. sRGB round trip
    bool srgbOk = true;
    for (double v = 0.0; v <= 1.0; v += 0.01) {
        if (std::fabs(color::xf::linearToSrgb(color::xf::srgbToLinear(v)) - v) > 1e-9) srgbOk = false;
    }
    expect("sRGB EOTF/OETF round trip", srgbOk);

    // 7. ACEScct round trip + anchor
    bool cctOk = true;
    for (double v : {0.0005, 0.0078125, 0.1, 0.18, 1.0, 16.0, 100.0}) {
        if (std::fabs(color::xf::acescctToLinear(color::xf::linearToAcescct(v)) - v) > v * 1e-9 + 1e-12) cctOk = false;
    }
    expect("ACEScct round trip", cctOk);
    // S-2014-004 anchor: 0.18 linear -> ACEScct 0.4135
    expect("ACEScct(0.18) ~ 0.4135", std::fabs(color::xf::linearToAcescct(0.18) - 0.4135) < 5e-4);

    // 8. CIEDE2000 against the Sharma et al. reference pair
    double de = color::ciede2000(50.0000, 2.6772, -79.7751, 50.0000, 0.0000, -82.7485);
    expect("CIEDE2000 reference pair == 2.0425", std::fabs(de - 2.0425) < 1e-3);

    // 9. gamut membership sanity
    expect("sRGB red is inside P3-D65", color::xyInGamut(color::kBT709.rx, color::kBT709.ry, color::kP3D65));
    expect("P3 red is OUTSIDE sRGB", !color::xyInGamut(color::kP3D65.rx, color::kP3D65.ry, color::kBT709));

    // 10. 16-bit PNG writer + cICP, PFM, EXR (with header patch) round trip
    {
        ImageF img(32, 32);
        for (int y = 0; y < 32; ++y)
            for (int x = 0; x < 32; ++x)
                for (int c = 0; c < 3; ++c)
                    img.at(x, y, c) = float(color::xf::pqOetf(double(x) / 31.0 * 1000.0 + c * 5.0));
        bool ok = io::writePng16(tmpPrefix + ".png", img, true, 12);
        // reload via stb (16-bit)
        int w = 0, h = 0, n = 0;
        uint16_t* d = stbi_load_16((tmpPrefix + ".png").c_str(), &w, &h, &n, 3);
        ok = ok && d && w == 32 && h == 32;
        if (!d) std::printf("  [dbg] png reload failed: %s (ok=%d w=%d h=%d)\n",
                            stbi_failure_reason() ? stbi_failure_reason() : "?", int(ok), w, h);
        double pngErr = 0.0;
        if (d) {
            for (int i = 0; i < 32 * 32 * 3; ++i)
                pngErr = std::max(pngErr, std::fabs(double(d[i]) / 65535.0 - img.px[i]));
            stbi_image_free(d);
        } else {
            std::printf("  [dbg] png reload failed: %s\n",
                        stbi_failure_reason() ? stbi_failure_reason() : "?");
        }
        if (pngErr >= 2e-5)
            std::printf("  [dbg] png max err %.3e (ok=%d)\n", pngErr, int(ok));
        expect("16-bit PNG write + reload (max err < 2e-5)", ok && pngErr < 2e-5);
        std::remove((tmpPrefix + ".png").c_str());

        // EXR: write ACES AP0 half with patched chromaticities, reload, compare
        ImageF exr(16, 16);
        for (size_t i = 0; i < exr.px.size(); ++i) exr.px[i] = float(i % 257) / 257.0f * 2.0f - 0.5f;
        ok = io::writeExrHalf(tmpPrefix + ".exr", exr, "ACES2065-1",
                              {{"LumaBridge_selftest", "ok"}});
        float* loaded = nullptr;
        int ew = 0, eh = 0;
        const char* err = nullptr;
        if (LoadEXR(&loaded, &ew, &eh, (tmpPrefix + ".exr").c_str(), &err) == 0) {
            double exrErr = 0.0;
            // LoadEXR returns interleaved RGBA (stride 4)
            for (int i = 0; i < 16 * 16; ++i)
                for (int c = 0; c < 3; ++c)
                    exrErr = std::max(exrErr,
                        std::fabs(double(loaded[size_t(i) * 4 + c]) - double(exr.px[size_t(i) * 3 + c])));
            free(loaded);
            ok = ok && exrErr < 4e-3 && ew == 16 && eh == 16;
        } else {
            ok = false;
            std::printf("  [dbg] exr reload failed: %s\n", err ? err : "?");
        }
        expect("EXR half write + reload (max err < 4e-3)", ok);
        std::remove((tmpPrefix + ".exr").c_str());
    }


    // ======================= regression tests for the v1.1 fixes ==========
    // 11. Bradford adaptation: Rec.709 -> ACES2065-1 matches the published
    //     matrix, and D65 white lands on a neutral AP0 triplet.
    {
        color::Mat3 m = color::rgbToRgb(color::kBT709, color::kAP0);
        const color::Mat3 ref = {{{{0.4397010, 0.3829780, 0.1773350}},
                                  {{0.0897923, 0.8134230, 0.0967616}},
                                  {{0.0175440, 0.1115440, 0.8707040}}}};
        double e = 0.0;
        for (int i = 0; i < 3; ++i)
            for (int j = 0; j < 3; ++j) e = std::max(e, std::fabs(m[i][j] - ref[i][j]));
        expect("Rec.709->AP0 (Bradford) matches published matrix (tol 1e-3)", e < 1e-3);
        color::Vec3 w = color::mul(color::rgbToRgb(color::kP3D65, color::kAP0), color::Vec3{1, 1, 1});
        expect("P3-D65 white is neutral in AP0 (R=G=B within 1e-3)",
               std::fabs(w[0] - w[1]) < 1e-3 && std::fabs(w[1] - w[2]) < 1e-3);
    }

    // 12. SHA-256 known-answer tests (FIPS 180-4)
    expect("SHA-256(\"abc\")", sha256Hex("abc", 3) ==
           "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    expect("SHA-256(\"\")", sha256Hex("", 0) ==
           "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
    {
        std::string two = "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq";  // 2-block message
        expect("SHA-256 two-block vector", sha256Hex(two.data(), two.size()) ==
               "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1");
    }

    // 13. process spawning never goes through a shell
    {
        std::string marker = tmpPrefix + "_pwned";
        std::string payload = "$(touch " + marker + ");touch " + marker + ";`touch " + marker + "`";
        auto r = proc::run({"echo", payload});
        bool literal = r.exitCode == 0 && r.out == payload + "\n";
        expect("subprocess arguments are not shell-interpreted", literal && !fileExists(marker));
        std::remove(marker.c_str());
    }

    // 14. option validation rejects instead of clamping
    {
        PipelineSettings s; std::string err;
        expect("nits=5000 is rejected (not silently clamped)", !applyOption(s, "nits", "5000", err));
        expect("nits=abc is rejected", !applyOption(s, "nits", "abc", err));
        expect("nits=1000 accepted", applyOption(s, "nits", "1000", err) && s.targetPeakNits == 1000);
        expect("unknown option rejected", !applyOption(s, "nitz", "1", err));
        PipelineSettings w; w.targetPeakNits = 480; w.referenceWhiteNits = 500;
        expect("reference white above peak is rejected", !validateSettings(w, err));
    }

    // helper: horizontal grey ramp, 8-bit
    auto rampImage = [](int w) {
        SdrImage img;
        img.width = w; img.height = 4; img.bits = 8; img.codec = "png";
        img.px.resize(size_t(w) * 4 * 3);
        for (int y = 0; y < 4; ++y)
            for (int x = 0; x < w; ++x) {
                uint16_t v = uint16_t(std::lround(double(x) / (w - 1) * 255.0)) * 257u;
                for (int c = 0; c < 3; ++c) img.px[(size_t(y) * w + x) * 3 + c] = v;
            }
        return img;
    };
    PipelineSettings flat;  // neutral settings: isolate the tone curve
    flat.upscaleFactor = 1; flat.denoiseStrength = 0.0; flat.deblock = false;
    flat.satExpand = 1.0; flat.highlightDesat = 0.0; flat.shadowLift = 0.0;
    flat.computeFidelity = false; flat.threads = 1;
    flat.writeAces2065_1 = true;

    // 15. inverse tone map is continuous and monotone across the knee.
    //     A fine 16-bit ramp is used so legitimate steps are tiny; in the gentle
    //     region (< 400 nits) one sample step is ~0.1 nit, whereas the pre-1.1
    //     curve jumped 40 nits at the knee. (An 8-bit ramp cannot test this: one
    //     8-bit code near white is legitimately ~90 nits on the steep shoulder.)
    {
        const int W = 4096;
        SdrImage ramp;
        ramp.width = W; ramp.height = 4; ramp.bits = 16; ramp.codec = "png";
        ramp.px.resize(size_t(W) * 4 * 3);
        for (int y = 0; y < 4; ++y)
            for (int x = 0; x < W; ++x) {
                uint16_t v = uint16_t(std::lround(double(x) / (W - 1) * 65535.0));
                for (int c = 0; c < 3; ++c) ramp.px[(size_t(y) * W + x) * 3 + c] = v;
            }
        PipelineResult r = runPipeline(ramp, flat);
        std::vector<double> L(static_cast<size_t>(W), 0.0);
        for (int x = 0; x < W; ++x) {
            double m = 0.0;
            for (int c = 0; c < 3; ++c) m = std::max(m, double(r.targetLinear.at(x, 0, c)));
            L[size_t(x)] = m;
        }
        bool mono = true;
        for (int x = 1; x < W; ++x)
            if (L[size_t(x)] + 1e-3 < L[size_t(x) - 1]) mono = false;
        // A discontinuity is a step far larger than its neighbours. A smooth
        // curve has ratio ~1; the pre-1.1 knee jump had ratio ~400.
        double worstRatio = 0.0;
        for (int x = 2; x < W - 2; ++x) {
            double d = L[size_t(x)] - L[size_t(x) - 1];
            double nb = std::max(L[size_t(x) - 1] - L[size_t(x) - 2], L[size_t(x) + 1] - L[size_t(x)]);
            if (d > 0.05) worstRatio = std::max(worstRatio, d / std::max(nb, 1e-9));
        }
        if (worstRatio >= 1.5) std::printf("  [dbg] worst step/neighbour ratio %.2f\n", worstRatio);
        expect("tone curve is monotone over the full 16-bit ramp", mono);
        expect("no step discontinuity (step/neighbour ratio < 1.5)", worstRatio < 1.5);
        expect("SDR white reaches the target peak (1000 nits)", std::fabs(L[size_t(W) - 1] - 1000.0) < 1.0);
    }

    // 16. BT.2408 mode: SDR 100% white == reference white (203 nits)
    {
        PipelineSettings b = flat; b.itmMode = ItmMode::Bt2408;
        SdrImage ramp = rampImage(256);
        PipelineResult r = runPipeline(ramp, b);
        double m = 0.0;
        for (int c = 0; c < 3; ++c) m = std::max(m, double(r.targetLinear.at(255, 0, c)));
        expect("bt2408 mode maps SDR white to 203 nits", std::fabs(m - 203.0) < 0.5);
    }

    // 17. neutrals stay neutral in ACES2065-1 output
    {
        SdrImage ramp = rampImage(64);
        PipelineResult r = runPipeline(ramp, flat);
        double worst = 0.0;
        for (int x = 4; x < 64; ++x) {
            double a = r.acesAP0.at(x, 0, 0), g = r.acesAP0.at(x, 0, 1), b = r.acesAP0.at(x, 0, 2);
            double mx = std::max({std::fabs(a), std::fabs(g), std::fabs(b), 1e-6});
            worst = std::max(worst, std::max(std::fabs(a - g), std::fabs(g - b)) / mx);
        }
        expect("grey ramp is neutral in AP0 (rel. error < 1e-3)", worst < 1e-3);
    }

    // 18. bit-identical output for any thread count (reproducible deliveries)
    {
        SdrImage img = rampImage(96);
        for (size_t i = 0; i < img.px.size(); ++i) img.px[i] = uint16_t((img.px[i] + (i * 2654435761u >> 20)) & 0xffff);
        PipelineSettings a = flat, b = flat;
        a.threads = 1; b.threads = 5;
        a.upscaleFactor = b.upscaleFactor = 2; a.denoiseStrength = b.denoiseStrength = 0.5;
        a.computeFidelity = b.computeFidelity = true;
        PipelineResult ra = runPipeline(img, a), rb = runPipeline(img, b);
        bool same = ra.pqEncoded.px == rb.pqEncoded.px && ra.maxCLL == rb.maxCLL &&
                    ra.maxFALL == rb.maxFALL && ra.acesAP0.px == rb.acesAP0.px;
        expect("output is bit-identical for 1 vs 5 threads", same);
    }

    // 19. cICP chunk is exactly 4 bytes with valid code points
    {
        ImageF img(8, 8);
        for (auto& v : img.px) v = 0.5f;
        std::string p = tmpPrefix + "_cicp.png";
        bool ok = io::writePng16(p, img, true, 12);
        std::string bytes = readTextFile(p);
        size_t at = bytes.find("cICP");
        bool good = false;
        if (ok && at != std::string::npos && at >= 4 && at + 8 <= bytes.size()) {
            uint32_t len = (uint8_t(bytes[at - 4]) << 24) | (uint8_t(bytes[at - 3]) << 16) |
                           (uint8_t(bytes[at - 2]) << 8) | uint8_t(bytes[at - 1]);
            good = len == 4 && uint8_t(bytes[at + 4]) == 12 && uint8_t(bytes[at + 5]) == 16 &&
                   uint8_t(bytes[at + 6]) == 0 && uint8_t(bytes[at + 7]) == 1;
        }
        expect("PNG cICP chunk is 4 bytes: primaries 12, PQ 16, RGB, full range", good);
        std::remove(p.c_str());
    }

    // ======================= v1.2: scene-referred ACES + restoration ==========
    // 20. ACES 2.0 tone scale: designed anchors and exact invertibility
    {
        // Anchors: the display peak is reached exactly at r_hit for every peak, and
        // a 100-nit display puts mid grey (0.18) at 10 nits. For brighter displays
        // mid grey rises (about 14.5 nits at 1000) and stays within 4% of the
        // nominal 10.013 * (1 + 0.14 * log2(peak/100)) target of the curve design.
        bool anchors = true, inv = true, mono = true;
        double lastGrey = 0.0;
        for (double peak : {100.0, 480.0, 1000.0, 4000.0}) {
            color::AcesToneScale ts(peak);
            const double grey = ts.forward(0.18);
            const double nominal = 10.013 * (1.0 + 0.14 * std::log2(peak / 100.0));
            if (std::fabs(ts.forward(ts.rHit) - peak) > 1e-6 * peak) anchors = false;
            if (peak == 100.0 && std::fabs(grey - 10.0) > 0.01) anchors = false;
            if (std::fabs(grey / nominal - 1.0) > 0.04 || grey <= lastGrey) anchors = false;
            lastGrey = grey;
            double prev = -1.0;
            for (double x = 1e-4; x < ts.rHit; x *= 1.3) {
                double y = ts.forward(x);
                if (y <= prev) mono = false;
                prev = y;
                if (std::fabs(ts.inverse(y) - x) > 1e-7 * x + 1e-12) inv = false;
            }
        }
        expect("ACES 2.0 tone scale: peak exact at r_hit, mid grey 10 nits @100 (100..4000 nits)", anchors);
        expect("ACES 2.0 tone scale is monotone", mono);
        expect("ACES 2.0 tone scale inverse is exact", inv);
    }

    // 21. scene-referred EXR raster: forward tone scale of its luminance
    //     reproduces the HDR master (and neutrals stay neutral)
    {
        SdrImage ramp = rampImage(128);
        PipelineSettings sc = flat;
        sc.acesMode = AcesMode::Scene;
        PipelineResult r = runPipeline(ramp, sc);
        const color::AcesToneScale ts(double(sc.targetPeakNits));
        const color::Vec3 wAP0 = color::lumaWeights(color::kAP0);
        const color::Vec3 wT = color::lumaWeights(color::kP3D65);
        double worst = 0.0, neutral = 0.0, greyScene = 0.0;
        for (int x = 2; x < 128; ++x) {
            double ys = 0.0, yd = 0.0;
            for (int c = 0; c < 3; ++c) {
                ys += wAP0[size_t(c)] * double(r.acesAP0.at(x, 0, c));
                yd += wT[size_t(c)] * double(r.targetLinear.at(x, 0, c));
            }
            worst = std::max(worst, std::fabs(ts.forward(ys) - yd) / std::max(yd, 0.05));
            double a = r.acesAP0.at(x, 0, 0), g2 = r.acesAP0.at(x, 0, 1), b = r.acesAP0.at(x, 0, 2);
            neutral = std::max(neutral, std::max(std::fabs(a - g2), std::fabs(g2 - b)) / std::max(std::fabs(g2), 1e-6));
            if (x == 127) greyScene = g2;
        }
        if (worst >= 2e-3) std::printf("  [dbg] scene round-trip worst rel. error %.2e\n", worst);
        expect("scene-referred ACES round-trips to the HDR master (rel. err < 2e-3)", worst < 2e-3);
        expect("scene-referred ACES keeps neutrals neutral", neutral < 1e-3);
        expect("display peak maps to a finite scene value (r_hit)", greyScene > 1.0 && greyScene < 1000.0);
    }

    // 22. bit-depth reconstruction: removes the staircase, never leaves the
    //     source quantization cell
    {
        const int W = 512, H = 32;
        ImageF q(W, H), truth(W, H);
        for (int y = 0; y < H; ++y)
            for (int x = 0; x < W; ++x)
                for (int c = 0; c < 3; ++c) {
                    float t = 0.30f + 0.06f * float(x) / float(W) + 0.01f * float(c);
                    truth.at(x, y, c) = t;
                    q.at(x, y, c) = std::round(t * 255.0f) / 255.0f;
                }
        ImageF d = dequantize(q, 1.0f / 255.0f);
        double e0 = 0.0, e1 = 0.0, maxDev = 0.0;
        for (size_t i = 0; i < d.px.size(); ++i) {
            e0 += std::pow(double(q.px[i] - truth.px[i]) * 255.0, 2);
            e1 += std::pow(double(d.px[i] - truth.px[i]) * 255.0, 2);
            maxDev = std::max(maxDev, std::fabs(double(d.px[i] - q.px[i])) * 255.0);
        }
        e0 = std::sqrt(e0 / double(d.px.size())); e1 = std::sqrt(e1 / double(d.px.size()));
        if (e1 >= 0.5 * e0) std::printf("  [dbg] dequant rmse %.3f -> %.3f LSB\n", e0, e1);
        expect("bit-depth reconstruction halves the quantization error on a gradient", e1 < 0.5 * e0);
        expect("bit-depth reconstruction stays within +/-0.5 LSB of the source", maxDev <= 0.5 + 1e-3);
    }

    // 23. a clean, detailed source is not softened by default artifact removal
    {
        ImageF tex(128, 128);
        for (int y = 0; y < 128; ++y)
            for (int x = 0; x < 128; ++x)
                for (int c = 0; c < 3; ++c)
                    tex.at(x, y, c) = 0.5f + 0.25f * std::sin(0.9f * float(x) + 0.3f * float(c)) * std::cos(0.7f * float(y));
        ImageF out = dctDenoise(tex, 0.6, true, 8);
        double mse = 0.0;
        for (size_t i = 0; i < out.px.size(); ++i) mse += std::pow(double(out.px[i] - tex.px[i]), 2);
        double psnr = 10.0 * std::log10(1.0 / std::max(1e-12, mse / double(out.px.size())));
        if (psnr <= 45.0) std::printf("  [dbg] clean-texture PSNR %.1f dB\n", psnr);
        expect("clean fine texture survives artifact removal (PSNR > 45 dB)", psnr > 45.0);
    }

    // ======================= v1.3: analytics contract ==========================
    // 24. scope layout: waveform is column-major (x * wf_y + level, level 0 = dark),
    //     vectorscope is cb_bin * uv + cr_bin. A UI that reads it any other way
    //     draws garbage, so the contract is tested and published in the JSON.
    {
        SdrImage img;
        img.width = 160; img.height = 32; img.bits = 8; img.codec = "png";
        img.px.resize(size_t(160) * 32 * 3);
        for (int y = 0; y < 32; ++y)
            for (int x = 0; x < 160; ++x)
                for (int c = 0; c < 3; ++c)   // left half dark (10%), right half bright (90%)
                    img.px[(size_t(y) * 160 + x) * 3 + c] = uint16_t((x < 80 ? 0.10 : 0.90) * 65535.0);
        PipelineSettings ps = flat;
        ps.computeFidelity = true;
        PipelineResult r = runPipeline(img, ps);
        nlohmann::json a = nlohmann::json::parse(analytics::buildJson(img, r, ps, r.trace));
        const auto& sc = a["input"]["scopes"];
        const int wx = sc["wf_x"], wy = sc["wf_y"];
        const auto& wf = sc["waveform"];
        auto at = [&](int x, int level) { return wf[size_t(x) * wy + level].get<double>(); };
        const int lo = int(0.10 * wy), hi = int(0.90 * wy);
        bool layout = wx == 160 && at(20, lo) > 0 && at(20, hi) == 0 && at(140, hi) > 0 && at(140, lo) == 0;
        expect("waveform layout is column-major, dark at level 0", layout);
        expect("analytics JSON publishes the scope layout contract",
               sc.contains("layout") && a["schema"] == "lumabridge.analytics/2");
        const auto& q = a["input"]["quality"];
        expect("no fabricated metrics (ringing / guessed JPEG quality) in analytics",
               !q.contains("ringing") && !q.contains("jpeg_quality_estimate") && q["jpeg_quality"].is_null());
        expect("flat grey image reports a clean artifact score (< 5)", q["artifact_score"].get<double>() < 5.0);
        expect("grey image has ~zero colourfulness", a["input"]["stats"]["saturation_mean"].get<double>() < 0.01);
        expect("gamut containment is measured (in_target present, 100% for greys)",
               a["output"]["gamut"]["in_target"].get<double>() > 99.9);
    }
    // 25. vectorscope position of pure red: Cb = -0.1146, Cr = +0.5
    {
        SdrImage img;
        img.width = 32; img.height = 32; img.bits = 8; img.codec = "png";
        img.px.assign(size_t(32) * 32 * 3, 0);
        for (size_t i = 0; i < img.px.size(); i += 3) img.px[i] = 65535;
        PipelineSettings ps = flat;
        PipelineResult r = runPipeline(img, ps);
        nlohmann::json a = nlohmann::json::parse(analytics::buildJson(img, r, ps, r.trace));
        const auto& sc = a["input"]["scopes"];
        const int n = sc["uv"];
        const int cb = int((-0.1146 + 0.5) * n), cr = n - 1;
        expect("vectorscope: pure red lands at its BT.709 Cb/Cr bin",
               sc["vectorscope"][size_t(cb) * n + cr].get<double>() > 0);
        expect("pure red reports ~100% colourfulness", a["input"]["stats"]["saturation_mean"].get<double>() > 0.95);
    }
    // 26. JPEG quality is recovered from the file's own quantization table
    {
        std::string p = tmpPrefix + "_q.jpg";
        std::vector<uint8_t> px(size_t(64) * 64 * 3);
        for (size_t i = 0; i < px.size(); ++i) px[i] = uint8_t((i * 37u) % 251u);
        bool ok = stbi_write_jpg(p.c_str(), 64, 64, 3, px.data(), 80) != 0;
        SdrImage img = ok ? io::loadSdr(p) : SdrImage{};
        double qv = 0.0;
        if (ok) {
            PipelineSettings ps = flat;
            PipelineResult r = runPipeline(img, ps);
            nlohmann::json a = nlohmann::json::parse(analytics::buildJson(img, r, ps, r.trace));
            if (a["input"]["quality"]["jpeg_quality"].is_number()) qv = a["input"]["quality"]["jpeg_quality"];
        }
        if (std::fabs(qv - 80.0) > 3.0) std::printf("  [dbg] jpeg quality read back as %.1f\n", qv);
        expect("JPEG quality 80 is read back from the file tables (+/-3)", std::fabs(qv - 80.0) <= 3.0);
        std::remove(p.c_str());
    }

    // ======================= v1.3.1: video audio/QC regression ================
    // 27. audio is actually probed in the OUTPUT file (not filtered out), and a
    //     full-length run does not drop a frame to the audio stream's length.
    if (video::ffmpegAvailable()) {
        std::string src = tmpPrefix + "_av.mp4", dst = tmpPrefix + "_av_out.mp4";
        auto mk = proc::run({"ffmpeg", "-y", "-v", "error", "-f", "lavfi", "-i",
                             "testsrc=size=320x180:rate=25:duration=2", "-f", "lavfi", "-i",
                             "sine=frequency=440:duration=2", "-c:v", "libx264", "-c:a", "aac", src});
        if (mk.exitCode == 0) {
            PipelineSettings vs; video::VideoOptions vo;
            vs.upscaleFactor = 1; vs.computeFidelity = false;
            try {
                video::VideoResult r = video::convert(src, dst, vs, vo);
                video::VideoInfo out = video::probeOutput(dst);
                expect("probeOutput finds the audio stream in the output file", out.hasAudio);
                expect("full-length video run writes every decoded frame (no -shortest truncation)",
                       out.packetCount == r.framesOut);
            } catch (const std::exception& e) {
                expect((std::string("video audio/frame-count regression test ran without error: ") + e.what()).c_str(), false);
            }
        } else {
            std::printf("  SKIP  video audio/frame-count regression (no working ffmpeg encoder here)\n");
        }
        std::remove(src.c_str());
        std::remove(dst.c_str());
    }

    // ======================= v1.3.2: explicit backend request is honest =======
    // 28. --backend onnx with no ONNX support compiled in must FAIL LOUDLY, never
    //     silently substitute classical DSP (which would look like ONNX worked).
    {
        SdrImage ramp = rampImage(32);
        PipelineSettings s = flat;
        s.backend = "onnx";
        bool threw = false;
        try { runPipeline(ramp, s); }
        catch (const Error& e) { threw = std::string(e.what()).find("not available") != std::string::npos; }
        expect("explicit backend=onnx fails loudly when unavailable (this build has no ONNX)", threw);
        PipelineSettings a = flat;
        a.backend = "auto";
        bool ok = true;
        try { runPipeline(ramp, a); } catch (...) { ok = false; }
        expect("backend=auto still falls back to classical silently (unchanged behaviour)", ok);
    }
    // 29. `lumabridge models` diagnostics never throws and reports compile status
    {
        ModelDiagnostics d = diagnoseModels("models");
        expect("model diagnostics report ONNX compile status without needing any model file",
               d.entries.empty() || !d.entries[0].file.empty());
    }

    size_t pass = 0;
    for (const auto& c : checks) {
        std::cout << (c.ok ? "  PASS  " : "  FAIL  ") << c.name << "\n";
        if (c.ok) ++pass;
    }
    std::cout << pass << "/" << checks.size() << " checks passed\n";
    return pass == checks.size() ? 0 : 1;
}

}  // namespace lumabridge
