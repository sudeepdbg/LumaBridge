// SPDX-License-Identifier: MIT
// LumaBridge — enhancement backends.
//
// Two interchangeable implementations per enhancement stage:
//   * classical : self-contained DSP (deblock, bilateral denoise,
//                 edge-directed upsampling) — always available, zero deps
//   * onnx      : ONNX Runtime inference for denoiser / super-resolution
//                 models (compiled when LUMABRIDGE_WITH_ONNX is set and a
//                 model is supplied; silently falls back otherwise)
//
// Both operate on *encoded* (gamma-domain) float images in [0,1].
#pragma once

#include "image.hpp"

#include <memory>
#include <string>
#include <vector>

namespace lumabridge {

// Algorithm choices for the classical backend (ignored by model backends).
struct EnhanceOptions {
    std::string denoiser = "dct";      // dct | bilateral
    std::string upscaler = "lanczos";  // lanczos | edge
};

struct EnhanceBackend {
    virtual ~EnhanceBackend() = default;
    virtual void setOptions(const EnhanceOptions&) {}

    // Remove compression artifacts / sensor noise. strength: 0..1 (0 = off).
    // `deblock` enables the 8x8 compression-grid removal pass.
    // `prior`: compression facts from the container (may be null).
    virtual ImageF denoise(const ImageF& in, double strength, int bits, bool deblock,
                           const CompressionPrior* prior = nullptr) = 0;

    // Upscale by an integer factor (2 or 4).
    virtual ImageF upscale(const ImageF& in, int factor) = 0;

    virtual std::string name() const = 0;
};

// Always-available classical DSP backend.
std::unique_ptr<EnhanceBackend> makeClassicalBackend();

// ONNX backend: returns nullptr when ONNX Runtime support was not compiled in
// or when no compatible model is found in modelsDir. `modelsDir` may contain:
//   denoiser.onnx / upscaler.onnx  + optional .json sidecars (see docs).
std::unique_ptr<EnhanceBackend> makeOnnxBackend(const std::string& modelsDir);

// Selects a backend according to settings.backend ("auto" | "classical" | "onnx").
std::unique_ptr<EnhanceBackend> selectBackend(const std::string& mode,
                                              const std::string& modelsDir);

// Diagnostic report for `lumabridge models`: whether this binary was compiled
// with ONNX support, and for each expected file in modelsDir, whether it exists
// and loads, with its input/output tensor shape when it does. Never throws.
struct ModelDiagnostics {
    bool onnxCompiled = false;
    struct Entry {
        std::string file;
        bool present = false;
        bool loaded = false;
        std::string detail;  // shape/layout on success, the ORT error on failure
    };
    std::vector<Entry> entries;  // denoiser.onnx, upscaler.onnx
};
ModelDiagnostics diagnoseModels(const std::string& modelsDir);

}  // namespace lumabridge
