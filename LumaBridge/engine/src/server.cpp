// SPDX-License-Identifier: MIT
// LumaBridge — HTTP API + embedded UI.
//
// Built for shared, long-running use inside a facility:
//   * secure by default: binds to loopback; a non-loopback bind REQUIRES an API
//     token (Authorization: Bearer / X-API-Key / ?token=)
//   * bounded work queue + fixed worker pool (no thread-per-request)
//   * uploads are streamed to disk (a 10 GB master never sits in RAM)
//   * downloads are streamed with HTTP range support (browser video seeking)
//   * job state is mutex-protected and persisted (job.json) — a restart keeps
//     history and marks interrupted jobs instead of losing them
//   * graceful shutdown: running jobs are cancelled and workers joined
//
//   GET    /                          UI
//   GET    /api/health                liveness + queue depth (no auth)
//   GET    /api/system                runtime info
//   GET    /api/profiles              delivery profiles
//   POST   /api/process               raw media body; query = settings -> 202 {job_id}
//   GET    /api/jobs                  job list
//   GET    /api/job/<id>              status + progress
//   GET    /api/job/<id>/analytics    analytics JSON
//   GET    /api/job/<id>/manifest     delivery manifest + QC verdict
//   GET    /api/job/<id>/file/<name>  deliverables (?download=1 forces attachment)
//   DELETE /api/job/<id>              cancel / delete
#include "server.hpp"

#include "jobs.hpp"
#include "settings.hpp"
#include "util.hpp"

#include <httplib.h>
#include <nlohmann/json.hpp>

#if __has_include("ui_embed.h")
#include "ui_embed.h"
#define LUMABRIDGE_HAS_EMBEDDED_UI 1
#else
#define LUMABRIDGE_HAS_EMBEDDED_UI 0
#endif

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <csignal>
#include <deque>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <memory>
#include <mutex>
#include <random>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include <stb_image_write.h>

namespace fs = std::filesystem;
using nlohmann::json;

namespace lumabridge {

namespace {

std::atomic<bool> g_shutdown{false};
void onSignal(int) { g_shutdown = true; }

std::string randomId() {
    static std::mutex m;
    static std::mt19937_64 rng{std::random_device{}() ^ uint64_t(std::chrono::steady_clock::now().time_since_epoch().count())};
    std::lock_guard<std::mutex> lk(m);
    static const char* hex = "0123456789abcdef";
    uint64_t a = rng(), b = rng();
    std::string id = "j";
    for (int i = 0; i < 16; ++i) id.push_back(hex[((i < 8 ? a : b) >> ((i % 8) * 4)) & 0xf]);
    return id;
}

// Strip directories, control characters and quotes; bound the length. The name
// is only ever used for its extension and for display.
std::string sanitizeName(std::string n) {
    auto slash = n.find_last_of("/\\");
    if (slash != std::string::npos) n = n.substr(slash + 1);
    std::string out;
    for (unsigned char c : n) {
        if (c < 32 || c == 127 || c == '"' || c == '<' || c == '>' || c == '\\') continue;
        out.push_back(char(c));
    }
    if (out.size() > 200) out = out.substr(out.size() - 200);
    return out.empty() ? "upload" : out;
}

bool isLoopback(const std::string& host) {
    return host == "127.0.0.1" || host == "localhost" || host == "::1";
}

bool constantTimeEq(const std::string& a, const std::string& b) {
    unsigned diff = unsigned(a.size() ^ b.size());
    for (size_t i = 0; i < std::min(a.size(), b.size()); ++i) diff |= unsigned((unsigned char)a[i] ^ (unsigned char)b[i]);
    return diff == 0;
}

void writeInputPreview(const SdrImage& src, const std::string& path) {
    // 8-bit sRGB preview capped at 1600px for the compare slider
    double sc = std::min(1.0, 1600.0 / std::max(src.width, src.height));
    int tw = std::max(1, int(src.width * sc)), th = std::max(1, int(src.height * sc));
    std::vector<uint8_t> px(size_t(tw) * th * 3);
    for (int y = 0; y < th; ++y) {
        int sy = std::min(src.height - 1, int(y / sc));
        for (int x = 0; x < tw; ++x) {
            int sx = std::min(src.width - 1, int(x / sc));
            for (int c = 0; c < 3; ++c)
                px[(size_t(y) * tw + x) * 3 + c] = uint8_t(src.px[(size_t(sy) * src.width + sx) * 3 + c] / 257u);
        }
    }
    stbi_write_png(path.c_str(), tw, th, 3, px.data(), tw * 3);
}

// ------------------------------------------------------------------ jobs
struct Job {
    // immutable after creation
    std::string id, kind, inputName, created, dir, ext, profile;
    PipelineSettings settings;
    video::VideoOptions video;

    // everything below is guarded by `m`
    std::mutex m;
    std::string status = "queued";  // queued | running | done | error | cancelled
    std::string stage, error, qc;
    float progress = 0.0f;
    int64_t finishedAt = 0;  // unix seconds

    std::atomic<bool> cancel{false};
    std::atomic<bool> deleteRequested{false};

    json info() {
        std::lock_guard<std::mutex> lk(m);
        return {{"id", id}, {"kind", kind}, {"input", inputName}, {"status", status},
                {"stage", stage}, {"progress", progress}, {"error", error}, {"created", created},
                {"qc", qc}, {"profile", profile}};
    }
};

class JobManager {
public:
    explicit JobManager(const ServerConfig& cfg) : cfg_(cfg), root_(cfg.dataDir + "/jobs") {
        fs::create_directories(root_);
        loadExisting();
    }
    ~JobManager() { stop(); }

    void start(int workers) {
        for (int i = 0; i < workers; ++i) threads_.emplace_back([this] { workerLoop(); });
        retention_ = std::thread([this] { retentionLoop(); });
    }

    void stop() {
        {
            std::lock_guard<std::mutex> lk(qm_);
            if (stopping_) return;
            stopping_ = true;
            for (auto& kv : jobs_) kv.second->cancel = true;
        }
        qcv_.notify_all();
        for (auto& t : threads_) if (t.joinable()) t.join();
        if (retention_.joinable()) retention_.join();
    }

    std::string dirFor(const std::string& id) const { return root_ + "/" + id; }

    std::shared_ptr<Job> newJob(const std::string& inputName, const std::string& kind,
                                const PipelineSettings& s, const video::VideoOptions& v,
                                const std::string& profile) {
        auto job = std::make_shared<Job>();
        job->id = randomId();
        job->kind = kind;
        job->inputName = inputName;
        job->ext = jobs::lowerExt(inputName);
        job->created = isoNow();
        job->dir = dirFor(job->id);
        job->settings = s;
        job->video = v;
        job->profile = profile;
        fs::create_directories(job->dir);
        return job;
    }

    size_t pending() {
        std::lock_guard<std::mutex> lk(qm_);
        return queue_.size();
    }
    int running() const { return running_.load(); }

    bool submit(const std::shared_ptr<Job>& job) {
        {
            std::lock_guard<std::mutex> lk(qm_);
            if (stopping_ || int(queue_.size()) >= cfg_.queueLimit) return false;
            jobs_[job->id] = job;
            queue_.push_back(job);
        }
        persist(*job);
        qcv_.notify_one();
        return true;
    }

    std::shared_ptr<Job> get(const std::string& id) {
        std::lock_guard<std::mutex> lk(qm_);
        auto it = jobs_.find(id);
        return it == jobs_.end() ? nullptr : it->second;
    }

    std::vector<std::shared_ptr<Job>> list() {
        std::lock_guard<std::mutex> lk(qm_);
        std::vector<std::shared_ptr<Job>> v;
        for (auto& kv : jobs_) v.push_back(kv.second);
        std::sort(v.begin(), v.end(), [](const auto& a, const auto& b) {
            return a->created != b->created ? a->created > b->created : a->id > b->id;
        });
        return v;
    }

    // Cancels a queued/running job or deletes a finished one.
    bool remove(const std::string& id) {
        std::shared_ptr<Job> job = get(id);
        if (!job) return false;
        job->deleteRequested = true;
        job->cancel = true;
        bool wasQueued = false;
        {
            std::lock_guard<std::mutex> lk(qm_);
            auto it = std::find(queue_.begin(), queue_.end(), job);
            if (it != queue_.end()) { queue_.erase(it); wasQueued = true; }
        }
        std::string st;
        { std::lock_guard<std::mutex> lk(job->m); st = job->status; }
        if (wasQueued || (st != "running" && st != "queued")) eraseJob(job);
        // a running job is erased by its worker as soon as it observes the cancel flag
        return true;
    }

    void persist(Job& job) {
        json j;
        {
            std::lock_guard<std::mutex> lk(job.m);
            j = {{"id", job.id}, {"kind", job.kind}, {"input", job.inputName}, {"created", job.created},
                 {"status", job.status}, {"error", job.error}, {"qc", job.qc}, {"profile", job.profile},
                 {"finished_at", job.finishedAt}, {"ext", job.ext}};
        }
        writeTextFileAtomic(job.dir + "/job.json", j.dump(2));
    }

private:
    void eraseJob(const std::shared_ptr<Job>& job) {
        {
            std::lock_guard<std::mutex> lk(qm_);
            jobs_.erase(job->id);
        }
        std::error_code ec;
        fs::remove_all(job->dir, ec);
    }

    void loadExisting() {
        std::error_code ec;
        for (const auto& de : fs::directory_iterator(root_, ec)) {
            if (!de.is_directory()) continue;
            std::string jp = de.path().string() + "/job.json";
            if (!fileExists(jp)) continue;
            try {
                json j = json::parse(readTextFile(jp));
                auto job = std::make_shared<Job>();
                job->id = j.value("id", de.path().filename().string());
                if (job->id != de.path().filename().string()) continue;
                job->kind = j.value("kind", "image");
                job->inputName = j.value("input", "");
                job->created = j.value("created", "");
                job->dir = de.path().string();
                job->ext = j.value("ext", "");
                job->profile = j.value("profile", "custom");
                job->status = j.value("status", "error");
                job->error = j.value("error", "");
                job->qc = j.value("qc", "");
                job->finishedAt = j.value("finished_at", int64_t(0));
                if (job->status == "queued" || job->status == "running") {
                    job->status = "error";
                    job->error = "interrupted by server restart - resubmit the file";
                    job->finishedAt = int64_t(std::time(nullptr));
                    persist(*job);
                }
                jobs_[job->id] = job;
            } catch (...) { /* ignore unreadable records */ }
        }
    }

    void workerLoop() {
        for (;;) {
            std::shared_ptr<Job> job;
            {
                std::unique_lock<std::mutex> lk(qm_);
                qcv_.wait(lk, [&] { return stopping_ || !queue_.empty(); });
                if (stopping_) return;
                job = queue_.front();
                queue_.pop_front();
            }
            running_++;
            execute(job);
            running_--;
        }
    }

    void execute(const std::shared_ptr<Job>& job) {
        if (job->cancel) {  // cancelled while queued
            finish(job, false, true, "cancelled", "n/a");
            return;
        }
        {
            std::lock_guard<std::mutex> lk(job->m);
            job->status = "running";
            job->stage = "starting";
            job->progress = 0.01f;
        }
        persist(*job);

        jobs::Spec spec;
        spec.input = job->dir + "/input." + (job->ext.empty() ? "bin" : job->ext);
        spec.outDir = job->dir;
        spec.names = jobs::Naming::fixedServerNames(job->video.codec == "hevc" ? "mp4" : "mov");
        spec.settings = job->settings;
        spec.video = job->video;
        spec.profile = job->profile;
        spec.jobId = job->id;
        spec.cancel = [job] { return job->cancel.load() || g_shutdown.load(); };
        spec.onProgress = [job](const std::string& stage, float f) {
            std::lock_guard<std::mutex> lk(job->m);
            job->stage = stage;
            job->progress = std::max(job->progress, f);
        };
        spec.onSourceLoaded = [job](const SdrImage& src) {
            writeInputPreview(src, job->dir + "/preview.png");
        };

        jobs::Outcome o = jobs::run(spec);
        if (o.ok) writeSummary(*job, o);
        finish(job, o.ok, o.cancelled, o.error, o.qcStatus);
    }

    void writeSummary(Job& job, const jobs::Outcome& o) {
        json s = {{"kind", job.kind}, {"input", job.inputName}, {"in_width", o.inW}, {"in_height", o.inH},
                  {"in_bits", o.inBits}, {"out_width", o.outW}, {"out_height", o.outH},
                  {"maxcll", o.maxCLL}, {"maxfall", o.maxFALL}, {"backend", o.backend},
                  {"qc", o.qcStatus}, {"seconds", o.seconds}};
        if (job.kind == "image") {
            s["deltaE_mean"] = o.deltaEMean;
        } else {
            s["fps"] = o.fps;
            s["duration_sec"] = o.durationSec;
            s["frames_processed"] = o.frames;
            s["video_file"] = job.video.codec == "hevc" ? "result.mp4" : "result.mov";
            s["out"] = job.video.codec;
        }
        writeTextFileAtomic(job.dir + "/summary.json", s.dump(2));
    }

    void finish(const std::shared_ptr<Job>& job, bool ok, bool cancelled, const std::string& err,
                const std::string& qc) {
        {
            std::lock_guard<std::mutex> lk(job->m);
            job->status = ok ? "done" : (cancelled ? "cancelled" : "error");
            job->error = ok ? "" : err;
            job->qc = qc;
            job->stage = ok ? "done" : job->stage;
            if (ok) job->progress = 1.0f;
            job->finishedAt = int64_t(std::time(nullptr));
        }
        if (job->deleteRequested) { eraseJob(job); return; }
        persist(*job);
    }

    void retentionLoop() {
        while (true) {
            for (int i = 0; i < 600; ++i) {
                {
                    std::lock_guard<std::mutex> lk(qm_);
                    if (stopping_) return;
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(100));
            }
            if (cfg_.retentionHours <= 0) continue;
            const int64_t cutoff = int64_t(std::time(nullptr)) - int64_t(cfg_.retentionHours) * 3600;
            for (auto& job : list()) {
                int64_t fin; std::string st;
                { std::lock_guard<std::mutex> lk(job->m); fin = job->finishedAt; st = job->status; }
                if (fin > 0 && fin < cutoff && st != "running" && st != "queued") eraseJob(job);
            }
        }
    }

    ServerConfig cfg_;
    std::string root_;
    std::mutex qm_;
    std::condition_variable qcv_;
    std::deque<std::shared_ptr<Job>> queue_;
    std::map<std::string, std::shared_ptr<Job>> jobs_;
    std::vector<std::thread> threads_;
    std::thread retention_;
    bool stopping_ = false;
    std::atomic<int> running_{0};
};

// --------------------------------------------------------------- requests
// Resource-control keys are fixed by the operator at server start; they cannot
// be chosen over the network (a client must not point `models` at server paths
// or oversubscribe the machine).
bool settingsFromRequest(const httplib::Request& req, const ServerConfig& cfg, PipelineSettings& s,
                         video::VideoOptions& v, std::string& profile, std::string& err) {
    s = cfg.defaultSettings;
    v = cfg.defaultVideo;
    profile = cfg.defaultProfile;
    if (req.has_param("profile")) {
        const std::string wanted = req.get_param_value("profile");
        // file-path profiles would let a client read server files; built-ins only
        bool builtin = false;
        for (const auto& p : builtinProfiles()) if (p.name == wanted) builtin = true;
        if (!builtin) { err = "unknown profile '" + wanted + "' (only built-in profiles are selectable over the API)"; return false; }
        if (!loadProfile(wanted, s, v, profile, err)) return false;
    }
    static const std::set<std::string> ignore = {"name", "token", "profile"};
    static const std::set<std::string> forbidden = {"models", "threads", "workers"};
    for (const auto& p : req.params) {
        if (ignore.count(p.first)) continue;
        if (forbidden.count(p.first)) { err = "option '" + p.first + "' is not settable over the API"; return false; }
        if (!applyOption(s, v, p.first, p.second, err)) return false;
    }
    return validateSettings(s, err);
}

void sendJson(httplib::Response& res, int status, const json& j) {
    res.status = status;
    res.set_content(j.dump(), "application/json");
}
void sendError(httplib::Response& res, int status, const std::string& msg) {
    sendJson(res, status, {{"error", msg}});
}

}  // anonymous namespace

int serve(const ServerConfig& cfg) {
    if (!isLoopback(cfg.bind) && cfg.token.empty() && !cfg.allowInsecure) {
        std::cerr << "refusing to listen on " << cfg.bind << " without an API token.\n"
                  << "  set --token SECRET (or LUMABRIDGE_TOKEN), bind to 127.0.0.1, or pass --insecure.\n";
        return 2;
    }
    std::signal(SIGINT, onSignal);
    std::signal(SIGTERM, onSignal);

    std::error_code ec;
    fs::create_directories(cfg.dataDir, ec);
    JobManager mgr(cfg);
    mgr.start(cfg.workers);

    httplib::Server svr;
    svr.set_payload_max_length(size_t(cfg.maxUploadBytes));
    svr.set_read_timeout(600, 0);
    svr.set_write_timeout(600, 0);
    svr.set_keep_alive_max_count(100);
    svr.new_task_queue = [] { return new httplib::ThreadPool(16); };

    // ---- cross-cutting: headers, CORS, auth ---------------------------------
    svr.set_pre_routing_handler([&](const httplib::Request& req, httplib::Response& res) {
        res.set_header("X-Content-Type-Options", "nosniff");
        res.set_header("X-Frame-Options", "DENY");
        res.set_header("Referrer-Policy", "no-referrer");
        if (req.path.rfind("/api/", 0) == 0) res.set_header("Cache-Control", "no-store");
        if (!cfg.corsOrigin.empty()) {
            res.set_header("Access-Control-Allow-Origin", cfg.corsOrigin);
            res.set_header("Access-Control-Allow-Methods", "GET, POST, DELETE, OPTIONS");
            res.set_header("Access-Control-Allow-Headers", "Content-Type, Authorization, X-API-Key");
            res.set_header("Vary", "Origin");
        }
        if (req.method == "OPTIONS") {
            res.status = cfg.corsOrigin.empty() ? 405 : 204;
            return httplib::Server::HandlerResponse::Handled;
        }
        if (!cfg.token.empty() && req.path.rfind("/api/", 0) == 0 && req.path != "/api/health") {
            std::string given;
            std::string auth = req.get_header_value("Authorization");
            if (auth.rfind("Bearer ", 0) == 0) given = auth.substr(7);
            if (given.empty()) given = req.get_header_value("X-API-Key");
            if (given.empty() && req.has_param("token")) given = req.get_param_value("token");
            if (!constantTimeEq(given, cfg.token)) {
                res.set_header("WWW-Authenticate", "Bearer");
                sendError(res, 401, "missing or invalid API token");
                return httplib::Server::HandlerResponse::Handled;
            }
        }
        return httplib::Server::HandlerResponse::Unhandled;
    });

    // ---- UI -------------------------------------------------------------------
    svr.Get("/", [&](const httplib::Request&, httplib::Response& res) {
        res.set_header("Cache-Control", "no-cache");
#if LUMABRIDGE_HAS_EMBEDDED_UI
        res.set_content(g_embeddedUi, "text/html; charset=utf-8");
#else
        std::string path = cfg.uiPath.empty() ? "ui/embedded/index.html" : cfg.uiPath;
        if (fileExists(path)) res.set_content(readTextFile(path), "text/html; charset=utf-8");
        else { res.status = 404; res.set_content("<h1>LumaBridge UI not found</h1>", "text/html"); }
#endif
    });

    // ---- health / system / profiles --------------------------------------------
    svr.Get("/api/health", [&](const httplib::Request&, httplib::Response& res) {
        sendJson(res, 200, {{"status", g_shutdown ? "shutting-down" : "ok"}, {"version", toolVersion()},
                            {"queued", mgr.pending()}, {"running", mgr.running()}});
    });
    svr.Get("/api/system", [&](const httplib::Request&, httplib::Response& res) {
        json j = {{"name", "LumaBridge"}, {"version", toolVersion()},
                  {"onnx_compiled",
#ifdef LUMABRIDGE_WITH_ONNX
                   true
#else
                   false
#endif
                  },
                  {"ffmpeg", video::ffmpegAvailable()},
                  {"threads", threadCount()},
                  {"workers", cfg.workers},
                  {"queue_limit", cfg.queueLimit},
                  {"auth_required", !cfg.token.empty()},
                  {"max_upload_bytes", cfg.maxUploadBytes},
                  {"free_disk_bytes", freeDiskBytes(cfg.dataDir)},
                  {"retention_hours", cfg.retentionHours},
                  {"endpoints", json::array({"POST /api/process", "GET /api/jobs", "GET /api/job/{id}",
                                             "GET /api/job/{id}/analytics", "GET /api/job/{id}/manifest",
                                             "GET /api/job/{id}/file/{name}", "DELETE /api/job/{id}",
                                             "GET /api/profiles", "GET /api/health"})}};
        sendJson(res, 200, j);
    });
    svr.Get("/api/profiles", [&](const httplib::Request&, httplib::Response& res) {
        json arr = json::array();
        for (const auto& p : builtinProfiles()) {
            json o = json::object();
            for (const auto& kv : p.options) o[kv.first] = kv.second;
            arr.push_back({{"name", p.name}, {"description", p.description}, {"options", o}});
        }
        sendJson(res, 200, arr);
    });

    // ---- submit -----------------------------------------------------------------
    svr.Post("/api/process", [&](const httplib::Request& req, httplib::Response& res,
                                 const httplib::ContentReader& reader) {
        res.set_header("Connection", "close");  // error paths leave the body unread
        if (g_shutdown) return sendError(res, 503, "server is shutting down");
        const std::string name = sanitizeName(req.has_param("name") ? req.get_param_value("name") : "upload.png");
        const std::string ext = jobs::lowerExt(name);
        const bool isImg = jobs::isImageExt(ext), isVid = jobs::isVideoExt(ext);
        if (!isImg && !isVid)
            return sendError(res, 400, "unsupported media type '." + ext +
                                       "' (images: png jpg bmp tga; video: mp4 mov mkv mxf ts ...)");
        if (isVid && !video::ffmpegAvailable())
            return sendError(res, 503, "video requested but ffmpeg is not installed");
        if (req.is_multipart_form_data())
            return sendError(res, 415, "send the raw file bytes as the request body (not multipart)");

        PipelineSettings s; video::VideoOptions v; std::string profile, err;
        if (!settingsFromRequest(req, cfg, s, v, profile, err)) return sendError(res, 400, err);
        if (mgr.pending() >= size_t(cfg.queueLimit))
            return sendError(res, 429, "job queue is full (" + std::to_string(cfg.queueLimit) + ")");

        uint64_t declared = 0;
        try { declared = std::stoull(req.get_header_value("Content-Length")); } catch (...) {}
        uint64_t freeBytes = freeDiskBytes(cfg.dataDir);
        if (freeBytes != 0 && declared * 3 + (1ull << 30) > freeBytes)
            return sendError(res, 507, "not enough free disk space for this upload");

        auto job = mgr.newJob(name, isVid ? "video" : "image", s, v, profile);
        const std::string inputPath = job->dir + "/input." + ext;
        uint64_t received = 0;
        bool writeOk = true;
        {
            std::ofstream f(inputPath, std::ios::binary | std::ios::trunc);
            bool opened = bool(f);
            bool ok = opened && reader([&](const char* data, size_t len) {
                received += len;
                f.write(data, std::streamsize(len));
                writeOk = bool(f);
                return writeOk;
            });
            if (!ok || !writeOk || received == 0) {
                f.close();
                std::error_code rec;
                fs::remove_all(job->dir, rec);
                return sendError(res, received == 0 ? 400 : 500,
                                 received == 0 ? "empty request body" : "upload failed (disk full or connection lost)");
            }
        }
        res.set_header("Connection", "keep-alive");
        if (!mgr.submit(job)) {
            std::error_code rec;
            fs::remove_all(job->dir, rec);
            return sendError(res, 429, "job queue is full");
        }
        sendJson(res, 202, {{"job_id", job->id}, {"kind", job->kind}, {"profile", profile}});
    });

    // ---- jobs ---------------------------------------------------------------------
    svr.Get("/api/jobs", [&](const httplib::Request&, httplib::Response& res) {
        json arr = json::array();
        for (const auto& j : mgr.list()) arr.push_back(j->info());
        sendJson(res, 200, arr);
    });
    svr.Get(R"(/api/job/([a-z0-9]+))", [&](const httplib::Request& req, httplib::Response& res) {
        auto j = mgr.get(req.matches[1]);
        if (!j) return sendError(res, 404, "no such job");
        sendJson(res, 200, j->info());
    });

    auto sendJobFile = [&](const std::string& id, const std::string& name, const httplib::Request& req,
                           httplib::Response& res) {
        static const std::set<std::string> allowed = {
            "preview.png", "result.png", "result.exr", "result_acescct.exr", "result_linear.pfm",
            "result.mp4", "result.mov", "analytics.json", "summary.json", "manifest.json"};
        auto j = mgr.get(id);
        if (!j || !allowed.count(name)) return sendError(res, 404, "file not found");
        const std::string path = j->dir + "/" + name;
        if (!fileExists(path)) return sendError(res, 404, "file not found");
        static const std::map<std::string, std::string> mime = {
            {"png", "image/png"}, {"exr", "image/x-exr"}, {"mp4", "video/mp4"}, {"mov", "video/quicktime"},
            {"json", "application/json"}, {"pfm", "application/octet-stream"}};
        const std::string e = name.substr(name.rfind('.') + 1);
        if (req.has_param("download")) {
            std::string stem = fs::path(j->inputName).stem().string();
            res.set_header("Content-Disposition", "attachment; filename=\"" + sanitizeName(stem) + "_" + name + "\"");
        }
        auto f = std::make_shared<std::ifstream>(path, std::ios::binary);
        const size_t size = size_t(fileSize(path));
        res.set_content_provider(size, mime.count(e) ? mime.at(e) : "application/octet-stream",
            [f](size_t offset, size_t length, httplib::DataSink& sink) {
                f->clear();
                f->seekg(std::streamoff(offset));
                std::vector<char> buf(std::min<size_t>(length, size_t(1) << 20));
                f->read(buf.data(), std::streamsize(buf.size()));
                size_t n = size_t(f->gcount());
                if (n == 0) return false;
                return sink.write(buf.data(), n);
            });
    };
    svr.Get(R"(/api/job/([a-z0-9]+)/analytics)", [&](const httplib::Request& req, httplib::Response& res) {
        sendJobFile(req.matches[1], "analytics.json", req, res);
    });
    svr.Get(R"(/api/job/([a-z0-9]+)/manifest)", [&](const httplib::Request& req, httplib::Response& res) {
        sendJobFile(req.matches[1], "manifest.json", req, res);
    });
    svr.Get(R"(/api/job/([a-z0-9]+)/file/([a-z0-9_.\-]+))", [&](const httplib::Request& req, httplib::Response& res) {
        sendJobFile(req.matches[1], req.matches[2], req, res);
    });
    svr.Delete(R"(/api/job/([a-z0-9]+))", [&](const httplib::Request& req, httplib::Response& res) {
        if (!mgr.remove(req.matches[1])) return sendError(res, 404, "no such job");
        sendJson(res, 200, {{"ok", true}});
    });

    // ---- listen ---------------------------------------------------------------------
    if (!svr.bind_to_port(cfg.bind, cfg.port)) {
        std::cerr << "failed to bind " << cfg.bind << ":" << cfg.port << "\n";
        mgr.stop();
        return 1;
    }
    std::cout << "LumaBridge " << toolVersion() << " — http://" << cfg.bind << ":" << cfg.port
              << "  (data: " << cfg.dataDir << ", workers: " << cfg.workers
              << ", auth: " << (cfg.token.empty() ? "OFF" : "token") << ")" << std::endl;
    if (cfg.token.empty() && !isLoopback(cfg.bind))
        std::cerr << "WARNING: listening on " << cfg.bind << " with NO authentication (--insecure)\n";
    std::thread watcher([&] {
        while (!g_shutdown) std::this_thread::sleep_for(std::chrono::milliseconds(200));
        svr.stop();
    });
    svr.listen_after_bind();
    g_shutdown = true;
    watcher.join();
    std::cout << "shutting down: cancelling jobs..." << std::endl;
    mgr.stop();
    return 0;
}

}  // namespace lumabridge
