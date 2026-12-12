// SPDX-License-Identifier: MIT
// LumaBridge — CLI entry point.
//
//   lumabridge convert  --in F --out DIR [--profile P] [settings]   still OR video
//   lumabridge process  --in IMG --out DIR [settings]               still
//   lumabridge video    --in CLIP --out FILE [settings]             video
//   lumabridge batch    --in PATH... --out DIR [--jobs N] ...       many files
//   lumabridge watch    --in DIR --out DIR [--once] ...             watch folder
//   lumabridge probe    --in FILE                                   JSON probe + readiness
//   lumabridge verify   --manifest FILE [--dir D]                   re-check checksums
//   lumabridge analyze  --in IMG [settings]                         analytics JSON
//   lumabridge profiles                                             list profiles
//   lumabridge serve    [--port 8099] [--bind 127.0.0.1] [--token T] ...
//   lumabridge selftest
//
// Exit codes (stable, for schedulers / render-farm wrappers):
//   0 success (QC pass or warn)   1 runtime error   2 usage error   3 QC failure
#include "analytics.hpp"
#include "backend.hpp"
#include "enhance.hpp"
#include "io.hpp"
#include "jobs.hpp"
#include "manifest.hpp"
#include "pipeline.hpp"
#include "selftest.hpp"
#include "server.hpp"
#include "settings.hpp"
#include "util.hpp"
#include "video.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <vector>

namespace fs = std::filesystem;
using namespace lumabridge;
using nlohmann::json;

namespace {

constexpr int kExitOk = 0, kExitError = 1, kExitUsage = 2, kExitQcFail = 3;

std::atomic<bool> g_stop{false};
void onSignal(int) { g_stop = true; }

// ------------------------------------------------------------ arg parsing
struct Cli {
    std::vector<std::pair<std::string, std::string>> kv;  // in command-line order
    std::vector<std::string> positional;
    bool has(const std::string& k) const {
        for (const auto& p : kv) if (p.first == k) return true;
        return false;
    }
    std::string get(const std::string& k, const std::string& def = "") const {
        std::string v = def;
        for (const auto& p : kv) if (p.first == k) v = p.second;  // last wins
        return v;
    }
    std::vector<std::string> all(const std::string& k) const {
        std::vector<std::string> v;
        for (const auto& p : kv) if (p.first == k) v.push_back(p.second);
        return v;
    }
};

const std::set<std::string>& boolFlags() {
    static const std::set<std::string> f = {"acescct", "pfm", "deblock", "aces", "png", "fidelity",
                                            "force-source", "recursive", "skip-existing", "json",
                                            "once", "quiet", "insecure"};
    return f;
}
bool boolLike(const std::string& v) {
    return v == "0" || v == "1" || v == "true" || v == "false" || v == "yes" || v == "no" ||
           v == "on" || v == "off";
}

bool parseCli(const std::vector<std::string>& a, size_t start, Cli& cli, std::string& err) {
    for (size_t i = start; i < a.size(); ++i) {
        const std::string& t = a[i];
        if (t.rfind("--", 0) != 0) { cli.positional.push_back(t); continue; }
        std::string key = t.substr(2), val;
        auto eq = key.find('=');
        if (eq != std::string::npos) {
            val = key.substr(eq + 1);
            key = key.substr(0, eq);
        } else if (key.rfind("no-", 0) == 0 && boolFlags().count(key.substr(3))) {
            key = key.substr(3);
            val = "0";
        } else if (boolFlags().count(key)) {
            if (i + 1 < a.size() && boolLike(a[i + 1])) val = a[++i];
            else val = "1";
        } else {
            if (i + 1 >= a.size()) { err = "missing value for --" + key; return false; }
            val = a[++i];
        }
        cli.kv.emplace_back(key, val);
    }
    return true;
}

// Keys consumed by commands (everything else is a pipeline/video setting).
bool isCommandKey(const std::string& k) {
    static const std::set<std::string> keys = {"in", "out", "profile", "jobs", "report", "json",
                                               "recursive", "skip-existing", "interval", "once",
                                               "manifest", "dir", "port", "data-dir", "ui", "bind",
                                               "token", "queue", "retention-hours", "max-upload-gb",
                                               "cors-origin", "quiet", "insecure"};
    return keys.count(k) > 0;
}

// profile first, then explicit settings override it
bool buildSettings(const Cli& cli, PipelineSettings& s, video::VideoOptions& v, std::string& profile,
                   std::string& err) {
    profile = "custom";
    if (cli.has("profile")) {
        if (!loadProfile(cli.get("profile"), s, v, profile, err)) return false;
    }
    for (const auto& p : cli.kv) {
        if (isCommandKey(p.first)) continue;
        if (!applyOption(s, v, p.first, p.second, err)) return false;
    }
    return validateSettings(s, err);
}

int usageError(const std::string& msg) {
    std::cerr << "error: " << msg << "\n(run 'lumabridge help' for usage)\n";
    return kExitUsage;
}

// ------------------------------------------------------------------ output
void printOutcome(const std::string& input, const jobs::Outcome& o, bool asJson) {
    if (asJson) {
        json j = {{"input", input}, {"status", o.ok ? "ok" : (o.cancelled ? "cancelled" : "error")},
                  {"qc", o.qcStatus}, {"manifest", o.manifestPath}, {"seconds", o.seconds},
                  {"kind", o.kind}};
        if (!o.ok) j["error"] = o.error;
        else { j["max_cll"] = o.maxCLL; j["max_fall"] = o.maxFALL;
               j["output_width"] = o.outW; j["output_height"] = o.outH; }
        std::cout << j.dump() << std::endl;
        return;
    }
    if (o.ok) {
        std::printf("OK    %-40s QC %-4s MaxCLL %.0f / MaxFALL %.0f nits  %dx%d  %.1fs\n",
                    fs::path(input).filename().string().c_str(), o.qcStatus.c_str(), o.maxCLL, o.maxFALL,
                    o.outW, o.outH, o.seconds);
        std::printf("      manifest: %s\n", o.manifestPath.c_str());
    } else {
        std::printf("FAIL  %-40s %s\n", fs::path(input).filename().string().c_str(), o.error.c_str());
    }
    std::fflush(stdout);
}

int exitFor(const jobs::Outcome& o) {
    if (!o.ok) return kExitError;
    return o.qcStatus == "fail" ? kExitQcFail : kExitOk;
}

std::string defaultVideoExt(const video::VideoOptions& v) { return v.codec == "hevc" ? "mp4" : "mov"; }

// ---------------------------------------------------------------- commands
int cmdConvertLike(const std::vector<std::string>& a, const std::string& mode) {
    Cli cli; std::string err;
    if (!parseCli(a, 1, cli, err)) return usageError(err);
    const std::string in = cli.get("in");
    if (in.empty() || !cli.has("out"))
        return usageError("usage: lumabridge " + mode + " --in FILE --out " +
                          (mode == "video" ? "FILE.mp4" : "DIR") + " [--profile P] [settings]");
    jobs::Spec spec;
    spec.input = in;
    if (!buildSettings(cli, spec.settings, spec.video, spec.profile, err)) return usageError(err);
    const bool asJson = cli.get("json") == "1";
    if (!fs::exists(in)) return usageError("input not found: " + in);

    if (mode == "video") {
        fs::path out = cli.get("out");
        spec.outDir = out.has_parent_path() ? out.parent_path().string() : ".";
        std::string vext = out.extension().string();
        if (!vext.empty()) vext = vext.substr(1);
        spec.names = jobs::Naming::forStem(out.stem().string(), vext.empty() ? defaultVideoExt(spec.video) : vext);
        spec.names.video = out.filename().string();
    } else {
        spec.outDir = cli.get("out");
        spec.names = jobs::Naming::forStem(fs::path(in).stem().string(), defaultVideoExt(spec.video));
    }
    if (mode == "process" && !jobs::isImageExt(jobs::lowerExt(in)))
        return usageError("'process' handles still images (png jpg bmp tga); use 'video' or 'convert'");
    if (mode == "video" && !jobs::isVideoExt(jobs::lowerExt(in)))
        return usageError("'video' expects a video file");

    spec.cancel = [] { return g_stop.load(); };
    int lastPct = -1;
    spec.onProgress = [&](const std::string& stage, float f) {
        if (asJson || cli.get("quiet") == "1") return;
        int pct = int(f * 100);
        if (pct != lastPct) {
            lastPct = pct;
            std::fprintf(stderr, "\r[%3d%%] %-28s", pct, stage.c_str());
            std::fflush(stderr);
        }
    };
    jobs::Outcome o = jobs::run(spec);
    if (!asJson) std::fprintf(stderr, "\r%60s\r", "");
    printOutcome(in, o, asJson);
    return exitFor(o);
}

int cmdAnalyze(const std::vector<std::string>& a) {
    Cli cli; std::string err;
    if (!parseCli(a, 1, cli, err)) return usageError(err);
    if (!cli.has("in")) return usageError("usage: lumabridge analyze --in IMG [settings]");
    PipelineSettings s; video::VideoOptions v; std::string prof;
    if (!buildSettings(cli, s, v, prof, err)) return usageError(err);
    SdrImage src = io::loadSdr(cli.get("in"));
    PipelineResult r = runPipeline(src, s);
    std::cout << analytics::buildJson(src, r, s, r.trace) << "\n";
    return kExitOk;
}

// SDR restoration only: artifact removal + bit-depth reconstruction + upscale,
// written as a 16-bit sRGB PNG. Useful on its own and for objective evaluation.
int cmdRestore(const std::vector<std::string>& a) {
    Cli cli; std::string err;
    if (!parseCli(a, 1, cli, err)) return usageError(err);
    if (!cli.has("in") || !cli.has("out")) return usageError("usage: lumabridge restore --in IMG --out OUT.png [settings]");
    PipelineSettings s; video::VideoOptions v; std::string prof;
    if (!buildSettings(cli, s, v, prof, err)) return usageError(err);
    SdrImage src = io::loadSdr(cli.get("in"));
    auto backend = selectBackend(s.backend, s.modelsDir);
    if (!backend) backend = makeClassicalBackend();
    std::vector<StageTrace> trace;
    ImageF out = enhanceSdr(src, s, backend.get(), trace);
    if (!io::writePng16(cli.get("out"), out, false)) { std::cerr << "error: cannot write output\n"; return kExitError; }
    if (cli.get("quiet") != "1") {
        for (const auto& t : trace) std::printf("%-26s %8.0f ms (%s)\n", t.name.c_str(), t.ms, t.backend.c_str());
        std::printf("wrote %s (%dx%d, 16-bit)\n", cli.get("out").c_str(), out.width, out.height);
    }
    return kExitOk;
}

// ---------------------------------------------------------------- batch
struct BatchItem {
    std::string input;
    std::string relOutDir;  // relative to --out (directory structure + stem)
};

bool supportedInput(const fs::path& p) {
    std::string e = jobs::lowerExt(p.string());
    return jobs::isImageExt(e) || jobs::isVideoExt(e);
}

std::vector<BatchItem> gatherInputs(const std::vector<std::string>& ins, bool recursive) {
    std::vector<BatchItem> items;
    std::error_code ec;
    for (const auto& in : ins) {
        fs::path p(in);
        if (fs::is_directory(p, ec)) {
            auto add = [&](const fs::directory_entry& de) {
                std::error_code e2;
                if (!de.is_regular_file(e2)) return;
                const std::string name = de.path().filename().string();
                if (name.empty() || name[0] == '.' || !supportedInput(de.path())) return;
                fs::path rel = fs::relative(de.path(), p, e2);
                fs::path relDir = rel.parent_path() / rel.stem();
                items.push_back({de.path().string(), relDir.generic_string()});
            };
            if (recursive) { for (const auto& de : fs::recursive_directory_iterator(p, ec)) add(de); }
            else { for (const auto& de : fs::directory_iterator(p, ec)) add(de); }
        } else if (fs::is_regular_file(p, ec)) {
            items.push_back({p.string(), p.stem().string()});
        } else {
            std::cerr << "warning: skipping '" << in << "' (not found)\n";
        }
    }
    std::sort(items.begin(), items.end(),
              [](const BatchItem& x, const BatchItem& y) { return x.input < y.input; });
    return items;
}

struct BatchResult {
    std::string input;
    jobs::Outcome outcome;
    bool skipped = false;
};

std::vector<BatchResult> runBatch(const std::vector<BatchItem>& items, const std::string& outRoot,
                                  const PipelineSettings& settings, const video::VideoOptions& vopt,
                                  const std::string& profile, int parallel, bool skipExisting,
                                  bool asJson, bool quiet) {
    std::vector<BatchResult> results(items.size());
    std::atomic<size_t> next{0};
    std::mutex printMutex;
    auto worker = [&] {
        for (;;) {
            size_t i = next.fetch_add(1);
            if (i >= items.size() || g_stop) return;
            const BatchItem& it = items[i];
            jobs::Spec spec;
            spec.input = it.input;
            spec.outDir = (fs::path(outRoot) / it.relOutDir).string();
            spec.settings = settings;
            spec.video = vopt;
            spec.profile = profile;
            spec.names = jobs::Naming::forStem(fs::path(it.input).stem().string(), defaultVideoExt(vopt));
            spec.cancel = [] { return g_stop.load(); };
            BatchResult& br = results[i];
            br.input = it.input;
            std::string manifestPath = spec.outDir + "/" + spec.names.manifest;
            if (skipExisting && fileExists(manifestPath) && manifest::verify(manifestPath).ok) {
                br.skipped = true;
                br.outcome.ok = true;
                br.outcome.qcStatus = "pass";
                br.outcome.manifestPath = manifestPath;
                std::lock_guard<std::mutex> lk(printMutex);
                if (!quiet && !asJson) std::printf("SKIP  %s (verified manifest exists)\n", it.input.c_str());
                continue;
            }
            br.outcome = jobs::run(spec);
            std::lock_guard<std::mutex> lk(printMutex);
            printOutcome(it.input, br.outcome, asJson);
        }
    };
    std::vector<std::thread> pool;
    for (int i = 0; i < std::max(1, parallel); ++i) pool.emplace_back(worker);
    for (auto& t : pool) t.join();
    return results;
}

int summarize(const std::vector<BatchResult>& results, const std::string& reportPath, bool asJson) {
    int ok = 0, warn = 0, qcFail = 0, err = 0, skipped = 0;
    json report = json::array();
    for (const auto& r : results) {
        if (r.input.empty()) continue;  // never started (interrupted)
        if (r.skipped) ++skipped;
        else if (!r.outcome.ok) ++err;
        else if (r.outcome.qcStatus == "fail") ++qcFail;
        else if (r.outcome.qcStatus == "warn") ++warn;
        else ++ok;
        report.push_back({{"input", r.input},
                          {"status", r.skipped ? "skipped" : (r.outcome.ok ? "ok" : "error")},
                          {"qc", r.outcome.qcStatus}, {"manifest", r.outcome.manifestPath},
                          {"error", r.outcome.error}, {"seconds", r.outcome.seconds}});
    }
    if (!reportPath.empty()) writeTextFileAtomic(reportPath, report.dump(2));
    if (!asJson)
        std::printf("\nbatch complete: %d pass, %d warn, %d QC-fail, %d error, %d skipped\n", ok, warn,
                    qcFail, err, skipped);
    if (g_stop) { std::fprintf(stderr, "interrupted\n"); return kExitError; }
    if (err > 0) return kExitError;
    if (qcFail > 0) return kExitQcFail;
    return kExitOk;
}

int cmdBatch(const std::vector<std::string>& a) {
    Cli cli; std::string err;
    if (!parseCli(a, 1, cli, err)) return usageError(err);
    std::vector<std::string> ins = cli.all("in");
    for (const auto& p : cli.positional) ins.push_back(p);
    if (ins.empty() || !cli.has("out"))
        return usageError("usage: lumabridge batch --in FILE|DIR [--in ...] --out DIR [--jobs N] "
                          "[--recursive] [--skip-existing] [--report FILE] [--profile P] [settings]");
    PipelineSettings s; video::VideoOptions v; std::string profile;
    if (!buildSettings(cli, s, v, profile, err)) return usageError(err);
    int parallel = 1;
    if (cli.has("jobs")) {
        try { parallel = std::clamp(std::stoi(cli.get("jobs")), 1, 64); }
        catch (...) { return usageError("--jobs expects an integer"); }
    }
    auto items = gatherInputs(ins, cli.get("recursive") == "1");
    if (items.empty()) return usageError("no supported inputs found");
    if (!cli.has("threads") && parallel > 1)
        setThreadCount(std::max(1, threadCount() / parallel));  // share cores between jobs
    const bool asJson = cli.get("json") == "1";
    if (!asJson) std::printf("batch: %zu file(s), %d parallel job(s), profile '%s'\n", items.size(), parallel,
                             profile.c_str());
    auto results = runBatch(items, cli.get("out"), s, v, profile, parallel, cli.get("skip-existing") == "1",
                            asJson, cli.get("quiet") == "1");
    return summarize(results, cli.get("report"), asJson);
}

int cmdWatch(const std::vector<std::string>& a) {
    Cli cli; std::string err;
    if (!parseCli(a, 1, cli, err)) return usageError(err);
    if (!cli.has("in") || !cli.has("out"))
        return usageError("usage: lumabridge watch --in DIR --out DIR [--interval 5] [--once] [--profile P] [settings]");
    PipelineSettings s; video::VideoOptions v; std::string profile;
    if (!buildSettings(cli, s, v, profile, err)) return usageError(err);
    int interval = 5;
    try { interval = std::clamp(std::stoi(cli.get("interval", "5")), 1, 3600); }
    catch (...) { return usageError("--interval expects seconds"); }
    const bool once = cli.get("once") == "1", asJson = cli.get("json") == "1";
    const std::string inDir = cli.get("in"), outDir = cli.get("out");
    if (!fs::is_directory(inDir)) return usageError("not a directory: " + inDir);

    std::map<std::string, uintmax_t> lastSize;  // stability: size unchanged between two polls
    std::set<std::string> done;
    int worst = kExitOk;
    if (!asJson) std::printf("watching %s -> %s (every %ds, Ctrl-C to stop)\n", inDir.c_str(), outDir.c_str(), interval);
    while (!g_stop) {
        std::vector<BatchItem> ready;
        for (auto& it : gatherInputs({inDir}, cli.get("recursive") == "1")) {
            if (done.count(it.input)) continue;
            std::error_code ec;
            uintmax_t sz = fs::file_size(it.input, ec);
            if (ec) continue;
            auto f = lastSize.find(it.input);
            bool stable = f != lastSize.end() && f->second == sz && sz > 0;
            lastSize[it.input] = sz;
            // a copy still in progress keeps growing; only take stable files
            if (stable || once) ready.push_back(it);
        }
        if (!ready.empty()) {
            auto results = runBatch(ready, outDir, s, v, profile, 1, true, asJson, cli.get("quiet") == "1");
            for (const auto& r : results)
                if (!r.input.empty()) done.insert(r.input);
            worst = std::max(worst, summarize(results, "", asJson));
        }
        if (once) break;
        for (int i = 0; i < interval * 10 && !g_stop; ++i)
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    return worst;
}

int cmdProbe(const std::vector<std::string>& a) {
    Cli cli; std::string err;
    if (!parseCli(a, 1, cli, err)) return usageError(err);
    std::string in = cli.get("in");
    if (in.empty() && !cli.positional.empty()) in = cli.positional[0];
    if (in.empty()) return usageError("usage: lumabridge probe --in FILE");
    if (!fs::exists(in)) return usageError("input not found: " + in);
    json j;
    j["file"] = in;
    const std::string e = jobs::lowerExt(in);
    try {
        if (jobs::isVideoExt(e)) {
            auto i = video::probe(in);
            j["kind"] = "video";
            j["width"] = i.width; j["height"] = i.height;
            j["fps"] = std::to_string(i.fpsNum) + "/" + std::to_string(i.fpsDen);
            j["frames"] = i.frameCount; j["duration_sec"] = i.durationSec;
            j["codec"] = i.codec; j["pix_fmt"] = i.pixFmt; j["bit_depth"] = i.bitDepth;
            j["color_space"] = i.colorSpace; j["color_primaries"] = i.colorPrimaries;
            j["color_transfer"] = i.colorTransfer; j["color_range"] = i.colorRange;
            j["field_order"] = i.fieldOrder; j["timecode"] = i.timecode; j["has_audio"] = i.hasAudio;
            const bool wide = i.colorPrimaries == "bt2020" || i.colorPrimaries == "smpte431" ||
                              i.colorPrimaries == "smpte432";
            json issues = json::array();
            if (i.isHdr()) issues.push_back("already HDR (" + i.colorTransfer + ") - not a candidate for SDR->HDR conversion");
            if (wide) issues.push_back("wide-gamut primaries (" + i.colorPrimaries + ") - pipeline assumes BT.709");
            if (i.interlaced()) issues.push_back("interlaced (" + i.fieldOrder + ") - will be deinterlaced with bwdif");
            if (i.colorSpace.empty() || i.colorSpace == "unknown")
                issues.push_back(std::string("untagged matrix - assuming ") + (i.height >= 720 ? "BT.709" : "BT.601"));
            if (i.width % 2 || i.height % 2) issues.push_back("odd dimensions");
            j["issues"] = issues;
            j["ready"] = !i.isHdr() && !wide;
        } else if (jobs::isImageExt(e)) {
            SdrImage img = io::loadSdr(in);
            j["kind"] = "image"; j["width"] = img.width; j["height"] = img.height;
            j["bit_depth"] = img.bits; j["codec"] = img.codec; j["ready"] = true;
            {
                ImageF f(img.width, img.height);
                for (size_t k = 0; k < f.px.size(); ++k) f.px[k] = float(img.px[k]) / 65535.0f;
                ArtifactEstimate ae = estimateArtifacts(f);
                j["artifacts"] = {{"noise_sigma", ae.noiseSigma}, {"blockiness_8x8", ae.blockiness},
                                  {"jpeg_table_sigma_luma", img.prior.sigmaLuma},
                                  {"jpeg_table_sigma_chroma", img.prior.sigmaChroma}};
            }
            j["issues"] = json::array({"embedded ICC profiles are ignored; source is assumed sRGB/BT.709"});
        } else {
            return usageError("unsupported media type: ." + e);
        }
    } catch (const std::exception& ex) {
        j["error"] = ex.what();
        std::cout << j.dump(2) << "\n";
        return kExitError;
    }
    std::cout << j.dump(2) << "\n";
    return kExitOk;
}

int cmdVerify(const std::vector<std::string>& a) {
    Cli cli; std::string err;
    if (!parseCli(a, 1, cli, err)) return usageError(err);
    std::string m = cli.get("manifest");
    if (m.empty() && !cli.positional.empty()) m = cli.positional[0];
    if (m.empty()) return usageError("usage: lumabridge verify --manifest FILE [--dir DIR]");
    auto rep = manifest::verify(m, cli.get("dir"));
    for (const auto& l : rep.lines) std::cout << l << "\n";
    std::cout << (rep.ok ? "VERIFIED" : "VERIFICATION FAILED") << "\n";
    return rep.ok ? kExitOk : kExitQcFail;
}

int cmdModels(const std::vector<std::string>& a) {
    Cli cli; std::string err;
    if (!parseCli(a, 1, cli, err)) return usageError(err);
    const std::string dir = cli.get("dir", "models");
    ModelDiagnostics d = diagnoseModels(dir);
    const bool asJson = cli.get("json") == "1";
    if (asJson) {
        json j = {{"onnx_compiled", d.onnxCompiled}, {"models_dir", dir}, {"models", json::array()}};
        for (const auto& e : d.entries)
            j["models"].push_back({{"file", e.file}, {"present", e.present}, {"loaded", e.loaded}, {"detail", e.detail}});
        std::cout << j.dump(2) << "\n";
        return kExitOk;
    }
    std::printf("ONNX Runtime compiled in: %s\n", d.onnxCompiled ? "yes" : "no");
    if (!d.onnxCompiled) {
        std::printf("  This binary was built without -DLUMABRIDGE_WITH_ONNX=ON, so --backend onnx\n"
                   "  can never be used, regardless of what is in '%s'. Rebuild with ONNX enabled\n"
                   "  (see README.md) to change this.\n", dir.c_str());
        return kExitOk;
    }
    std::printf("Looking in: %s\n\n", dir.c_str());
    bool anyLoaded = false;
    for (const auto& e : d.entries) {
        std::printf("  %-16s %s\n", e.file.c_str(),
                    !e.present ? "not found" : e.loaded ? "OK" : "FOUND BUT FAILED TO LOAD");
        if (!e.detail.empty() && e.detail != "not found") std::printf("    %s\n", e.detail.c_str());
        anyLoaded = anyLoaded || e.loaded;
    }
    std::printf("\n--backend onnx would %s.\n", anyLoaded ? "work" : "FAIL (no usable model found)");
    return kExitOk;
}

int cmdProfiles() {
    for (const auto& p : builtinProfiles()) {
        std::printf("%-14s %s\n", p.name.c_str(), p.description.c_str());
        for (const auto& kv : p.options) std::printf("%16s--%s %s\n", "", kv.first.c_str(), kv.second.c_str());
    }
    std::printf("\nCustom profile: --profile FILE.json  { \"name\": \"...\", \"settings\": { \"nits\": 1000, ... } }\n");
    return kExitOk;
}

int cmdServe(const std::vector<std::string>& a) {
    Cli cli; std::string err;
    if (!parseCli(a, 1, cli, err)) return usageError(err);
    ServerConfig cfg;
    try {
        cfg.port = std::stoi(cli.get("port", "8099"));
        cfg.workers = std::stoi(cli.get("jobs", "1"));
        cfg.queueLimit = std::stoi(cli.get("queue", "64"));
        cfg.retentionHours = std::stoi(cli.get("retention-hours", "0"));
        cfg.maxUploadBytes = uint64_t(std::stod(cli.get("max-upload-gb", "16")) * 1073741824.0);
    } catch (...) { return usageError("invalid numeric option"); }
    cfg.bind = cli.get("bind", "127.0.0.1");
    cfg.dataDir = cli.get("data-dir", "data");
    cfg.uiPath = cli.get("ui", "ui/embedded/index.html");
    cfg.token = cli.get("token");
    if (cfg.token.empty()) if (const char* e = std::getenv("LUMABRIDGE_TOKEN")) cfg.token = e;
    cfg.corsOrigin = cli.get("cors-origin");
    cfg.allowInsecure = cli.get("insecure") == "1";
    if (!buildSettings(cli, cfg.defaultSettings, cfg.defaultVideo, cfg.defaultProfile, err)) return usageError(err);
    if (cfg.port < 1 || cfg.port > 65535) return usageError("--port must be 1..65535");
    if (cfg.workers < 1 || cfg.workers > 16) return usageError("--jobs must be 1..16");
    return serve(cfg);
}

void printUsage() {
    std::cout <<
        "LumaBridge " << toolVersion() << " — SDR -> HDR conversion for media supply chains\n\n"
        "  lumabridge convert --in F --out DIR   still or video (auto-detected)\n"
        "  lumabridge process --in IMG --out DIR still image -> PQ PNG + ACES2065-1 EXR + manifest\n"
        "  lumabridge video   --in CLIP --out F  clip -> HDR10 HEVC / ProRes 4444 XQ / DNxHR HQX master\n"
        "  lumabridge batch   --in DIR --out DIR many files, --jobs N, --recursive, --skip-existing\n"
        "  lumabridge watch   --in DIR --out DIR hot folder, processes files once stable (--once for cron)\n"
        "  lumabridge probe   --in FILE          media facts + conversion readiness (JSON)\n"
        "  lumabridge verify  --manifest FILE    re-check SHA-256 of every deliverable\n"
        "  lumabridge analyze --in IMG           analytics JSON only\n"
        "  lumabridge profiles                   list delivery profiles\n"
        "  lumabridge models  [--dir models] [--json]   check ONNX Runtime + model files\n"
        "  lumabridge serve   [--port 8099] [--bind 127.0.0.1] [--token T] [--jobs N] [--queue N]\n"
        "                     [--data-dir D] [--retention-hours H] [--max-upload-gb G] [--insecure]\n"
        "  lumabridge selftest\n\n"
        "common: --profile NAME|FILE.json  --json  --quiet\n"
        "exit codes: 0 ok | 1 error | 2 usage | 3 QC failure\n\n"
        "settings (also accepted as profile keys / API query parameters):\n" << settingKeysHelp();
}

}  // anonymous namespace

int main(int argc, char** argv) {
    std::vector<std::string> args(argv + (argc > 0 ? 1 : 0), argv + argc);
    if (args.empty() || args[0] == "help" || args[0] == "--help" || args[0] == "-h") {
        printUsage();
        return kExitOk;
    }
    std::signal(SIGINT, onSignal);
    std::signal(SIGTERM, onSignal);
    try {
        const std::string& cmd = args[0];
        if (cmd == "selftest") return runSelftest();
        if (cmd == "version" || cmd == "--version") { std::cout << "LumaBridge " << toolVersion() << "\n"; return kExitOk; }
        if (cmd == "process" || cmd == "convert" || cmd == "video") return cmdConvertLike(args, cmd);
        if (cmd == "restore") return cmdRestore(args);
        if (cmd == "batch") return cmdBatch(args);
        if (cmd == "watch") return cmdWatch(args);
        if (cmd == "probe") return cmdProbe(args);
        if (cmd == "verify") return cmdVerify(args);
        if (cmd == "analyze") return cmdAnalyze(args);
        if (cmd == "models") return cmdModels(args);
        if (cmd == "profiles") return cmdProfiles();
        if (cmd == "serve") return cmdServe(args);
        std::cerr << "unknown command: " << cmd << "\n";
        printUsage();
        return kExitUsage;
    } catch (const std::exception& e) {
        std::cerr << "error: " << e.what() << "\n";
        return kExitError;
    }
}
