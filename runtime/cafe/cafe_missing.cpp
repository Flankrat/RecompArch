// SPDX-License-Identifier: GPL-3.0-or-later
// Functions of the console that a game calls and we don't have. The game goes on, since most can do without the thing asked
// for (measuring, the network, controllers that aren't there); the log names each once, and the player is told at the first
// one while playing and again, with the libraries' names, at the end.
//
// The answer is 0, as in Cemu: "fine" or "nothing there", also as a float. But a function that hands out data must not look as
// if it had worked, with whatever lay in the game's memory for a result. So:
//  - a C++ function that writes through one of its parameters (its name says so) fails, and so do the free functions of the
//    console's services on the network or beside it (nn_olv, nn_fp, nn_nfp, nn_boss, nn_uds, nn_ec)
//  - the camera, the microphone, USB devices, sockets and the like fail the way each of them says so
//  - any other function that hands out data by its name (Get..., Read...) ends the game with a sentence, unless we know that it
//    only gives back a number, where 0 is right; and so do those that change where the game goes on
#include "cafe_missing.h"

#include <algorithm>
#include <atomic>
#include <optional>
#include <string_view>
#include <vector>

#include "cafe_loader.h"

namespace cafe
{
namespace
{
const CafeImport* s_names = nullptr;
std::vector<std::atomic<bool>> s_told;
std::atomic<bool> s_playerKnows;

template <size_t N>
bool IsOneOf(std::string_view name, const char* const (&names)[N]) { return std::find(std::begin(names), std::end(names), name) != std::end(names); }
template <size_t N>
bool StartsWithOneOf(std::string_view name, const char* const (&starts)[N])
{
    return std::any_of(std::begin(starts), std::end(starts), [&](const char* start) { return name.starts_with(start); });
}

// What says nothing about the game when it isn't there: marks for the makers' tools, and the time things take
bool OnlyForMakers(std::string_view name)
{
    static constexpr const char* kStarts[] = { "GX2DebugTag", "GX2DebugCapture", "GX2Perf", "GX2Temp", "GX2PrintGPUStatus", "GX2RSetDebugOptions", "GX2RGetDebugOptions", "GX2SetDebugMode" };
    return StartsWithOneOf(name, kStarts);
}
// The console's shops, friends and messages: a console without a network does without them too, so there is nothing to tell
bool OnlyOnline(std::string_view library)
{
    static constexpr const char* kLibraries[] = { "nn_olv", "nn_fp", "nn_boss", "nn_ec", "nlibcurl", "nsysnet" };
    return IsOneOf(library, kLibraries);
}

// Whether a C++ function writes through a parameter, by its name as the console's compiler wrote it: a pointer or reference to
// something that isn't const. "GetTagInfo__Q2_2nn3nfpFPQ3_2nn3nfp7TagInfo": name__(where)F(parameters), names with their length in front.
bool WritesThroughParameter(std::string_view name)
{
    size_t at = name.find("__Q");
    if (at == name.npos || at == 0) return false;
    at += 2;
    const auto number = [&] {
        size_t value = 0;
        while (at < name.size() && name[at] >= '0' && name[at] <= '9' && value < 1000) value = value * 10 + (size_t)(name[at++] - '0');
        return value;
    };
    const auto type = [&] {                      // one name, or several inside each other
        size_t parts = 1;
        if (name[at] == 'Q')
        {
            at++;
            parts = number();
            at++;                                // (the _)
        }
        while (parts-- && at < name.size()) at += number();
    };
    type();
    if (at < name.size() && name[at] == 'C') at++;
    if (at >= name.size() || name[at++] != 'F') return false;
    while (at < name.size())
    {
        const char c = name[at];
        if (c == 'P' || c == 'R')
        {
            if (at + 1 >= name.size() || name[at + 1] != 'C') return true;
            at += 2;
        }
        else if (c == 'Q' || (c >= '0' && c <= '9')) type();
        else if (c == 'A') { at++; number(); at++; }                 // (so many of them, _)
        else at += c == 'T' ? 2 : c == 'N' ? 3 : 1;                  // (T1: as the first; N21: two more as the first)
    }
    return false;
}

// Nothing: the game can't go on
std::optional<uint32> Answer(std::string_view library, std::string_view name)
{
    constexpr uint32 kNoService = 0xC0000001;      // (an nn::Result below zero is a failure)
    constexpr uint32 kFailed = (uint32)-1;
    if (library.starts_with("nn_") && name.find("__") != name.npos)
    {
        static constexpr const char* kOnlyTake[] = { "__", "Set", "Initialize", "Register", "Update" };     // (what they point at is the game's own: settings, memory to work in)
        if (WritesThroughParameter(name) && !StartsWithOneOf(name, kOnlyTake)) return kNoService;
        static constexpr const char* kServices[] = { "nn_olv", "nn_fp", "nn_nfp", "nn_boss", "nn_uds", "nn_ec" };
        if (!IsOneOf(library, kServices)) return 0;
        // (free functions only: "name__Q2_2nn3olvF..."; a class's say Q3 and mostly set or read a field)
        if (name.find("__Q2_2nn") == name.npos) return 0;
        static constexpr const char* kFine[] = { "Finalize", "Is", "Has", "Cancel", "GetErrorCode", "ResultToErrorCode", "Logout", "StopDetection", "GetNfpState", "GetBossState", "GetMyPrincipalId",
                                                 "SetNotificationHandler", "SetActivateEvent", "SetDeactivateEvent" };
        if (StartsWithOneOf(name, kFine)) return 0;
        if (name.starts_with("Initialize") && library != "nn_olv" && library != "nn_ec" && library != "nn_uds") return 0;
        return kNoService;
    }
    if (library == "lzma920" || library == "camera" || library == "nn_temp" || library == "nn_acp") return kFailed;
    if (library == "mic") return name == "MICInit" ? kFailed : (uint32)-7;                                // (no such device)
    if (library == "nsyshid") return name.starts_with("HIDAddClient") || name.starts_with("HIDDelClient") || name == "HIDSetup" || name == "HIDTeardown" ? 0 : kFailed;
    if (library == "nn_hpad") return name == "HPADRead" ? kFailed : 0;
    if (library == "nsysnet" && (name == "mw_socket" || name == "sendto_multi" || name == "recvfrom_ex" || name == "NSSLCreateContext")) return kFailed;
    if (library == "nlibcurl")
    {
        for (const char* works : { "perform", "getinfo", "fdset", "timeout", "add_handle", "pause" })
            if (name.find(works) != name.npos) return 7;                                                  // (could not connect)
        return 0;                                                                                         // (no handle, no list)
    }
    static constexpr const char* kElsewhere[] = { "OSGetCurrentContext", "OSSaveContext", "OSLoadContext", "OSSwitchStack", "__PPCHalt" };
    if (IsOneOf(name, kElsewhere)) return {};
    // They give back a number or say no, and write nothing
    static constexpr const char* kJustNumbers[] = { "FSGetLastError", "OSGetSharedData", "OSGetSecurityLevel", "OSGetShutdownReason", "OSGetConsoleType", "GX2GetMiscParam",
                                                    "GX2GetGeometryShaderGPRs", "GX2GetGeometryShaderStackEntries", "AIGetDMALength", "AIGetDMAStartAddr", "AI2GetDMALength", "AI2GetDMAStartAddr",
                                                    "KPADGetMplsStatus", "MIXGetDeviceSoundMode", "KBDGetKey", "VPADBASEGetHeadphoneStatus" };
    if (OnlyForMakers(name) || IsOneOf(name, kJustNumbers) || (name.starts_with("AXFX") && name.ends_with("GetMemSize"))) return 0;
    for (const char* word : { "Get", "Read", "Receive", "Query", "Load", "Decode", "Copy", "Convert" })
        if (name.find(word) != name.npos) return {};
    return 0;
}
}

void PrepareMissing(const CafeImport* names, uint32 count)
{
    s_names = names;
    s_told = std::vector<std::atomic<bool>>(count);
    s_playerKnows = false;
}
void MissingImport(PPCContext& cpu, uint8_t*, uint32 number)
{
    const CafeImport& import = s_names[number];
    const std::string_view name = import.name, library = import.library;
    // (a C++ constructor gives back the object it was given)
    const std::optional<uint32> answer = name.starts_with("__ct__") ? (uint32)cpu.r[3] : Answer(library, name);
    if (!answer) GameFailed(std::format("This game uses {} of the console's {} library, which RecompArch doesn't have yet.", name, library));
    if (!s_told[number].exchange(true))
    {
        LOG_WARN("the game uses {}.{}, which is not there yet: it is told {:X} (first from {:08X})", library, name, *answer, (uint32)cpu.lr);
        if (!OnlyForMakers(name) && !OnlyOnline(library) && !s_playerKnows.exchange(true))
            TellPlayer("Something in this game may not work", "It uses a part of the Wii U that RecompArch doesn't have yet. It goes on without it.");
    }
    cpu.r[3] = *answer;
    cpu.f[1] = {};
}
void TellMissing()
{
    std::vector<std::string> libraries;
    uint32 count = 0;
    for (size_t i = 0; i < s_told.size(); i++)
        if (s_told[i] && !OnlyForMakers(s_names[i].name) && !OnlyOnline(s_names[i].library))
        {
            count++;
            if (std::find(libraries.begin(), libraries.end(), s_names[i].library) == libraries.end()) libraries.push_back(s_names[i].library);
        }
    s_told.clear();
    if (!count) return;
    std::string list;
    for (const std::string& library : libraries) list += (list.empty() ? "" : ", ") + library;
    TellPlayer("This game uses parts of the Wii U that RecompArch doesn't have yet",
               std::format("It called {} function{} of the console that {} not there yet ({}). Something may have looked, sounded or behaved wrong; the log names them.",
                           count, count == 1 ? "" : "s", count == 1 ? "is" : "are", list));
}
}
