// SPDX-License-Identifier: GPL-3.0-or-later
// Derived from Free Riders Recompiled (src/camera_capture_win32.cpp, commit e2ea76b3), Copyright (C) 2026 YuutaTsubasa, knuckleslee and the Free Riders Recompiled contributors,
// licensed GPL-3.0-or-later. https://github.com/YuutaTsubasa/Free-Riders-Recompiled
// Modified for RecompArch (Dec 2026, batch 14): Media Foundation is loaded only when a camera is
// listed or opened (LoadLibrary, not linked: a program that never uses the camera never loads
// it); the camera controls (UVC zoom / exposure / gain) are left out; every step goes through
// camera_gate.h.
//
// The webcam on Windows, through Media Foundation's source reader. The reader is asked for BGRA
// (it puts in a converter for whatever the camera offers); a camera that can't is read in its own
// format and converted in camera_capture.cpp.
#include "motion/camera_capture.h"
#include "motion/camera_gate.h"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <mferror.h>
#include <wrl/client.h>

#include <cstdio>
#include <functional>
#include <mutex>
#include <stop_token>
#include <string>
#include <thread>
#include <vector>

#pragma comment(lib, "mfuuid.lib")   // (the GUIDs only: a static library, no DLL)

namespace motion
{
namespace
{
using Microsoft::WRL::ComPtr;

// Media Foundation's functions, from its DLLs once a camera is wanted (started once per process).
struct MediaFoundation
{
    HRESULT(WINAPI* Startup)(ULONG, DWORD) = nullptr;
    HRESULT(WINAPI* CreateAttributes)(IMFAttributes**, UINT32) = nullptr;
    HRESULT(WINAPI* CreateMediaType)(IMFMediaType**) = nullptr;
    HRESULT(WINAPI* EnumDeviceSources)(IMFAttributes*, IMFActivate***, UINT32*) = nullptr;
    HRESULT(WINAPI* CreateReader)(IMFMediaSource*, IMFAttributes*, IMFSourceReader**) = nullptr;
    bool ready = false;
    MediaFoundation()
    {
        HMODULE plat = LoadLibraryExW(L"mfplat.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        HMODULE mf = LoadLibraryExW(L"mf.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        HMODULE rw = LoadLibraryExW(L"mfreadwrite.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (!plat || !mf || !rw) return;
        Startup = (decltype(Startup))GetProcAddress(plat, "MFStartup");
        CreateAttributes = (decltype(CreateAttributes))GetProcAddress(plat, "MFCreateAttributes");
        CreateMediaType = (decltype(CreateMediaType))GetProcAddress(plat, "MFCreateMediaType");
        EnumDeviceSources = (decltype(EnumDeviceSources))GetProcAddress(mf, "MFEnumDeviceSources");
        CreateReader = (decltype(CreateReader))GetProcAddress(rw, "MFCreateSourceReaderFromMediaSource");
        ready = Startup && CreateAttributes && CreateMediaType && EnumDeviceSources && CreateReader &&
                SUCCEEDED(Startup(MF_VERSION, MFSTARTUP_NOSOCKET));
        // (never shut down: a process that used the camera keeps Media Foundation until it ends)
    }
};
MediaFoundation& Mf()
{
    static MediaFoundation mf;
    return mf;
}

class Win32Camera final : public CameraCapture
{
public:
    Win32Camera(ComPtr<IMFSourceReader> reader, ComPtr<IMFMediaSource> source, std::string name, CameraPixels format,
                uint32_t width, uint32_t height, uint32_t stride)
        : m_reader(std::move(reader)), m_source(std::move(source)), m_name(std::move(name)), m_format(format), m_width(width),
          m_height(height), m_stride(stride)
    {
        // read on a thread of its own: a read blocks until the camera has a picture
        m_worker = std::jthread([this](std::stop_token stop) { ReadFrames(stop); });
    }
    ~Win32Camera() override
    {
        m_worker.request_stop();
        if (m_source) m_source->Shutdown();   // (wakes a blocked read; the camera's light goes off)
        if (m_worker.joinable()) m_worker.join();
    }

    bool Next(CameraFrame& frame) override
    {
        std::lock_guard g(m_lock);
        if (m_latest.number == m_taken) return false;
        frame = m_latest;
        m_taken = m_latest.number;
        return true;
    }
    const std::string& Name() const override { return m_name; }

private:
    void ReadFrames(std::stop_token stop)
    {
        uint64_t number = 0;
        while (!stop.stop_requested())
        {
            DWORD stream = 0, flags = 0;
            LONGLONG timestamp = 0;
            ComPtr<IMFSample> sample;
            if (FAILED(m_reader->ReadSample(MF_SOURCE_READER_FIRST_VIDEO_STREAM, 0, &stream, &flags, &timestamp, sample.GetAddressOf())))
                break;
            if (flags & MF_SOURCE_READERF_ENDOFSTREAM) break;
            if (!sample) continue;   // a timeout or a format change
            ComPtr<IMFMediaBuffer> buffer;
            if (FAILED(sample->ConvertToContiguousBuffer(buffer.GetAddressOf()))) continue;
            BYTE* bytes = nullptr;
            DWORD length = 0;
            if (FAILED(buffer->Lock(&bytes, nullptr, &length))) continue;
            CameraFrame converted;
            const bool ok = ConvertCameraPixels(m_format, {bytes, length}, m_width, m_height, m_stride, converted);
            buffer->Unlock();
            if (!ok) continue;
            converted.number = ++number;
            std::lock_guard g(m_lock);
            m_latest = std::move(converted);
        }
    }

    ComPtr<IMFSourceReader> m_reader;
    ComPtr<IMFMediaSource> m_source;
    std::string m_name;
    CameraPixels m_format;
    uint32_t m_width, m_height, m_stride;
    std::mutex m_lock;
    CameraFrame m_latest;
    uint64_t m_taken = 0;
    std::jthread m_worker;
};

bool PixelsOf(const GUID& subtype, CameraPixels& format)
{
    if (subtype == MFVideoFormat_RGB32 || subtype == MFVideoFormat_ARGB32) format = CameraPixels::bgra;
    else if (subtype == MFVideoFormat_YUY2) format = CameraPixels::yuy2;
    else if (subtype == MFVideoFormat_NV12) format = CameraPixels::nv12;
    else return false;
    return true;
}

std::string Narrow(const std::wstring& text)
{
    if (text.empty()) return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, text.data(), int(text.size()), nullptr, 0, nullptr, nullptr);
    std::string out(size_t(n), 0);
    WideCharToMultiByte(CP_UTF8, 0, text.data(), int(text.size()), out.data(), n, nullptr, nullptr);
    return out;
}

// The video capture devices Media Foundation lists, with their friendly names.
bool ForEachDevice(const std::function<void(IMFActivate&, const std::string&)>& visit)
{
    MediaFoundation& mf = Mf();
    if (!mf.ready) return false;
    ComPtr<IMFAttributes> attributes;
    if (FAILED(mf.CreateAttributes(attributes.GetAddressOf(), 1)) ||
        FAILED(attributes->SetGUID(MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE, MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE_VIDCAP_GUID)))
        return false;
    IMFActivate** devices = nullptr;
    UINT32 count = 0;
    if (FAILED(mf.EnumDeviceSources(attributes.Get(), &devices, &count)) || !count)
    {
        if (devices) CoTaskMemFree(devices);
        return false;
    }
    for (UINT32 i = 0; i < count; ++i)
    {
        std::wstring name;
        WCHAR* friendly = nullptr;
        UINT32 length = 0;
        if (SUCCEEDED(devices[i]->GetAllocatedString(MF_DEVSOURCE_ATTRIBUTE_FRIENDLY_NAME, &friendly, &length)))
        {
            name.assign(friendly, length);
            CoTaskMemFree(friendly);
        }
        visit(*devices[i], Narrow(name));
    }
    for (UINT32 i = 0; i < count; ++i) devices[i]->Release();
    CoTaskMemFree(devices);
    return true;
}
}  // namespace

std::vector<std::string> CameraCapture::Devices()
{
    CameraGate::Note(CameraStep::list_devices);
    std::vector<std::string> names;
    ForEachDevice([&](IMFActivate&, const std::string& name) { names.push_back(name); });
    return names;
}

std::unique_ptr<CameraCapture> CameraCapture::Open(uint32_t width, uint32_t height, const std::string& wanted, std::string& why)
{
    CameraGate::Note(CameraStep::list_devices);
    CameraGate::Note(CameraStep::open_device);
    MediaFoundation& mf = Mf();
    if (!mf.ready)
    {
        why = "Media Foundation is not available";
        return nullptr;
    }
    // listed once here, so the name that matches belongs to the device opened
    std::vector<std::string> names;
    std::vector<ComPtr<IMFActivate>> activators;
    ForEachDevice([&](IMFActivate& device, const std::string& name) {
        names.push_back(name);
        activators.emplace_back(&device);
    });
    if (activators.empty())
    {
        why = "no camera";
        return nullptr;
    }
    const size_t index = CameraDeviceIndex(names, wanted);
    const std::string chosen = names[index];
    ComPtr<IMFMediaSource> source;
    if (FAILED(activators[index]->ActivateObject(IID_PPV_ARGS(source.GetAddressOf()))))
    {
        why = "the camera is busy or not allowed (Windows Settings > Privacy > Camera): " + chosen;
        return nullptr;
    }
    ComPtr<IMFAttributes> readerAttributes;
    if (FAILED(mf.CreateAttributes(readerAttributes.GetAddressOf(), 1)) ||
        FAILED(readerAttributes->SetUINT32(MF_SOURCE_READER_ENABLE_ADVANCED_VIDEO_PROCESSING, TRUE)))
        return why = "Media Foundation attributes", nullptr;
    ComPtr<IMFSourceReader> reader;
    if (FAILED(mf.CreateReader(source.Get(), readerAttributes.Get(), reader.GetAddressOf())))
    {
        source->Shutdown();
        why = "no source reader for " + chosen;
        return nullptr;
    }
    // BGRA at the size wanted; the reader converts and scales where it can
    ComPtr<IMFMediaType> wantedType;
    if (SUCCEEDED(mf.CreateMediaType(wantedType.GetAddressOf())))
    {
        wantedType->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
        wantedType->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_RGB32);
        MFSetAttributeSize(wantedType.Get(), MF_MT_FRAME_SIZE, width, height);
        reader->SetCurrentMediaType(MF_SOURCE_READER_FIRST_VIDEO_STREAM, nullptr, wantedType.Get());
    }
    ComPtr<IMFMediaType> settled;
    GUID subtype{};
    UINT32 w = 0, h = 0;
    CameraPixels format = CameraPixels::bgra;
    if (FAILED(reader->GetCurrentMediaType(MF_SOURCE_READER_FIRST_VIDEO_STREAM, settled.GetAddressOf())) ||
        FAILED(settled->GetGUID(MF_MT_SUBTYPE, &subtype)) || !PixelsOf(subtype, format) ||
        FAILED(MFGetAttributeSize(settled.Get(), MF_MT_FRAME_SIZE, &w, &h)))
    {
        source->Shutdown();
        why = "the camera's picture format isn't one this reads: " + chosen;
        return nullptr;
    }
    // a negative stride is a bottom-up picture, which the converter doesn't take
    INT32 stride = 0;
    if (SUCCEEDED(settled->GetUINT32(MF_MT_DEFAULT_STRIDE, reinterpret_cast<UINT32*>(&stride))) && stride < 0)
    {
        source->Shutdown();
        why = "the camera's picture is bottom-up: " + chosen;
        return nullptr;
    }
    CameraLogf("camera: %s, %ux%u %s\n", chosen.c_str(), w, h,
                 format == CameraPixels::bgra ? "bgra" : format == CameraPixels::yuy2 ? "yuy2" : "nv12");
    return std::make_unique<Win32Camera>(std::move(reader), std::move(source), chosen, format, w, h, uint32_t(stride));
}
}  // namespace motion
