// SPDX-License-Identifier: GPL-2.0-or-later
// The game's disc, as the installed game folder holds it (the "data dir"): its files under
// files/, its system area under sys/ (boot.bin, bi2.bin, apploader.img, main.dol, fst.bin), and
// optionally tmd.bin, ticket.bin and disc/unencrypted.bin. Reads of the disc (DI, /dev/di) are
// served from those files as if from the disc's data partition, with mods' replacement files in
// place of the disc's (mods/mods.h).
#pragma once
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

struct ModInfo;

// Opens the disc in dataDir (isoPath: the image, for raw reads when the folder has no
// disc/unencrypted.bin) with these mods; false (logged) if it is not a usable disc folder
bool Disc_Open(const std::string& dataDir, const std::string& isoPath, const std::vector<ModInfo>& mods);

// The data partition, with the mods' files: len bytes at offset (bytes) into out. Parts no file
// covers read as zeros. Thread-safe.
bool Disc_ReadPartition(uint64_t offset, uint32_t len, uint8_t* out);
// The disc image itself (unencrypted area): len bytes at offset; false without an image
bool Disc_ReadRaw(uint64_t offset, uint32_t len, uint8_t* out);
// A whole file by its path below files/ (the mod's file if a mod replaces it)
bool Disc_ReadFileByPath(const std::string& discPath, std::string& out);

// File-system table handed to the game; entries of mod-replaced files already point to where the
// replacement sits and how long it is
const std::vector<uint8_t>& Disc_Fst();
// The disc header (the first 0x440 bytes of boot.bin)
const uint8_t* Disc_Header();
const std::string& Disc_DataDir();
// Where the data partition starts on the disc (0 on GameCube)
uint64_t Disc_PartitionOffset();
// The host files read last, newest first (at most 16)
std::vector<std::filesystem::path> Disc_RecentFiles();
