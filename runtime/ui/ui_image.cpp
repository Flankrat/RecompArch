// SPDX-License-Identifier: GPL-3.0-or-later
#include "ui_image.h"
#include "../log.h"
#include "../net/http.h"
#include "../platform/image.h"

#ifndef RECOMP_UI_SDL
#include <d3d11.h>
#endif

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
// One picture: where it is in loading, its decoded pixels until they become a texture, and
// the texture's view once made
enum class Load { Pending, Loading, Decoded, Ready, Failed };
struct Entry
{
    Load state = Load::Pending;
    std::vector<uint8_t> rgba;   // RGBA8 rows, kept only between decoding and upload
    uint32_t w = 0, h = 0;
    UiTexture* view = nullptr;
};

// Everything below is shared with the worker thread and guarded by s_lock (s_textureDevice excepted)
std::mutex s_lock;
// Signals the worker thread that a request was queued. Allocated with new and never deleted on purpose:
// that thread is detached and may still be blocked on it while the process exits.
std::condition_variable& s_wake = *new std::condition_variable;
std::map<std::string, std::shared_ptr<Entry>> s_entries;   // by URL
std::deque<std::string> s_pendingUrls;                           // URLs waiting to be loaded
bool s_workerRunning = false;
UiDevice* s_textureDevice = nullptr;   // textures are made on this one (UI thread only)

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

// The loader thread: reads and decodes one requested picture at a time
void Worker()
{
    for (;;)
    {
        std::string url;
        std::shared_ptr<Entry> entry;
        {
            std::unique_lock lock(s_lock);
            s_wake.wait(lock, [] { return !s_pendingUrls.empty(); });
            // the newest request first: that is what is on screen right now
            url = std::move(s_pendingUrls.back());
            s_pendingUrls.pop_back();
            auto it = s_entries.find(url);
            if (it == s_entries.end()) continue;   // dropped meanwhile (device changed)
            entry = it->second;
            entry->state = Load::Loading;
        }
        // filled in by the reading and decoding below
        uint32_t w = 0, h = 0;
        std::vector<uint8_t> rgba;
        std::string body, error;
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
        if (!ok) LOG_DEBUG("ui image: {} not loaded: {}", url, error.empty() ? std::string("not a picture it can decode") : error);
        // hand the result to the UI thread
        std::lock_guard lock(s_lock);
        if (ok)
        {
            entry->rgba = std::move(rgba);
            entry->w = w;
            entry->h = h;
            entry->state = Load::Decoded;
        }
        else
            entry->state = Load::Failed;
    }
}
}   // namespace

UiDevice* UiImage_Device() { return s_textureDevice; }

void UiImage_SetDevice(UiDevice* device)
{
    std::lock_guard lock(s_lock);
    if (device == s_textureDevice) return;
    // textures belong to the old device: let them go, and forget those pictures so they are
    // loaded again for the new one
    for (auto& [url, e] : s_entries)
        if (e->view)
        {
#ifdef RECOMP_UI_SDL
            UiTexture_Free(e->view);
#else
            e->view->Release();
#endif
            e->view = nullptr;
            e->state = Load::Failed;
        }
    std::erase_if(s_entries, [](const auto& kv) { return kv.second->state == Load::Failed; });
    s_textureDevice = device;
}

ImTextureID UiImage_Get(const std::string& url, ImVec2* size)
{
    if (url.empty() || !s_textureDevice) return ImTextureID{};
    std::lock_guard lock(s_lock);
    auto it = s_entries.find(url);
    if (it == s_entries.end())
    {
        // first time asked: queue it, starting the loader thread the first time
        s_entries[url] = std::make_shared<Entry>();
        s_pendingUrls.push_back(url);
        if (!s_workerRunning)
        {
            s_workerRunning = true;
            std::thread(Worker).detach();
        }
        s_wake.notify_one();
        return ImTextureID{};
    }
    Entry& e = *it->second;
    if (e.state == Load::Decoded)
    {
        // decoded pixels waiting: make them a texture of the UI's device (once)
#ifdef RECOMP_UI_SDL
        e.view = UiGfx_MakeTexture(s_textureDevice, e.w, e.h, e.rgba.data(), false);
#else
        D3D11_TEXTURE2D_DESC td = {};
        td.Width = e.w;
        td.Height = e.h;
        td.MipLevels = 1;
        td.ArraySize = 1;
        td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_IMMUTABLE;
        td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        D3D11_SUBRESOURCE_DATA init = {};
        init.pSysMem = e.rgba.data();
        init.SysMemPitch = e.w * 4;
        ID3D11Texture2D* tex = nullptr;
        if (SUCCEEDED(s_textureDevice->CreateTexture2D(&td, &init, &tex)) && tex)
        {
            s_textureDevice->CreateShaderResourceView(tex, nullptr, &e.view);
            tex->Release();   // (the view keeps the texture alive)
        }
#endif
        e.rgba.clear();
        e.rgba.shrink_to_fit();
        e.state = e.view ? Load::Ready : Load::Failed;
    }
    if (e.state != Load::Ready) return ImTextureID{};
    if (size) *size = ImVec2((float)e.w, (float)e.h);
    return (ImTextureID)(intptr_t)e.view;
}
