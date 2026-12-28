// SPDX-License-Identifier: GPL-3.0-or-later
// Tests for families/psp/save_keys.cpp: the glue between PPSSPP's SavedataParam (as the PSP family runs it) and
// psp_save_crypt. Every value is MADE UP (a counter); the key file is written by the test into a temporary folder.
// The calls copy what SavedataParam::Save and ::LoadCryptedSave do (06d5847): the buffer sizes, the in-place layout,
// the length bookkeeping, UpdateHash on a PARAM.SFO whose SAVEDATA_PARAMS are zeros. What they show: a save written
// through the glue reads back through the glue and through psp_save_crypt directly; the key file is read again at
// every call (taken away or changed between calls, the next call notices); without a key file or with values missing
// everything fails the way PPSSPP does without keys (so the save stays plain) and the player is told which values.
#include "../../families/psp/save_keys.h"
#include "psp_save_crypt.h"
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <string>
#include <vector>
#define CHECK(c) do { if (!(c)) { std::printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

namespace fs = std::filesystem;

#if RECOMP_PLAYER_KEYS
static std::string Hex(const std::vector<uint8_t>& v)
{
    static const char* d = "0123456789abcdef";
    std::string s;
    for (uint8_t b : v) { s += d[b >> 4]; s += d[b & 15]; }
    return s;
}

// The made-up values of every name the decryption knows, as a key file's text (name = hex), leaving out `skip`
static std::string MadeUpKeyFile(uint32_t x, const std::string& skip, NamedKeys* keep)
{
    std::string text = "# made-up values for the test\n";
    for (auto& [name, size] : PspPlain_KeyNames())
    {
        std::vector<uint8_t> v(size);
        for (auto& b : v) { x = x * 1103515245u + 12345u; b = (uint8_t)(x >> 16); }
        if (keep) (*keep)[name] = v;
        if (name != skip) text += name + " = " + Hex(v) + "\n";
    }
    return text;
}
#endif

static void Write(const fs::path& p, const std::string& text) { std::ofstream(p, std::ios::binary) << text; }

// What SavedataParam::Save does with the game's data: a buffer of align16(size) + 16, EncryptData in place.
// Returns the bytes Save writes (cryptedSize of them), or nothing if EncryptData failed
static std::vector<uint8_t> SaveLikePpsspp(int mode, const std::vector<uint8_t>& plain, const uint8_t* gameKey, uint8_t hash[16], int& result)
{
    int cryptedSize = (int)plain.size(), aligned = (cryptedSize + 15) & ~15;
    std::vector<uint8_t> buf(aligned + 0x10, 0);
    if (!plain.empty()) std::memcpy(buf.data(), plain.data(), plain.size());   // (memcpy from an empty vector's null data is UB)
    result = psp_save_keys::encrypt((unsigned)mode, buf.data(), &cryptedSize, &aligned, hash, gameKey);
    if (result != 0) return {};
    buf.resize(cryptedSize);
    return buf;
}

// What SavedataParam::LoadCryptedSave does: a buffer of align16(size), zero padded, DecryptData in place
static int LoadLikePpsspp(int mode, const std::vector<uint8_t>& file, const uint8_t* gameKey, const uint8_t* hash, std::vector<uint8_t>& out)
{
    int saveSize = (int)file.size(), align = (saveSize + 15) & ~15;
    std::vector<uint8_t> buf(align, 0);
    if (!file.empty()) std::memcpy(buf.data(), file.data(), file.size());   // empty when an earlier step failed: FAIL lines, not a UBSan abort
    int r = psp_save_keys::decrypt((unsigned)mode, buf.data(), &saveSize, &align, gameKey, hash);
    if (r == 0) out.assign(buf.begin(), buf.begin() + saveSize);
    return r;
}

void PspSaveKeysTests(int& fails)
{
    const fs::path dir = fs::temp_directory_path() / ("recomparch_save_keys_test_" + std::to_string((unsigned long long)std::hash<std::string>{}(fs::current_path().string()) % 100000));
    std::error_code ec;
    fs::remove_all(dir, ec);
    fs::create_directories(dir, ec);
    const fs::path keyFile = dir / "psp.key";
    uint8_t gameKey[16]; for (int i = 0; i < 16; i++) gameKey[i] = (uint8_t)(0x31 + i * 5);
    std::vector<uint8_t> plain(1234); for (size_t i = 0; i < plain.size(); i++) plain[i] = (uint8_t)(i * 7 + 3);
    uint8_t hash[16];
    int r = 0;

    // No key file named: saves stay plain (on() false, every call fails, nothing is said when writing)
    psp_save_keys::set_file("");
    CHECK(!psp_save_keys::on());
    CHECK(SaveLikePpsspp(1, plain, nullptr, hash, r).empty() && r != 0);
    CHECK(psp_save_keys::last_message().empty());
    std::vector<uint8_t> back;
    CHECK(LoadLikePpsspp(1, std::vector<uint8_t>(64, 9), nullptr, nullptr, back) != 0);
#if RECOMP_PLAYER_KEYS
    CHECK(psp_save_keys::last_message().find("key file") != std::string::npos);   // reading an encrypted save: told

    NamedKeys made;
    Write(keyFile, MadeUpKeyFile(4242, "", &made));
    psp_save_keys::set_file(keyFile.string());
    CHECK(psp_save_keys::on());
    for (int mode : {1, 3, 5})
    {
        const uint8_t* key = mode > 1 ? gameKey : nullptr;
        std::vector<uint8_t> file = SaveLikePpsspp(mode, plain, key, hash, r);
        CHECK(r == 0 && file.size() == plain.size() + 16);
        // Through the glue as LoadCryptedSave does it, with and without the listed hash
        CHECK(LoadLikePpsspp(mode, file, key, hash, back) == 0 && back == plain);
        CHECK(LoadLikePpsspp(mode, file, key, nullptr, back) == 0 && back == plain);
        // And through psp_save_crypt directly, with the same values: the glue changes nothing in the format
        std::vector<std::string> missing; PspBytes direct;
        CHECK(PspSave_Decrypt(mode, file, key, hash, made, direct, missing) == PspSaveCrypt::Ok && direct == plain);
        // A damaged file with its hash: refused (PPSSPP's -8, data untouched)
        std::vector<uint8_t> bad = file; if (bad.size() > 40) bad[40] ^= 1;   // (empty when the save above failed)
        CHECK(LoadLikePpsspp(mode, bad, key, hash, back) == -8);
        // PARAM.SFO's hashes, as Save calls UpdateHash: SAVEDATA_PARAMS zeros, the file padded to 16 by the caller
        std::vector<uint8_t> sfo(0x400, 0); for (size_t i = 0; i < sfo.size(); i++) sfo[i] = (uint8_t)(i * 13);
        std::memcpy(sfo.data(), "\0PSF", 4);
        const int at = 0x200; std::memset(sfo.data() + at, 0, 128);
        std::vector<uint8_t> orig = sfo;
        CHECK(psp_save_keys::update_hash(sfo.data(), (int)sfo.size(), at, mode) == 0);
        CHECK(sfo[at] == (uint8_t)(0x01 | ((mode & 6) << 4)));
        PspBytes viaApi = orig;
        CHECK(PspSave_UpdateSfoHash(viaApi, at, mode, made, missing) == PspSaveCrypt::Ok && viaApi == sfo);
    }

    // The key file is read again at every call: changed between the save and the load, the load notices
    uint8_t hash1[16];
    std::vector<uint8_t> file1 = SaveLikePpsspp(1, plain, nullptr, hash1, r);
    CHECK(r == 0);
    Write(keyFile, MadeUpKeyFile(999, "", nullptr));            // other values now
    CHECK(LoadLikePpsspp(1, file1, nullptr, hash1, back) == -8);  // the MAC row differs: refused
    // ... and a value taken out: the call fails, the player hears its name, the next save stays plain
    Write(keyFile, MadeUpKeyFile(4242, "psp_kirk_vault_04", nullptr));
    CHECK(SaveLikePpsspp(1, plain, nullptr, hash, r).empty() && r != 0);
    CHECK(psp_save_keys::last_message().find("psp_kirk_vault_04") != std::string::npos);
    std::vector<uint8_t> sfo(0x300, 7); const std::vector<uint8_t> sfoOrig = sfo;
    Write(keyFile, MadeUpKeyFile(4242, "psp_kirk_vault_03", nullptr));
    CHECK(psp_save_keys::update_hash(sfo.data(), (int)sfo.size(), 0x100, 1) != 0 && sfo == sfoOrig);   // untouched: stays "plain"
    // back to the right file: works again without a restart
    Write(keyFile, MadeUpKeyFile(4242, "", nullptr));
    CHECK(LoadLikePpsspp(1, file1, nullptr, hash1, back) == 0 && back == plain);
    // A file that isn't a key file: told, nothing done
    Write(keyFile, "this is not a key file\n");
    CHECK(SaveLikePpsspp(1, plain, nullptr, hash, r).empty() && r != 0);
    CHECK(!psp_save_keys::last_message().empty());
    // The file taken away: on() says so, calls fail
    fs::remove(keyFile, ec);
    CHECK(!psp_save_keys::on());
    CHECK(SaveLikePpsspp(1, plain, nullptr, hash, r).empty() && r != 0);
    // ... and what the player is told fits the path: a read writes nothing, a write stays plain
    CHECK(LoadLikePpsspp(1, file1, nullptr, hash1, back) != 0);
    CHECK(psp_save_keys::last_message().find("can't be read") != std::string::npos &&
          psp_save_keys::last_message().find("written") == std::string::npos);
    CHECK(SaveLikePpsspp(1, plain, nullptr, hash, r).empty() && r != 0);
    CHECK(psp_save_keys::last_message().find("written without encryption") != std::string::npos);
    // A file too big for a key file (over player_key.cpp's 64 KiB cap) isn't read at all
    Write(keyFile, MadeUpKeyFile(4242, "", nullptr) + std::string(64 << 10, '#'));
    CHECK(SaveLikePpsspp(1, plain, nullptr, hash, r).empty() && r != 0);
    CHECK(psp_save_keys::last_message().find("can't be read") != std::string::npos);
    // Console-bound modes are refused
    Write(keyFile, MadeUpKeyFile(4242, "", nullptr));
    CHECK(SaveLikePpsspp(2, plain, gameKey, hash, r).empty() && r != 0);
    CHECK(psp_save_keys::last_message().find("console") != std::string::npos);
#else
    // Without player keys: never on, and an encrypted save is not read
    Write(keyFile, "psp_kirk_vault_03 = " + std::string(32, 'a') + "\n");
    psp_save_keys::set_file(keyFile.string());
    CHECK(!psp_save_keys::on());
    CHECK(SaveLikePpsspp(1, plain, nullptr, hash, r).empty() && r != 0);
    CHECK(LoadLikePpsspp(1, std::vector<uint8_t>(64, 9), nullptr, nullptr, back) != 0);
    CHECK(!psp_save_keys::last_message().empty());
#endif
    psp_save_keys::set_file("");
    fs::remove_all(dir, ec);
}
