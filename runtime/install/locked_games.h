// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Games that the player has in a form no console family opens as it is: encrypted programs, disc images and packages of the
// PlayStation 3, Vita, Wii U, 3DS and PSP. They are turned into the readable form once, while the game is installed; building,
// checking and playing never see a key. This file joins the consoles' own modules (ps3_plain.h, vita_plain.h, wiiu_plain.h,
// n3ds_plain.h, psp_plain.h) to the installer; what their files are and how they are opened is all in those.
//
// Only consoles that are shown (rom_games.h RomConsole_At) take part. An install looks like a game folder's (rom_sets.h): the
// readable files under folder/, and "main" and "file" lines in recomparch_release.txt. A game that is readable already needs no
// key file here either (a decrypted 3DS package, a PS3 folder with a resigned program), also with RECOMP_PLAYER_KEYS=OFF;
// encrypted ones are none of ours then, and the console's own sentence says what they are (Rom_Instead).
//
//   PlayStation 3  EBOOT.BIN in its game's folder (USRDIR), a single .self, or the disc's .iso
//   Vita           an encrypted .vpk, or eboot.bin in the game's folder (beside sce_sys)
//   Wii U          .wud, .wux, or title.tmd in a title's folder
//   3DS            .cia, or an encrypted .3ds, .cci or .cxi
//   PSP            EBOOT.BIN, .prx or .pbp with an encrypted program. A game from the PlayStation Store (NPUMDIMG) is refused:
//                  it holds a disc, which the PSP's row takes from nobody yet. Whoever adds that: only with the player's own
//                  licence, after PspDrm_RifMatchesGame and PspDrm_KeyFromRif both succeed (psp_npdrm.h).
#include "install.h"
#include "player_key.h"
#include "rom_games.h"

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

// Whether a console that is shown installs this file by the step here (asked before Rom_IsFile)
bool LockedGame_Is(const std::filesystem::path& file);
// Whether that file is encrypted, so that installing it asks for `which`, its console's key file (Install_NeedsKey). A readable
// one that is only packed the console's way (a homebrew .cia, a program that is merely wrapped) needs none
bool LockedGame_NeedsKey(const std::filesystem::path& file, PlayerKey& which);
// The file endings that go with it, without their dots ("wud"), for the file dialogs
std::vector<std::string> LockedGame_Endings();
// Its ID and name. No key is needed or asked for. title: the game chosen on a disc with several (InstallAnswers), 0: none yet
bool LockedGame_Read(const std::filesystem::path& file, uint64_t title, RomInfo& out, std::string& error);
// Installing again a game that came from a disc with several: whether one of the disc's games has this ID. true: `rom` is that game,
// and progress.answers names it. false: none has it; or error (and progress.question) say what the player has to give first. Nothing is
// written; `scratch` is a folder that may be made for it
bool LockedGame_FindTitle(const std::filesystem::path& file, const std::string& id, const std::filesystem::path& scratch, RomInfo& rom,
                          InstallProgress& progress, std::string& error);
// Writes the readable game into the new install `to` and adds its lines to the marker's text. progress.answers: what the player
// was asked for before. false: error says why; if the player can help, progress.question says what to ask (its text is the error
// too). A console's key file that is missing is told as everywhere, by PlayerKey_IsMissingError(error)
bool LockedGame_Unlock(const std::filesystem::path& file, const RomInfo& rom, const std::filesystem::path& to, std::string& marker,
                       InstallProgress& progress, std::string& error);
