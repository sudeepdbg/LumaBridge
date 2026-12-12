// SPDX-License-Identifier: MIT
#pragma once

#include "pipeline.hpp"
#include "video.hpp"

#include <cstdint>
#include <string>

namespace lumabridge {

struct ServerConfig {
    int port = 8099;
    std::string bind = "127.0.0.1";   // loopback by default; see `token`
    std::string dataDir = "data";
    std::string uiPath = "ui/embedded/index.html";
    std::string token;                // API bearer token; REQUIRED for non-loopback binds
    bool allowInsecure = false;       // permit a non-loopback bind without a token
    int workers = 1;                  // concurrent jobs
    int queueLimit = 64;              // pending jobs before 429
    int retentionHours = 0;           // delete finished jobs after N hours (0 = keep)
    uint64_t maxUploadBytes = 16ull << 30;
    std::string corsOrigin;           // "" = no CORS headers (same-origin only)
    PipelineSettings defaultSettings; // server-wide defaults a request may override
    video::VideoOptions defaultVideo;
    std::string defaultProfile = "default";
};

// Runs the HTTP API + UI server (blocking until SIGINT/SIGTERM). Returns an exit code.
int serve(const ServerConfig& cfg);

}  // namespace lumabridge
