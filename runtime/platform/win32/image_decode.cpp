// SPDX-License-Identifier: GPL-2.0-or-later
#include "../image.h"
#include <windows.h>
#include <wincodec.h>
// Images from the web (mod browser thumbnails and the like) decoded from memory through WIC,
// which reads whatever formats are installed on the system (PNG, JPEG, GIF, WebP, ...).

// Largest width or height accepted, checked before any pixel memory is allocated.
static constexpr UINT kLongestEdgeAllowed = 4096;

bool Image_Decode(const void* data, size_t size, uint32_t& width, uint32_t& height, std::vector<uint8_t>& rgba)
{
    // each calling thread gets its own factory (and COM), made the first time it calls
    thread_local IWICImagingFactory* factory = nullptr;
    if (!factory)
    {
        CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory))))
        {
            factory = nullptr;
            return false;
        }
    }
    IWICStream* stream = nullptr;
    IWICBitmapDecoder* decoder = nullptr;
    IWICBitmapFrameDecode* frame = nullptr;
    IWICFormatConverter* converter = nullptr;
    bool ok = false;
    // a stream over the caller's bytes -> a decoder WIC picks from them -> the first frame ->
    // that frame converted to 8-bit RGBA
    if (SUCCEEDED(factory->CreateStream(&stream)) &&
        SUCCEEDED(stream->InitializeFromMemory((BYTE*)data, (DWORD)size)) &&
        SUCCEEDED(factory->CreateDecoderFromStream(stream, nullptr, WICDecodeMetadataCacheOnDemand, &decoder)) &&
        SUCCEEDED(decoder->GetFrame(0, &frame)) && SUCCEEDED(factory->CreateFormatConverter(&converter)) &&
        SUCCEEDED(converter->Initialize(frame, GUID_WICPixelFormat32bppRGBA, WICBitmapDitherTypeNone, nullptr, 0.0,
                                        WICBitmapPaletteTypeCustom)))
    {
        UINT w = 0, h = 0;
        // reject empty or oversized images before allocating for them
        if (SUCCEEDED(converter->GetSize(&w, &h)) && w >= 1 && h >= 1 && w <= kLongestEdgeAllowed && h <= kLongestEdgeAllowed)
        {
            rgba.resize((size_t)w * h * 4);
            ok = SUCCEEDED(converter->CopyPixels(nullptr, w * 4, (UINT)rgba.size(), rgba.data()));
            // the size is reported even when the copy failed (the result says whether rgba is valid)
            width = w;
            height = h;
        }
    }
    // (on failure rgba is left as it is; callers go by the result)
    if (converter) converter->Release();
    if (frame) frame->Release();
    if (decoder) decoder->Release();
    if (stream) stream->Release();
    return ok;
}
