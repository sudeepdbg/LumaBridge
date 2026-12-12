// SPDX-License-Identifier: MIT
// LumaBridge — video support via the ffmpeg/ffprobe CLI tools.
//
// Streaming architecture (no intermediate frame files):
//
//   ffmpeg (decode, rgb48le) --pipe--> workers (pipeline) --pipe--> ffmpeg (encode)
//
// * full source resolution and EXACT rational frame rate are preserved
// * audio is stream-copied, container metadata (timecode, tags) is carried
// * the encode is tagged correctly: BT.2020 primaries, PQ transfer, BT.2020nc
//   matrix, limited range, ST 2086 mastering display + CTA-861.3 MaxCLL/FALL
// * inputs that are already HDR are refused (they would be tone-mangled)
// * every ffmpeg invocation is argv-based; file names are never shell-parsed
#pragma once

#include "image.hpp"
#include "pipeline.hpp"

#include <functional>
#include <string>
#include <vector>

namespace lumabridge {
namespace video {

struct VideoInfo {
    int width = 0, height = 0;
    int fpsNum = 24, fpsDen = 1;      // exact rational frame rate
    double fps = 24.0;
    double durationSec = 0.0;
    long long frameCount = 0;         // from container if known, else estimated
    bool hasAudio = false;
    std::string codec;
    std::string pixFmt;
    int bitDepth = 8;
    std::string colorSpace;           // matrix: bt709, bt470bg, bt2020nc, ...
    std::string colorPrimaries;
    std::string colorTransfer;        // bt709, smpte2084, arib-std-b67, ...
    std::string colorRange;           // tv | pc | ""
    std::string fieldOrder;           // progressive | tt | bb | ...
    std::string timecode;             // from stream/format tags if present
    // Filled by probeOutput(): HDR10 static metadata read back from the file
    int cllMax = -1, cllAvg = -1;     // MaxCLL / MaxFALL (-1 = absent)
    bool hasMasteringDisplay = false;
    long long packetCount = -1;       // probeOutput(): decoded-packet count
    bool isHdr() const {
        return colorTransfer == "smpte2084" || colorTransfer == "arib-std-b67";
    }
    bool interlaced() const {
        return !fieldOrder.empty() && fieldOrder != "progressive" && fieldOrder != "unknown";
    }
};

struct VideoOptions {
    std::string codec = "hevc";   // hevc | prores4444xq | prores422hq | dnxhr-hqx
    int crf = 14;                 // hevc: visually-lossless mastering default
    std::string preset = "medium";
    int bitrateKbps = 0;          // >0 switches hevc to ABR
    int workers = 0;              // frames in flight (0 = auto, memory-aware)
    bool copyAudio = true;
    bool forceSource = false;     // override source colour-space guards (HDR / wide-gamut / interlaced-unknown)
    int maxFrames = 0;            // >0: process only the first N frames (proxy/test)
};

struct VideoResult {
    long long framesIn = 0;
    long long framesOut = 0;
    double maxCLL = 0.0;
    double maxFALL = 0.0;         // max over frames of the per-frame average
    uint64_t nonFiniteSamples = 0;
    double pctAtPeakMax = 0.0;
    int outWidth = 0, outHeight = 0;
    std::string encoder;          // human readable encoder description
    std::string encodeLog;        // ffmpeg stderr (kept for diagnostics)
    std::string sampleAnalyticsJson;  // analytics pack of the middle frame (UI / reports)
    long long sampleFrame = -1;
    double sampleMaxCLL = 0.0, sampleMaxFALL = 0.0;  // light levels of that frame, container-referred
    double seconds = 0.0;
};

bool ffmpegAvailable();                 // ffmpeg + ffprobe on PATH
VideoInfo probe(const std::string& path);

// Probes an arbitrary output file for the QC stage (same struct).
VideoInfo probeOutput(const std::string& path);

using VideoProgressFn = std::function<void(long long done, long long total)>;

// Converts `input` into an HDR master at `output`. Throws lumabridge::Error
// (or Cancelled) on failure; on failure the partial output is removed.
VideoResult convert(const std::string& input, const std::string& output,
                    const PipelineSettings& settings, const VideoOptions& options,
                    const VideoProgressFn& progress = nullptr,
                    const CancelFn& cancel = nullptr,
                    const std::string& workDir = "");

// Applies a --key value for video options. Returns false + err on bad input.
bool applyVideoOption(VideoOptions& o, const std::string& key, const std::string& value,
                      std::string& err);

}  // namespace video
}  // namespace lumabridge
