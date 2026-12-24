// SPDX-License-Identifier: GPL-3.0-or-later
// save_keys.cpp: see save_keys.h. Turns PPSSPP's in-place calling convention into runtime/install/psp_save_crypt.h's
// and reads the player's key file afresh for every call.
#include "save_keys.h"
#include "psp_save_crypt.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <mutex>
#include <set>
#include <sstream>

namespace psp_save_keys {
namespace {

std::mutex g_lock;              // the file name and the messages (the cipher's own lock is in PspKeySession)
std::string g_file;
std::string g_last;
std::set<std::string> g_told;   // each sentence goes to standard error once per run
constexpr std::streamoff kMaxKeyFile = 64 << 10;   // the same cap as runtime/install/player_key.cpp's key-file reader

std::filesystem::path Utf8Path(const std::string& s) { return std::filesystem::path(std::u8string(s.begin(), s.end())); }

// Tells the player (standard error, once per sentence); never holds a value
void Tell(const std::string& sentence)
{
    std::lock_guard<std::mutex> guard(g_lock);
    g_last = sentence;
    if (g_told.insert(sentence).second) fprintf(stderr, "PSP saves: %s\n", sentence.c_str());
}

// Reads the key file now and keeps only the save values (the KIRK rows and psp_save_*): every other value of the
// player's file is wiped at once. False: no file, or one that isn't a key file (the player is told)
bool LoadSaveValues(NamedKeys& keys, bool reading)
{
#if !RECOMP_PLAYER_KEYS
    // (a build without the player's keys: the key file isn't even opened)
    if (reading) Tell(PspSave_Message(PspSaveCrypt::NotSupported, {}));
    (void)keys;
    return false;
#endif
    std::string file;
    {
        std::lock_guard<std::mutex> guard(g_lock);
        file = g_file;
    }
    if (file.empty())
    {
        // writing: saves simply stay plain, as without keys. Reading an encrypted save: say what it needs
        if (reading) Tell("This save is encrypted. Reading it needs the PSP key file.");
        return false;
    }
    // what the player is told when the file can't be read: reading a save writes nothing, so say so on that path
    const char* cantRead = reading ? "The PSP key file can't be read, so this encrypted save can't be read."
                                   : "The PSP key file can't be read, so this save is written without encryption.";
    std::string text;
    {
        std::ifstream in(Utf8Path(file), std::ios::binary);
        if (!in) { Tell(cantRead); return false; }
        // sized once from the file's length and read in one go: a string grown in steps would leave earlier,
        // freed copies of the key text behind in memory (only this one buffer is wiped below)
        in.seekg(0, std::ios::end);
        const std::streamoff size = in.tellg();
        in.seekg(0, std::ios::beg);
        if (size < 0 || size > kMaxKeyFile) { Tell(cantRead); return false; }
        text.resize((size_t)size);
        if (size > 0 && !in.read(text.data(), size))
        {
            std::fill(text.begin(), text.end(), '\0');
            Tell(cantRead);
            return false;
        }
    }
    NamedKeys all;
    std::string error;
    const bool ok = PlayerKey_ParseNamed(text, all, error);
    std::fill(text.begin(), text.end(), '\0');      // the file's text held every value
    if (!ok) { PlayerKey_WipeNamed(all); Tell(error); return false; }
    for (auto& [name, value] : all)
        if (name.rfind("psp_save_", 0) == 0 || name.rfind("psp_kirk_vault_", 0) == 0) keys[name] = value;
    PlayerKey_WipeNamed(all);
    return true;
}

// What a failed call tells the player
void TellResult(PspSaveCrypt r, const std::vector<std::string>& missing)
{
    if (r != PspSaveCrypt::Ok) Tell(PspSave_Message(r, missing));
}

}  // namespace

void set_file(const std::string& path)
{
    std::lock_guard<std::mutex> guard(g_lock);
    g_file = path;
    g_last.clear();
    g_told.clear();
}

bool on()
{
#if RECOMP_PLAYER_KEYS
    std::string file;
    {
        std::lock_guard<std::mutex> guard(g_lock);
        file = g_file;
    }
    std::error_code ec;
    return !file.empty() && std::filesystem::is_regular_file(Utf8Path(file), ec);
#else
    return false;
#endif
}

int encrypt(unsigned mode, uint8_t* data, int* dataLen, int* alignedLen, uint8_t* hash, const uint8_t* gameKey)
{
    if (!data || !dataLen || !alignedLen || !hash || *dataLen <= 0 || *alignedLen < *dataLen) return -1;
    NamedKeys keys;
    if (!LoadSaveValues(keys, false)) return -1;
    const PspBytes plain(data, data + *dataLen);
    PspBytes file;
    std::vector<std::string> missing;
    const PspSaveCrypt r = PspSave_Encrypt((int)mode, plain, gameKey, keys, file, hash, missing);
    PlayerKey_WipeNamed(keys);
    if (r != PspSaveCrypt::Ok) { TellResult(r, missing); return -1; }
    // PPSSPP's result: IV + the encrypted data, the pad up to the 16-byte boundary zeroed, both lengths + 16
    // (psp_save_crypt gives the file without its pad: the pad is encrypted zeros the caller never writes)
    const int aligned = *alignedLen + 0x10;
    std::memset(data, 0, (size_t)aligned);
    std::memcpy(data, file.data(), std::min(file.size(), (size_t)aligned));
    *dataLen += 0x10;
    *alignedLen = aligned;
    return 0;
}

int decrypt(unsigned mode, uint8_t* data, int* dataLen, int* alignedLen, const uint8_t* gameKey, const uint8_t* expectedHash)
{
    if (!data || !dataLen || !alignedLen || *dataLen <= 0x10 || *alignedLen < *dataLen) return -1;
    NamedKeys keys;
    if (!LoadSaveValues(keys, true)) return -1;
    const PspBytes file(data, data + *dataLen);
    PspBytes plain;
    std::vector<std::string> missing;
    const PspSaveCrypt r = PspSave_Decrypt((int)mode, file, gameKey, expectedHash, keys, plain, missing);
    PlayerKey_WipeNamed(keys);
    if (r != PspSaveCrypt::Ok) { TellResult(r, missing); return r == PspSaveCrypt::WrongValues ? -8 : -1; }
    std::memcpy(data, plain.data(), plain.size());
    *dataLen -= 0x10;
    *alignedLen -= 0x10;
    return 0;
}

int update_hash(uint8_t* sfo, int sfoSize, int paramsOffset, int mode)
{
    if (!sfo || sfoSize <= 0 || paramsOffset < 0) return -1;
    NamedKeys keys;
    if (!LoadSaveValues(keys, false)) return -1;
    PspBytes copy(sfo, sfo + sfoSize);
    std::vector<std::string> missing;
    const PspSaveCrypt r = PspSave_UpdateSfoHash(copy, (size_t)paramsOffset, mode, keys, missing);
    PlayerKey_WipeNamed(keys);
    if (r != PspSaveCrypt::Ok) { TellResult(r, missing); return -1; }
    std::memcpy(sfo, copy.data(), (size_t)sfoSize);
    return 0;
}

std::string last_message()
{
    std::lock_guard<std::mutex> guard(g_lock);
    return g_last;
}

}  // namespace psp_save_keys
