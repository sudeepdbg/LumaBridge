# Reading the analytics page

Schema `lumabridge.analytics/2`. For **video**, scopes and per-frame tiles describe one representative frame
(`clip.sample_frame`, the middle of the clip); tiles marked "(clip)" cover every frame.

## Input tiles (the SDR source)

| tile | meaning | how it is obtained |
| --- | --- | --- |
| mean luma / median / p95 | brightness on the 0-100% SDR signal scale | measured (BT.709 luma of the encoded signal) |
| colourfulness | BT.709 chroma magnitude; 100% is a fully saturated primary | measured. (v1.2 used HSV saturation, which reported dark colours as highly saturated.) |
| noise floor sigma | random noise level, in 8-bit code values | measured: 25th percentile over 16x16 blocks of the median absolute diagonal detail; texture-robust, capped at ~5 codes |
| compression sigma | compression error level, in 8-bit code values | from the file's own JPEG quantization tables when present; otherwise the measured 8x8-grid step (median over grid lines, minus off-grid control phases) |
| artifact score | 0 clean .. 100 heavy | `100 * min(1, sqrt(noise^2 + compression^2) / 0.04)`; the same quantities drive the restoration strength |
| JPEG quality (file) | IJG quality the file was saved at | recovered from the quantization table; shown only for JPEG sources |
| in sRGB | share of pixels inside the BT.709 gamut | measured (boundary colours count as inside) |

Removed in v1.3 because they were not measurements: *ringing* (a formula of two other tiles), *JPEG quality est.*
(guessed from blocking and noise, even for non-JPEG sources), the ratio-based *blocking* figure, and a noise value
that measured fine texture as noise.

## Output tiles (the HDR result)

| tile | meaning |
| --- | --- |
| MaxCLL / MaxFALL | brightest pixel / frame-average light level, CTA-861.3 (max of R,G,B). For video both the clip and the frame values are measured on the BT.2020 container signal, i.e. what the HDR10 metadata carries, so a frame can never exceed the clip. |
| p50 / p95 / p99 | luminance percentiles in nits |
| contrast max : p1 | brightest pixel divided by the 1st-percentile luminance |
| in target gamut | share of sampled pixels inside the target gamut (measured; must be 100%) |
| beyond BT.709 | share of sampled pixels now outside BT.709, i.e. actually using the wider gamut |
| round-trip dE00 mean / p95 | CIEDE2000 between the source and the HDR result mapped back to SDR. Deliberate look changes (shadow lift, saturation, highlight expansion) raise it: **informational, not pass/fail.** |
| upscale x / engine time | resolution factor / processing time for this frame or still |

## Scopes

* **Histogram (input):** pixel count per 8-bit level for R, G, B and luma. Scaled to the tallest interior bin;
  clipped blacks/whites are flagged as a percentage at the edges instead of flattening the plot.
* **PQ luminance histogram (output):** pixel count per luminance on a log axis from 0.005 to 10,000 nits.
* **Waveform:** horizontal = image column, vertical = level, bright at the top (input: 0-100% signal; output: log nits).
* **RGB parade:** the same per channel.
* **Vectorscope:** standard orientation, Cb to the right and Cr up; boxes are the 75% colour-bar targets computed
  from the BT.709 matrix. Distance from the centre is saturation, angle is hue.
* **CIE 1931:** chromaticity of the pixels against the sRGB triangle and (output) the target gamut triangle.

## Data layout (for anyone drawing these)

The JSON carries `scopes.layout`. Waveform and parade are **column-major**: `index = x * wf_y + level`, level 0 is
darkest. Vectorscope: `index = cb_bin * uv + cr_bin`. CIE: `index = x_bin * cie_xy + y_bin`. The v1.2 UI read the
waveform row-major and drew a dot lattice; `lumabridge selftest` now pins this contract.

*Created using Anthropic Claude. Keep on internal versions until a human has reviewed and verified the content.*
