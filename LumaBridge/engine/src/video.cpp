// SPDX-License-Identifier: MIT
// LumaBridge — streaming video conversion (see video.hpp for the design).
#include "video.hpp"

#include "analytics.hpp"
#include "backend.hpp"
#include "pipeline.hpp"
#include "util.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <deque>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <thread>

#include <unistd.h>

namespace fs = std::filesystem;

namespace lumabridge {
namespace video {

namespace {

// "file:" forces ffmpeg's plain-file protocol, so a name like "concat:..." or
// "http://..." can never be interpreted as a network/pseudo protocol.
std::string fileArg(const std::string& p) { return "file:" + p; }

bool parseRational(const std::string& r, int& num, int& den) {
    auto slash = r.find('/');
    if (slash == std::string::npos) return false;
    try {
        num = std::stoi(r.substr(0, slash));
        den = std::stoi(r.substr(slash + 1));
    } catch (...) { return false; }
    return num > 0 && den > 0;
}

int bitDepthFrom(const nlohmann::json& s, const std::string& pixFmt) {
    try {
        std::string b = s.value("bits_per_raw_sample", "");
        if (!b.empty()) return std::max(8, std::stoi(b));
    } catch (...) {}
    if (pixFmt.find("12") != std::string::npos) return 12;
    if (pixFmt.find("10") != std::string::npos) return 10;
    if (pixFmt.find("16") != std::string::npos) return 16;
    return 8;
}

VideoInfo parseProbe(const std::string& jsonText, const std::string& path) {
    nlohmann::json j;
    try { j = nlohmann::json::parse(jsonText); }
    catch (const std::exception& e) { throw Error(std::string("ffprobe output unreadable: ") + e.what()); }
    VideoInfo info;
    if (j.contains("streams")) {
        for (const auto& s : j["streams"]) {
            std::string type = s.value("codec_type", "");
            if (type == "video" && info.width == 0) {
                // attached pictures (cover art) are not the program video
                if (s.contains("disposition") && s["disposition"].value("attached_pic", 0) == 1) continue;
                info.width = s.value("width", 0);
                info.height = s.value("height", 0);
                info.codec = s.value("codec_name", "");
                info.pixFmt = s.value("pix_fmt", "");
                info.bitDepth = bitDepthFrom(s, info.pixFmt);
                info.colorSpace = s.value("color_space", "");
                info.colorPrimaries = s.value("color_primaries", "");
                info.colorTransfer = s.value("color_transfer", "");
                info.colorRange = s.value("color_range", "");
                info.fieldOrder = s.value("field_order", "");
                int n = 0, d = 1;
                if (parseRational(s.value("avg_frame_rate", "0/0"), n, d) ||
                    parseRational(s.value("r_frame_rate", "0/0"), n, d)) {
                    info.fpsNum = n; info.fpsDen = d;
                    info.fps = double(n) / double(d);
                }
                std::string nb = s.value("nb_frames", "");
                if (!nb.empty() && std::isdigit((unsigned char)nb[0])) info.frameCount = std::stoll(nb);
                if (s.contains("tags") && s["tags"].contains("timecode"))
                    info.timecode = s["tags"].value("timecode", "");
                if (s.contains("side_data_list")) {
                    for (const auto& sd : s["side_data_list"]) {
                        if (sd.value("side_data_type", "") == "Content light level metadata") {
                            info.cllMax = sd.value("max_content", -1);
                            info.cllAvg = sd.value("max_average", -1);
                        } else if (sd.value("side_data_type", "") == "Mastering display metadata") {
                            info.hasMasteringDisplay = true;
                        }
                    }
                }
                std::string np = s.value("nb_read_packets", "");
                if (!np.empty() && std::isdigit((unsigned char)np[0])) info.packetCount = std::stoll(np);
            } else if (type == "audio") {
                info.hasAudio = true;
            } else if (type == "data" && info.timecode.empty() && s.contains("tags") &&
                       s["tags"].contains("timecode")) {
                info.timecode = s["tags"].value("timecode", "");
            }
        }
    }
    if (j.contains("format")) {
        const auto& f = j["format"];
        try {
            std::string dur = f.value("duration", "");
            if (!dur.empty()) info.durationSec = std::stod(dur);
        } catch (...) {}
        if (info.timecode.empty() && f.contains("tags") && f["tags"].contains("timecode"))
            info.timecode = f["tags"].value("timecode", "");
    }
    if (info.width == 0) throw Error("no video stream in '" + path + "'");
    if (info.frameCount <= 0 && info.durationSec > 0)
        info.frameCount = (long long)(info.durationSec * info.fps + 0.5);
    return info;
}

// scale-filter name for the source's YCbCr matrix. Untagged material follows
// the usual convention: HD -> BT.709, SD -> BT.601.
std::string inputMatrix(const VideoInfo& i) {
    const std::string& cs = i.colorSpace;
    if (cs == "bt709") return "bt709";
    if (cs == "bt2020nc" || cs == "bt2020c") return "bt2020";
    if (cs == "smpte170m" || cs == "bt470bg") return "smpte170m";
    if (cs == "smpte240m") return "smpte240m";
    return i.height >= 720 ? "bt709" : "smpte170m";
}

bool isYuvLike(const std::string& pf) {
    return pf.rfind("yuv", 0) == 0 || pf.rfind("yuvj", 0) == 0 || pf.rfind("nv", 0) == 0 ||
           pf.rfind("gray", 0) == 0 || pf.rfind("p0", 0) == 0 || pf.rfind("p2", 0) == 0;
}

std::string masterDisplayString(const PipelineSettings& s) {
    // SMPTE ST 2086 (chromaticity in 0.00002 units, luminance in 0.0001 cd/m2)
    std::string md = s.gamut == Gamut::BT2020
        ? "G(8500,39850)B(6550,2300)R(35400,14600)WP(15635,16450)"
        : "G(13250,34500)B(7500,3000)R(34000,16000)WP(15635,16450)";
    return md + "L(" + std::to_string(s.targetPeakNits * 10000) + ",50)";  // min 0.005 nits
}

std::string tailOf(const std::string& path, size_t n = 3000) {
    std::string t = readTextFile(path);
    if (t.size() > n) t = "..." + t.substr(t.size() - n);
    return t;
}

// Placeholder CLL/FALL signalled at encode start (the real values are only
// known once every frame has been processed) and then patched in place.
constexpr uint8_t kPlaceholder[4] = {0x0A, 0x0B, 0x0C, 0x0D};

// Rewrites every Content Light Level SEI payload (payloadType 144, size 4)
// that still carries the placeholder. Returns the number of patched sites.
int patchContentLightLevel(const std::string& path, int maxCll, int maxFall) {
    maxCll = std::clamp(maxCll, 1, 65535);
    maxFall = std::clamp(maxFall, 1, maxCll);
    uint8_t b[4] = {uint8_t(maxCll >> 8), uint8_t(maxCll & 0xff),
                    uint8_t(maxFall >> 8), uint8_t(maxFall & 0xff)};
    // HEVC emulation prevention: "00 00 0x(<=3)" would need an inserted 0x03
    // byte, which an in-place patch cannot do. Nudge MaxFALL to avoid it.
    if (b[1] == 0 && b[2] == 0 && b[3] <= 3) b[3] = 4;
    const uint8_t pat[6] = {0x90, 0x04, kPlaceholder[0], kPlaceholder[1], kPlaceholder[2], kPlaceholder[3]};

    std::fstream f(path, std::ios::in | std::ios::out | std::ios::binary);
    if (!f) return 0;
    std::vector<uint8_t> buf(size_t(4) << 20);
    uint64_t offset = 0;
    int patched = 0;
    for (;;) {
        f.clear();
        f.seekg(std::streamoff(offset));
        f.read(reinterpret_cast<char*>(buf.data()), std::streamsize(buf.size()));
        const size_t n = size_t(f.gcount());
        if (n < sizeof pat) break;
        for (size_t i = 0; i + sizeof pat <= n; ++i) {
            if (buf[i] == pat[0] && std::memcmp(buf.data() + i, pat, sizeof pat) == 0) {
                f.clear();
                f.seekp(std::streamoff(offset + i + 2));
                f.write(reinterpret_cast<const char*>(b), 4);
                f.flush();
                ++patched;
                i += sizeof pat - 1;
            }
        }
        if (n < buf.size()) break;       // reached end of file
        offset += n - (sizeof pat - 1);  // overlap so a split pattern is still found
    }
    return patched;
}

struct RawFrame {
    long long idx = 0;
    std::vector<uint8_t> bytes;
};

}  // anonymous namespace

bool ffmpegAvailable() {
    static std::once_flag flag;
    static bool ok = false;
    std::call_once(flag, [] { ok = proc::toolAvailable("ffmpeg") && proc::toolAvailable("ffprobe"); });
    return ok;
}

VideoInfo probe(const std::string& path) {
    if (!ffmpegAvailable()) throw Error("ffmpeg/ffprobe not found on PATH");
    auto r = proc::run({"ffprobe", "-v", "error", "-protocol_whitelist", "file", "-print_format", "json",
                        "-show_streams", "-show_format", "-i", fileArg(path)});
    if (r.exitCode != 0 && r.out.empty())
        throw Error("ffprobe failed for '" + path + "': " + r.err);
    return parseProbe(r.out, path);
}

VideoInfo probeOutput(const std::string& path) {
    if (!ffmpegAvailable()) throw Error("ffmpeg/ffprobe not found on PATH");
    // Full stream list (NOT filtered to v:0): parseProbe needs to see the audio
    // stream too, or hasAudio is always false and QC wrongly fails audio_preserved
    // even when the audio is actually there.
    auto r = proc::run({"ffprobe", "-v", "error", "-protocol_whitelist", "file", "-print_format", "json",
                        "-show_streams", "-show_format", "-i", fileArg(path)});
    if (r.exitCode != 0 && r.out.empty())
        throw Error("ffprobe failed for '" + path + "': " + r.err);
    VideoInfo info = parseProbe(r.out, path);
    // Packet count on the video stream only, as a separate lightweight call
    // (combining -count_packets with the unfiltered call above would count
    // every stream's packets together).
    auto rc = proc::run({"ffprobe", "-v", "error", "-protocol_whitelist", "file", "-print_format", "json",
                         "-count_packets", "-select_streams", "v:0", "-show_entries", "stream=nb_read_packets",
                         "-i", fileArg(path)});
    try {
        nlohmann::json jc = nlohmann::json::parse(rc.out);
        if (jc.contains("streams") && !jc["streams"].empty()) {
            std::string np = jc["streams"][0].value("nb_read_packets", "");
            if (!np.empty() && std::isdigit((unsigned char)np[0])) info.packetCount = std::stoll(np);
        }
    } catch (...) {}
    // HDR10 SEI is exposed as frame side data
    auto fr = proc::run({"ffprobe", "-v", "error", "-protocol_whitelist", "file", "-print_format", "json",
                         "-select_streams", "v:0", "-read_intervals", "%+#1", "-show_frames",
                         "-show_entries", "frame=side_data_list", "-i", fileArg(path)});
    try {
        nlohmann::json j = nlohmann::json::parse(fr.out);
        if (j.contains("frames") && !j["frames"].empty() && j["frames"][0].contains("side_data_list")) {
            for (const auto& sd : j["frames"][0]["side_data_list"]) {
                std::string t = sd.value("side_data_type", "");
                if (t == "Content light level metadata") {
                    info.cllMax = sd.value("max_content", -1);
                    info.cllAvg = sd.value("max_average", -1);
                } else if (t == "Mastering display metadata") {
                    info.hasMasteringDisplay = true;
                }
            }
        }
    } catch (...) {}
    return info;
}

bool applyVideoOption(VideoOptions& o, const std::string& key, const std::string& value,
                      std::string& err) {
    err.clear();
    auto toInt = [&](int lo, int hi, int& dst) {
        try {
            size_t pos = 0;
            int v = std::stoi(value, &pos);
            if (pos != value.size() || v < lo || v > hi) throw std::out_of_range("");
            dst = v;
            return true;
        } catch (...) {
            err = "'" + key + "' must be an integer in [" + std::to_string(lo) + ", " +
                  std::to_string(hi) + "], got '" + value + "'";
            return false;
        }
    };
    if (key == "codec") {
        if (value != "hevc" && value != "prores4444xq" && value != "prores422hq" &&
            value != "dnxhr-hqx") {
            err = "'codec' must be one of: hevc prores4444xq prores422hq dnxhr-hqx";
            return false;
        }
        o.codec = value;
    } else if (key == "crf") { return toInt(0, 51, o.crf); }
    else if (key == "preset") {
        static const char* ok[] = {"ultrafast", "superfast", "veryfast", "faster", "fast",
                                   "medium", "slow", "slower", "veryslow"};
        for (const char* p : ok) if (value == p) { o.preset = value; return true; }
        err = "'preset' must be an x265 preset name (ultrafast .. veryslow)";
        return false;
    }
    else if (key == "bitrate") { return toInt(0, 2000000, o.bitrateKbps); }
    else if (key == "workers") { return toInt(0, 64, o.workers); }
    else if (key == "max-frames") { return toInt(0, 100000000, o.maxFrames); }
    else if (key == "audio") {
        if (value != "copy" && value != "none") { err = "'audio' must be copy or none"; return false; }
        o.copyAudio = value == "copy";
    } else if (key == "force-source") {
        o.forceSource = value == "1" || value == "true" || value == "yes" || value == "on";
    } else {
        err = "unknown option '" + key + "'";
        return false;
    }
    return true;
}

VideoResult convert(const std::string& input, const std::string& output,
                    const PipelineSettings& settings, const VideoOptions& opt,
                    const VideoProgressFn& progress, const CancelFn& cancel,
                    const std::string& workDirIn) {
    const auto t0 = std::chrono::steady_clock::now();
    if (!ffmpegAvailable()) throw Error("ffmpeg/ffprobe not found on PATH — install ffmpeg >= 5.1");
    const VideoInfo info = probe(input);

    // ---- source guards: refuse to mis-convert rather than emit a bad master
    if (!opt.forceSource) {
        if (info.isHdr())
            throw Error("source is already HDR (" + info.colorTransfer +
                        "); SDR->HDR conversion would corrupt it. Use force-source to override.");
        const std::string& cp = info.colorPrimaries;
        if (cp == "bt2020" || cp == "smpte431" || cp == "smpte432")
            throw Error("source colour primaries are " + cp +
                        " but LumaBridge assumes BT.709 SDR input. Use force-source to override.");
    }
    if (info.width < 16 || info.height < 16) throw Error("source frame is too small");

    // ---- sizes and memory plan
    int outW = 0, outH = 0;
    computeOutputSize(info.width, info.height, settings, outW, outH);
    const bool wantHevc = opt.codec == "hevc";
    const int encW = (outW + 1) & ~1, encH = (outH + 1) & ~1;  // 4:2:0/4:2:2 need even
    const size_t srcBytes = size_t(info.width) * info.height * 6;
    const size_t outBytes = size_t(outW) * outH * 6;
    const uint64_t perFrameMem = uint64_t(outW) * outH * 48 + uint64_t(info.width) * info.height * 40;
    const int hw = std::max(1, threadCount());
    uint64_t budget = uint64_t(double(availableMemoryBytes()) * 0.6);
    int workers = opt.workers > 0 ? opt.workers
                                  : int(std::clamp<uint64_t>(budget / std::max<uint64_t>(perFrameMem, 1), 1, uint64_t(hw)));
    if (opt.workers == 0 && perFrameMem > budget)
        throw Error("a single " + std::to_string(outW) + "x" + std::to_string(outH) +
                    " frame needs ~" + std::to_string(perFrameMem >> 20) +
                    " MiB but only ~" + std::to_string(budget >> 20) +
                    " MiB is available; lower scale/long-edge or free memory");
    const int pixelThreads = std::max(1, hw / workers);

    // ---- work dir for logs
    std::string workDir = workDirIn;
    bool ownWorkDir = false;
    if (workDir.empty()) {
        workDir = (fs::temp_directory_path() / ("lumabridge_" + std::to_string(::getpid()) + "_" +
                   std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()))).string();
        ownWorkDir = true;
    }
    std::error_code ec;
    fs::create_directories(workDir, ec);
    const std::string decLog = workDir + "/decode.log", encLog = workDir + "/encode.log";

    // ---- decoder
    std::string vf;
    if (info.interlaced()) vf += "bwdif=mode=send_frame:parity=auto:deint=all,";
    if (isYuvLike(info.pixFmt)) {
        const bool full = info.colorRange == "pc" || info.pixFmt.rfind("yuvj", 0) == 0;
        vf += "scale=in_range=" + std::string(full ? "full" : "limited") +
              ":in_color_matrix=" + inputMatrix(info) +
              ":out_range=full:flags=accurate_rnd+full_chroma_int+full_chroma_inp";
    } else {
        vf += "scale=flags=accurate_rnd+full_chroma_int";
    }
    std::vector<std::string> decArgs = {"ffmpeg", "-hide_banner", "-nostdin", "-v", "error",
                                        "-protocol_whitelist", "file", "-i", fileArg(input),
                                        "-map", "0:v:0", "-an", "-sn", "-dn"};
    if (opt.maxFrames > 0) { decArgs.push_back("-frames:v"); decArgs.push_back(std::to_string(opt.maxFrames)); }
    for (const char* a : {"-vf"}) decArgs.push_back(a);
    decArgs.push_back(vf);
    for (const char* a : {"-fps_mode", "passthrough", "-pix_fmt", "rgb48le", "-f", "rawvideo", "pipe:1"})
        decArgs.push_back(a);

    // ---- encoder
    std::string ext = fs::path(output).extension().string();
    for (auto& c : ext) c = char(std::tolower((unsigned char)c));
    std::string muxer = ext == ".mov" ? "mov" : ext == ".mkv" ? "matroska" : ext == ".mxf" ? "mxf" : "mp4";
    if (!wantHevc && muxer == "mp4") muxer = "mov";  // ProRes/DNxHR belong in mov/mxf
    const std::string partial = output + ".partial";
    fs::remove(partial, ec);

    const std::string fpsArg = std::to_string(info.fpsNum) + "/" + std::to_string(info.fpsDen);
    std::vector<std::string> encArgs = {"ffmpeg", "-hide_banner", "-nostdin", "-y", "-v", "error",
        "-f", "rawvideo", "-pix_fmt", "rgb48le", "-s", std::to_string(outW) + "x" + std::to_string(outH),
        "-framerate", fpsArg, "-i", "pipe:0"};
    // second input = the source, used for audio and container metadata (timecode, tags)
    const bool audio = opt.copyAudio && info.hasAudio;
    for (const char* a : {"-protocol_whitelist", "file"}) encArgs.push_back(a);
    encArgs.push_back("-i"); encArgs.push_back(fileArg(input));
    encArgs.push_back("-map"); encArgs.push_back("0:v:0");
    encArgs.push_back("-map_metadata"); encArgs.push_back("1");
    if (audio) {
        for (const char* a : {"-map", "1:a?", "-c:a", "copy"}) encArgs.push_back(a);
        // "-shortest" only when the run is a deliberate partial decode (--max-frames):
        // otherwise it can silently drop a full video frame when the audio and video
        // stream lengths do not land on exactly the same sample, which breaks the
        // "every decoded frame is in the file" guarantee QC checks for.
        if (opt.maxFrames > 0) encArgs.push_back("-shortest");
    }
    std::string vfe = "scale=in_range=full:out_range=limited:out_color_matrix=bt2020:"
                      "flags=accurate_rnd+full_chroma_int+full_chroma_inp";
    if (encW != outW || encH != outH)
        vfe = "pad=" + std::to_string(encW) + ":" + std::to_string(encH) + ":0:0," + vfe;
    encArgs.push_back("-vf"); encArgs.push_back(vfe);

    std::string encoderDesc;
    if (wantHevc) {
        std::string x265 = "hdr10=1:hdr10-opt=1:repeat-headers=1:aud=1:colorprim=bt2020:transfer=smpte2084"
                           ":colormatrix=bt2020nc:range=limited:master-display=" + masterDisplayString(settings) +
                           ":max-cll=" + std::to_string(kPlaceholder[0] << 8 | kPlaceholder[1]) + "," +
                           std::to_string(kPlaceholder[2] << 8 | kPlaceholder[3]);
        for (const char* a : {"-c:v", "libx265", "-pix_fmt", "yuv420p10le", "-preset"}) encArgs.push_back(a);
        encArgs.push_back(opt.preset);
        if (opt.bitrateKbps > 0) { encArgs.push_back("-b:v"); encArgs.push_back(std::to_string(opt.bitrateKbps) + "k"); }
        else { encArgs.push_back("-crf"); encArgs.push_back(std::to_string(opt.crf)); }
        for (const char* a : {"-tag:v", "hvc1", "-x265-params"}) encArgs.push_back(a);
        encArgs.push_back(x265);
        encoderDesc = "HEVC Main10 HDR10 (libx265, " + (opt.bitrateKbps > 0 ? std::to_string(opt.bitrateKbps) + " kbps"
                                                                           : "crf " + std::to_string(opt.crf)) + ")";
    } else if (opt.codec == "prores4444xq") {
        for (const char* a : {"-c:v", "prores_ks", "-profile:v", "5", "-pix_fmt", "yuv444p12le", "-vendor", "apl0"})
            encArgs.push_back(a);
        encoderDesc = "ProRes 4444 XQ (12-bit)";
    } else if (opt.codec == "prores422hq") {
        for (const char* a : {"-c:v", "prores_ks", "-profile:v", "3", "-pix_fmt", "yuv422p10le", "-vendor", "apl0"})
            encArgs.push_back(a);
        encoderDesc = "ProRes 422 HQ (10-bit)";
    } else {
        for (const char* a : {"-c:v", "dnxhd", "-profile:v", "dnxhr_hqx", "-pix_fmt", "yuv422p10le"})
            encArgs.push_back(a);
        encoderDesc = "DNxHR HQX (10-bit)";
    }
    for (const char* a : {"-colorspace", "bt2020nc", "-color_primaries", "bt2020", "-color_trc", "smpte2084",
                          "-color_range", "tv"})
        encArgs.push_back(a);
    if (!info.timecode.empty()) { encArgs.push_back("-timecode"); encArgs.push_back(info.timecode); }
    if (muxer == "mp4") { encArgs.push_back("-movflags"); encArgs.push_back("+faststart"); }
    encArgs.push_back("-f"); encArgs.push_back(muxer);
    encArgs.push_back(fileArg(partial));

    proc::Child decoder, encoder;
    if (!decoder.start(decArgs, false, true, decLog)) throw Error("cannot start ffmpeg (decoder)");
    if (!encoder.start(encArgs, true, false, encLog)) {
        decoder.terminate();
        throw Error("cannot start ffmpeg (encoder)");
    }

    // ---- per-frame pipeline settings
    PipelineSettings vs = settings;
    vs.threads = pixelThreads;
    vs.writeAces2065_1 = false;
    vs.writeAcescct = false;
    vs.writePqPng = false;
    vs.writePfm = false;
    vs.computeFidelity = false;
    vs.pqInBt2020Container = true;
    std::unique_ptr<EnhanceBackend> backend = selectBackend(vs.backend, vs.modelsDir);
    if (!backend) {
        if (vs.backend == "onnx")
            throw Error("backend=onnx was requested but is not available (not built with ONNX, or no "
                        "usable model in '" + vs.modelsDir + "'). Run 'lumabridge models --dir " +
                        vs.modelsDir + "' to see why.");
        backend = makeClassicalBackend();
    }

    // ---- shared state
    std::mutex m;
    std::condition_variable cv;
    std::deque<RawFrame> inQ;
    std::map<long long, std::vector<uint8_t>> outMap;
    long long sampleIdx = info.frameCount > 0 ? info.frameCount / 2 : 0;
    if (opt.maxFrames > 0) sampleIdx = std::min<long long>(sampleIdx, opt.maxFrames / 2);
    const size_t inCap = size_t(workers) + 1;
    const long long window = 2LL * workers;
    long long nextWrite = 0, totalRead = -1;  // totalRead set when the reader finishes
    bool failed = false, cancelled = false;
    std::string failMsg;
    VideoResult res;
    res.outWidth = outW; res.outHeight = outH; res.encoder = encoderDesc;
    res.sampleFrame = sampleIdx;

    auto fail = [&](const std::string& msg, bool isCancel = false) {
        std::lock_guard<std::mutex> lk(m);
        if (!failed) { failed = true; failMsg = msg; cancelled = isCancel; }
        cv.notify_all();
    };
    auto stopRequested = [&] {
        std::lock_guard<std::mutex> lk(m);
        return failed;
    };

    // reader: decoder pipe -> inQ
    std::thread reader([&] {
        long long idx = 0;
        for (;;) {
            RawFrame f;
            f.idx = idx;
            f.bytes.resize(srcBytes);
            if (!decoder.readExact(f.bytes.data(), srcBytes)) break;  // EOF / error
            std::unique_lock<std::mutex> lk(m);
            cv.wait(lk, [&] { return inQ.size() < inCap || failed; });
            if (failed) return;
            inQ.push_back(std::move(f));
            ++idx;
            cv.notify_all();
        }
        std::lock_guard<std::mutex> lk(m);
        totalRead = idx;
        cv.notify_all();
    });

    // workers: pipeline per frame
    auto workerFn = [&] {
        for (;;) {
            RawFrame f;
            {
                std::unique_lock<std::mutex> lk(m);
                // Wake when: failure, or a frame is available AND within the
                // back-pressure window of the writer, or the reader is done and
                // the queue drained. One predicate -> never touches an empty queue.
                cv.wait(lk, [&] {
                    return failed ||
                           (!inQ.empty() && inQ.front().idx < nextWrite + window) ||
                           (inQ.empty() && totalRead >= 0);
                });
                if (failed) return;
                if (inQ.empty()) return;  // reader done and drained
                f = std::move(inQ.front());
                inQ.pop_front();
                cv.notify_all();
            }
            try {
                SdrImage img;
                img.width = info.width; img.height = info.height;
                img.bits = info.bitDepth > 8 ? 16 : 8;
                img.codec = "video-frame"; img.isVideoFrame = true;
                img.px.resize(size_t(info.width) * info.height * 3);
                const uint8_t* b = f.bytes.data();
                for (size_t i = 0; i < img.px.size(); ++i)
                    img.px[i] = uint16_t(b[2 * i] | (b[2 * i + 1] << 8));
                f.bytes = std::vector<uint8_t>();  // free the raw frame early

                PipelineResult r = runPipeline(img, vs, nullptr,
                                               [&] { return stopRequested(); }, backend.get());
                std::vector<uint8_t> outBuf(outBytes);
                const float* pq = r.pqEncoded.px.data();
                for (size_t i = 0; i < r.pqEncoded.px.size(); ++i) {
                    float v = std::clamp(pq[i], 0.0f, 1.0f);
                    uint16_t u = uint16_t(v * 65535.0f + 0.5f);
                    outBuf[2 * i] = uint8_t(u & 0xff);
                    outBuf[2 * i + 1] = uint8_t(u >> 8);
                }
                // One representative frame also gets the full analytics pack
                // (target-gamut raster + fidelity metric), for UI and reports.
                std::string sampleJson;
                if (f.idx == sampleIdx) {
                    PipelineSettings as = vs;
                    as.pqInBt2020Container = false;
                    as.computeFidelity = true;
                    PipelineResult ar = runPipeline(img, as, nullptr,
                                                    [&] { return stopRequested(); }, backend.get());
                    sampleJson = analytics::buildJson(img, ar, as, ar.trace);
                }
                std::lock_guard<std::mutex> lk(m);
                if (!sampleJson.empty()) {
                    res.sampleAnalyticsJson = std::move(sampleJson);
                    res.sampleMaxCLL = r.maxCLL;     // from the encode run: BT.2020 container signal,
                    res.sampleMaxFALL = r.maxFALL;   // i.e. the same definition as the clip values
                }
                res.maxCLL = std::max(res.maxCLL, r.maxCLL);
                res.maxFALL = std::max(res.maxFALL, r.maxFALL);
                res.nonFiniteSamples += r.nonFiniteSamples;
                res.pctAtPeakMax = std::max(res.pctAtPeakMax, r.pctAtPeak);
                outMap[f.idx] = std::move(outBuf);
                cv.notify_all();
            } catch (const Cancelled&) {
                return;
            } catch (const std::exception& e) {
                fail(std::string("frame ") + std::to_string(f.idx) + ": " + e.what());
                return;
            }
        }
    };
    std::vector<std::thread> pool;
    for (int i = 0; i < workers; ++i) pool.emplace_back(workerFn);

    // writer (this thread): ordered frames -> encoder stdin
    while (true) {
        std::vector<uint8_t> frame;
        {
            std::unique_lock<std::mutex> lk(m);
            cv.wait_for(lk, std::chrono::milliseconds(250), [&] {
                return failed || outMap.count(nextWrite) || (totalRead >= 0 && nextWrite >= totalRead);
            });
            if (!failed && cancel && cancel()) { failed = true; cancelled = true; failMsg = "cancelled"; cv.notify_all(); }
            if (failed) break;
            auto it = outMap.find(nextWrite);
            if (it == outMap.end()) {
                if (totalRead >= 0 && nextWrite >= totalRead) break;  // all frames written
                continue;
            }
            frame = std::move(it->second);
            outMap.erase(it);
        }
        if (!encoder.writeAll(frame.data(), frame.size())) {
            fail("encoder closed its input unexpectedly:\n" + tailOf(encLog));
            break;
        }
        {
            std::lock_guard<std::mutex> lk(m);
            ++nextWrite;
            res.framesOut = nextWrite;
            cv.notify_all();
        }
        if (progress) progress(nextWrite, info.frameCount);
    }

    const bool wasFailed = [&] { std::lock_guard<std::mutex> lk(m); return failed; }();
    if (wasFailed) {
        decoder.terminate();
        encoder.terminate();
    }
    cv.notify_all();
    reader.join();
    for (auto& t : pool) t.join();

    auto cleanup = [&] {
        fs::remove(partial, ec);
        if (ownWorkDir) fs::remove_all(workDir, ec);
    };
    if (wasFailed) {
        std::string msg = failMsg;
        std::string dl = tailOf(decLog, 1500);
        cleanup();
        if (cancelled) throw Cancelled();
        throw Error(msg + (dl.empty() ? "" : "\n[decoder] " + dl));
    }

    encoder.closeStdin();
    int encRc = encoder.wait();
    int decRc = decoder.wait();
    res.framesIn = totalRead;
    res.encodeLog = tailOf(encLog);
    if (totalRead <= 0) {
        std::string dl = tailOf(decLog, 1500);
        cleanup();
        throw Error("no frames could be decoded from '" + input + "'" + (dl.empty() ? "" : ": " + dl));
    }
    if (decRc != 0 && !(opt.maxFrames > 0)) {
        std::string dl = tailOf(decLog, 1500);
        cleanup();
        throw Error("decoder failed (exit " + std::to_string(decRc) + ") after " +
                    std::to_string(totalRead) + " frames: " + dl);
    }
    if (encRc != 0) {
        std::string el = res.encodeLog;
        cleanup();
        throw Error("encoder failed (exit " + std::to_string(encRc) + "): " + el);
    }

    if (wantHevc) {
        int n = patchContentLightLevel(partial, int(res.maxCLL + 0.5), int(res.maxFALL + 0.5));
        if (n == 0) res.encodeLog += "\n[lumabridge] warning: MaxCLL/MaxFALL SEI not found for patching";
    }
    fs::remove(output, ec);
    fs::rename(partial, output, ec);
    if (ec) {
        cleanup();
        throw Error("cannot finalize output '" + output + "': " + ec.message());
    }
    if (ownWorkDir) fs::remove_all(workDir, ec);
    res.seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    return res;
}

}  // namespace video
}  // namespace lumabridge
