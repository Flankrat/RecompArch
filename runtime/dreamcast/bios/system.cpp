// SPDX-License-Identifier: GPL-3.0-or-later
// RecompArch. system.cpp: system information, font, settings memory and leaving (unit DCB3).
// Written from the behaviour note cleanroom-impl/dreamcast-dcb3/NOTE.md and its ANSWERS.md, and from nothing else.
// Numbers in brackets are the note's; R and a number is a row of the second round of answers.
#include "dreamcast/dc_bios.h"

#include <cstdio>
#include <cstring>
#include <new>
#include <optional>

namespace
{
constexpr uint32_t kFailed = 0xFFFFFFFF;                    // -1
constexpr uint32_t kMainMemoryBytes = 16u << 20;
constexpr uint32_t kFlashBytes = 128u << 10;
constexpr uint32_t kFactoryPart = 0, kParts = 5;            // part 0 is read only (3.1)
constexpr uint32_t kInfoAt = 0x8C000068;

using Result = std::optional<uint32_t>;                     // what goes into R0; nothing: R0 stays

// The program's memory. The physical, the cached and the uncached spelling of an address mean the same place;
// anything else is left for `ram` to judge. No size gets there that memory couldn't hold.
uint8_t* programMemory(const DcBiosHost* host, uint32_t address, uint32_t bytes)
{
    if (bytes == 0 || bytes > kMainMemoryBytes) return nullptr;
    const uint32_t view = address >> 29;
    if (view == 0 || view == 4 || view == 5) address = (address & 0x1FFFFFFF) | 0x80000000;
    if (uint64_t(address) + bytes > uint64_t(1) << 32) return nullptr;
    return host->ram(host->m, address, bytes);
}

void putWord(uint8_t* p, uint32_t v) { for (int i = 0; i < 4; ++i) p[i] = uint8_t(v >> (8 * i)); }

class Flash                                                 // the settings memory
{
public:
    explicit Flash(const DcBiosHost* host) : host_(host) {}

    static bool inside(uint32_t offset, uint32_t bytes) { return uint64_t(offset) + bytes <= kFlashBytes; }

    const DcSettingsPart* part(uint32_t number) const
    {
        if (number >= kParts) return nullptr;
        const DcSettingsPart& p = host_->settings_part[number];
        return p.size && inside(p.offset, p.size) ? &p : nullptr;
    }
    const DcSettingsPart* partStartingAt(uint32_t offset) const
    {
        for (uint32_t i = 0; i < kParts; ++i)
            if (const DcSettingsPart* p = part(i); p && p->offset == offset) return p;
        return nullptr;
    }
    const uint8_t* read(uint32_t offset, uint32_t bytes) const { return host_->flash && inside(offset, bytes) ? host_->flash + offset : nullptr; }
    bool writable(uint32_t offset, uint32_t bytes) const    // `bytes` isn't 0
    {
        const DcSettingsPart* factory = part(kFactoryPart);
        const bool touches = factory && offset < factory->offset + factory->size && factory->offset < uint64_t(offset) + bytes;
        return host_->flash && inside(offset, bytes) && !touches;
    }
    void write(uint32_t offset, const uint8_t* from, uint32_t bytes)        // ones can become zeros, never the other way (3.4)
    {
        for (uint32_t i = 0; i < bytes; ++i) set(offset + i, host_->flash[offset + i] & from[i]);
        tell();
    }
    void clear(const DcSettingsPart& p)
    {
        for (uint32_t i = 0; i < p.size; ++i) set(p.offset + i, 0xFF);
        tell();
    }

private:
    void set(uint32_t at, uint8_t value)
    {
        changed_ |= host_->flash[at] != value;
        host_->flash[at] = value;
    }
    void tell() { if (changed_) host_->settings_changed(host_->m); }

    const DcBiosHost* host_;
    bool changed_ = false;
};
} // namespace

struct DcBiosSystem
{
    bool fontTaken = false;                                 // free at the start (4.2)
    bool infoPlaced = false;                                // the 24 bytes stand in memory
    bool outsideLogged = false;                             // an address of a settings call outside main memory
    uint64_t logged[DC_CALL_COUNT + 1] = {};                // a bit for each number of a group; 63 stands for all from there on

    void logOnce(const DcBiosHost* host, int group, uint32_t number, const char* what);
    bool placeInfo(const DcBiosHost* host);
    uint8_t* settingsBuffer(const DcBiosHost* host, const DcBiosRegs& in, uint32_t bytes);
    Result information(const DcBiosHost* host, const DcBiosRegs& in);
    Result font(const DcBiosHost* host, const DcBiosRegs& in);
    Result settings(const DcBiosHost* host, const DcBiosRegs& in);
    Result leave(const DcBiosHost* host, const DcBiosRegs& in);
};

void DcBiosSystem::logOnce(const DcBiosHost* host, int group, uint32_t number, const char* what)
{
    const uint64_t bit = uint64_t(1) << (number < 63 ? number : 63);
    if (logged[group] & bit) return;
    logged[group] |= bit;
    char line[96];
    std::snprintf(line, sizeof line, "bios: %s %d is not available", what, int(number));
    host->log(host->m, line);
}

bool DcBiosSystem::placeInfo(const DcBiosHost* host)
{
    uint8_t* const to = programMemory(host, kInfoAt, sizeof host->system_info);
    if (!to) return false;
    std::memcpy(to, host->system_info, sizeof host->system_info);
    return infoPlaced = true;
}

Result DcBiosSystem::information(const DcBiosHost* host, const DcBiosRegs& in)
{
    switch (in.r[7])
    {
    case 0: return placeInfo(host) ? 0 : kFailed;
    case 3:                                                 // the address must be good even without a call 0 before (2.4)
        if (host->system_number_at > sizeof host->system_info - 8 || (!infoPlaced && !placeInfo(host))) return 0;      // "none"
        return kInfoAt + host->system_number_at;
    case 2:                                                 // there is no icon data (2.5)
    default: logOnce(host, DC_CALL_INFO, in.r[7], "system information call"); return kFailed;
    }
}

Result DcBiosSystem::font(const DcBiosHost* host, const DcBiosRegs& in)
{
    switch (in.r[1])                                        // not R7 (1.3)
    {
    case 0: return host->font_address;
    case 1:
        if (fontTaken) return kFailed;
        fontTaken = true;
        return 0;
    case 2: fontTaken = false; return std::nullopt;
    default: logOnce(host, DC_CALL_FONT, in.r[1], "font call"); return kFailed;
    }
}

// The program's side of settings calls 0 to 2, at R5. Outside main memory the call fails (3.9), and the log says so once (R4)
uint8_t* DcBiosSystem::settingsBuffer(const DcBiosHost* host, const DcBiosRegs& in, uint32_t bytes)
{
    uint8_t* const at = programMemory(host, in.r[5], bytes);
    if (!at && !outsideLogged)
    {
        outsideLogged = true;
        char line[128];
        std::snprintf(line, sizeof line, "bios: settings memory call %u with an address outside main memory, 0x%08X, is refused", unsigned(in.r[7]), unsigned(in.r[5]));
        host->log(host->m, line);
    }
    return at;
}

Result DcBiosSystem::settings(const DcBiosHost* host, const DcBiosRegs& in)
{
    Flash flash(host);
    const uint32_t offset = in.r[4], bytes = in.r[6];
    switch (in.r[7])
    {
    case 0:
    {
        const DcSettingsPart* const part = flash.part(in.r[4]);
        uint8_t* const to = part ? settingsBuffer(host, in, 8) : nullptr;
        if (!to) return kFailed;
        putWord(to, part->offset);
        putWord(to + 4, part->size);
        return 0;
    }
    case 1:
    {
        if (bytes == 0) return 0;
        const uint8_t* const from = flash.read(offset, bytes);
        uint8_t* const to = from ? settingsBuffer(host, in, bytes) : nullptr;
        if (!to) return kFailed;
        std::memcpy(to, from, bytes);
        return bytes;
    }
    case 2:
    {
        if (bytes == 0) return 0;
        const uint8_t* const from = flash.writable(offset, bytes) ? settingsBuffer(host, in, bytes) : nullptr;
        if (!from) return kFailed;
        flash.write(offset, from, bytes);
        return bytes;
    }
    case 3:
    {
        const DcSettingsPart* const part = flash.partStartingAt(offset);
        if (!part || !flash.writable(part->offset, part->size)) return kFailed;
        flash.clear(*part);
        return 0;
    }
    default: logOnce(host, DC_CALL_SETTINGS, in.r[7], "settings memory call"); return kFailed;
    }
}

Result DcBiosSystem::leave(const DcBiosHost* host, const DcBiosRegs& in)
{
    int why = DC_LEAVE_OTHER;
    switch (in.r[4])
    {
    case 0xFFFFFFFF: why = DC_LEAVE_RESTART; break;
    case 1: why = DC_LEAVE_MENU; break;
    case 3: why = DC_LEAVE_MUSIC_MENU; break;
    default: logOnce(host, DC_CALL_LEAVE, in.r[4], "way of leaving"); break;        // it ends the game all the same (5.3)
    }
    host->leave_game(host->m, why);
    return std::nullopt;
}

extern "C" DcBiosSystem* DcBiosSystem_New(void) { return new (std::nothrow) DcBiosSystem; }
extern "C" void DcBiosSystem_Free(DcBiosSystem* unit) { delete unit; }

extern "C" void DcBiosSystem_Call(DcBiosSystem* unit, const DcBiosHost* host, int call, DcBiosRegs* regs)
{
    Result r0 = kFailed;
    switch (call)
    {
    case DC_CALL_INFO: r0 = unit->information(host, *regs); break;
    case DC_CALL_FONT: r0 = unit->font(host, *regs); break;
    case DC_CALL_SETTINGS: r0 = unit->settings(host, *regs); break;
    case DC_CALL_LEAVE: r0 = unit->leave(host, *regs); break;
    default: unit->logOnce(host, DC_CALL_COUNT, uint32_t(call), "system call group"); break;
    }
    if (r0) regs->r[0] = *r0;
}
