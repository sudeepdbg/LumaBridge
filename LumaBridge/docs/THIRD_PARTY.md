# Third-party components

LumaBridge bundles the following single-header libraries in
`engine/third_party/`. All are distributed under permissive licenses and are
reproduced unmodified.

| library            | file                    | license                        | upstream                                        |
| ------------------ | ----------------------- | ------------------------------ | ----------------------------------------------- |
| stb_image          | `stb_image.h`           | MIT / public domain            | https://github.com/nothings/stb                 |
| stb_image_write    | `stb_image_write.h`     | MIT / public domain            | https://github.com/nothings/stb                 |
| TinyEXR            | `tinyexr.h` (v1.0.8)    | BSD 3-Clause                   | https://github.com/syoyo/tinyexr                |
| cpp-httplib        | `httplib.h`             | MIT                            | https://github.com/yhirose/cpp-httplib          |
| nlohmann/json      | `nlohmann/json.hpp` (v3.11.3) | MIT                       | https://github.com/nlohmann/json                |

Runtime (not bundled): zlib (system library, zlib license), FFmpeg/ffprobe
(LGPL/GPL — used as external executables, never linked), optional ONNX Runtime
(MIT) when built with `LUMABRIDGE_WITH_ONNX=ON`.

LumaBridge itself is MIT licensed — see [LICENSE](../LICENSE).
