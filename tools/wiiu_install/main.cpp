// SPDX-License-Identifier: GPL-3.0-or-later
// recomparch_wiiu_install: installs a Wii U game the player owns into the decrypted code/, content/, meta/ folders
// that tools/build_cafe_game.py takes (runtime/install/wiiu_plain.h does the work):
//   recomparch_wiiu_install <game> <out folder> [--key-file <Wii U key file>] [--disc-key <file>]
//     <game>        a decrypted game's folder (nothing is copied: its path is printed), a NUS title's folder
//                   (title.tmd, title.tik or cetk, the .app files), or a .wud / .wux / game_part1.wud disc image
//     --key-file    the player's Wii U key file ("wiiu_common = <32 hex digits>"); default: keys/wiiu.key beside this
//                   program
//     --disc-key    a file with the disc image's key (16 bytes or 32 hex digits), if it doesn't lie beside the image
// Prints one line "<result>: <sentence>" (Plain: the folder) and exits 0 only for Plain. The key file's values are
// read here, used once and wiped; they are never printed, passed on or written anywhere.
#include "wiiu_plain.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <string>

namespace fs = std::filesystem;

static const char* Name(WiiuOpen w)
{
    switch (w)
    {
    case WiiuOpen::Plain: return "Plain";
    case WiiuOpen::AskKeyFile: return "AskKeyFile";
    case WiiuOpen::AskDiscKey: return "AskDiscKey";
    case WiiuOpen::Refused: return "Refused";
    case WiiuOpen::Damaged: return "Damaged";
    case WiiuOpen::PartMissing: return "PartMissing";
    case WiiuOpen::TooBig: return "TooBig";
    case WiiuOpen::NotSupported: return "NotSupported";
    }
    return "?";
}

int main(int argc, char** argv)
{
    if (argc < 3 || std::strcmp(argv[1], "--help") == 0)
    {
        std::printf("usage: recomparch_wiiu_install <game> <out folder> [--key-file <file>] [--disc-key <file>]\n");
        return 2;
    }
    fs::path keyFile = fs::path(argv[0]).parent_path() / "keys" / "wiiu.key", discKeyFile;
    for (int i = 3; i < argc; i += 2)
    {
        if (i + 1 < argc && std::strcmp(argv[i], "--key-file") == 0) keyFile = argv[i + 1];
        else if (i + 1 < argc && std::strcmp(argv[i], "--disc-key") == 0) discKeyFile = argv[i + 1];
        else { std::printf("Refused: unknown option %s\n", argv[i]); return 2; }
    }
    // the key file (if there is one): "name = hex digits" lines, checked as the program's key screens check them
    NamedKeys keys;
    bool haveKeys = false;
    std::error_code ec;
    if (fs::is_regular_file(keyFile, ec) && fs::file_size(keyFile, ec) <= 64 * 1024)
    {
        std::ifstream in(keyFile, std::ios::binary);
        std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        std::string error;
        haveKeys = PlayerKey_ParseNamed(text, keys, error) && WiiuPlain_CheckValues(keys, error);
        std::fill(text.begin(), text.end(), '\0');
        if (!haveKeys)
        {
            PlayerKey_WipeNamed(keys);
            std::printf("AskKeyFile: %s\n", error.c_str());
            return 1;
        }
    }
    std::vector<std::array<uint8_t, 16>> discKeys;
    if (!discKeyFile.empty() && !WiiuPlain_ReadDiscKeys(discKeyFile, discKeys))
    {
        PlayerKey_WipeNamed(keys);
        std::printf("AskDiscKey: That file doesn't hold a disc key (16 bytes, or 32 hex digits).\n");
        return 1;
    }
    WiiuOpenResult r;
    if (discKeys.empty()) r = WiiuPlain_Install(argv[1], argv[2], haveKeys ? &keys : nullptr);
    else
        for (const auto& k : discKeys)   // each key of the file, until one opens the image
        {
            r = WiiuPlain_Install(argv[1], argv[2], haveKeys ? &keys : nullptr, k.data());
            if (r.what != WiiuOpen::AskDiscKey) break;
        }
    PlayerKey_WipeNamed(keys);
    for (auto& k : discKeys) std::fill(k.begin(), k.end(), (uint8_t)0);
    if (r.what == WiiuOpen::Plain) std::printf("Plain: %s\n", (const char*)r.folder.u8string().c_str());
    else std::printf("%s: %s\n", Name(r.what), r.message.c_str());
    return r.what == WiiuOpen::Plain ? 0 : 1;
}
