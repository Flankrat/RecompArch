// SPDX-License-Identifier: GPL-3.0-or-later
// recomparch_psp_save_check KEYFILE SAVEFOLDER [GAMEKEY | @GAMEKEYFILE | -]
// Checks one PSP save folder (made on a PSP or in PPSSPP) against RecompArch's save code (runtime/install/psp_save_crypt.h),
// with the player's own key file. For the player or a developer to run on their own files: it shows whether this
// program computes the same hashes as the console did. It prints results only - never a key value, never save data.
//   1. PARAM.SFO: the save's mode, and whether its hashes of itself match ours.
//   2. Each data file PARAM.SFO lists with a hash: whether it opens with that hash. Modes 3 and 5 need the game's own
//      16-byte key (32 hex digits): typed as the third argument, read from a file (@FILE), or from standard input (-).
//      Typed on the command line it can end up in the shell's history, so @FILE or - is kinder. Without it those
//      files are skipped.
//   3. Each file that opened: encrypted again and opened back (our own round trip).
// Exit code 0 when everything that was checked matched (and for --help). Built only with RECOMP_PLAYER_KEYS.
#include "psp_save_crypt.h"
#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>

namespace fs = std::filesystem;

// Reads a whole file of at most `most` bytes (PARAM.SFO and key files are small; save data far below 64 MB)
static bool ReadFile(const fs::path& p, PspBytes& out, size_t most)
{
    std::error_code ec;
    const auto size = fs::file_size(p, ec);
    if (ec || size > most) return false;
    std::ifstream f(p, std::ios::binary);
    if (!f) return false;
    out.assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
    return out.size() <= most;
}

// Exactly 32 hex digits (spaces or a line end around them allowed), nothing else
static bool Hex16(std::string s, uint8_t out[16])
{
    while (!s.empty() && std::isspace((unsigned char)s.back())) s.pop_back();
    size_t start = 0;
    while (start < s.size() && std::isspace((unsigned char)s[start])) start++;
    bool ok = s.size() - start == 32;
    for (size_t i = 0; ok && i < 32; i++) ok = std::isxdigit((unsigned char)s[start + i]) != 0;
    for (int i = 0; ok && i < 16; i++) out[i] = (uint8_t)std::stoul(s.substr(start + 2 * i, 2), nullptr, 16);
    std::fill(s.begin(), s.end(), '\0');
    return ok;
}

// The game key from the argument: the digits themselves, @FILE or - (standard input)
static bool GameKey(const char* arg, uint8_t out[16])
{
    std::string text;
    if (!std::strcmp(arg, "-")) std::getline(std::cin, text);
    else if (arg[0] == '@')
    {
        PspBytes b;
        if (!ReadFile(arg + 1, b, 4096)) return false;
        text.assign(b.begin(), b.end());
        std::fill(b.begin(), b.end(), 0);
    }
    else text = arg;
    bool ok = Hex16(text, out);
    std::fill(text.begin(), text.end(), '\0');
    return ok;
}

int main(int argc, char** argv)
{
    if (argc < 3 || !std::strcmp(argv[1], "--help"))
    {
        std::printf("usage: recomparch_psp_save_check KEYFILE SAVEFOLDER [GAMEKEY | @GAMEKEYFILE | -]\n"
                    "Checks a PSP save against RecompArch's save code with your own key file. Prints results only.\n"
                    "GAMEKEY: the game's 16-byte key as 32 hex digits (modes 3 and 5). Typed here it can end up in the shell's\n"
                    "history: @FILE reads it from a file, - from standard input.\n");
        return argc >= 2 && !std::strcmp(argv[1], "--help") ? 0 : 2;
    }
    PspBytes keyText, sfo;
    if (!ReadFile(argv[1], keyText, 1u << 20)) { std::printf("can't read the key file\n"); return 2; }
    NamedKeys keys; std::string err;
    std::string text(keyText.begin(), keyText.end());
    std::fill(keyText.begin(), keyText.end(), 0);
    bool parsed = PlayerKey_ParseNamed(text, keys, err);
    std::fill(text.begin(), text.end(), '\0');      // it held every value of the file
    if (!parsed) { std::printf("key file: %s\n", err.c_str()); return 2; }
    fs::path dir = argv[2];
    if (!ReadFile(dir / "PARAM.SFO", sfo, 1u << 20)) { std::printf("no PARAM.SFO in that folder\n"); PlayerKey_WipeNamed(keys); return 2; }
    uint8_t gameKey[16] = {}; bool haveGameKey = argc > 3 && GameKey(argv[3], gameKey);
    if (argc > 3 && !haveGameKey) { std::printf("GAMEKEY must be 32 hex digits\n"); PlayerKey_WipeNamed(keys); return 2; }

    int bad = 0;
    std::vector<std::string> missing;
    int mode = PspSave_SfoMode(sfo);
    if (mode <= 0)
    {
        std::printf("PARAM.SFO: %s\n", mode == 0 ? "not encrypted (nothing to check)" : "no SAVEDATA_PARAMS (not a save?)");
        PlayerKey_WipeNamed(keys);
        return mode == 0 ? 0 : 1;
    }
    std::printf("mode: %d\n", mode);
    PspSaveCrypt r = PspSave_CheckSfoHash(sfo, keys, missing);
    std::printf("PARAM.SFO hashes: %s\n", r == PspSaveCrypt::Ok ? "match" : PspSave_Message(r, missing).c_str());
    bad += r != PspSaveCrypt::Ok;

    std::error_code ec;
    for (auto& entry : fs::directory_iterator(dir, ec))
    {
        std::string name = entry.path().filename().string();
        uint8_t listed[16], zero[16] = {};
        if (!entry.is_regular_file() || !PspSave_SfoFileHash(sfo, name, listed) || !std::memcmp(listed, zero, 16)) continue;
        if (mode > 1 && !haveGameKey) { std::printf("%s: skipped (mode %d needs the game's key)\n", name.c_str(), mode); continue; }
        PspBytes file, plain, again, back; uint8_t h[16];
        if (!ReadFile(entry.path(), file, 64u << 20)) { std::printf("%s: can't read (or larger than 64 MB)\n", name.c_str()); bad++; continue; }
        const uint8_t* gk = haveGameKey ? gameKey : nullptr;
        r = PspSave_Decrypt(mode, file, gk, listed, keys, plain, missing);
        std::printf("%s: %s\n", name.c_str(), r == PspSaveCrypt::Ok ? "opens (its hash matches)" : PspSave_Message(r, missing).c_str());
        if (r != PspSaveCrypt::Ok) { bad++; continue; }
        bool round = PspSave_Encrypt(mode, plain, gk, keys, again, h, missing) == PspSaveCrypt::Ok &&
                     PspSave_Decrypt(mode, again, gk, h, keys, back, missing) == PspSaveCrypt::Ok && back == plain;
        std::printf("%s: encrypted again and opened back: %s\n", name.c_str(), round ? "OK" : "FAILED");
        bad += !round;
        std::fill(plain.begin(), plain.end(), 0); std::fill(back.begin(), back.end(), 0);
    }
    PlayerKey_WipeNamed(keys);
    std::memset(gameKey, 0, sizeof(gameKey));
    std::printf("%s\n", bad ? "SOME CHECKS FAILED" : "ALL CHECKS MATCHED");
    return bad ? 1 : 0;
}
