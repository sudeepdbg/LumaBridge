// SPDX-License-Identifier: MIT
// LumaBridge — floating-point image model shared by every pipeline stage.
//
// All stages exchange ImageF (interleaved RGB float32). Bit-depth expansion
// from 8/16-bit integer sources happens at load time: the pipeline never
// quantizes below float32; deliverables are written as 16-bit half EXR or
// 16-bit PNG.
#pragma once

#include <cstdint>
#include <stdexcept>
#include <string>
#include <vector>

namespace lumabridge {

// Floating-point raster, interleaved RGB, 3 channels.
// Value range is stage-dependent: encoded (0..1) or linear nits after the
// inverse tone map (see pipeline.hpp for the stage contract).
struct ImageF {
    int width = 0;
    int height = 0;
    std::vector<float> px;  // size = width * height * 3

    ImageF() = default;
    ImageF(int w, int h) : width(w), height(h), px(size_t(w) * h * 3, 0.0f) {}

    void allocate(int w, int h) {
        width = w;
        height = h;
        px.assign(size_t(w) * h * 3, 0.0f);
    }
    bool empty() const { return px.empty(); }

    float& at(int x, int y, int c) { return px[(size_t(y) * width + x) * 3 + c]; }
    float  at(int x, int y, int c) const { return px[(size_t(y) * width + x) * 3 + c]; }
    float* row(int y) { return px.data() + size_t(y) * width * 3; }
    const float* row(int y) const { return px.data() + size_t(y) * width * 3; }

    size_t pixelCount() const { return size_t(width) * height; }
    size_t sampleCount() const { return px.size(); }
};

// Compression facts read from the file itself (JPEG quantization tables).
struct CompressionPrior {
    double sigmaLuma = 0.0;    // expected quantization-noise std, [0,1] units; 0 = unknown
    double sigmaChroma = 0.0;
    bool hasLumaTable = false;
    uint16_t lumaQ[64] = {0};  // luma quantizer steps, natural (row-major) order
};

// Integer source as loaded from disk (PNG 8/16-bit, JPEG).
struct SdrImage {
    int width = 0;
    int height = 0;
    int bits = 8;                 // source container depth (8 or 16)
    std::vector<uint16_t> px;     // interleaved RGB, 3 channels, full 0..65535
    std::string source;           // original filename or descriptor
    std::string codec;            // png / jpeg / video-frame
    bool isVideoFrame = false;
    CompressionPrior prior;       // what the container tells us about its compression
};

struct StageTrace {
    std::string name;
    std::string backend;   // classical | onnx
    double ms = 0.0;
};

// CLI/backend error type.
struct Error : std::runtime_error {
    using std::runtime_error::runtime_error;
};

}  // namespace lumabridge
