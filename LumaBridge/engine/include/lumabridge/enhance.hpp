// SPDX-License-Identifier: MIT
// LumaBridge — classical restoration building blocks (encoded domain, [0,1]).
//
//   dctDenoise        sliding-window 8x8 DCT shrinkage in an opponent colour
//                     space. Removes JPEG/H.26x blocking, mosquito noise and
//                     sensor noise; threshold is derived from a measured noise
//                     level and a measured 8x8 blockiness, so clean sources pass
//                     through nearly untouched.
//   dequantize        bit-depth reconstruction. Rebuilds a continuous signal from
//                     an 8-bit staircase with a HARD guarantee: every output
//                     sample stays within +/-0.5 source LSB of its input, i.e. the
//                     result re-quantizes to exactly the same 8-bit image. It can
//                     therefore remove banding but can never remove real detail.
//   upscaleLanczos    Lanczos-3 with anti-ringing (halo suppression).
//   sharpenLimited    unsharp mask clamped to the local min/max (no overshoot).
#pragma once

#include "image.hpp"

namespace lumabridge {

struct ArtifactEstimate {
    double noiseSigma = 0.0;   // robust (median) high-frequency noise std, [0,1] units
    double blockiness = 0.0;   // excess (capped) gradient energy on the 8x8 grid, [0,1] units
    double compressionSigma = 0.0;  // blockiness mapped to an RMS error level (what the denoiser uses)
};
ArtifactEstimate estimateArtifacts(const ImageF& im);

// strength 0..1; `useBlockiness` adds the 8x8-grid term (deblocking).
// With a JPEG luma table in `prior`, the result is additionally projected onto the
// quantization constraint set: every aligned 8x8 luma DCT coefficient stays inside
// the interval the JPEG actually encodes, so restoration cannot contradict the file.
ImageF dctDenoise(const ImageF& in, double strength, bool useBlockiness, int sourceBits,
                  const CompressionPrior* prior = nullptr);

// lsb = one source code step in [0,1] units (1/255 for 8-bit).
ImageF dequantize(const ImageF& in, float lsb);

ImageF upscaleLanczos(const ImageF& in, int dw, int dh, float antiRing = -1.0f);  // <0: tuned default

ImageF sharpenLimited(const ImageF& in, float amount);

}  // namespace lumabridge
