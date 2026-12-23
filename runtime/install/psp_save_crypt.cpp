// SPDX-License-Identifier: GPL-3.0-or-later
#include "psp_save_crypt.h"
#include <algorithm>
#include <cstring>
#if RECOMP_PLAYER_KEYS
#include "psp_key_session.h"
#include "psp_decrypt/psp_save_chnnlsv.h"
#endif

#if RECOMP_PLAYER_KEYS
// The PSP's save modes as PPSSPP numbers them: 1 has no game key, 3 and 5 take the game's key; 2, 4 and 6 use the
// console's own fuse key (KIRK commands 5 and 8), which no emulator has
static bool NeedsFuse(int mode) { return mode == 2 || mode == 4 || mode == 6; }
static bool Known(int mode) { return mode == 1 || mode == 3 || mode == 5; }
static const size_t kMaxSave = 64u << 20;   // far above any PSP save (the Memory Stick holds a few hundred MB in all)
#endif

std::vector<std::string> PspSave_NeededNames(int mode)
{
    // The MAC's KIRK row (numFromMode), the cipher's two KIRK rows (numFromMode2 for the counter's start, and the
    // type number itself, 83/87/100, for the counter blocks in sub_15B0), the MAC's final value and the two values
    // the cipher's type xors in. The save test runs every mode with ONLY these values, so the list can't fall short.
    switch (mode)
    {
    case 1: return {"psp_kirk_vault_03", "psp_kirk_vault_04", "psp_kirk_vault_53"};
    case 3: return {"psp_kirk_vault_0c", "psp_kirk_vault_0e", "psp_kirk_vault_57", "psp_save_hash198C", "psp_save_key199C", "psp_save_key19AC"};
    case 5: return {"psp_kirk_vault_10", "psp_kirk_vault_12", "psp_kirk_vault_64", "psp_save_hash19BC", "psp_save_key19CC", "psp_save_key19DC"};
    }
    return {};
}

#if RECOMP_PLAYER_KEYS
// The missing names the run noted, plus those of the mode's list that aren't in the file (so the player hears all of
// them at once, not one per try); sorted as the list is
static void AddListed(int mode, const NamedKeys& keys, std::vector<std::string>& missing)
{
    for (auto& n : PspSave_NeededNames(mode))
        if (!keys.count(n) && std::find(missing.begin(), missing.end(), n) == missing.end()) missing.push_back(n);
}
#endif

PspSaveCrypt PspSave_Encrypt(int mode, const PspBytes& plain, const uint8_t* gameKey, const NamedKeys& keys,
                             PspBytes& file, uint8_t hash[16], std::vector<std::string>& missing)
{
    file.clear();
    missing.clear();
    std::memset(hash, 0, 16);
#if RECOMP_PLAYER_KEYS
    if (NeedsFuse(mode)) return PspSaveCrypt::NeedsConsole;
    if (!Known(mode) || plain.empty() || plain.size() > kMaxSave || (mode > 1 && !gameKey)) return PspSaveCrypt::BadInput;
    int dataLen = (int)plain.size(), alignedLen = (dataLen + 15) & ~15;
    PspBytes buf(alignedLen + 0x10, 0);                        // EncryptData moves the data up by 16 for the IV
    std::memcpy(buf.data(), plain.data(), plain.size());
    int r;
    {
        PspKeySession session(keys, missing);
        psp_save_begin();
        r = psp_savedata::EncryptData((unsigned)mode, buf.data(), &dataLen, &alignedLen, hash, mode > 1 ? gameKey : nullptr);
        psp_save_end();
    }
    if (r == 0 && missing.empty())
    {
        // IV + the data's own length, not padded: PPSSPP's Save writes cryptedSize bytes. The cipher is a stream of
        // encrypted counter blocks xored in, so the cut-off pad isn't needed to decrypt, and the hash covers the pad
        // as zeros, which is how DecryptData pads the file again
        buf.resize(dataLen);
        file = std::move(buf);
        return PspSaveCrypt::Ok;
    }
    std::fill(buf.begin(), buf.end(), 0);
    std::memset(hash, 0, 16);
    AddListed(mode, keys, missing);
    return missing.empty() ? PspSaveCrypt::WrongValues : PspSaveCrypt::MissingValues;
#else
    (void)mode; (void)plain; (void)gameKey; (void)keys;
    return PspSaveCrypt::NotSupported;
#endif
}

PspSaveCrypt PspSave_Decrypt(int mode, const PspBytes& file, const uint8_t* gameKey, const uint8_t* expectedHash,
                             const NamedKeys& keys, PspBytes& plain, std::vector<std::string>& missing)
{
    plain.clear();
    missing.clear();
#if RECOMP_PLAYER_KEYS
    if (NeedsFuse(mode)) return PspSaveCrypt::NeedsConsole;
    if (!Known(mode) || file.size() <= 0x10 || file.size() > kMaxSave || (mode > 1 && !gameKey)) return PspSaveCrypt::BadInput;
    int dataLen = (int)file.size(), alignedLen = (dataLen + 15) & ~15;
    PspBytes buf(alignedLen, 0);                               // padded with zeros to 16, as PPSSPP's LoadCryptedSave does
    std::memcpy(buf.data(), file.data(), file.size());
    int r;
    {
        PspKeySession session(keys, missing);
        psp_save_begin();
        r = psp_savedata::DecryptData((unsigned)mode, buf.data(), &dataLen, &alignedLen, mode > 1 ? gameKey : nullptr, expectedHash);
        psp_save_end();
    }
    if (r == 0 && missing.empty())
    {
        buf.resize(dataLen);                                   // the data without its IV
        plain = std::move(buf);
        return PspSaveCrypt::Ok;
    }
    std::fill(buf.begin(), buf.end(), 0);
    AddListed(mode, keys, missing);
    return missing.empty() ? PspSaveCrypt::WrongValues : PspSaveCrypt::MissingValues;
#else
    (void)mode; (void)file; (void)gameKey; (void)expectedHash; (void)keys;
    return PspSaveCrypt::NotSupported;
#endif
}

// own11D0: null when a save is written (PPSSPP's 0x01s at 0x20); the file's own 16 bytes there when one is checked
static PspSaveCrypt UpdateSfoHash(PspBytes& sfo, size_t paramsOffset, int encryptMode, const NamedKeys& keys,
                                  std::vector<std::string>& missing, const uint8_t* own11D0)
{
    missing.clear();
#if RECOMP_PLAYER_KEYS
    if (!Known(encryptMode) || sfo.empty() || sfo.size() > kMaxSave || paramsOffset > sfo.size() || sfo.size() - paramsOffset < 128)
        return PspSaveCrypt::BadInput;
    size_t size = sfo.size();
    PspBytes buf((size + 15) & ~(size_t)15, 0);                // BuildHash reads up to the next 16 bytes: zeros there
    std::memcpy(buf.data(), sfo.data(), size);
    int r;
    {
        PspKeySession session(keys, missing);
        psp_save_begin();
        r = psp_savedata::UpdateHash(buf.data(), (int)size, (int)paramsOffset, encryptMode, own11D0);
        psp_save_end();
    }
    // PPSSPP's BuildHash answers a failed MAC with 16 bytes of 0x01 and success, so a missing value only shows in the
    // names the run noted: then nothing is written
    if (r == 0 && missing.empty())
    {
        std::memcpy(sfo.data(), buf.data(), size);
        return PspSaveCrypt::Ok;
    }
    return missing.empty() ? PspSaveCrypt::WrongValues : PspSaveCrypt::MissingValues;
#else
    (void)sfo; (void)paramsOffset; (void)encryptMode; (void)keys; (void)own11D0;
    return PspSaveCrypt::NotSupported;
#endif
}

PspSaveCrypt PspSave_UpdateSfoHash(PspBytes& sfo, size_t paramsOffset, int encryptMode, const NamedKeys& keys,
                                   std::vector<std::string>& missing)
{
    return UpdateSfoHash(sfo, paramsOffset, encryptMode, keys, missing, nullptr);
}

static uint32_t Le(const PspBytes& b, size_t at, int n)
{
    uint32_t v = 0;
    for (int i = n - 1; i >= 0; i--) v = (v << 8) | b[at + i];
    return v;
}

long PspSave_SfoValueOffset(const PspBytes& sfo, const char* key, uint32_t want)
{
    if (sfo.size() < 20 || std::memcmp(sfo.data(), "\0PSF", 4) != 0) return -1;
    uint64_t keys = Le(sfo, 8, 4), data = Le(sfo, 12, 4), count = Le(sfo, 16, 4);
    if (20 + count * 16 > sfo.size()) return -1;                     // every number from the file is checked first
    size_t klen = std::strlen(key);
    for (uint64_t i = 0; i < count; i++)
    {
        size_t e = 20 + (size_t)i * 16;
        uint64_t k = keys + Le(sfo, e, 2), len = Le(sfo, e + 4, 4), room = Le(sfo, e + 8, 4), at = data + Le(sfo, e + 12, 4);
        if (k + klen + 1 > sfo.size() || std::memcmp(sfo.data() + k, key, klen + 1) != 0) continue;
        if (std::max(len, room) < want || at + want > sfo.size()) return -1;
        return (long)at;
    }
    return -1;
}

int PspSave_SfoMode(const PspBytes& sfo)
{
    long at = PspSave_SfoValueOffset(sfo, "SAVEDATA_PARAMS", 1);
    if (at < 0) return -1;
    switch (sfo[at])
    {
    case 0x00: return 0;
    case 0x01: return 1;
    case 0x21: return 3;
    case 0x41: return 5;
    }
    return 1;                                                        // as PPSSPP: not zero, so encrypted
}

bool PspSave_SfoFileHash(const PspBytes& sfo, const std::string& name, uint8_t hash[16])
{
    const uint32_t rows = 99, row = 32;                              // PPSSPP's FILE_LIST_COUNT_MAX rows of 32 bytes
    long at = PspSave_SfoValueOffset(sfo, "SAVEDATA_FILE_LIST", row);
    if (at < 0 || name.empty() || name.size() > 12) return false;
    for (uint32_t i = 0; i < rows && (size_t)at + (i + 1) * row <= sfo.size(); i++)
    {
        const uint8_t* r = sfo.data() + at + i * row;
        if (r[0] == 0) break;
        if (strnlen((const char*)r, 13) == name.size() && std::memcmp(r, name.data(), name.size()) == 0)
        {
            std::memcpy(hash, r + 13, 16);
            return true;
        }
    }
    return false;
}

PspSaveCrypt PspSave_CheckSfoHash(const PspBytes& sfo, const NamedKeys& keys, std::vector<std::string>& missing)
{
    missing.clear();
    int mode = PspSave_SfoMode(sfo);
    long at = PspSave_SfoValueOffset(sfo, "SAVEDATA_PARAMS", 128);
    if (mode <= 0 || at < 0) return PspSaveCrypt::BadInput;
    PspBytes again = sfo;
    // The file's own 11D0 hash (0x20) stays in: a console-made save has its real, console-bound one there and its 1220
    // and 11C0 hashes cover it; a save written by PPSSPP or us has the 0x01s there (rev-pss, 194-read.md FIX 1)
    uint8_t own11D0[16];
    std::memcpy(own11D0, sfo.data() + at + 0x20, 16);
    PspSaveCrypt r = UpdateSfoHash(again, (size_t)at, mode, keys, missing, own11D0);
    if (r != PspSaveCrypt::Ok) return r;
    bool same = std::memcmp(again.data() + at + 0x10, sfo.data() + at + 0x10, 16) == 0;
    if (mode != 1) same = same && std::memcmp(again.data() + at + 0x70, sfo.data() + at + 0x70, 16) == 0;
    return same ? PspSaveCrypt::Ok : PspSaveCrypt::WrongValues;
}

std::string PspSave_Message(PspSaveCrypt r, const std::vector<std::string>& missing)
{
    std::string names;
    for (auto& n : missing) names += (names.empty() ? "" : ", ") + n;
    switch (r)
    {
    case PspSaveCrypt::Ok: return {};
    case PspSaveCrypt::MissingValues: return "This game's saves need " + std::string(missing.size() == 1 ? "a value that isn't" : "values that aren't") + " in your key file: " + names + ".";
    case PspSaveCrypt::WrongValues: return "This save doesn't open with these values: one of them is wrong, or the save is damaged.";
    case PspSaveCrypt::NeedsConsole: return "This save is tied to the console it was made on and can't be opened here.";
    case PspSaveCrypt::BadInput: return "This save is damaged.";
    case PspSaveCrypt::NotSupported: return "This game's saves are encrypted, which this version of the program doesn't read.";
    }
    return {};
}
