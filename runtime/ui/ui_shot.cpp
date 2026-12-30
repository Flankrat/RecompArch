// SPDX-License-Identifier: GPL-3.0-or-later
// UI screenshot test aid (ui_shot.h): reads the bound render target back through a staging
// texture and writes it as an uncompressed 24-bit BMP.
#ifndef RECOMP_UI_SDL   // (macOS: UiGfx_Save, ui_gfx_sdl.cpp)
#include "ui_shot.h"
#include <cstdio>
#include <cstring>
#include <vector>

namespace
{
// Little-endian field writers for the BMP headers (the format stores every number that way)
void Put16(std::vector<unsigned char>& out, unsigned v)
{
    out.push_back((unsigned char)(v & 0xFF));
    out.push_back((unsigned char)((v >> 8) & 0xFF));
}

void Put32(std::vector<unsigned char>& out, unsigned v)
{
    Put16(out, v & 0xFFFF);
    Put16(out, (v >> 16) & 0xFFFF);
}

// The 54 bytes in front of the pixels: BITMAPFILEHEADER (14) then BITMAPINFOHEADER (40)
std::vector<unsigned char> BmpHeader(unsigned width, unsigned height, unsigned pixelBytes)
{
    const unsigned kHeaderBytes = 14 + 40;
    std::vector<unsigned char> h;
    h.reserve(kHeaderBytes);
    // file header: the "BM" signature, total size, two reserved words, where the pixels start
    h.push_back('B');
    h.push_back('M');
    Put32(h, kHeaderBytes + pixelBytes);
    Put16(h, 0);
    Put16(h, 0);
    Put32(h, kHeaderBytes);
    // info header: its own size, the picture's size (a positive height: rows stored bottom-up),
    // one plane, 24 bits per pixel, no compression (BI_RGB), the pixel data size, about 72 dpi,
    // and no colour table
    Put32(h, 40);
    Put32(h, width);
    Put32(h, height);
    Put16(h, 1);
    Put16(h, 24);
    Put32(h, 0);
    Put32(h, pixelBytes);
    Put32(h, 2835);
    Put32(h, 2835);
    Put32(h, 0);
    Put32(h, 0);
    return h;
}
}   // namespace

bool UI_SaveBoundTarget(ID3D11Device* device, ID3D11DeviceContext* ctx, const char* path)
{
    if (!device || !ctx || !path) return false;
    // 1. the first render target the output merger has bound
    ID3D11RenderTargetView* rtv = nullptr;
    ctx->OMGetRenderTargets(1, &rtv, nullptr);
    if (!rtv) return false;
    ID3D11Resource* res = nullptr;
    rtv->GetResource(&res);
    rtv->Release();
    if (!res) return false;
    // 2. it has to be a 2D texture to be read back as a picture
    ID3D11Texture2D* tex = nullptr;
    HRESULT hr = res->QueryInterface(__uuidof(ID3D11Texture2D), (void**)&tex);
    res->Release();
    if (FAILED(hr) || !tex) return false;
    // 3. a CPU-readable copy of the same size and format
    D3D11_TEXTURE2D_DESC desc;
    tex->GetDesc(&desc);
    D3D11_TEXTURE2D_DESC sd = desc;
    sd.MipLevels = 1;
    sd.ArraySize = 1;
    sd.SampleDesc.Count = 1;
    sd.SampleDesc.Quality = 0;
    sd.Usage = D3D11_USAGE_STAGING;
    sd.BindFlags = 0;
    sd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    sd.MiscFlags = 0;
    ID3D11Texture2D* staging = nullptr;
    if (FAILED(device->CreateTexture2D(&sd, nullptr, &staging)) || !staging)
    {
        tex->Release();
        return false;
    }
    ctx->CopyResource(staging, tex);
    tex->Release();
    D3D11_MAPPED_SUBRESOURCE map;
    if (FAILED(ctx->Map(staging, 0, D3D11_MAP_READ, 0, &map)))
    {
        staging->Release();
        return false;
    }
    // 4. the BMP: rows bottom-up, B G R per pixel, each row padded to 4 bytes
    const unsigned w = desc.Width, h = desc.Height;
    const unsigned paddedStride = (w * 3 + 3) & ~3u;
    // (a BGRA target already has blue first; the usual RGBA one has red first)
    const bool bgra = desc.Format == DXGI_FORMAT_B8G8R8A8_UNORM || desc.Format == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB;
    std::vector<unsigned char> file = BmpHeader(w, h, paddedStride * h);
    std::vector<unsigned char> row(paddedStride, 0);
    for (unsigned y = 0; y < h; y++)
    {
        // the bottom row of the picture goes first
        const unsigned char* src = (const unsigned char*)map.pData + (size_t)(h - 1 - y) * map.RowPitch;
        for (unsigned x = 0; x < w; x++)
        {
            const unsigned char* p = src + (size_t)x * 4;
            row[x * 3 + 0] = bgra ? p[0] : p[2];   // blue
            row[x * 3 + 1] = p[1];                 // green
            row[x * 3 + 2] = bgra ? p[2] : p[0];   // red (alpha is dropped)
        }
        file.insert(file.end(), row.begin(), row.end());
    }
    // 5. done with the copy, then write the file
    ctx->Unmap(staging, 0);
    staging->Release();
    FILE* f = fopen(path, "wb");
    if (!f) return false;
    fwrite(file.data(), 1, file.size(), f);
    fclose(f);
    return true;
}
#endif
