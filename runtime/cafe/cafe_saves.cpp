// SPDX-License-Identifier: GPL-3.0-or-later
// Who plays, and where that player's saves are: nn_act (accounts), nn_save, nn_aoc (added content).
// One player, without an account on the network: slot 1, persistent id 80000001, as the first one made on a console has.
// The saves lie in /vol/save/80000001 (the player's) and /vol/save/common (everybody's), in the PC's folder of saves
// (cafe_files.cpp). What each function answers is as in Cemu (nn_save.cpp, nn_act.cpp, nn_aoc.cpp); written new.
#include <array>
#include <cstdio>
#include <cstring>

#include "cafe_files.h"
#include "cafe_life.h"

#include "coreinit/coreinit_FS.h"

namespace coreinit
{
// (the two that coreinit_FS.h leaves out)
sint32 FSGetStatAsync(FSClient_t* client, FSCmdBlock_t* block, const char* path, FSStat_t* stat, uint32 errors, FSAsyncParams* then);
sint32 FSGetStat(FSClient_t* client, FSCmdBlock_t* block, const char* path, FSStat_t* stat, uint32 errors);
}

namespace cafe
{
namespace
{
using coreinit::FSClient_t, coreinit::FSCmdBlock_t;

constexpr uint32 kSlot = 1, kCurrentSlot = 0xFE, kEverybody = 0xFF;
constexpr uint32 kPersistentId = 0x80000001;
constexpr sint32 kFine = 0, kNotFound = (sint32)FS_RESULT::NOT_FOUND, kTooLong = (sint32)FS_RESULT::FATAL_ERROR;

// -- nn_save: the FS functions with the player's folder in front of the path
struct SavePath
{
    char text[FSA_CMD_PATH_MAX_LENGTH];
    sint32 problem = kFine;
    SavePath(uint8 slot, const char* path)
    {
        int size = -1;
        if (!path) path = "";
        if (slot == kEverybody) size = snprintf(text, sizeof text, "/vol/save/common/%s", path);
        else if (slot == kSlot) size = snprintf(text, sizeof text, "/vol/save/%08x/%s", kPersistentId, path);
        else problem = kNotFound;
        if (size >= (int)sizeof text) problem = kTooLong;
    }
};
template <class Do>
sint32 At(uint8 slot, const char* path, Do todo)
{
    SavePath full(slot, path);
    return full.problem ? full.problem : (sint32)todo(full.text);
}

sint32 SAVEInit() { return kFine; }
void SAVEShutdown() {}
sint32 SAVEInitSaveDir(uint8 slot)
{
    if (slot != kEverybody && slot != kSlot) return kNotFound;
    MakeSaveFolder(slot == kEverybody ? "common" : "80000001");
    return kFine;
}

sint32 SAVEOpenFile(FSClient_t* c, FSCmdBlock_t* b, uint8 slot, const char* path, char* mode, FSFileHandlePtr file, uint32 errors)
{
    return At(slot, path, [&](char* p) { return coreinit::FSOpenFile(c, b, p, mode, file, errors); });
}
sint32 SAVEOpenFileAsync(FSClient_t* c, FSCmdBlock_t* b, uint8 slot, const char* path, char* mode, FSFileHandlePtr file, uint32 errors, FSAsyncParams* then)
{
    return At(slot, path, [&](char* p) { return coreinit::FSOpenFileAsync(c, b, p, mode, file, errors, then); });
}
sint32 SAVEOpenDir(FSClient_t* c, FSCmdBlock_t* b, uint8 slot, const char* path, FSDirHandlePtr folder, uint32 errors)
{
    return At(slot, path, [&](char* p) { return coreinit::FSOpenDir(c, b, p, folder, errors); });
}
sint32 SAVEOpenDirAsync(FSClient_t* c, FSCmdBlock_t* b, uint8 slot, const char* path, FSDirHandlePtr folder, uint32 errors, FSAsyncParams* then)
{
    return At(slot, path, [&](char* p) { return coreinit::FSOpenDirAsync(c, b, p, folder, errors, then); });
}
sint32 SAVEGetStat(FSClient_t* c, FSCmdBlock_t* b, uint8 slot, const char* path, FSStat_t* stat, uint32 errors)
{
    return At(slot, path, [&](char* p) { return coreinit::FSGetStat(c, b, p, stat, errors); });
}
sint32 SAVEGetStatAsync(FSClient_t* c, FSCmdBlock_t* b, uint8 slot, const char* path, FSStat_t* stat, uint32 errors, FSAsyncParams* then)
{
    return At(slot, path, [&](char* p) { return coreinit::FSGetStatAsync(c, b, p, stat, errors, then); });
}
sint32 SAVERemove(FSClient_t* c, FSCmdBlock_t* b, uint8 slot, const char* path, uint32 errors)
{
    return At(slot, path, [&](char* p) { return coreinit::FSRemove(c, b, (uint8*)p, errors); });
}
sint32 SAVERemoveAsync(FSClient_t* c, FSCmdBlock_t* b, uint8 slot, const char* path, uint32 errors, FSAsyncParams* then)
{
    return At(slot, path, [&](char* p) { return coreinit::FSRemoveAsync(c, b, (uint8*)p, errors, then); });
}
sint32 SAVERename(FSClient_t* c, FSCmdBlock_t* b, uint8 slot, const char* from, const char* to, uint32 errors)
{
    return At(slot, from, [&](char* f) { return At(slot, to, [&](char* t) { return coreinit::FSRename(c, b, f, t, errors); }); });
}
sint32 SAVERenameAsync(FSClient_t* c, FSCmdBlock_t* b, uint8 slot, const char* from, const char* to, uint32 errors, FSAsyncParams* then)
{
    return At(slot, from, [&](char* f) { return At(slot, to, [&](char* t) { return coreinit::FSRenameAsync(c, b, f, t, errors, then); }); });
}
sint32 SAVEMakeDir(FSClient_t* c, FSCmdBlock_t* b, uint8 slot, const char* path, uint32 errors)
{
    return At(slot, path, [&](char* p) { return coreinit::FSMakeDir(c, b, p, errors); });
}
sint32 SAVEMakeDirAsync(FSClient_t* c, FSCmdBlock_t* b, uint8 slot, const char* path, uint32 errors, FSAsyncParams* then)
{
    return At(slot, path, [&](char* p) { return coreinit::FSMakeDirAsync(c, b, p, errors, then); });
}
sint32 SAVEChangeDir(FSClient_t* c, FSCmdBlock_t* b, uint8 slot, const char* path, uint32 errors)
{
    return At(slot, path, [&](char* p) { return coreinit::FSChangeDir(c, b, p, errors); });
}
sint32 SAVEChangeDirAsync(FSClient_t* c, FSCmdBlock_t* b, uint8 slot, const char* path, uint32 errors, FSAsyncParams* then)
{
    return At(slot, path, [&](char* p) { return coreinit::FSChangeDirAsync(c, b, p, errors, then); });
}
sint32 SAVEGetFreeSpaceSize(FSClient_t* c, FSCmdBlock_t* b, uint8 slot, FSLargeSize* size, uint32 errors)
{
    return At(slot, "", [&](char* p) { return coreinit::FSGetFreeSpaceSize(c, b, p, size, errors); });
}
sint32 SAVEGetFreeSpaceSizeAsync(FSClient_t* c, FSCmdBlock_t* b, uint8 slot, FSLargeSize* size, uint32 errors, FSAsyncParams* then)
{
    return At(slot, "", [&](char* p) { return coreinit::FSGetFreeSpaceSizeAsync(c, b, p, size, errors, then); });
}
// (rolling back: what was written since the last flush stays written here, so both only say when they are done)
sint32 SAVEFlushQuota(FSClient_t* c, FSCmdBlock_t* b, uint8 slot, uint32 errors)
{
    return At(slot, "", [&](char* p) { return coreinit::FSFlushQuota(c, b, p, errors); });
}
sint32 SAVEFlushQuotaAsync(FSClient_t* c, FSCmdBlock_t* b, uint8 slot, uint32 errors, FSAsyncParams* then)
{
    return At(slot, "", [&](char* p) { return coreinit::FSFlushQuotaAsync(c, b, p, errors, then); });
}
// Another title's files: the paths are right, but nothing lies there (cafe_files.cpp knows no such folder)
sint32 OtherTitle(const char* kind, uint64 title, const char* sub, const char* name, char* out, uint32 room)
{
    const int size = snprintf(out, room, "/vol/storage_mlc01/%s/%08x/%08x/%s/%s", kind, (uint32)(title >> 32), (uint32)title, sub, name);
    return size >= 0 && (uint32)size < room ? kFine : kTooLong;
}
sint32 SAVEGetSharedDataTitlePath(uint64 title, const char* name, char* out, uint32 room) { return OtherTitle("sys/title", title, "content", name, out, room); }
sint32 SAVEGetSharedSaveDataPath(uint64 title, const char* name, char* out, uint32 room) { return OtherTitle("usr/save", title, "user/common", name, out, room); }
sint32 SAVEGetStatOther(FSClient_t*, FSCmdBlock_t*) { return kNotFound; }

// -- nn_act
constexpr uint32 kTransferableId = 0x10000001;
constexpr char16_t kName[] = u"Player";
bool Known(uint8 slot) { return slot == kSlot || slot == kCurrentSlot; }
sint32 Fine() { return kFine; }
uint32 One() { return 1; }
uint32 Zero() { return 0; }
sint32 ActError(uint32be* number) { if (number) *number = 0; return kFine; }       // (Ex functions: a number, of a slot)
sint32 ActNoText(char* text) { if (text) *text = 0; return kFine; }
uint32 IsSlotOccupied(uint8 slot) { return Known(slot); }
uint32 GetPersistentId() { return kPersistentId; }
uint32 GetPersistentIdEx(uint8 slot) { return Known(slot) ? kPersistentId : 0; }
sint32 GetUuidEx(uint8* uuid) { memset(uuid, 0, 16); uuid[0] = 0x80; uuid[15] = 1; return kFine; }
sint32 GetTransferableIdEx(uint32be* id) { id[0] = 0; id[1] = kTransferableId; return kFine; }
uint64 GetTransferableId() { return kTransferableId; }
sint32 GetMiiName(uint16be* name)
{
    for (size_t i = 0; i < std::size(kName); i++) name[i] = kName[i];
    return kFine;
}
// The player's Mii: a plain one. Games copy its 96 bytes without asking whether there is one. What stands where, and which
// values are usual: 3dbrew.org/wiki/Mii. (Numbers are stored with the low byte first)
const std::array<uint8, 96>& Mii()
{
    static const std::array<uint8, 96> made = [] {
        std::array<uint8, 96> mii{};
        const auto put = [&](size_t at, uint32 value, int bytes = 2) { for (int i = 0; i < bytes; i++) mii[at + i] = (uint8)(value >> (8 * i)); };
        put(0x00, 0x40000003, 4);                // the kind of data, and made on a Wii U
        put(0x04, 0x52415243, 4);                // whose console it is from
        put(0x08, 0x00000001, 4);
        mii[0x0C] = 0x90;                        // its number: an ordinary Mii (8) of a Wii U (1). Games refuse a special one
        mii[0x0F] = 0x01;
        mii[0x10] = 0x02;                        // the console's address: one that no maker has
        mii[0x15] = 0x01;
        put(0x2E, 0x4040);                       // height and width: in the middle
        mii[0x32] = 0x21;                        // hair
        put(0x34, 2 | 4 << 9 | 3 << 13 | 4 << 16 | 2 << 21 | 12 << 25, 4);      // eyes: which, size, height, turned, apart, how low
        put(0x38, 6 | 4 << 8 | 3 << 12 | 6 << 16 | 2 << 21 | 10 << 25, 4);      // eyebrows: the same
        put(0x3C, 1 | 4 << 5 | 9 << 9);          // nose: which, size, how low
        put(0x3E, 23 | 4 << 9 | 3 << 13);        // mouth: which, size, height
        put(0x40, 13);                           // how low
        put(0x42, 4 << 6 | 10 << 10);            // no beard, no glasses, no mole: their sizes and places
        put(0x44, 4 << 7 | 10 << 11);
        put(0x46, 4 << 1 | 2 << 5 | 20 << 10);
        for (size_t i = 0; i < std::size(kName) - 1; i++) { put(0x1A + 2 * i, kName[i]); put(0x48 + 2 * i, kName[i]); }      // its name, and its maker's
        uint16 sum = 0;                          // over everything before it, high byte first
        for (const uint8 byte : mii)
        {
            for (int bit = 0; bit < 8; bit++) sum = (uint16)(sum << 1 ^ (sum & 0x8000 ? 0x1021 : 0));
            sum ^= byte;
        }
        mii[0x5E] = (uint8)(sum >> 8);
        mii[0x5F] = (uint8)sum;
        return mii;
    }();
    return made;
}
sint32 GetMii(uint8* out) { memcpy(out, Mii().data(), Mii().size()); return kFine; }
sint32 GetParentalSlot(uint8* out, uint8 slot) { *out = slot; return kFine; }
uint64 GetUtcOffset() { return 0; }
sint32 GetCountry(char* out) { memcpy(out, "US", 3); return kFine; }
sint32 GetTimeZone(char* out) { memcpy(out, "America/New_York", 17); return kFine; }
// (what needs the network: a failure of level "status", module nn_act)
sint32 WithoutNetwork() { return (sint32)(5u << 29 | 7u << 20 | 1); }

sint32 NoFriends(uint32be*, uint32be* count) { if (count) *count = 0; return kFine; }
sint32 NoFriendAtAll(uint8* each, uint32be*, uint32 count) { memset(each, 0, count); return kFine; }       // (0: not a friend)

// -- nn_aoc: no added content is installed
uint32 AOC_CalculateWorkBufferSize(uint32 count) { return 0x80 + (count < 256 ? count : 256) * 0x61; }
sint32 AOC_ListTitle(uint32be* count) { if (count) *count = 0; return kFine; }
sint32 AOC_OpenTitle() { return -1; }
sint32 AOC_GetPurchaseInfo(uint32be* bought, uint64, uint16be*, uint32 count)
{
    for (uint32 i = 0; i < count; i++) bought[i] = 0;
    return kFine;
}
}

void InitializeSaves()
{
#define SAVE(name) cafeExportRegister("nn_save", name, 0); cafeExportRegister("nn_save", name##Async, 0)
    SAVE(SAVEOpenFile);
    SAVE(SAVEOpenDir);
    SAVE(SAVEGetStat);
    SAVE(SAVERemove);
    SAVE(SAVERename);
    SAVE(SAVEMakeDir);
    SAVE(SAVEChangeDir);
    SAVE(SAVEGetFreeSpaceSize);
    SAVE(SAVEFlushQuota);
#undef SAVE
    cafeExportRegisterFunc(SAVEFlushQuota, "nn_save", "SAVERollbackQuota", 0);
    cafeExportRegisterFunc(SAVEFlushQuotaAsync, "nn_save", "SAVERollbackQuotaAsync", 0);
    cafeExportRegister("nn_save", SAVEInit, 0);
    cafeExportRegister("nn_save", SAVEShutdown, 0);
    cafeExportRegister("nn_save", SAVEInitSaveDir, 0);
    cafeExportRegister("nn_save", SAVEGetSharedDataTitlePath, 0);
    cafeExportRegister("nn_save", SAVEGetSharedSaveDataPath, 0);
    for (const char* call : { "OpenFile", "OpenDir", "GetStat" })
        for (const char* whose : { "OtherApplication", "OtherNormalApplication", "OtherNormalApplicationVariation", "OtherDemoApplication", "OtherDemoApplicationVariation" })
            for (const char* how : { "", "Async" })
                cafeExportRegisterFunc(SAVEGetStatOther, "nn_save", (std::string("SAVE") + call + whose + how).c_str(), 0);

#define ACT(function, ...) for (const char* name : { __VA_ARGS__ }) cafeExportRegisterFunc(function, "nn_act", name, 0)
    ACT(Fine, "Initialize__Q2_2nn3actFv", "Finalize__Q2_2nn3actFv", "Cancel__Q2_2nn3actFv", "GetErrorCode__Q2_2nn3actFRCQ2_2nn6Result");
    ACT(One, "GetSlotNo__Q2_2nn3actFv", "GetNumOfAccounts__Q2_2nn3actFv", "GetDefaultAccount__Q2_2nn3actFv");
    ACT(Zero, "IsNetworkAccount__Q2_2nn3actFv", "IsNetworkAccountEx__Q2_2nn3actFUc", "HasNfsAccount__Q2_2nn3actFv", "GetPrincipalId__Q2_2nn3actFv",
                "GetSimpleAddressId__Q2_2nn3actFv", "IsParentalControlCheckEnabled__Q2_2nn3actFv");
    ACT(ActError, "GetPrincipalIdEx__Q2_2nn3actFPUiUc", "GetSimpleAddressIdEx__Q2_2nn3actFPUiUc");
    ACT(ActNoText, "GetAccountId__Q2_2nn3actFPc", "GetAccountIdEx__Q2_2nn3actFPcUc", "GetNfsPasswordEx__Q2_2nn3actFPcUc");
    ACT(IsSlotOccupied, "IsSlotOccupied__Q2_2nn3actFUc");
    ACT(GetPersistentId, "GetPersistentId__Q2_2nn3actFv");
    ACT(GetPersistentIdEx, "GetPersistentIdEx__Q2_2nn3actFUc");
    ACT(GetUuidEx, "GetUuid__Q2_2nn3actFP7ACTUuid", "GetUuidEx__Q2_2nn3actFP7ACTUuidUc");
    ACT(GetTransferableId, "GetTransferableId__Q2_2nn3actFUi");
    ACT(GetTransferableIdEx, "GetTransferableIdEx__Q2_2nn3actFPULUiUc");
    ACT(GetMii, "GetMii__Q2_2nn3actFP12FFLStoreData", "GetMiiEx__Q2_2nn3actFP12FFLStoreDataUc");
    ACT(GetMiiName, "GetMiiName__Q2_2nn3actFPw", "GetMiiNameEx__Q2_2nn3actFPwUc");
    ACT(GetParentalSlot, "GetParentalControlSlotNoEx__Q2_2nn3actFPUcUc");
    ACT(GetUtcOffset, "GetUtcOffset__Q2_2nn3actFv");
    ACT(GetCountry, "GetCountry__Q2_2nn3actFPc");
    ACT(GetTimeZone, "GetTimeZoneId__Q2_2nn3actFPc");
    ACT(WithoutNetwork, "AcquireNexServiceToken__Q2_2nn3actFP26ACTNexAuthenticationResultUi", "GetHostServerSettings__Q2_2nn3actFP11ACTNnasTypeP10ACTNfsTypePUcUc",
                          "GetHostServerSettings__Q2_2nn3actFPcT1Uc");
#undef ACT

    // nn_fp, friends: a player without a network has none. Not a failure: Smash Bros. goes on with whatever number lay in its
    // memory if the list can't be asked for
#define FP(function, ...) for (const char* name : { __VA_ARGS__ }) cafeExportRegisterFunc(function, "nn_fp", name, 0)
    FP(Fine, "Initialize__Q2_2nn2fpFv", "Finalize__Q2_2nn2fpFv", "Logout__Q2_2nn2fpFv",
             "SetNotificationHandler__Q2_2nn2fpFUiPFQ3_2nn2fp16NotificationTypeUiPv_vPv");
    FP(One, "IsInitialized__Q2_2nn2fpFv");
    FP(Zero, "IsOnline__Q2_2nn2fpFv", "HasLoggedIn__Q2_2nn2fpFv", "IsPreferenceValid__Q2_2nn2fpFv", "GetMyPrincipalId__Q2_2nn2fpFv");
    FP(NoFriends, "GetFriendList__Q2_2nn2fpFPUiT1UiT3", "GetFriendListAll__Q2_2nn2fpFPUiT1UiT3", "GetFriendRequestList__Q2_2nn2fpFPUiT1UiT3");
    FP(NoFriendAtAll, "GetFriendRelationship__Q2_2nn2fpFPUcPCUiUi");
    FP(ActNoText, "GetMyAccountId__Q2_2nn2fpFPc");
    FP(GetMiiName, "GetMyScreenName__Q2_2nn2fpFPw");
    FP(GetMii, "GetMyMii__Q2_2nn2fpFP12FFLStoreData");
#undef FP

    for (const char* name : { "AOC_Initialize", "AOC_Finalize", "AOC_CloseTitle", "AOC_GetErrorCode" }) cafeExportRegisterFunc(Fine, "nn_aoc", name, 0);
    cafeExportRegister("nn_aoc", AOC_CalculateWorkBufferSize, 0);
    cafeExportRegister("nn_aoc", AOC_ListTitle, 0);
    cafeExportRegister("nn_aoc", AOC_OpenTitle, 0);
    cafeExportRegister("nn_aoc", AOC_GetPurchaseInfo, 0);
}
}
