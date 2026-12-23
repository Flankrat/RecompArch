// SPDX-License-Identifier: GPL-3.0-or-later
#include "../image.h"
#include <windows.h>
#include <wincodec.h>
// Reading and writing PNG files, for texture packs and texture dumps, done with WIC (the
// Windows Imaging Component).
#pragma comment(lib, "windowscodecs.lib")

// The one WIC factory of the process, made by Image_Init; null until then (or if it failed).
static IWICImagingFactory* s_factory = nullptr;

void Image_Init()
{
    // WIC is COM: make sure this thread has COM (an "already initialised" answer is fine too)
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    if (!s_factory)
        CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&s_factory));
}

bool Image_LoadPNG(const std::filesystem::path& path, uint32_t& width, uint32_t& height, std::vector<uint8_t>& rgba)
{
    if (!s_factory) return false;
    // a decoder picked by WIC from the file itself
    IWICBitmapDecoder* decoder = nullptr;
    if (FAILED(s_factory->CreateDecoderFromFilename(path.c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnDemand,
                                                    &decoder)))
        return false;
    IWICBitmapFrameDecode* frame = nullptr;
    IWICFormatConverter* converter = nullptr;
    bool ok = false;
    // the first frame, converted to 8-bit RGBA whatever the file stores
    if (SUCCEEDED(decoder->GetFrame(0, &frame)) && SUCCEEDED(s_factory->CreateFormatConverter(&converter)) &&
        SUCCEEDED(converter->Initialize(frame, GUID_WICPixelFormat32bppRGBA, WICBitmapDitherTypeNone, nullptr, 0.0,
                                        WICBitmapPaletteTypeCustom)))
    {
        UINT w = 0, h = 0;
        if (SUCCEEDED(converter->GetSize(&w, &h)) && w && h)
        {
            // copy the pixels into a zeroed buffer, rows packed tightly (4 bytes per pixel)
            rgba.assign((size_t)w * h * 4, 0);
            ok = SUCCEEDED(converter->CopyPixels(nullptr, w * 4, (UINT)rgba.size(), rgba.data()));
            width = w;
            height = h;
        }
    }
    // release in reverse order of creation
    if (converter) converter->Release();
    if (frame) frame->Release();
    decoder->Release();
    return ok;
}

bool Image_SavePNG(const std::filesystem::path& path, uint32_t width, uint32_t height, const uint32_t* rgba)
{
    if (!s_factory || !width || !height) return false;
    // WIC's PNG writer has no 8-bit RGBA: asked for it, it answers BGRA and takes the bytes as that, so
    // red and blue came out swapped. BGRA is asked for, and the caller's R, G, B, A bytes are put in
    // that order here, in a copy.
    std::vector<uint32_t> bgra((size_t)width * height);
    for (size_t i = 0; i < bgra.size(); i++)
    {
        const uint32_t v = rgba[i];   // 0xAABBGGRR
        bgra[i] = (v & 0xFF00FF00u) | ((v & 0xFFu) << 16) | ((v >> 16) & 0xFFu);
    }
    // Written to "<name>.part" first and renamed to the real name only when the whole file is out: a write
    // that fails half way (disk full, the program stopped) would otherwise leave a broken PNG behind, or
    // spoil the good one that was there before.
    std::filesystem::path part = path;
    part += L".part";
    IWICStream* stream = nullptr;
    IWICBitmapEncoder* encoder = nullptr;
    IWICBitmapFrameEncode* frame = nullptr;
    bool ok = false;
    // a file stream -> a PNG encoder on it -> one frame of the image's size
    if (SUCCEEDED(s_factory->CreateStream(&stream)) && SUCCEEDED(stream->InitializeFromFilename(part.c_str(), GENERIC_WRITE)) &&
        SUCCEEDED(s_factory->CreateEncoder(GUID_ContainerFormatPng, nullptr, &encoder)) &&
        SUCCEEDED(encoder->Initialize(stream, WICBitmapEncoderNoCache)) && SUCCEEDED(encoder->CreateNewFrame(&frame, nullptr)) &&
        SUCCEEDED(frame->Initialize(nullptr)) && SUCCEEDED(frame->SetSize(width, height)))
    {
        // the pixel format is a request: the writer may put another one in its place, and then these
        // bytes would be read wrongly, so any other answer is a failure
        WICPixelFormatGUID format = GUID_WICPixelFormat32bppBGRA;
        ok = SUCCEEDED(frame->SetPixelFormat(&format)) && IsEqualGUID(format, GUID_WICPixelFormat32bppBGRA) &&
             SUCCEEDED(frame->WritePixels(height, width * 4, width * height * 4, (BYTE*)bgra.data())) &&
             SUCCEEDED(frame->Commit()) && SUCCEEDED(encoder->Commit());
    }
    if (frame) frame->Release();
    if (encoder) encoder->Release();
    if (stream) stream->Release();   // (closes the file: only now can it be renamed or removed)
    std::error_code ec;
    if (ok) std::filesystem::rename(part, path, ec);   // (replaces an older file of that name)
    ok = ok && !ec;
    if (!ok) std::filesystem::remove(part, ec);
    return ok;
}
