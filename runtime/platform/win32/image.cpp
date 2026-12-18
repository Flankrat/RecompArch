// SPDX-License-Identifier: GPL-2.0-or-later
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
    if (!s_factory) return false;
    IWICStream* stream = nullptr;
    IWICBitmapEncoder* encoder = nullptr;
    IWICBitmapFrameEncode* frame = nullptr;
    bool ok = false;
    // a file stream -> a PNG encoder on it -> one frame of the image's size
    if (SUCCEEDED(s_factory->CreateStream(&stream)) && SUCCEEDED(stream->InitializeFromFilename(path.c_str(), GENERIC_WRITE)) &&
        SUCCEEDED(s_factory->CreateEncoder(GUID_ContainerFormatPng, nullptr, &encoder)) &&
        SUCCEEDED(encoder->Initialize(stream, WICBitmapEncoderNoCache)) && SUCCEEDED(encoder->CreateNewFrame(&frame, nullptr)) &&
        SUCCEEDED(frame->Initialize(nullptr)) && SUCCEEDED(frame->SetSize(width, height)))
    {
        ok = true;
        // the pixel format request may come back changed; the steps from here on are not checked
        WICPixelFormatGUID format = GUID_WICPixelFormat32bppRGBA;
        frame->SetPixelFormat(&format);
        frame->WritePixels(height, width * 4, width * height * 4, (BYTE*)rgba);
        frame->Commit();
        encoder->Commit();
    }
    if (frame) frame->Release();
    if (encoder) encoder->Release();
    if (stream) stream->Release();
    return ok;
}
