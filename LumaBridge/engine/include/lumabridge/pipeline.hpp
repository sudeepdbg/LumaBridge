// SPDX-License-Identifier: MIT
// LumaBridge — pipeline contract.
//
// Stage flow (see docs/PIPELINE.md for the full rationale):
//   1. artifact removal      : deblock + adaptive denoise (8-bit source, encoded domain)
//   2. upscale               : edge-directed resampler or ONNX SR model, to <= 4K
//   3. linearize             : sRGB/BT.709 EOTF -> float32 linear (bit depth: 8 -> fp32 >= 16-bit)
//   4. inverse tone map      : SDR display linear -> HDR luminance (nits), highlight expansion,
//                              shadow lift, highlight desaturation
//   5. chroma expansion      : saturation boost + hue-preserving gamut fit into target gamut
//   6. encode deliverables   : PQ (16-bit PNG), ACES2065-1 linear AP0 (half EXR),
//                              optional ACEScct AP1 (half EXR)
//   7. analytics             : input/output scopes, MaxCLL/MaxFALL, fidelity dE2000
//
// The pipeline is deterministic: identical input + settings produce
// bit-identical output regardless of thread count.
#pragma once

#include "image.hpp"

#include <functional>
#include <string>
#include <vector>

namespace lumabridge {

enum class Gamut { P3D65, BT2020 };
enum class Transfer { SRGB, BT709 };  // assumed SDR source transfer

// How SDR luminance is mapped into HDR luminance.
//   Expand : SDR 100% white is stretched toward the target peak through a
//            continuous shoulder (look-oriented "HDR-ification").
//   Bt2408 : SDR 100% white lands exactly on reference white (203 nits),
//            linear gain, no highlight expansion. This is the BT.2408
//            direct-mapping used for legacy/archive and compliance-sensitive
//            conversions: graphics, subtitles and logos stay at diffuse white.
enum class ItmMode { Expand, Bt2408 };

// What the ACES2065-1 EXR contains.
//   Scene   : SCENE-REFERRED. The HDR picture is taken back through the inverse
//             ACES 2.0 tone scale for the target peak, so 0.18 is mid grey and
//             highlights are open-ended scene-linear. Viewed through an ACES
//             output transform of the same peak it reproduces the HDR master's
//             luminance. This is what grading/VFX pipelines expect.
//   Display : display-referred linear light / reference white, in AP0 primaries
//             (v1.x behaviour; NOT scene-referred — do not feed it to an ACES
//             viewing pipeline without an inverse output transform).
enum class AcesMode { Scene, Display };

struct PipelineSettings {
    // HDR target (configurable)
    int    targetPeakNits    = 1000;    // 480..4000
    double referenceWhiteNits = 203.0; // BT.2408 reference white
    Gamut gamut              = Gamut::P3D65;
    Transfer sourceTransfer  = Transfer::SRGB;
    ItmMode itmMode          = ItmMode::Expand;
    AcesMode acesMode        = AcesMode::Scene;

    // Deliverables
    bool writeAces2065_1 = true;        // AP0 linear half EXR
    bool writeAcescct    = false;       // AP1 ACEScct half EXR (grading copy)
    bool writePqPng      = true;        // 16-bit PQ PNG (display master preview)
    bool writePfm        = false;       // linear float debug dump

    // Enhancer strength
    double denoiseStrength = 0.6;       // 0..1 (0 = off)
    bool   deblock         = true;
    int    upscaleFactor   = 4;         // 1 (none), 2 or 4
    int    targetLongEdge  = 3840;      // cap for the long edge

    // Restoration algorithms (classical backend)
    std::string denoiser   = "dct";     // dct: sliding-window DCT shrinkage | bilateral (v1.0)
    std::string upscaler   = "lanczos"; // lanczos: anti-ringing Lanczos-3 | edge (v1.0)
    bool   dequantize      = true;      // 8-bit -> high-bit-depth de-contouring (see enhance.hpp)
    double sharpen         = 0.0;       // 0..1 overshoot-free detail recovery after upscale

    // Inverse tone map shaping
    double shadowLift      = 0.20;      // 0..1
    double satExpand       = 1.10;      // chroma expansion factor (1 = off)
    double highlightDesat  = 0.35;      // 0..1, highlight desaturation toward white

    // Backend
    std::string backend    = "auto";    // auto | classical | onnx
    std::string modelsDir  = "models";
    int  onnxTile          = 384;
    int  onnxOverlap       = 16;

    // Execution
    int  threads           = 0;         // 0 = global default
    bool computeFidelity   = true;      // CIEDE2000 round trip (skip for video)
    // Emit pqEncoded in BT.2020 container primaries even when the target
    // gamut is P3-D65 (required for HDR10 video: CTA-861 / BT.2100 signal
    // BT.2020 primaries, the P3 volume is carried inside it).
    bool pqInBt2020Container = false;

    std::string gamutName() const { return gamut == Gamut::P3D65 ? "P3-D65" : "BT.2020"; }
    std::string acesName() const { return acesMode == AcesMode::Scene ? "scene" : "display"; }
    std::string itmName() const { return itmMode == ItmMode::Bt2408 ? "bt2408" : "expand"; }
};

struct PipelineProgress {
    std::string stage;      // load | deblock | denoise | upscale | linearize | itm |
                            // chroma | encode | analytics | done
    float fraction = 0.0f;  // 0..1 overall
    std::string detail;
};

using ProgressFn = std::function<void(const PipelineProgress&)>;
// Polled between stages; return true to abort (runPipeline throws Cancelled).
using CancelFn = std::function<bool()>;

struct Cancelled : Error {
    Cancelled() : Error("cancelled") {}
};

struct FidelityReport {
    double deltaEMean = 0.0;
    double deltaEP95  = 0.0;
    double deltaEMax  = 0.0;
};

struct PipelineResult {
    // Deliverable-ready rasters
    ImageF pqEncoded;        // [0,1] PQ code values                  -> 16-bit PNG
    ImageF acesAP0;          // linear AP0 (ACES2065-1)               -> half EXR
    ImageF acescctAP1;       // ACEScct-encoded AP1                   -> half EXR (optional)
    ImageF targetLinear;     // linear nits, target gamut

    // Metadata. maxCLL / maxFALL follow CTA-861.3: the "light level" of a
    // pixel is max(R,G,B) in linear nits, MaxFALL is the frame average of it.
    double maxCLL  = 0.0;    // nits
    double maxFALL = 0.0;    // nits
    double maxLumaNits = 0.0;  // peak of Y (informational)
    int    outputWidth = 0, outputHeight = 0;
    int    inputWidth = 0, inputHeight = 0;
    int    inputBits = 8;

    // QC counters
    uint64_t nonFiniteSamples = 0;  // NaN/Inf found in the HDR raster (must be 0)
    double   pctAtPeak = 0.0;       // % of pixels whose maxRGB sits at the target peak

    FidelityReport fidelity;
    std::vector<StageTrace> trace;
    std::string backendUsed;  // classical | onnx (mixed stages -> per-stage in trace)
};

struct EnhanceBackend;  // backend.hpp

// Stages 1-2 (+ bit-depth reconstruction) only: restored, upscaled SDR image in
// the encoded domain [0,1]. Used by runPipeline and by `lumabridge restore`.
// `encOut` (optional) receives the untouched source as float.
ImageF enhanceSdr(const SdrImage& src, const PipelineSettings& s, EnhanceBackend* backend,
                  std::vector<StageTrace>& trace, const ProgressFn& progress = nullptr,
                  const CancelFn& cancel = nullptr, ImageF* encOut = nullptr);

// Output raster size the pipeline will produce for a given source size.
void computeOutputSize(int srcW, int srcH, const PipelineSettings& s, int& outW, int& outH);

// Runs the full pipeline. Throws lumabridge::Error on failure and
// lumabridge::Cancelled when `cancel` fires. `sharedBackend` lets batch/video
// callers create the (possibly expensive) ONNX session once and reuse it for
// every frame; when null a backend is selected from the settings.
PipelineResult runPipeline(const SdrImage& src, const PipelineSettings& s,
                           const ProgressFn& progress = nullptr,
                           const CancelFn& cancel = nullptr,
                           EnhanceBackend* sharedBackend = nullptr);

}  // namespace lumabridge
