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

PspSaveCrypt PspSave_UpdateSfoHash(PspBytes& sfo, size_t paramsOffset, int encryptMode, const NamedKeys& keys,
                                   std::vector<std::string>& missing)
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
        r = psp_savedata::UpdateHash(buf.data(), (int)size, (int)paramsOffset, encryptMode);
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
    (void)sfo; (void)paramsOffset; (void)encryptMode; (void)keys;
    return PspSaveCrypt::NotSupported;
#endif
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
