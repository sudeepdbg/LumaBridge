// SPDX-License-Identifier: MIT
#include "settings.hpp"

#include "util.hpp"

#include <nlohmann/json.hpp>

#include <cerrno>
#include <cmath>
#include <cstdlib>

namespace lumabridge {

namespace {

bool parseDouble(const std::string& v, double& out) {
    if (v.empty()) return false;
    char* end = nullptr;
    errno = 0;
    double d = std::strtod(v.c_str(), &end);
    if (errno || end == v.c_str() || *end != '\0' || !std::isfinite(d)) return false;
    out = d;
    return true;
}
bool parseInt(const std::string& v, int& out) {
    if (v.empty()) return false;
    char* end = nullptr;
    errno = 0;
    long l = std::strtol(v.c_str(), &end, 10);
    if (errno || end == v.c_str() || *end != '\0' || l < -2000000000L || l > 2000000000L) return false;
    out = int(l);
    return true;
}
bool parseBool(const std::string& v, bool& out) {
    std::string l;
    for (char c : v) l.push_back(char(std::tolower((unsigned char)c)));
    if (l == "1" || l == "true" || l == "yes" || l == "on") { out = true; return true; }
    if (l == "0" || l == "false" || l == "no" || l == "off") { out = false; return true; }
    return false;
}

bool rangeD(const char* key, const std::string& v, double lo, double hi, double& dst,
            std::string& err) {
    double d;
    if (!parseDouble(v, d)) { err = std::string("'") + key + "' expects a number, got '" + v + "'"; return false; }
    if (d < lo || d > hi) {
        err = std::string("'") + key + "' must be in [" + std::to_string(lo) + ", " +
              std::to_string(hi) + "], got " + v;
        return false;
    }
    dst = d;
    return true;
}
bool rangeI(const char* key, const std::string& v, int lo, int hi, int& dst, std::string& err) {
    int d;
    if (!parseInt(v, d)) { err = std::string("'") + key + "' expects an integer, got '" + v + "'"; return false; }
    if (d < lo || d > hi) {
        err = std::string("'") + key + "' must be in [" + std::to_string(lo) + ", " +
              std::to_string(hi) + "], got " + v;
        return false;
    }
    dst = d;
    return true;
}
bool boolOpt(const char* key, const std::string& v, bool& dst, std::string& err) {
    if (!parseBool(v, dst)) { err = std::string("'") + key + "' expects 0/1/true/false, got '" + v + "'"; return false; }
    return true;
}
bool oneOf(const char* key, const std::string& v, std::initializer_list<const char*> allowed,
           std::string& err) {
    for (const char* a : allowed) if (v == a) return true;
    err = std::string("'") + key + "' must be one of:";
    for (const char* a : allowed) err += std::string(" ") + a;
    err += ", got '" + v + "'";
    return false;
}

}  // namespace

bool applyOption(PipelineSettings& s, const std::string& key, const std::string& value,
                 std::string& err) {
    err.clear();
    if (key == "gamut") {
        if (!oneOf("gamut", value, {"p3d65", "bt2020"}, err)) return false;
        s.gamut = value == "bt2020" ? Gamut::BT2020 : Gamut::P3D65;
    } else if (key == "nits") {
        if (!rangeI("nits", value, 480, 4000, s.targetPeakNits, err)) return false;
    } else if (key == "white") {
        if (!rangeD("white", value, 100.0, 400.0, s.referenceWhiteNits, err)) return false;
    } else if (key == "scale") {
        if (!rangeI("scale", value, 1, 4, s.upscaleFactor, err)) return false;
    } else if (key == "long-edge") {
        if (!rangeI("long-edge", value, 256, 16384, s.targetLongEdge, err)) return false;
    } else if (key == "denoise") {
        if (!rangeD("denoise", value, 0.0, 1.0, s.denoiseStrength, err)) return false;
    } else if (key == "shadow") {
        if (!rangeD("shadow", value, 0.0, 1.0, s.shadowLift, err)) return false;
    } else if (key == "sat") {
        if (!rangeD("sat", value, 1.0, 1.4, s.satExpand, err)) return false;
    } else if (key == "hldesat") {
        if (!rangeD("hldesat", value, 0.0, 1.0, s.highlightDesat, err)) return false;
    } else if (key == "transfer") {
        if (!oneOf("transfer", value, {"srgb", "bt709"}, err)) return false;
        s.sourceTransfer = value == "bt709" ? Transfer::BT709 : Transfer::SRGB;
    } else if (key == "itm") {
        if (!oneOf("itm", value, {"expand", "bt2408"}, err)) return false;
        s.itmMode = value == "bt2408" ? ItmMode::Bt2408 : ItmMode::Expand;
    } else if (key == "aces-mode") {
        if (!oneOf("aces-mode", value, {"scene", "display"}, err)) return false;
        s.acesMode = value == "display" ? AcesMode::Display : AcesMode::Scene;
    } else if (key == "backend") {
        if (!oneOf("backend", value, {"auto", "classical", "onnx"}, err)) return false;
        s.backend = value;
    } else if (key == "models") {
        if (value.empty()) { err = "'models' must not be empty"; return false; }
        s.modelsDir = value;
    } else if (key == "denoiser") {
        if (!oneOf("denoiser", value, {"dct", "bilateral"}, err)) return false;
        s.denoiser = value;
    } else if (key == "upscaler") {
        if (!oneOf("upscaler", value, {"lanczos", "edge"}, err)) return false;
        s.upscaler = value;
    } else if (key == "dequant") {
        if (!boolOpt("dequant", value, s.dequantize, err)) return false;
    } else if (key == "sharpen") {
        if (!rangeD("sharpen", value, 0.0, 1.0, s.sharpen, err)) return false;
    } else if (key == "aces") {
        if (!boolOpt("aces", value, s.writeAces2065_1, err)) return false;
    } else if (key == "acescct") {
        if (!boolOpt("acescct", value, s.writeAcescct, err)) return false;
    } else if (key == "png") {
        if (!boolOpt("png", value, s.writePqPng, err)) return false;
    } else if (key == "pfm") {
        if (!boolOpt("pfm", value, s.writePfm, err)) return false;
    } else if (key == "deblock") {
        if (!boolOpt("deblock", value, s.deblock, err)) return false;
    } else if (key == "fidelity") {
        if (!boolOpt("fidelity", value, s.computeFidelity, err)) return false;
    } else if (key == "threads") {
        if (!rangeI("threads", value, 0, 256, s.threads, err)) return false;
    } else {
        err = "unknown option '" + key + "'";
        return false;
    }
    return true;
}

bool applyOption(PipelineSettings& s, video::VideoOptions& v, const std::string& key,
                 const std::string& value, std::string& err) {
    std::string perr;
    if (applyOption(s, key, value, perr)) { err.clear(); return true; }
    if (perr.rfind("unknown option", 0) != 0) { err = perr; return false; }
    return video::applyVideoOption(v, key, value, err);
}

bool validateSettings(const PipelineSettings& s, std::string& err) {
    if (s.referenceWhiteNits >= s.targetPeakNits) {
        err = "reference white (" + std::to_string(int(s.referenceWhiteNits)) +
              " nits) must be below the target peak (" + std::to_string(s.targetPeakNits) + " nits)";
        return false;
    }
    return true;
}

std::string settingKeysHelp() {
    return
        "  gamut p3d65|bt2020      target gamut (default p3d65)\n"
        "  nits 480..4000          target peak luminance (default 1000)\n"
        "  white 100..400          reference white in nits (default 203)\n"
        "  itm expand|bt2408       expand: look-oriented expansion;\n"
        "                          bt2408: SDR white -> reference white, no expansion\n"
        "  scale 1|2|3|4           upscale factor (1 = keep resolution)\n"
        "  long-edge N             cap for the long edge in pixels (default 3840)\n"
        "  denoise 0..1            compression-artifact / noise removal strength\n"
        "  deblock 0|1             8x8 block-grid removal\n"
        "  shadow 0..1             shadow lift          sat 1..1.4  chroma expansion\n"
        "  hldesat 0..1            highlight desaturation\n"
        "  transfer srgb|bt709     assumed SDR source transfer\n"
        "  backend auto|classical|onnx   models DIR\n"
        "  aces 0|1  acescct 0|1  png 0|1  pfm 0|1   still deliverables\n"
        "  aces-mode scene|display scene: scene-referred via inverse ACES 2.0 tone scale (default)\n"
        "                          display: display-linear / reference white (legacy)\n"
        "  denoiser dct|bilateral  upscaler lanczos|edge  dequant 0|1  sharpen 0..1\n"
        "  fidelity 0|1            CIEDE2000 round-trip metric (stills)\n"
        "  threads N               pixel threads (0 = all cores)\n"
        "video: codec hevc|prores4444xq|prores422hq|dnxhr-hqx  crf N  preset NAME\n"
        "       bitrate KBPS  workers N  audio copy|none  force-source 0|1  max-frames N\n";
}

const std::vector<Profile>& builtinProfiles() {
    static const std::vector<Profile> p = {
        {"default",
         "Look-oriented SDR->HDR10 upconversion, 1000 nits P3-D65, 4K restore.",
         {}},
        {"archive-safe",
         "Compliance-safe legacy conversion: SDR white = 203 nits (BT.2408), no look "
         "change, no resolution change, light artifact cleanup.",
         {{"itm", "bt2408"}, {"shadow", "0"}, {"sat", "1.0"}, {"hldesat", "0"},
          {"denoise", "0.3"}, {"scale", "1"}, {"nits", "1000"}}},
        {"hdr10-4000",
         "High-peak BT.2020 grading master (4000 nits).",
         {{"nits", "4000"}, {"gamut", "bt2020"}, {"sat", "1.15"}}},
        {"proxy-fast",
         "Fast review proxy: no upscale, no fidelity metric, light denoise.",
         {{"scale", "1"}, {"denoise", "0.2"}, {"fidelity", "0"}, {"aces", "0"},
          {"crf", "24"}, {"preset", "veryfast"}}},
    };
    return p;
}

bool loadProfile(const std::string& nameOrPath, PipelineSettings& s, video::VideoOptions& v,
                 std::string& profileName, std::string& err) {
    err.clear();
    std::vector<std::pair<std::string, std::string>> opts;
    for (const auto& p : builtinProfiles()) {
        if (p.name == nameOrPath) {
            profileName = p.name;
            opts = p.options;
            goto apply;
        }
    }
    {
        if (!fileExists(nameOrPath)) {
            err = "unknown profile '" + nameOrPath + "' (not a built-in name or a file)";
            return false;
        }
        try {
            nlohmann::json j = nlohmann::json::parse(readTextFile(nameOrPath));
            profileName = j.value("name", nameOrPath);
            if (j.contains("settings")) {
                for (auto it = j["settings"].begin(); it != j["settings"].end(); ++it) {
                    std::string val = it.value().is_string() ? it.value().get<std::string>()
                                      : it.value().is_boolean() ? (it.value().get<bool>() ? "1" : "0")
                                      : it.value().dump();
                    opts.emplace_back(it.key(), val);
                }
            }
        } catch (const std::exception& e) {
            err = std::string("profile '") + nameOrPath + "' is not valid JSON: " + e.what();
            return false;
        }
    }
apply:
    for (const auto& kv : opts) {
        std::string e;
        if (!applyOption(s, v, kv.first, kv.second, e)) {
            err = "profile '" + profileName + "': " + e;
            return false;
        }
    }
    return validateSettings(s, err);
}

std::string settingsToJsonString(const PipelineSettings& s, const video::VideoOptions& v) {
    nlohmann::json j = {
        {"gamut", s.gamut == Gamut::P3D65 ? "p3d65" : "bt2020"},
        {"nits", s.targetPeakNits},
        {"white", s.referenceWhiteNits},
        {"itm", s.itmName()},
        {"aces_mode", s.acesName()},
        {"denoiser", s.denoiser}, {"upscaler", s.upscaler}, {"dequant", s.dequantize}, {"sharpen", s.sharpen},
        {"scale", s.upscaleFactor},
        {"long_edge", s.targetLongEdge},
        {"denoise", s.denoiseStrength},
        {"deblock", s.deblock},
        {"shadow", s.shadowLift},
        {"sat", s.satExpand},
        {"hldesat", s.highlightDesat},
        {"transfer", s.sourceTransfer == Transfer::SRGB ? "srgb" : "bt709"},
        {"backend", s.backend},
        {"video", {{"codec", v.codec}, {"crf", v.crf}, {"preset", v.preset},
                   {"bitrate_kbps", v.bitrateKbps}, {"copy_audio", v.copyAudio}}}};
    return j.dump();
}

}  // namespace lumabridge
