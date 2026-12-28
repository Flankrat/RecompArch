// SPDX-License-Identifier: GPL-3.0-or-later
// Films on Windows (film_codec.h): Media Foundation's H.264 decoder, asked directly, without a player around it. mfplat.dll is
// opened by hand: the N editions of Windows don't have it, and everything but the films has to work there too.
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include "../film_codec.h"
#include "../quiet_load.h"

#include <objbase.h>
#include <mfapi.h>
#include <mferror.h>
#include <mfidl.h>
#include <mftransform.h>
#include <strmif.h>
#include <codecapi.h>
#include <wmcodecdsp.h>
#include <wrl/client.h>

#include <cstring>

using Microsoft::WRL::ComPtr;

namespace
{
constexpr LONGLONG kEach = 400000;           // a piece's number as a time (in 100 ns): each picture keeps the time of its piece

struct Foundation
{
    decltype(&MFCreateMediaType) createType = nullptr;
    decltype(&MFCreateSample) createSample = nullptr;
    decltype(&MFCreateMemoryBuffer) createBuffer = nullptr;
    bool there = false;

    Foundation()
    {
        const HMODULE lib = Platform_LoadLibraryQuiet(L"mfplat.dll", LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (!lib) return;
        const auto startup = (decltype(&MFStartup))GetProcAddress(lib, "MFStartup");
        createType = (decltype(createType))GetProcAddress(lib, "MFCreateMediaType");
        createSample = (decltype(createSample))GetProcAddress(lib, "MFCreateSample");
        createBuffer = (decltype(createBuffer))GetProcAddress(lib, "MFCreateMemoryBuffer");
        if (!startup || !createType || !createSample || !createBuffer) return;
        // (for every thread that has not chosen itself: a film's pieces come on any)
        CO_MTA_USAGE_COOKIE cookie;
        if (FAILED(CoIncrementMTAUsage(&cookie)) || FAILED(startup(MF_VERSION, MFSTARTUP_LITE))) return;
        ComPtr<IMFTransform> one;
        there = SUCCEEDED(Create(one));
    }
    static HRESULT Create(ComPtr<IMFTransform>& to) { return CoCreateInstance(CLSID_CMSH264DecoderMFT, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&to)); }
};
const Foundation& TheFoundation()
{
    static const Foundation it;              // (never shut down: another film may come until the program ends)
    return it;
}

class Codec final : public FilmCodec
{
public:
    explicit Codec(uint32_t heldBack) : m_heldBack(heldBack) {}
    bool Open(uint32_t width, uint32_t height)
    {
        const Foundation& mf = TheFoundation();
        if (!mf.there || FAILED(Foundation::Create(m_decoder))) return false;
        // Each picture as soon as the stream allows it, not several pieces later
        if (ComPtr<ICodecAPI> settings; SUCCEEDED(m_decoder.As(&settings)))
        {
            VARIANT on{};
            on.vt = VT_BOOL;
            on.boolVal = VARIANT_TRUE;
            if (FAILED(settings->SetValue(&CODECAPI_AVLowLatencyMode, &on)))
            {
                on.vt = VT_UI4;
                on.ulVal = 1;
                settings->SetValue(&CODECAPI_AVLowLatencyMode, &on);
            }
        }
        ComPtr<IMFMediaType> in;
        if (FAILED(mf.createType(&in))) return false;
        in->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
        in->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_H264);
        in->SetUINT64(MF_MT_FRAME_SIZE, (UINT64)width << 32 | height);
        in->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_MixedInterlaceOrProgressive);
        if (FAILED(m_decoder->SetInputType(0, in.Get(), 0)) || !ChooseOutput()) return false;
        m_decoder->ProcessMessage(MFT_MESSAGE_NOTIFY_BEGIN_STREAMING, 0);
        m_decoder->ProcessMessage(MFT_MESSAGE_NOTIFY_START_OF_STREAM, 0);
        return true;
    }
    bool Decode(const uint8_t* stream, size_t size, uint32_t number, bool picture, const FilmShow& show) override
    {
        const Foundation& mf = TheFoundation();
        ComPtr<IMFSample> piece;
        ComPtr<IMFMediaBuffer> bytes;
        BYTE* to = nullptr;
        if (size > 0x7FFFFFFF || FAILED(mf.createSample(&piece)) || FAILED(mf.createBuffer((DWORD)size, &bytes)) || FAILED(bytes->Lock(&to, nullptr, nullptr))) return false;
        memcpy(to, stream, size);
        bytes->Unlock();
        bytes->SetCurrentLength((DWORD)size);
        piece->AddBuffer(bytes.Get());
        piece->SetSampleTime(number * kEach);
        piece->SetSampleDuration(kEach);
        HRESULT done = m_decoder->ProcessInput(0, piece.Get(), 0);
        if (done == MF_E_NOTACCEPTING)
        {
            if (!TakePictures(show)) return false;
            done = m_decoder->ProcessInput(0, piece.Get(), 0);
        }
        m_inside += picture;
        bool fine = TakePictures(show) && SUCCEEDED(done);
        // It works on threads of its own and may say that it wants more a moment before a picture is there that the stream lets it
        // show by now (seen on a busy PC). If none comes it holds back more than the stream says, could not read one, or it was half
        // a picture; after a few of those nothing is waited for any more
        for (const ULONGLONG since = GetTickCount64(); fine && m_inside > m_heldBack && m_misses < 2;)
        {
            if (GetTickCount64() - since > 50) { m_heldBack = m_inside; m_misses++; break; }
            Sleep(1);
            fine = TakePictures(show);
        }
        return fine;
    }
    void Drain(const FilmShow& show) override
    {
        m_decoder->ProcessMessage(MFT_MESSAGE_NOTIFY_END_OF_STREAM, 0);
        m_decoder->ProcessMessage(MFT_MESSAGE_COMMAND_DRAIN, 0);
        TakePictures(show);
    }
private:
    bool ChooseOutput()
    {
        for (DWORD i = 0;; i++)
        {
            ComPtr<IMFMediaType> type;
            GUID kind;
            if (FAILED(m_decoder->GetOutputAvailableType(0, i, &type))) return false;
            if (FAILED(type->GetGUID(MF_MT_SUBTYPE, &kind)) || kind != MFVideoFormat_NV12) continue;
            UINT64 size = 0;
            if (FAILED(m_decoder->SetOutputType(0, type.Get(), 0)) || FAILED(type->GetUINT64(MF_MT_FRAME_SIZE, &size))) return false;
            m_width = (uint32_t)(size >> 32);
            m_height = (uint32_t)size;
            UINT32 row = 0;
            m_row = SUCCEEDED(type->GetUINT32(MF_MT_DEFAULT_STRIDE, &row)) && (INT32)row > 0 ? row : m_width;
            MFT_OUTPUT_STREAM_INFO info{};
            if (FAILED(m_decoder->GetOutputStreamInfo(0, &info))) return false;
            m_bytes = info.cbSize;
            m_brings = info.dwFlags & (MFT_OUTPUT_STREAM_PROVIDES_SAMPLES | MFT_OUTPUT_STREAM_CAN_PROVIDE_SAMPLES);
            return true;
        }
    }
    bool TakePictures(const FilmShow& show)
    {
        const Foundation& mf = TheFoundation();
        for (int changes = 0;;)
        {
            ComPtr<IMFSample> sample;
            if (!m_brings)
            {
                ComPtr<IMFMediaBuffer> room;
                if (FAILED(mf.createSample(&sample)) || FAILED(mf.createBuffer(m_bytes, &room))) return false;
                sample->AddBuffer(room.Get());
            }
            MFT_OUTPUT_DATA_BUFFER out{};
            out.pSample = sample.Get();
            DWORD status = 0;
            const HRESULT done = m_decoder->ProcessOutput(0, 1, &out, &status);
            if (out.pEvents) out.pEvents->Release();
            if (m_brings) sample.Attach(out.pSample);
            if (done == MF_E_TRANSFORM_NEED_MORE_INPUT) return true;
            if (done == MF_E_TRANSFORM_STREAM_CHANGE)
            {
                // (the stream's own size, once it has read it)
                if (++changes > 4 || !ChooseOutput()) return false;
                continue;
            }
            if (FAILED(done)) return false;
            if (sample) Show(sample.Get(), show);
        }
    }
    void Show(IMFSample* sample, const FilmShow& show)
    {
        ComPtr<IMFMediaBuffer> buffer;
        LONGLONG time = 0;
        BYTE* p = nullptr;
        DWORD size = 0;
        if (FAILED(sample->GetSampleTime(&time)) || FAILED(sample->ConvertToContiguousBuffer(&buffer)) || FAILED(buffer->Lock(&p, nullptr, &size))) return;
        if (size >= (uint64_t)m_row * m_height * 3 / 2)
        {
            FilmPlanes picture;
            picture.y = p;
            picture.u = p + (size_t)m_row * m_height;
            picture.v = picture.u + 1;
            picture.yRow = picture.uvRow = m_row;
            picture.uvStep = 2;
            picture.width = m_width;
            picture.height = m_height;
            picture.number = (uint32_t)((time + kEach / 2) / kEach);
            show(picture);
            if (m_inside) m_inside--;
        }
        buffer->Unlock();
    }

    ComPtr<IMFTransform> m_decoder;
    uint32_t m_width = 0, m_height = 0, m_row = 0;
    uint32_t m_heldBack, m_inside = 0, m_misses = 0;
    DWORD m_bytes = 0;
    bool m_brings = false;                   // its own memory for the pictures
};
}

const char* FilmCodec_WhyNone()
{
    return TheFoundation().there ? nullptr : "This Windows can't play films: an N edition needs the Media Feature Pack (Windows' Settings, System, Optional features). "
        "Until it is installed the picture stays black while a film plays; the game goes on after it.";
}
bool FilmCodec_InStreamOrder() { return true; }
std::unique_ptr<FilmCodec> FilmCodec_Open(uint32_t width, uint32_t height, uint32_t heldBack)
{
    auto codec = std::make_unique<Codec>(heldBack);
    if (!codec->Open(width, height)) return nullptr;
    return codec;
}
