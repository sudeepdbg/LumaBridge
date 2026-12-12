// SPDX-License-Identifier: MIT
#include "manifest.hpp"

#include "settings.hpp"
#include "util.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <fstream>

namespace fs = std::filesystem;
using nlohmann::json;

namespace lumabridge {
namespace manifest {

std::string Qc::overall() const {
    bool warn = false;
    for (const auto& c : checks) {
        if (c.status == "fail") return "fail";
        if (c.status == "warn") warn = true;
    }
    return warn ? "warn" : "pass";
}

namespace {

// Walks the PNG chunk list up to IDAT and validates the cICP chunk, if any.
// Returns "" when fine or no cICP is present, otherwise a problem description.
std::string pngCicpProblem(const std::string& path, bool& hasCicp, int& primaries) {
    hasCicp = false;
    std::ifstream f(path, std::ios::binary);
    if (!f) return "cannot open";
    uint8_t sig[8];
    f.read(reinterpret_cast<char*>(sig), 8);
    static const uint8_t ref[8] = {0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A};
    for (int i = 0; i < 8; ++i) if (sig[i] != ref[i]) return "not a PNG";
    for (;;) {
        uint8_t hdr[8];
        f.read(reinterpret_cast<char*>(hdr), 8);
        if (f.gcount() != 8) return "";
        uint32_t len = uint32_t(hdr[0]) << 24 | uint32_t(hdr[1]) << 16 | uint32_t(hdr[2]) << 8 | hdr[3];
        std::string type(reinterpret_cast<char*>(hdr + 4), 4);
        if (type == "IDAT" || type == "IEND") return "";
        if (type == "cICP") {
            hasCicp = true;
            if (len != 4) return "cICP chunk length is " + std::to_string(len) + ", must be 4";
            uint8_t d[4];
            f.read(reinterpret_cast<char*>(d), 4);
            primaries = d[0];
            if (d[1] != 16) return "cICP transfer is " + std::to_string(d[1]) + ", expected 16 (PQ)";
            if (d[2] != 0) return "cICP matrix is " + std::to_string(d[2]) + ", expected 0 (RGB)";
            if (d[3] > 1) return "cICP range flag is " + std::to_string(d[3]) + ", expected 0 or 1";
            f.seekg(4, std::ios::cur);  // CRC
            continue;
        }
        f.seekg(std::streamoff(len) + 4, std::ios::cur);  // data + CRC
    }
}

bool rationalEqual(int an, int ad, int bn, int bd) {
    return int64_t(an) * bd == int64_t(bn) * ad;
}

}  // namespace

Qc runStillQc(const SdrImage& src, const PipelineResult& r, const PipelineSettings& s,
              const std::vector<std::string>& outputPaths) {
    Qc qc;
    qc.add("non_finite_samples", r.nonFiniteSamples == 0 ? "pass" : "fail",
           std::to_string(r.nonFiniteSamples) + " NaN/Inf samples found in the HDR raster");

    qc.add("peak_within_target", r.maxCLL <= s.targetPeakNits * 1.001 ? "pass" : "fail",
           "MaxCLL " + std::to_string(r.maxCLL) + " nits vs target " + std::to_string(s.targetPeakNits));

    uint64_t neg = 0;
    for (float v : r.targetLinear.px) if (v < -1e-3f) ++neg;
    qc.add("gamut_containment", neg == 0 ? "pass" : "fail",
           std::to_string(neg) + " samples outside the " + s.gamutName() + " gamut");

    int ew = 0, eh = 0;
    computeOutputSize(src.width, src.height, s, ew, eh);
    qc.add("output_dimensions", (r.outputWidth == ew && r.outputHeight == eh) ? "pass" : "fail",
           std::to_string(r.outputWidth) + "x" + std::to_string(r.outputHeight) + " (expected " +
           std::to_string(ew) + "x" + std::to_string(eh) + ")");

    qc.add("highlight_clipping", r.pctAtPeak <= 1.0 ? "pass" : "warn",
           std::to_string(r.pctAtPeak) + "% of pixels sit at the target peak");

    for (const auto& p : outputPaths) {
        std::string name = fs::path(p).filename().string();
        if (fileSize(p) == 0) {
            qc.add("file_written:" + name, "fail", "missing or empty");
            continue;
        }
        qc.add("file_written:" + name, "pass", std::to_string(fileSize(p)) + " bytes");
        if (fs::path(p).extension() == ".png") {
            bool has = false; int prim = 0;
            std::string prob = pngCicpProblem(p, has, prim);
            if (!prob.empty()) qc.add("png_cicp:" + name, "fail", prob);
            else if (has) qc.add("png_cicp:" + name, "pass",
                                 "valid cICP: primaries " + std::to_string(prim) + ", PQ, RGB, full range");
        }
    }
    return qc;
}

Qc runVideoQc(const ManifestData& d, const video::VideoResult& r) {
    Qc qc;
    const bool hevc = d.videoOptions.codec == "hevc";
    qc.add("non_finite_samples", r.nonFiniteSamples == 0 ? "pass" : "fail",
           std::to_string(r.nonFiniteSamples) + " NaN/Inf samples across all frames");
    qc.add("peak_within_target", r.maxCLL <= d.settings.targetPeakNits * 1.001 ? "pass" : "fail",
           "MaxCLL " + std::to_string(r.maxCLL) + " nits vs target " + std::to_string(d.settings.targetPeakNits));
    qc.add("frames_converted", r.framesIn == r.framesOut ? "pass" : "fail",
           std::to_string(r.framesIn) + " decoded, " + std::to_string(r.framesOut) + " encoded");

    if (d.videoOptions.maxFrames == 0 && d.inInfo.frameCount > 0) {
        long long diff = std::llabs(r.framesIn - d.inInfo.frameCount);
        qc.add("source_frame_count", diff <= 1 ? "pass" : "warn",
               std::to_string(r.framesIn) + " decoded vs " + std::to_string(d.inInfo.frameCount) +
               " reported by the container");
    }
    if (!d.hasOutInfo) {
        qc.add("output_readback", "fail", "could not probe the finished file");
        return qc;
    }
    const auto& o = d.outInfo;
    qc.add("output_readback", "pass", o.codec + " " + o.pixFmt + " " + std::to_string(o.width) + "x" +
                                      std::to_string(o.height));
    int ew = (r.outWidth + 1) & ~1, eh = (r.outHeight + 1) & ~1;
    qc.add("output_resolution", (o.width == ew && o.height == eh) ? "pass" : "fail",
           std::to_string(o.width) + "x" + std::to_string(o.height) + " (expected " +
           std::to_string(ew) + "x" + std::to_string(eh) + ")");
    qc.add("output_frame_rate", rationalEqual(o.fpsNum, o.fpsDen, d.inInfo.fpsNum, d.inInfo.fpsDen) ? "pass" : "fail",
           std::to_string(o.fpsNum) + "/" + std::to_string(o.fpsDen) + " vs source " +
           std::to_string(d.inInfo.fpsNum) + "/" + std::to_string(d.inInfo.fpsDen));
    if (o.packetCount >= 0)
        qc.add("output_frame_count", o.packetCount == r.framesOut ? "pass" : "fail",
               std::to_string(o.packetCount) + " packets in file vs " + std::to_string(r.framesOut) + " frames written");
    if (d.videoOptions.maxFrames == 0 && d.inInfo.durationSec > 0 && o.durationSec > 0) {
        double tol = 2.0 / std::max(1.0, d.inInfo.fps);
        qc.add("duration_match", std::fabs(o.durationSec - d.inInfo.durationSec) <= tol + 0.05 ? "pass" : "warn",
               std::to_string(o.durationSec) + " s vs source " + std::to_string(d.inInfo.durationSec) + " s");
    }
    const bool tagsOk = o.colorPrimaries == "bt2020" && o.colorTransfer == "smpte2084" &&
                        o.colorSpace == "bt2020nc" &&
                        (o.colorRange == "tv" || (!hevc && o.colorRange.empty()));  // MOV nclc has no range field
    qc.add("colour_tags", tagsOk ? "pass" : "fail",
           "primaries=" + o.colorPrimaries + " transfer=" + o.colorTransfer + " matrix=" + o.colorSpace +
           " range=" + o.colorRange + " (expected bt2020 / smpte2084 / bt2020nc / tv; MOV-wrapped ProRes/DNxHR cannot signal range)");
    if (hevc) {
        int wantCll = std::clamp(int(r.maxCLL + 0.5), 1, 65535);
        int wantFall = std::clamp(int(r.maxFALL + 0.5), 1, wantCll);
        // patching may nudge FALL by a few nits to avoid emulation-prevention bytes
        bool cllOk = o.cllMax == wantCll && o.cllAvg >= wantFall && o.cllAvg <= wantFall + 4;
        qc.add("hdr10_maxcll_maxfall", cllOk ? "pass" : "fail",
               "file reports MaxCLL " + std::to_string(o.cllMax) + " / MaxFALL " + std::to_string(o.cllAvg) +
               ", measured " + std::to_string(wantCll) + " / " + std::to_string(wantFall));
        qc.add("hdr10_mastering_display", o.hasMasteringDisplay ? "pass" : "fail",
               o.hasMasteringDisplay ? "ST 2086 present" : "ST 2086 mastering display SEI missing");
    } else {
        qc.add("hdr10_static_metadata", "skip",
               d.videoOptions.codec + " carries colour tags only; MaxCLL/MaxFALL are recorded in this manifest");
    }
    if (d.inInfo.hasAudio && d.videoOptions.copyAudio)
        qc.add("audio_preserved", o.hasAudio ? "pass" : "fail",
               o.hasAudio ? "audio stream present" : "source audio missing from the output");
    return qc;
}

std::string build(const ManifestData& d, const Qc& qc) {
    json j;
    j["schema"] = "lumabridge.manifest/1";
    j["tool"] = {{"name", "LumaBridge"}, {"version", toolVersion()}};
    j["created_utc"] = isoNow();
    j["host"] = hostName();
    if (!d.jobId.empty()) j["job_id"] = d.jobId;
    j["profile"] = d.profile;
    j["kind"] = d.kind;
    j["deterministic"] = true;  // same input + settings => identical pixels, any thread count

    json in;
    in["file"] = fs::path(d.inputPath).filename().string();
    in["size_bytes"] = fileSize(d.inputPath);
    in["sha256"] = sha256File(d.inputPath);
    in["width"] = d.inW;
    in["height"] = d.inH;
    if (d.hasVideoInfo) {
        const auto& v = d.inInfo;
        in["video"] = {{"codec", v.codec}, {"pix_fmt", v.pixFmt}, {"bit_depth", v.bitDepth},
                       {"fps", std::to_string(v.fpsNum) + "/" + std::to_string(v.fpsDen)},
                       {"duration_sec", v.durationSec}, {"frames", v.frameCount},
                       {"color_space", v.colorSpace}, {"color_primaries", v.colorPrimaries},
                       {"color_transfer", v.colorTransfer}, {"color_range", v.colorRange},
                       {"field_order", v.fieldOrder}, {"timecode", v.timecode}, {"has_audio", v.hasAudio}};
    }
    j["input"] = in;
    j["settings"] = json::parse(settingsToJsonString(d.settings, d.videoOptions));

    const bool bt2020Container = d.kind == "video" || d.settings.gamut == Gamut::BT2020;
    json color;
    color["target_gamut"] = d.settings.gamutName();
    color["transfer"] = "SMPTE ST 2084 (PQ)";
    color["peak_nits"] = d.settings.targetPeakNits;
    color["reference_white_nits"] = d.settings.referenceWhiteNits;
    color["itm_mode"] = d.settings.itmName();
    if (d.kind == "video") {
        color["container_primaries"] = "BT.2020";
        color["matrix"] = "BT.2020 non-constant";
        color["range"] = "limited";
        color["mastering_display_primaries"] = d.settings.gamutName();
    } else {
        color["container_primaries"] = bt2020Container ? "BT.2020" : "P3-D65";
        color["matrix"] = "RGB (identity)";
        color["range"] = "full";
    }
    if (d.kind == "image" && (d.settings.writeAces2065_1 || d.settings.writeAcescct))
        color["aces_exr_encoding"] = d.settings.acesMode == AcesMode::Scene
            ? "scene-referred (inverse ACES 2.0 tone scale at the target peak, luminance-only, Bradford D65->ACES white)"
            : "display-referred linear / reference white (legacy)";
    color["max_cll_nits"] = d.maxCLL;
    color["max_fall_nits"] = d.maxFALL;
    color["light_level_definition"] = "CTA-861.3 (max of R,G,B per pixel)";
    j["colour"] = color;

    json outs = json::array();
    fs::path base = fs::path(d.manifestPath).parent_path();
    for (const auto& o : d.outputs) {
        json e;
        std::error_code ec;
        fs::path rel = fs::relative(o.first, base, ec);
        e["file"] = ec ? fs::path(o.first).filename().string() : rel.generic_string();
        e["role"] = o.second;
        e["size_bytes"] = fileSize(o.first);
        e["sha256"] = sha256File(o.first);
        outs.push_back(e);
    }
    j["outputs"] = outs;

    json st = {{"input_width", d.inW}, {"input_height", d.inH}, {"output_width", d.outW},
               {"output_height", d.outH}, {"pct_pixels_at_peak", d.pctAtPeak},
               {"non_finite_samples", d.nonFiniteSamples}, {"backend", d.backend},
               {"processing_seconds", d.seconds}};
    if (d.kind == "image") st["fidelity_deltaE00_mean"] = d.deltaEMean;
    if (d.kind == "video") {
        st["frames_in"] = d.framesIn;
        st["frames_out"] = d.framesOut;
        st["encoder"] = d.encoder;
    }
    j["stats"] = st;

    json q;
    q["status"] = qc.overall();
    q["checks"] = json::array();
    for (const auto& c : qc.checks)
        q["checks"].push_back({{"id", c.id}, {"status", c.status}, {"detail", c.detail}});
    j["qc"] = q;
    return j.dump(2);
}

bool write(const ManifestData& d, const Qc& qc) {
    return writeTextFileAtomic(d.manifestPath, build(d, qc));
}

VerifyReport verify(const std::string& manifestPath, const std::string& baseDirIn) {
    VerifyReport rep;
    json j;
    try {
        j = json::parse(readTextFile(manifestPath));
    } catch (const std::exception& e) {
        rep.ok = false;
        rep.lines.push_back(std::string("manifest unreadable: ") + e.what());
        return rep;
    }
    if (j.value("schema", "").rfind("lumabridge.manifest/", 0) != 0) {
        rep.ok = false;
        rep.lines.push_back("not a LumaBridge manifest");
        return rep;
    }
    fs::path base = baseDirIn.empty() ? fs::path(manifestPath).parent_path() : fs::path(baseDirIn);
    for (const auto& o : j.value("outputs", json::array())) {
        std::string rel = o.value("file", "");
        fs::path p = base / rel;
        if (!fileExists(p.string())) {
            rep.ok = false;
            rep.lines.push_back("MISSING   " + rel);
            continue;
        }
        uint64_t sz = fileSize(p.string());
        if (sz != o.value("size_bytes", uint64_t(0))) {
            rep.ok = false;
            rep.lines.push_back("SIZE      " + rel + " (" + std::to_string(sz) + " bytes, manifest says " +
                                std::to_string(o.value("size_bytes", uint64_t(0))) + ")");
            continue;
        }
        std::string h = sha256File(p.string());
        if (h != o.value("sha256", "")) {
            rep.ok = false;
            rep.lines.push_back("MISMATCH  " + rel);
        } else {
            rep.lines.push_back("OK        " + rel);
        }
    }
    return rep;
}

}  // namespace manifest
}  // namespace lumabridge
