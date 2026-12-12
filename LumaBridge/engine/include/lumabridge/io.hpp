// SPDX-License-Identifier: MIT
// LumaBridge — media I/O.
//
//   load   : PNG (8/16-bit), JPEG via stb_image; video frames via ffmpeg wrapper
//   save   : 16-bit PNG (hand-rolled writer over zlib, stb only writes 8-bit),
//            PFM float dump, half-float EXR via tinyexr with ACES metadata
#pragma once

#include "image.hpp"
#include "pipeline.hpp"

#include <string>

namespace lumabridge {
namespace io {

// Decodes any stb-supported still. 8-bit sources are widened to uint16.
SdrImage loadSdr(const std::string& path);

// ---- deliverable writers -------------------------------------------------
// 16-bit RGB PNG. values: [0,1] float code values (e.g. PQ-encoded).
// `hdrPq` writes a cICP chunk (primaries/transfer) so HDR-capable browsers
// tone-map the preview correctly. primariesCode: 9 = BT.2020, 12 = P3-D65.
bool writePng16(const std::string& path, const ImageF& img,
                bool hdrPq = false, int primariesCode = 9);

// Portable float map (linear RGB 1.0 = SDR white).
bool writePfm(const std::string& path, const ImageF& img);

// Half-float EXR. `primariesName` selects the chromaticities attribute:
// "ACES2065-1" (AP0), "ACESAP1", "P3D65", "BT2020", "BT709".
// Extra attributes are written as strings (e.g. mastering info).
bool writeExrHalf(const std::string& path, const ImageF& img,
                  const std::string& primariesName,
                  const std::vector<std::pair<std::string, std::string>>& attributes = {});

}  // namespace io
}  // namespace lumabridge
