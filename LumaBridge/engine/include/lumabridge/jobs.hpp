// SPDX-License-Identifier: MIT
// LumaBridge — the single job runner behind the CLI, batch mode and the server.
//
// One code path means one behaviour: the same settings produce the same
// deliverables, manifest and QC verdict whether launched from a terminal, a
// watch folder, a render-farm task or the web UI.
#pragma once

#include "image.hpp"
#include "manifest.hpp"
#include "pipeline.hpp"
#include "video.hpp"

#include <functional>
#include <string>
#include <vector>

namespace lumabridge {
namespace jobs {

bool isImageExt(const std::string& lowerExtWithoutDot);
bool isVideoExt(const std::string& lowerExtWithoutDot);
std::string lowerExt(const std::string& path);  // "jpg" (no dot, lower-case)

// File names of every artifact, relative to the job's output directory.
struct Naming {
    std::string png, exr, acescct, pfm, analytics, manifest, video;
    static Naming forStem(const std::string& stem, const std::string& videoExt);
    static Naming fixedServerNames(const std::string& videoExt);  // result.png, result.exr, ...
};

struct Spec {
    std::string input;
    std::string outDir;
    Naming names;
    PipelineSettings settings;
    video::VideoOptions video;
    std::string profile = "custom";
    std::string jobId;
    // optional hooks
    std::function<void(const SdrImage&)> onSourceLoaded;                  // stills
    std::function<void(const std::string& stage, float fraction)> onProgress;
    CancelFn cancel;
};

struct Outcome {
    bool ok = false;
    bool cancelled = false;
    std::string error;
    std::string qcStatus = "n/a";     // pass | warn | fail
    std::string manifestPath;
    std::vector<std::string> outputs; // absolute paths of deliverables
    double seconds = 0.0;
    double maxCLL = 0, maxFALL = 0;
    int outW = 0, outH = 0;
    std::string kind;                 // image | video
    std::string sampleAnalytics;      // video: analytics JSON of the sample frame
    // facts for summaries
    int inW = 0, inH = 0, inBits = 8;
    double deltaEMean = 0.0;
    std::string backend;
    double fps = 0.0, durationSec = 0.0;
    long long frames = 0;
};

Outcome runStill(const Spec& spec);
Outcome runVideo(const Spec& spec);
Outcome run(const Spec& spec);  // dispatches on the input extension

}  // namespace jobs
}  // namespace lumabridge
