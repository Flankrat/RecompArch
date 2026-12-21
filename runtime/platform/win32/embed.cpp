// SPDX-License-Identifier: GPL-3.0-or-later
// The shared block and frame event between the hub and the game it draws (platform/embed.h):
// a named file mapping and a named auto-reset event in this session's namespace ("Local\").
#include "../embed.h"
#include "../platform.h"
#include "../window.h"
#include "../../log.h"

#include <cstddef>
#include <format>
#include <new>
#include <windows.h>

namespace
{
HANDLE s_map = nullptr;
HANDLE s_event = nullptr;
EmbedShared* s_block = nullptr;
std::string s_name;   // the base name (game: what --embed said)

std::wstring Wide(const std::string& s) { return std::wstring(s.begin(), s.end()); }   // (ASCII names)
}   // namespace

std::string Embed_TextureName(const std::string& base, uint32_t generation, int index)
{
    return std::format("{}-tex-{}-{}", base, generation, index);
}

std::string Embed_Create(EmbedShared** block)
{
    Embed_Close();
    // a name no other hub or earlier game of this one uses: this process and a counter
    static int counter = 0;
    std::string base = std::format("Local\\RecompArch-embed-{}-{}", GetCurrentProcessId(), ++counter);
    s_map = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, sizeof(EmbedShared), Wide(base + "-block").c_str());
    s_event = CreateEventW(nullptr, FALSE, FALSE, Wide(base + "-frame").c_str());   // (auto-reset: one wake per frame)
    if (!s_map || !s_event)
    {
        LOG_WARN("embed: cannot make the shared block ({})", GetLastError());
        Embed_Close();
        return {};
    }
    void* view = MapViewOfFile(s_map, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(EmbedShared));
    if (!view)
    {
        Embed_Close();
        return {};
    }
    s_block = new (view) EmbedShared();   // (the atomics' starting values)
    s_name = base;
    *block = s_block;
    return base;
}

bool Embed_Open(const std::string& base, EmbedShared** block)
{
    s_map = OpenFileMappingW(FILE_MAP_ALL_ACCESS, FALSE, Wide(base + "-block").c_str());
    s_event = OpenEventW(EVENT_MODIFY_STATE | SYNCHRONIZE, FALSE, Wide(base + "-frame").c_str());
    void* view = s_map ? MapViewOfFile(s_map, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(EmbedShared)) : nullptr;
    auto* b = (EmbedShared*)view;
    if (!b || !s_event || b->magic != kEmbedMagic || b->version != kEmbedVersion)
    {
        LOG_WARN("embed: the hub's shared block {} isn't there or is another version ({})", base, GetLastError());
        if (view) UnmapViewOfFile(view);
        if (s_map) CloseHandle(s_map);
        if (s_event) CloseHandle(s_event);
        s_map = s_event = nullptr;
        return false;
    }
    s_block = b;
    s_name = base;
    *block = b;
    return true;
}

void Embed_SignalFrame()
{
    if (s_event) SetEvent(s_event);
}

bool Embed_WaitFrame(uint32_t ms)
{
    // (a wait that also watches the window's messages: Windows never counts it as "Not
    // responding", see ui/launcher.cpp UiWait)
    if (!s_event) return false;
    DWORD r = MsgWaitForMultipleObjectsEx(1, &s_event, ms, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
    return r == WAIT_OBJECT_0;
}

void Embed_Close()
{
    if (s_block) UnmapViewOfFile(s_block);
    if (s_map) CloseHandle(s_map);
    if (s_event) CloseHandle(s_event);
    s_block = nullptr;
    s_map = s_event = nullptr;
    s_name.clear();
}

void Embed_Leave()
{
    if (!s_block) return;
    LOG_INFO("hub: the game plays in a window of its own (this backend can't draw into the hub's window here)");
    s_block = nullptr;   // (unmapped when the process ends)
    Window_StandAlone();
    Platform_ParentSend("@@hub embed 0");
}

bool Embed_Active() { return s_block != nullptr; }
const std::string& Embed_Name() { return s_name; }
EmbedShared* Embed_Block() { return s_block; }
