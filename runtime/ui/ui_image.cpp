// SPDX-License-Identifier: GPL-2.0-only
#include "ui_image.h"
#include "../log.h"
#include "../net/http.h"
#include "../platform/image.h"

#include <d3d11.h>

#include <condition_variable>
#include <deque>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>
#include <algorithm>
#include <cstring>

namespace
{
struct Image
{
    enum State { Queued, Loading, Decoded, Ready, Failed } state = Queued;
    std::vector<uint8_t> rgba;
    int w = 0, h = 0;
    ID3D11ShaderResourceView* srv = nullptr;
};

std::mutex s_mutex;
// never destroyed: the detached worker can still be waiting on it when the process exits
// (glibc's destructor would wait for it)
std::condition_variable& s_cv = *new std::condition_variable;
std::map<std::string, std::shared_ptr<Image>> s_images;
std::deque<std::string> s_queue;
bool s_worker = false;
ID3D11Device* s_device = nullptr;   // UI thread only

// Cuts the fully (nearly) transparent rows and columns around a picture's content
void TrimTransparent(uint32_t& w, uint32_t& h, std::vector<uint8_t>& rgba)
{
    uint32_t x0 = w, y0 = h, x1 = 0, y1 = 0;
    for (uint32_t y = 0; y < h; y++)
        for (uint32_t x = 0; x < w; x++)
            if (rgba[((size_t)y * w + x) * 4 + 3] > 8)
            {
                x0 = std::min(x0, x); x1 = std::max(x1, x + 1);
                y0 = std::min(y0, y); y1 = std::max(y1, y + 1);
            }
    if (x0 >= x1 || y0 >= y1 || (x0 == 0 && y0 == 0 && x1 == w && y1 == h)) return;   // empty or nothing to cut
    std::vector<uint8_t> out((size_t)(x1 - x0) * (y1 - y0) * 4);
    for (uint32_t y = y0; y < y1; y++)
        memcpy(&out[(size_t)(y - y0) * (x1 - x0) * 4], &rgba[((size_t)y * w + x0) * 4], (size_t)(x1 - x0) * 4);
    w = x1 - x0;
    h = y1 - y0;
    rgba = std::move(out);
}

void Worker()
{
    for (;;)
    {
        std::string url;
        std::shared_ptr<Image> img;
        {
            std::unique_lock lk(s_mutex);
            s_cv.wait(lk, [] { return !s_queue.empty(); });
            url = s_queue.back();   // the newest request first: what is on screen now
            s_queue.pop_back();
            auto it = s_images.find(url);
            if (it == s_images.end()) continue;   // dropped with its device
            img = it->second;
            img->state = Image::Loading;
        }
        std::string body, error;
        std::vector<uint8_t> rgba;
        uint32_t w = 0, h = 0;
        // "file:<path>": a picture on this PC (the game list's game icons), else a web address
        bool got, raw = false;
        if (url.rfind("file:", 0) == 0 && url.size() > 5 && url.ends_with(".rgba"))
        {
            // the game list's kept banners (game_art.cpp): width, height, then RGBA8 rows
            std::ifstream f(std::filesystem::path(std::u8string(url.begin() + 5, url.end())), std::ios::binary);
            uint32_t head[2] = {};
            f.read((char*)head, sizeof(head));
            got = raw = f && head[0] && head[1] && head[0] <= 4096 && head[1] <= 4096;
            if (raw)
            {
                w = head[0];
                h = head[1];
                rgba.resize((size_t)w * h * 4);
                f.read((char*)rgba.data(), (std::streamsize)rgba.size());
                got = raw = (bool)f;
            }
        }
        else if (url.rfind("file:", 0) == 0)
        {
            std::ifstream f(std::filesystem::path(std::u8string(url.begin() + 5, url.end())), std::ios::binary);
            body.assign(std::istreambuf_iterator<char>(f), {});
            got = !body.empty();
        }
        else
            got = Http_Get(url, body, error);
        bool ok = got && (raw || Image_Decode(body.data(), body.size(), w, h, rgba));
        // a picture on this PC (the game list's): fully transparent borders cut off, so it fills
        // its box (tools/game_icon.py centres banners in a square with transparent sides)
        if (ok && url.rfind("file:", 0) == 0) TrimTransparent(w, h, rgba);
        if (!ok) LOG_DEBUG("ui image {}: {}", url, error.empty() ? "cannot decode" : error);
        std::lock_guard lk(s_mutex);
        img->rgba = std::move(rgba);
        img->w = (int)w;
        img->h = (int)h;
        img->state = ok ? Image::Decoded : Image::Failed;
    }
}
}   // namespace

void UiImage_SetDevice(ID3D11Device* device)
{
    std::lock_guard lk(s_mutex);
    if (device == s_device) return;
    for (auto& [url, img] : s_images)
        if (img->srv)
        {
            img->srv->Release();
            img->srv = nullptr;
            img->state = Image::Failed;
        }
    // dropped textures load again for the next device
    for (auto it = s_images.begin(); it != s_images.end();)
        it = it->second->state == Image::Failed ? s_images.erase(it) : std::next(it);
    s_device = device;
}

ImTextureID UiImage_Get(const std::string& url, ImVec2* size)
{
    if (url.empty() || !s_device) return ImTextureID{};
    std::lock_guard lk(s_mutex);
    auto& img = s_images[url];
    if (!img)
    {
        img = std::make_shared<Image>();
        s_queue.push_back(url);
        if (!s_worker)
        {
            s_worker = true;
            std::thread(Worker).detach();
        }
        s_cv.notify_one();
        return ImTextureID{};
    }
    if (img->state == Image::Decoded)
    {
        D3D11_TEXTURE2D_DESC td{};
        td.Width = img->w;
        td.Height = img->h;
        td.MipLevels = 1;
        td.ArraySize = 1;
        td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_IMMUTABLE;
        td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        D3D11_SUBRESOURCE_DATA sd{ img->rgba.data(), (UINT)img->w * 4, 0 };
        ID3D11Texture2D* tex = nullptr;
        if (SUCCEEDED(s_device->CreateTexture2D(&td, &sd, &tex)))
        {
            s_device->CreateShaderResourceView(tex, nullptr, &img->srv);
            tex->Release();
        }
        img->rgba.clear();
        img->rgba.shrink_to_fit();
        img->state = img->srv ? Image::Ready : Image::Failed;
    }
    if (img->state != Image::Ready) return ImTextureID{};
    if (size) *size = ImVec2((float)img->w, (float)img->h);
    return (ImTextureID)(intptr_t)img->srv;
}
