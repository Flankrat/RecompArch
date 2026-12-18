// SPDX-License-Identifier: GPL-2.0-or-later
// GameBanana client: reads the public v11 API for the current game's mod listing and a mod's
// profile page. The fetch functions block on the network; call them from worker threads.
#pragma once
#include <cstdint>
#include "game.h"
#include <string>
#include <vector>

// One downloadable file of a mod (profile answer).
struct GbFile
{
    uint64_t id = 0;
    std::string name;          // shown to the player, used as the saved file's name
    std::string url;           // download address
    std::string md5;
    std::string version;
    std::string description;
    uint64_t size = 0;         // bytes
    int64_t added = 0;         // upload time, seconds since 1970
    bool archived = false;
    bool clean = true;         // false when GameBanana's file checks flagged it
};

// One mod as the listing or its profile page describes it.
struct GbMod
{
    uint64_t id = 0;
    std::string model;                  // API model name, "Mod" or "Sound"
    std::string name, author, category, version;
    std::string summary;                // one-line description (profile answer)
    std::string text;                   // long description as plain text (profile answer)
    std::string url;                    // the mod's web page
    std::string thumb;                  // small preview picture
    std::vector<std::string> images;    // large preview pictures
    int64_t added = 0, modified = 0;
    uint32_t likes = 0, views = 0, downloads = 0;
    std::vector<GbFile> files;          // profile answer
    bool details = false;               // set once a profile answer has been read in
};

// GameBanana's id for the running game, or 0 when no game is running.
inline uint32_t GameBanana_GameId()
{
    const GameInfo* currentGame = Game_Current();
    return currentGame ? currentGame->gameBananaId : 0;
}

// Fetches every listing page of the current game into out, newest change first.
// False with error set when a request fails or an answer cannot be read.
bool Gb_FetchList(std::vector<GbMod>& out, std::string& error);

// Fetches the profile page of mod (by mod.model and mod.id) and reads it into mod.
bool Gb_FetchDetails(GbMod& mod, std::string& error);

// Appends the usable mods of one listing page to out; complete tells whether it was the last.
// False (nothing touched) when json is not a listing answer.
bool Gb_ParseList(const std::string& json, std::vector<GbMod>& out, bool& complete);

// Reads a profile answer into mod. False (mod untouched) when json is not one.
bool Gb_ParseDetails(const std::string& json, GbMod& mod);

// Turns GameBanana's description HTML into tidy plain text.
std::string Gb_HtmlToText(const std::string& html);
