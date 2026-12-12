// SPDX-License-Identifier: MIT
#include "jobs.hpp"

#include "analytics.hpp"
#include "io.hpp"
#include "settings.hpp"
#include "util.hpp"

#include <nlohmann/json.hpp>

#include <chrono>
#include <filesystem>
#include <fstream>

namespace fs = std::filesystem;

namespace lumabridge {
namespace jobs {

bool isImageExt(const std::string& e) {
    // stb_image decodes these; tif/webp/exr are NOT supported by the bundled
    // decoder, so they are rejected up front instead of failing mid-job.
    return e == "png" || e == "jpg" || e == "jpeg" || e == "bmp" || e == "tga";
}
bool isVideoExt(const std::string& e) {
    return e == "mp4" || e == "mov" || e == "mkv" || e == "webm" || e == "avi" || e == "m4v" ||
           e == "mpg" || e == "mpeg" || e == "mxf" || e == "ts" || e == "m2ts";
}
std::string lowerExt(const std::string& path) {
    auto dot = path.rfind('.');
    auto slash = path.find_last_of("/\\");
    if (dot == std::string::npos || (slash != std::string::npos && dot < slash)) return "";
    std::string e = path.substr(dot + 1);
    for (auto& c : e) c = char(std::tolower((unsigned char)c));
    return e;
}

Naming Naming::forStem(const std::string& stem, const std::string& videoExt) {
    Naming n;
    n.png = stem + "_pq.png";
    n.exr = stem + "_aces2065-1.exr";
    n.acescct = stem + "_acescct.exr";
    n.pfm = stem + "_linear.pfm";
    n.analytics = stem + "_analytics.json";
    n.manifest = stem + ".manifest.json";
    n.video = stem + "_hdr." + videoExt;
    return n;
}
Naming Naming::fixedServerNames(const std::string& videoExt) {
    Naming n;
    n.png = "result.png";
    n.exr = "result.exr";
    n.acescct = "result_acescct.exr";
    n.pfm = "result_linear.pfm";
    n.analytics = "analytics.json";
    n.manifest = "manifest.json";
    n.video = "result." + videoExt;
    return n;
}

namespace {
std::string join(const std::string& dir, const std::string& name) { return dir + "/" + name; }

double secondsSince(std::chrono::steady_clock::time_point t0) {
    return std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
}
}  // namespace

Outcome runStill(const Spec& spec) {
    const auto t0 = std::chrono::steady_clock::now();
    Outcome out;
    out.kind = "image";
    try {
        std::string verr;
        if (!validateSettings(spec.settings, verr)) throw Error(verr);
        std::error_code ec;
        fs::create_directories(spec.outDir, ec);
        if (ec) throw Error("cannot create output directory '" + spec.outDir + "': " + ec.message());
        if (freeDiskBytes(spec.outDir) != 0 && freeDiskBytes(spec.outDir) < (256ull << 20))
            throw Error("less than 256 MiB free in '" + spec.outDir + "'");

        const PipelineSettings& s = spec.settings;
        if (spec.onProgress) spec.onProgress("load", 0.01f);
        SdrImage src = io::loadSdr(spec.input);
        if (spec.onSourceLoaded) spec.onSourceLoaded(src);

        PipelineResult r = runPipeline(
            src, s,
            [&](const PipelineProgress& p) {
                if (spec.onProgress) spec.onProgress(p.stage, 0.02f + 0.90f * p.fraction);
            },
            spec.cancel);

        if (spec.onProgress) spec.onProgress("write", 0.93f);
        const int primCode = s.gamut == Gamut::BT2020 ? 9 : 12;
        auto need = [&](bool ok, const std::string& what) {
            if (!ok) throw Error("failed to write " + what);
        };
        if (s.writePqPng) {
            std::string p = join(spec.outDir, spec.names.png);
            need(io::writePng16(p, r.pqEncoded, true, primCode), p);
            out.outputs.push_back(p);
        }
        if (s.writeAces2065_1) {
            std::string p = join(spec.outDir, spec.names.exr);
            need(io::writeExrHalf(p, r.acesAP0, "ACES2065-1",
                                  {{"LumaBridge_target_gamut", s.gamutName()},
                                   {"LumaBridge_peak_nits", std::to_string(s.targetPeakNits)},
                                   {"LumaBridge_reference_white", std::to_string(s.referenceWhiteNits)},
                                   {"LumaBridge_aces_encoding",
                                    s.acesMode == AcesMode::Scene
                                        ? "scene-referred: inverse ACES 2.0 tone scale, display peak " +
                                              std::to_string(s.targetPeakNits) + " nits; 0.18 = mid grey"
                                        : "display-referred linear, reference white = 1.0"},
                                   {"LumaBridge_adaptation", "Bradford D65->ACES white"}}), p);
            out.outputs.push_back(p);
        }
        if (s.writeAcescct) {
            std::string p = join(spec.outDir, spec.names.acescct);
            need(io::writeExrHalf(p, r.acescctAP1, "ACESAP1", {{"LumaBridge_transfer", "ACEScct"}}), p);
            out.outputs.push_back(p);
        }
        if (s.writePfm) {
            std::string p = join(spec.outDir, spec.names.pfm);
            need(io::writePfm(p, r.targetLinear), p);
            out.outputs.push_back(p);
        }
        if (spec.onProgress) spec.onProgress("analytics", 0.97f);
        std::string analyticsPath = join(spec.outDir, spec.names.analytics);
        need(writeTextFileAtomic(analyticsPath, analytics::buildJson(src, r, s, r.trace)), analyticsPath);
        out.outputs.push_back(analyticsPath);

        manifest::ManifestData d;
        d.kind = "image";
        d.jobId = spec.jobId;
        d.profile = spec.profile;
        d.inputPath = spec.input;
        d.settings = s;
        d.videoOptions = spec.video;
        d.manifestPath = join(spec.outDir, spec.names.manifest);
        d.inW = src.width; d.inH = src.height; d.outW = r.outputWidth; d.outH = r.outputHeight;
        d.maxCLL = r.maxCLL; d.maxFALL = r.maxFALL; d.pctAtPeak = r.pctAtPeak;
        d.deltaEMean = r.fidelity.deltaEMean; d.nonFiniteSamples = r.nonFiniteSamples;
        d.backend = r.backendUsed;
        d.seconds = secondsSince(t0);
        for (const auto& p : out.outputs) {
            std::string role = p == analyticsPath ? "analytics"
                             : fs::path(p).extension() == ".png" ? "pq-preview"
                             : fs::path(p).extension() == ".pfm" ? "linear-debug"
                             : p.find("cct") != std::string::npos ? "aces-cct-grading"
                                                                  : "aces2065-1-master";
            d.outputs.emplace_back(p, role);
        }
        manifest::Qc qc = manifest::runStillQc(src, r, s, out.outputs);
        need(manifest::write(d, qc), d.manifestPath);

        out.manifestPath = d.manifestPath;
        out.qcStatus = qc.overall();
        out.maxCLL = r.maxCLL; out.maxFALL = r.maxFALL;
        out.outW = r.outputWidth; out.outH = r.outputHeight;
        out.inW = src.width; out.inH = src.height; out.inBits = src.bits;
        out.deltaEMean = r.fidelity.deltaEMean; out.backend = r.backendUsed;
        out.ok = true;
    } catch (const Cancelled&) {
        out.cancelled = true;
        out.error = "cancelled";
    } catch (const std::exception& e) {
        out.error = e.what();
    }
    out.seconds = secondsSince(t0);
    return out;
}

Outcome runVideo(const Spec& spec) {
    const auto t0 = std::chrono::steady_clock::now();
    Outcome out;
    out.kind = "video";
    try {
        std::string verr;
        if (!validateSettings(spec.settings, verr)) throw Error(verr);
        std::error_code ec;
        fs::create_directories(spec.outDir, ec);
        if (ec) throw Error("cannot create output directory '" + spec.outDir + "': " + ec.message());

        const std::string videoPath = join(spec.outDir, spec.names.video);
        video::VideoResult vr = video::convert(
            spec.input, videoPath, spec.settings, spec.video,
            [&](long long done, long long total) {
                if (spec.onProgress && total > 0)
                    spec.onProgress("frame " + std::to_string(done) + "/" + std::to_string(total),
                                    0.02f + 0.95f * float(double(done) / double(total)));
            },
            spec.cancel, spec.outDir + "/.work");
        std::error_code rec;
        fs::remove_all(spec.outDir + "/.work", rec);
        out.outputs.push_back(videoPath);

        manifest::ManifestData d;
        d.kind = "video";
        d.jobId = spec.jobId;
        d.profile = spec.profile;
        d.inputPath = spec.input;
        d.settings = spec.settings;
        d.videoOptions = spec.video;
        d.manifestPath = join(spec.outDir, spec.names.manifest);
        d.hasVideoInfo = true;
        d.inInfo = video::probe(spec.input);
        d.inW = d.inInfo.width; d.inH = d.inInfo.height;
        d.outW = vr.outWidth; d.outH = vr.outHeight;
        d.maxCLL = vr.maxCLL; d.maxFALL = vr.maxFALL; d.pctAtPeak = vr.pctAtPeakMax;
        d.nonFiniteSamples = vr.nonFiniteSamples;
        d.framesIn = vr.framesIn; d.framesOut = vr.framesOut;
        d.encoder = vr.encoder;
        d.backend = spec.settings.backend;
        try { d.outInfo = video::probeOutput(videoPath); d.hasOutInfo = true; } catch (...) {}
        d.seconds = secondsSince(t0);
        if (!vr.sampleAnalyticsJson.empty()) {
            // The scopes describe ONE representative frame; say so, and carry the
            // clip-wide light levels next to it so the two are never confused.
            try {
                nlohmann::json aj = nlohmann::json::parse(vr.sampleAnalyticsJson);
                aj["clip"] = {{"sample_frame", vr.sampleFrame}, {"frames", vr.framesOut},
                              {"fps", d.inInfo.fps}, {"duration_sec", d.inInfo.durationSec},
                              {"max_cll", vr.maxCLL}, {"max_fall", vr.maxFALL},
                              {"light_level_signal", "BT.2020 container RGB (as carried in the HDR10 metadata)"},
                              {"note", "scopes and statistics are for sample_frame only; "
                                       "max_cll/max_fall here cover every frame of the clip"}};
                // Frame light levels use the SAME signal as the clip values (the container),
                // otherwise a single frame could appear to exceed the clip maximum.
                aj["output"]["stats"]["maxcll"] = vr.sampleMaxCLL;
                aj["output"]["stats"]["maxfall"] = vr.sampleMaxFALL;
                vr.sampleAnalyticsJson = aj.dump();
            } catch (...) { /* keep the raw analytics if it cannot be parsed */ }
            std::string ap = join(spec.outDir, spec.names.analytics);
            if (writeTextFileAtomic(ap, vr.sampleAnalyticsJson)) {
                out.outputs.push_back(ap);
                out.sampleAnalytics = vr.sampleAnalyticsJson;
            }
        }
        for (const auto& p : out.outputs)
            d.outputs.emplace_back(p, p == videoPath ? "hdr-master" : "analytics");
        manifest::Qc qc = manifest::runVideoQc(d, vr);
        if (!manifest::write(d, qc)) throw Error("failed to write " + d.manifestPath);

        out.manifestPath = d.manifestPath;
        out.qcStatus = qc.overall();
        out.maxCLL = vr.maxCLL; out.maxFALL = vr.maxFALL;
        out.outW = vr.outWidth; out.outH = vr.outHeight;
        out.inW = d.inInfo.width; out.inH = d.inInfo.height; out.inBits = d.inInfo.bitDepth;
        out.backend = spec.settings.backend;
        out.fps = d.inInfo.fps; out.durationSec = d.inInfo.durationSec; out.frames = vr.framesOut;
        out.ok = true;
    } catch (const Cancelled&) {
        out.cancelled = true;
        out.error = "cancelled";
    } catch (const std::exception& e) {
        out.error = e.what();
    }
    out.seconds = secondsSince(t0);
    return out;
}

Outcome run(const Spec& spec) {
    const std::string e = lowerExt(spec.input);
    if (isVideoExt(e)) return runVideo(spec);
    if (isImageExt(e)) return runStill(spec);
    Outcome o;
    o.error = "unsupported media type '." + e + "' (images: png jpg bmp tga; video: mp4 mov mkv mxf ts ...)";
    return o;
}

}  // namespace jobs
}  // namespace lumabridge
