// SPDX-License-Identifier: GPL-3.0-or-later
// Derived from Free Riders Recompiled (src/pose_mediapipe_onnx.cpp and src/pose_estimator_onnx.cpp,
// commit e2ea76b3), Copyright (C) 2026 YuutaTsubasa, knuckleslee and the Free Riders Recompiled
// contributors, licensed GPL-3.0-or-later. https://github.com/YuutaTsubasa/Free-Riders-Recompiled
// Modified for RecompArch (Dec 2026, batch 14): ONNX Runtime is loaded here at run time (dlopen /
// LoadLibrary from the pose folder, ORT_API_MANUAL_INIT) instead of being linked, so a program
// that never uses the camera never loads it; only the MediaPipe models (no RTMPose); the folder
// comes from pose_onnx.h; RecompArch's environment variables (RECOMP_POSE_*); camera_gate.h.
#include "motion/pose_onnx.h"
#include "motion/camera_gate.h"
#include "motion/pose_mediapipe.h"
#ifndef _WIN32
#include "platform/self_path.h"
#endif

#define ORT_API_MANUAL_INIT
#include <onnxruntime_cxx_api.h>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <stdexcept>
#include <string>
#include <vector>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#else
#include <dlfcn.h>
#endif

namespace motion
{
namespace
{
std::mutex s_lock;
std::filesystem::path s_folder;
std::atomic<bool> s_loaded{false};
const OrtApi* s_api = nullptr;

std::filesystem::path ProgramFolder()
{
#ifdef _WIN32
    std::wstring name(32768, L'\0');
    const DWORD n = GetModuleFileNameW(nullptr, name.data(), DWORD(name.size()));
    if (!n || n >= name.size()) return {};
    name.resize(n);
    return std::filesystem::path(name).parent_path();
#else
    return Platform_SelfPath().parent_path();
#endif
}

// ONNX Runtime's API table, from the library loaded once (null: why says why).
const OrtApi* LoadRuntime(const std::filesystem::path& folder, std::string& why)
{
    static std::mutex loadLock;
    std::lock_guard g(loadLock);
    if (s_api) return s_api;
    CameraGate::Note(CameraStep::load_runtime);
    using GetApiBase = const OrtApiBase*(ORT_API_CALL*)();
    GetApiBase getBase = nullptr;
#ifdef _WIN32
    // by its full path: Windows has an older onnxruntime.dll of its own (Windows ML) in System32
    const std::filesystem::path dll = folder / "onnxruntime.dll";
    HMODULE lib = LoadLibraryExW(dll.c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
    if (!lib)
    {
        why = "ONNX Runtime not found: " + dll.string();
        return nullptr;
    }
    getBase = (GetApiBase)GetProcAddress(lib, "OrtGetApiBase");
#else
#ifdef __ANDROID__
    const std::string so = "libonnxruntime.so";   // (the app's native library folder)
#else
    const std::string so = (folder / "libonnxruntime.so.1").string();
#endif
    void* lib = dlopen(so.c_str(), RTLD_NOW | RTLD_LOCAL);
    if (!lib)
    {
        const char* e = dlerror();
        why = "ONNX Runtime not found: " + so + (e ? std::string(" (") + e + ")" : "");
        return nullptr;
    }
    getBase = (GetApiBase)dlsym(lib, "OrtGetApiBase");
#endif
    s_loaded = true;
    const OrtApiBase* base = getBase ? getBase() : nullptr;
    const OrtApi* api = base ? base->GetApi(ORT_API_VERSION) : nullptr;
    if (!api)
    {
        why = "ONNX Runtime doesn't offer API version " + std::to_string(ORT_API_VERSION);
        return nullptr;
    }
    Ort::InitApi(api);
    s_api = api;
    CameraLogf("pose: ONNX Runtime %s loaded\n", base->GetVersionString());
    return s_api;
}

Ort::SessionOptions Options()
{
    Ort::SessionOptions options;
    // one thread: this runs beside the game, which wants the cores
    options.SetIntraOpNumThreads(1);
    options.SetInterOpNumThreads(1);
    options.SetGraphOptimizationLevel(GraphOptimizationLevel::ORT_ENABLE_ALL);
    return options;
}

Ort::Session LoadModel(Ort::Env& env, const std::filesystem::path& file)
{
    CameraGate::Note(CameraStep::load_model);
#ifdef _WIN32
    return Ort::Session(env, file.wstring().c_str(), Options());
#else
    return Ort::Session(env, file.string().c_str(), Options());
#endif
}

// A model with the pinned tensor contract checked before a camera picture goes into it.
class PoseNetwork
{
public:
    PoseNetwork(Ort::Session session, std::vector<int64_t> shape, std::vector<std::vector<int64_t>> outputs)
        : m_session(std::move(session)), m_shape(std::move(shape)), m_outputShapes(std::move(outputs))
    {
        if (m_session.GetInputCount() != 1) throw std::runtime_error("pose model input count");
        const auto info = m_session.GetInputTypeInfo(0);
        const auto tensor = info.GetTensorTypeAndShapeInfo();
        if (tensor.GetElementType() != ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT || tensor.GetShape() != m_shape)
            throw std::runtime_error("pose model input shape/type");
        Ort::AllocatorWithDefaultOptions allocator;
        m_input = m_session.GetInputNameAllocated(0, allocator).get();
        for (const auto& wanted : m_outputShapes)
        {
            std::string name;
            for (size_t n = 0; n < m_session.GetOutputCount(); ++n)
            {
                const auto type = m_session.GetOutputTypeInfo(n);
                const auto candidate = type.GetTensorTypeAndShapeInfo();
                if (candidate.GetElementType() == ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT && candidate.GetShape() == wanted)
                {
                    if (!name.empty()) throw std::runtime_error("ambiguous pose model output");
                    name = m_session.GetOutputNameAllocated(n, allocator).get();
                }
            }
            if (name.empty()) throw std::runtime_error("missing pose model output");
            m_outputs.push_back(std::move(name));
        }
    }
    std::vector<Ort::Value> Run(std::vector<float>& data)
    {
        size_t expected = 1;
        for (const auto d : m_shape) expected *= size_t(d);
        if (data.size() != expected) throw std::runtime_error("pose input buffer size");
        auto memory = Ort::MemoryInfo::CreateCpu(OrtArenaAllocator, OrtMemTypeDefault);
        auto input = Ort::Value::CreateTensor<float>(memory, data.data(), data.size(), m_shape.data(), m_shape.size());
        const char* inputName = m_input.c_str();
        std::vector<const char*> names;
        for (const auto& n : m_outputs) names.push_back(n.c_str());
        auto values = m_session.Run(Ort::RunOptions{nullptr}, &inputName, &input, 1, names.data(), names.size());
        for (size_t i = 0; i < values.size(); ++i)
            if (!values[i].IsTensor() || values[i].GetTensorTypeAndShapeInfo().GetShape() != m_outputShapes[i])
                throw std::runtime_error("pose output shape changed");
        return values;
    }

private:
    Ort::Session m_session;
    std::vector<int64_t> m_shape;
    std::vector<std::vector<int64_t>> m_outputShapes;
    std::string m_input;
    std::vector<std::string> m_outputs;
};

class MediaPipePose final : public PoseEstimator
{
public:
    MediaPipePose(Ort::Env env, const std::filesystem::path& folder)
        : m_env(std::move(env)),
          m_pose(LoadModel(m_env, folder / "pose_estimation_mediapipe_2023mar.onnx"), {1, 256, 256, 3}, {{1, 195}, {1, 1}, {1, 117}}),
          m_detector(LoadModel(m_env, folder / "person_detection_mediapipe_2023mar.onnx"), {1, 3, 224, 224}, {{1, 2254, 12}, {1, 2254, 1}})
    {
        if (const char* text = std::getenv("RECOMP_POSE_CONFIDENCE"))
        {
            char* end = nullptr;
            const float v = std::strtof(text, &end);
            if (end != text && *end == '\0' && v > 0 && v < 1) m_threshold = v;
        }
    }
    bool Estimate(const PoseImage& frame, PoseLandmarks& landmarks) override
    {
        if (!frame.width || !frame.height || frame.bgra.size() / 4 < size_t(frame.width) * frame.height) return false;
        if (frame.width != m_width || frame.height != m_height)
        {
            m_region.reset();
            m_width = frame.width, m_height = frame.height;
        }
        try
        {
            if (!m_region)
            {
                // nobody tracked: the detector looks at the whole picture
                const PoseRegion full{frame.width / 2.0f, frame.height / 2.0f, std::max(frame.width, frame.height) / 2.0f, 0};
                auto pixels = MediaPipeInput(frame, full, true);
                auto values = m_detector.Run(pixels);
                m_region = DecodePerson({values[0].GetTensorData<float>(), kPersonAnchors * 12},
                                        {values[1].GetTensorData<float>(), kPersonAnchors}, frame.width, frame.height, m_threshold);
                if (!m_region) return false;
            }
            auto pixels = MediaPipeInput(frame, *m_region, false);
            auto values = m_pose.Run(pixels);
            std::optional<PoseRegion> next;
            const bool found = DecodeMediaPipe({values[0].GetTensorData<float>(), 195}, {values[2].GetTensorData<float>(), 117},
                                               values[1].GetTensorData<float>()[0], *m_region, m_threshold, landmarks, next);
            // a lost crop runs the detector on the next picture, never a second pose run on this one
            m_region = found ? next : std::nullopt;
            if (m_region && m_region->radius > 2 * std::max(m_width, m_height)) m_region.reset();
            return found;
        }
        catch (const std::exception& e)
        {
            m_region.reset();
            if (!m_reported) CameraLogf("pose: the model failed: %s\n", e.what()), m_reported = true;
            return false;
        }
    }

private:
    Ort::Env m_env;
    PoseNetwork m_pose, m_detector;
    std::optional<PoseRegion> m_region;
    uint32_t m_width = 0, m_height = 0;
    float m_threshold = .5f;
    bool m_reported = false;
};
}  // namespace

void SetPoseFolder(const std::filesystem::path& folder)
{
    std::lock_guard g(s_lock);
    s_folder = folder;
}

std::filesystem::path PoseFolder()
{
    if (const char* d = std::getenv("RECOMP_POSE_DIR"); d && *d) return d;
    {
        std::lock_guard g(s_lock);
        if (!s_folder.empty()) return s_folder;
    }
    return ProgramFolder() / "pose";
}

bool OnnxRuntimeLoaded() { return s_loaded.load(); }

std::unique_ptr<PoseEstimator> OpenOnnxPose(std::string& why)
{
    const std::filesystem::path folder = PoseFolder();
    std::error_code e;
    if (!std::filesystem::is_regular_file(folder / "pose_estimation_mediapipe_2023mar.onnx", e) ||
        !std::filesystem::is_regular_file(folder / "person_detection_mediapipe_2023mar.onnx", e))
    {
        why = "no pose model in " + folder.string();
        return nullptr;
    }
    if (!LoadRuntime(folder, why)) return nullptr;
    try
    {
        Ort::Env env(ORT_LOGGING_LEVEL_WARNING, "recomparch-pose");
        auto pose = std::make_unique<MediaPipePose>(std::move(env), folder);
        CameraLogf("pose: MediaPipe person detector and pose model from %s\n", folder.string().c_str());
        return pose;
    }
    catch (const std::exception& ex)
    {
        why = std::string("the pose model didn't load: ") + ex.what();
        return nullptr;
    }
}
}  // namespace motion
