// SPDX-License-Identifier: MIT
// LumaBridge — pro analytics.
//
// Produces the JSON consumed by both UIs (embedded + Next.js):
//
//   input  : resolution, bit depth, codec hints, per-channel + luma histograms,
//            luma statistics, artifact metrics (blocking, ringing, sharpness,
//            noise sigma, estimated JPEG quality), gamut coverage,
//            waveform / RGB parade / vectorscope / CIE xy scatter buffers
//   output : nits statistics (P1/P50/P95/P99/max), MaxCLL/MaxFALL, contrast
//            ratio, PQ histogram, gamut coverage vs target, tone-map-back
//            fidelity (CIEDE2000), same scope buffers in HDR space
//   process: per-stage timing, backend used, upscale factor
//
// Scope buffers are small 2D grids (rendered as canvas heatmaps by the UIs):
//   waveform/parade  : N_X x N_Y counts of (column bucket, luminance bucket)
//   vectorscope      : N_UV x N_UV counts of (Cb, Cr)
//   cie              : N_XY x N_XY counts of (x, y) chromaticity + gamut info
#pragma once

#include "color.hpp"
#include "image.hpp"
#include "pipeline.hpp"

#include <cstdint>
#include <string>
#include <vector>

namespace lumabridge {
namespace analytics {

constexpr int kWfX = 160;   // waveform/parade horizontal buckets
constexpr int kWfY = 112;   // waveform/parade vertical bins (log-spaced for PQ)
constexpr int kUv = 96;     // vectorscope bins per axis
constexpr int kCieXY = 112; // CIE xy scatter bins per axis
constexpr int kHistIn = 256;
constexpr int kHistPq = 128;

struct Scopes {
    std::vector<uint64_t> waveformY;  // kWfX*kWfY
    std::vector<uint64_t> paradeR, paradeG, paradeB;
    std::vector<uint64_t> vectorscope;  // kUv*kUv
    std::vector<uint64_t> cie;          // kCieXY*kCieXY
    std::vector<uint64_t> histR, histG, histB, histY;   // kHistIn bins (0..1 code value)
    std::vector<uint64_t> histNits;                     // kHistPq log bins (PQ only)
    size_t cieSamples = 0;
    size_t scopeSamples = 0;
    size_t covP3 = 0, covBT2020 = 0, covBT709 = 0;      // gamut membership counts
};

Scopes computeScopes(const ImageF& img, bool isPqEncoded, Gamut gamut,
                     const color::Primaries& prim);

// Full input+output analytics pack as a JSON string (nlohmann::json dump).
std::string buildJson(const SdrImage& src,
                      const PipelineResult& result,
                      const PipelineSettings& settings,
                      const std::vector<StageTrace>& trace);

}  // namespace analytics
}  // namespace lumabridge
