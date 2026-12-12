// SPDX-License-Identifier: MIT
// LumaBridge — ONNX Runtime enhancement backend.
//
// Compiled only when CMake option LUMABRIDGE_WITH_ONNX is ON and the onnxruntime
// C++ package is available (set ONNXRUNTIME_DIR to a prebuilt distribution or
// install the `libonnxruntime-dev` package). Without it, this file compiles to
// stubs and the engine falls back to the classical DSP backend.
//
// Expected models in modelsDir (all optional; missing ones just disable the
// corresponding stage):
//   denoiser.onnx   input  float32 RGB  [1,3,H,W] (NCHW) or [1,H,W,3] (NHWC),
//                   values 0..1; output same shape/layout.
//   upscaler.onnx   same contract; spatial output = scale x input.
// Optional per-model sidecar JSON (denoiser.json / upscaler.json):
//   {"layout":"NCHW","range":[0,1],"scale":4,"tile":512}
// Any compatible Real-ESRGAN/ESPCN-style denoiser or SR network works.
#include "backend.hpp"

#ifdef LUMABRIDGE_WITH_ONNX
#include <onnxruntime_cxx_api.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <cmath>
#include <fstream>
#include "util.hpp"
#include <thread>

namespace lumabridge {

namespace {

struct ModelSpec {
    std::string layout = "NCHW";
    double lo = 0.0, hi = 1.0;
    int scale = 1;
    int tile = 512;
};

struct LoadedModel {
    std::unique_ptr<Ort::Session> session;
    std::string inName, outName;
    ModelSpec spec;
    int inC = 3;
};

bool readSpec(const std::string& jsonPath, ModelSpec& spec) {
    std::ifstream f(jsonPath);
    if (!f) return false;
    try {
        nlohmann::json j = nlohmann::json::parse(f);
        if (j.contains("layout")) spec.layout = j["layout"].get<std::string>();
        if (j.contains("scale")) spec.scale = j["scale"].get<int>();
        if (j.contains("tile")) spec.tile = j["tile"].get<int>();
        if (j.contains("range") && j["range"].is_array() && j["range"].size() == 2) {
            spec.lo = j["range"][0].get<double>();
            spec.hi = j["range"][1].get<double>();
        }
        return true;
    } catch (...) {
        return false;
    }
}

std::unique_ptr<LoadedModel> loadModel(Ort::Env& env, const std::string& path) {
    try {
        Ort::SessionOptions opts;
        opts.SetIntraOpNumThreads(int(std::thread::hardware_concurrency()));
        opts.SetGraphOptimizationLevel(GraphOptimizationLevel::ORT_ENABLE_ALL);
        auto s = std::make_unique<Ort::Session>(env, path.c_str(), opts);
        auto m = std::make_unique<LoadedModel>();
        m->session = std::move(s);
        Ort::AllocatorWithDefaultOptions alloc;
        auto inName = m->session->GetInputNameAllocated(0, alloc);
        auto outName = m->session->GetOutputNameAllocated(0, alloc);
        m->inName = inName.get();
        m->outName = outName.get();
        readSpec(path.substr(0, path.size() - 5) + ".json", m->spec);
        return m;
    } catch (const Ort::Exception&) {
        return nullptr;
    }
}

// Tiled inference with feathered blending on overlap margins.
ImageF runModel(LoadedModel& m, const ImageF& in, int outScale) {
    const int C = 3;
    const int tile = std::max(64, m.spec.tile);
    const int overlap = std::min(32, tile / 8);
    const int step = tile - 2 * overlap;
    ImageF acc(in.width * outScale, in.height * outScale);
    ImageF wsum(acc.width, acc.height);
    for (int ty = 0; ty < in.height; ty += step) {
        for (int tx = 0; tx < in.width; tx += step) {
            int x0 = std::max(0, tx - overlap), y0 = std::max(0, ty - overlap);
            int x1 = std::min(in.width, tx + step + overlap);
            int y1 = std::min(in.height, ty + step + overlap);
            int tw = x1 - x0, th = y1 - y0;
            if (tw <= 0 || th <= 0) continue;
            std::vector<float> input(size_t(tw) * th * C);
            if (m.spec.layout == "NHWC") {
                for (int y = 0; y < th; ++y)
                    for (int x = 0; x < tw; ++x)
                        for (int c = 0; c < C; ++c)
                            input[(size_t(y) * tw + x) * C + c] =
                                (in.at(x0 + x, y0 + y, c) - float(m.spec.lo)) /
                                float(m.spec.hi - m.spec.lo);
            } else {
                for (int c = 0; c < C; ++c)
                    for (int y = 0; y < th; ++y)
                        for (int x = 0; x < tw; ++x)
                            input[(size_t(c) * th + y) * tw + x] =
                                (in.at(x0 + x, y0 + y, c) - float(m.spec.lo)) /
                                float(m.spec.hi - m.spec.lo);
            }
            std::vector<int64_t> shape = m.spec.layout == "NHWC"
                                             ? std::vector<int64_t>{1, th, tw, C}
                                             : std::vector<int64_t>{1, C, th, tw};
            auto mem = Ort::MemoryInfo::CreateCpu(OrtArenaAllocator, OrtMemTypeDefault);
            Ort::Value tensor = Ort::Value::CreateTensor<float>(
                mem, input.data(), input.size(), shape.data(), shape.size());
            const char* ins[] = {m.inName.c_str()};
            const char* outs[] = {m.outName.c_str()};
            auto outputs = m.session->Run(Ort::RunOptions{nullptr}, ins, &tensor, 1, outs, 1);
            if (outputs.empty() || !outputs[0].IsTensor()) continue;
            auto info = outputs[0].GetTensorTypeAndShapeInfo();
            auto oshape = info.GetShape();
            int64_t count = info.GetElementCount();
            const float* od = outputs[0].GetTensorMutableData<float>();
            int oh = int(oshape[oshape.size() - 2]);
            int ow = int(oshape[oshape.size() - 1]);
            if (m.spec.layout == "NHWC") {
                oh = int(oshape[1]); ow = int(oshape[2]);
            } else {
                oh = int(oshape[2]); ow = int(oshape[3]);
            }
            (void)count;
            if (ow <= 0 || oh <= 0) continue;
            const double oLo = m.spec.lo, oHi = m.spec.hi;
            // full 3-channel paste with feather weights
            int gx0 = x0 * outScale, gy0 = y0 * outScale;
            for (int y = 0; y < th * outScale; ++y) {
                for (int x = 0; x < tw * outScale; ++x) {
                    int ax = gx0 + x, ay = gy0 + y;
                    if (ax >= acc.width || ay >= acc.height) continue;
                    int sx = int(int64_t(x) * ow / (tw * outScale));
                    int sy = int(int64_t(y) * oh / (th * outScale));
                    sx = std::min(sx, ow - 1);
                    sy = std::min(sy, oh - 1);
                    // feather near tile borders (max 1.0 inside, ramp outside)
                    double fx = 1.0, fy = 1.0;
                    if (overlap > 0) {
                        fx = std::min(1.0, double(x) / (overlap * outScale));
                        fx = std::min(fx, std::min(1.0, double(tw * outScale - 1 - x) / (overlap * outScale)));
                        fy = std::min(1.0, double(y) / (overlap * outScale));
                        fy = std::min(fy, std::min(1.0, double(th * outScale - 1 - y) / (overlap * outScale)));
                    }
                    double wgt = std::max(1e-4, fx * fy);
                    for (int c = 0; c < C; ++c) {
                        double v;
                        if (m.spec.layout == "NHWC")
                            v = od[(size_t(sy) * ow + sx) * C + c] * oHi + oLo;
                        else
                            v = od[(size_t(c) * oh + sy) * ow + sx] * oHi + oLo;
                        acc.at(ax, ay, c) += float(v * wgt);
                        if (c == 0) wsum.at(ax, ay, 0) += float(wgt);
                    }
                }
            }
        }
    }
    ImageF out(acc.width, acc.height);
    for (size_t i = 0; i < acc.px.size(); i += 3) {
        float wgt = std::max(1e-4f, wsum.px[i]);
        out.px[i] = acc.px[i] / wgt;
        out.px[i + 1] = acc.px[i + 1] / wgt;
        out.px[i + 2] = acc.px[i + 2] / wgt;
    }
    return out;
}

class OnnxBackend final : public EnhanceBackend {
public:
    explicit OnnxBackend(const std::string& modelsDir)
        : env_(ORT_LOGGING_LEVEL_WARNING, "lumabridge") {
        denoiser_ = loadModel(env_, modelsDir + "/denoiser.onnx");
        upscaler_ = loadModel(env_, modelsDir + "/upscaler.onnx");
        ok_ = denoiser_ || upscaler_;
    }
    bool ready() const { return ok_; }

    ImageF denoise(const ImageF& in, double strength, int /*bits*/, bool /*deblock*/,
                   const CompressionPrior* /*prior*/) override {
        if (!denoiser_ || strength <= 0.0) return in;
        ImageF out = runModel(*denoiser_, in, 1);
        for (size_t i = 0; i < out.px.size(); ++i)
            out.px[i] = float(in.px[i] * (1.0 - strength) + out.px[i] * strength);
        return out;
    }

    ImageF upscale(const ImageF& in, int /*step*/) override {
        if (!upscaler_) return in;
        return runModel(*upscaler_, in, std::max(1, upscaler_->spec.scale));
    }

    std::string name() const override { return "onnx"; }

private:
    Ort::Env env_;
    std::unique_ptr<LoadedModel> denoiser_, upscaler_;
    bool ok_ = false;
};

}  // anonymous namespace

std::unique_ptr<EnhanceBackend> makeOnnxBackend(const std::string& modelsDir) {
    auto b = std::make_unique<OnnxBackend>(modelsDir);
    if (!b->ready()) return nullptr;
    return b;
}

}  // namespace lumabridge

namespace lumabridge {
ModelDiagnostics diagnoseModels(const std::string& modelsDir) {
    ModelDiagnostics d;
    d.onnxCompiled = true;
    Ort::Env env(ORT_LOGGING_LEVEL_ERROR, "lumabridge-diagnose");
    for (const char* name : {"denoiser.onnx", "upscaler.onnx"}) {
        ModelDiagnostics::Entry e;
        e.file = name;
        std::string path = modelsDir + "/" + name;
        e.present = fileExists(path);
        if (e.present) {
            try {
                Ort::SessionOptions opts;
                Ort::Session session(env, path.c_str(), opts);
                Ort::AllocatorWithDefaultOptions alloc;
                auto inName = session.GetInputNameAllocated(0, alloc);
                auto outName = session.GetOutputNameAllocated(0, alloc);
                auto ishape = session.GetInputTypeInfo(0).GetTensorTypeAndShapeInfo().GetShape();
                auto oshape = session.GetOutputTypeInfo(0).GetTensorTypeAndShapeInfo().GetShape();
                auto shapeStr = [](const std::vector<int64_t>& sh) {
                    std::string s = "[";
                    for (size_t i = 0; i < sh.size(); ++i) s += (i ? "," : "") + std::to_string(sh[i]);
                    return s + "]";
                };
                ModelSpec spec;
                bool hasSidecar = readSpec(path.substr(0, path.size() - 5) + ".json", spec);
                e.loaded = true;
                e.detail = "input '" + std::string(inName.get()) + "' " + shapeStr(ishape) +
                          " -> output '" + outName.get() + "' " + shapeStr(oshape) +
                          "; layout=" + spec.layout + " range=[" + std::to_string(spec.lo) + "," +
                          std::to_string(spec.hi) + "] scale=" + std::to_string(spec.scale) +
                          (hasSidecar ? "" : " (no sidecar .json, using defaults)");
            } catch (const Ort::Exception& ex) {
                e.loaded = false;
                e.detail = std::string("failed to load: ") + ex.what();
            }
        } else {
            e.detail = "not found";
        }
        d.entries.push_back(std::move(e));
    }
    return d;
}
}  // namespace lumabridge

#else  // !LUMABRIDGE_WITH_ONNX

namespace lumabridge {
std::unique_ptr<EnhanceBackend> makeOnnxBackend(const std::string&) { return nullptr; }
ModelDiagnostics diagnoseModels(const std::string&) {
    ModelDiagnostics d;
    d.onnxCompiled = false;
    return d;
}
}  // namespace lumabridge

#endif

namespace lumabridge {
std::unique_ptr<EnhanceBackend> selectBackend(const std::string& mode,
                                              const std::string& modelsDir) {
    if (mode == "classical") return makeClassicalBackend();
    if (mode == "onnx" || mode == "auto") {
        if (auto b = makeOnnxBackend(modelsDir)) return b;
        if (mode == "onnx") return nullptr;  // explicit onnx requested but unavailable
    }
    return makeClassicalBackend();
}
}  // namespace lumabridge
