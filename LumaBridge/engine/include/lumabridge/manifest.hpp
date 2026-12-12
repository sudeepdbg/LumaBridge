// SPDX-License-Identifier: MIT
// LumaBridge — delivery manifests and automated QC.
//
// Every conversion writes `<name>.manifest.json`:
//   * who/what/when: tool version, host, UTC time, profile, full settings
//   * provenance:    SHA-256 + size of the source and of every deliverable
//   * colour spec:   primaries / transfer / matrix / range / mastering display
//   * QC:            machine-readable pass / warn / fail checks, including a
//                    read-back of the finished file (ffprobe) to prove that the
//                    tags, frame count, frame rate and HDR10 SEI are as intended
//
// `lumabridge verify` re-hashes the files listed in a manifest later (after a
// copy to the archive, an Aspera/S3 transfer, ...) to prove they are intact.
#pragma once

#include "pipeline.hpp"
#include "video.hpp"

#include <string>
#include <utility>
#include <vector>

namespace lumabridge {
namespace manifest {

struct QcCheck {
    std::string id;
    std::string status;  // pass | warn | fail | skip
    std::string detail;
};

struct Qc {
    std::vector<QcCheck> checks;
    void add(const std::string& id, const std::string& status, const std::string& detail) {
        checks.push_back({id, status, detail});
    }
    std::string overall() const;  // fail > warn > pass
};

struct ManifestData {
    std::string kind;  // image | video
    std::string jobId;
    std::string profile = "custom";
    std::string inputPath;
    PipelineSettings settings;
    video::VideoOptions videoOptions;
    // deliverables: {absolute path, role}. Names in the manifest are relative to
    // the manifest's own directory.
    std::vector<std::pair<std::string, std::string>> outputs;
    std::string manifestPath;

    // stats
    int inW = 0, inH = 0, outW = 0, outH = 0;
    double maxCLL = 0, maxFALL = 0, pctAtPeak = 0, deltaEMean = 0;
    uint64_t nonFiniteSamples = 0;
    long long framesIn = 0, framesOut = 0;
    std::string backend;
    std::string encoder;
    double seconds = 0.0;

    bool hasVideoInfo = false;
    video::VideoInfo inInfo, outInfo;
    bool hasOutInfo = false;
};

// ---- QC ------------------------------------------------------------------
Qc runStillQc(const SdrImage& src, const PipelineResult& r, const PipelineSettings& s,
              const std::vector<std::string>& outputPaths);
Qc runVideoQc(const ManifestData& d, const video::VideoResult& r);

// ---- manifest ------------------------------------------------------------
std::string build(const ManifestData& d, const Qc& qc);
// Writes the manifest next to the deliverables (atomic). Returns false on I/O error.
bool write(const ManifestData& d, const Qc& qc);

struct VerifyReport {
    bool ok = true;
    std::vector<std::string> lines;
};
// Re-hashes every file listed in `manifestPath`. Files are looked up relative to
// `baseDir` (default: the manifest's directory).
VerifyReport verify(const std::string& manifestPath, const std::string& baseDir = "");

}  // namespace manifest
}  // namespace lumabridge
