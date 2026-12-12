// SPDX-License-Identifier: MIT
// LumaBridge — generic resampling (Lanczos-3 and box downsample).
#pragma once

#include "image.hpp"

namespace lumabridge {

// Lanczos-3 resize to an arbitrary target size (sinc-windowed, normalized).
ImageF resizeLanczos(const ImageF& in, int dstWidth, int dstHeight);

// Box-filter downsample/upsample to an arbitrary size (area averaging).
ImageF downsampleBox(const ImageF& in, int dstWidth, int dstHeight);

}  // namespace lumabridge
