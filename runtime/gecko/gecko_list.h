// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
// The list of a game's Gecko codes the player can turn on and off: gecko/<game ID>.ini next
// to the program, in Dolphin's game INI format ([Gecko] holds the codes, [Gecko_Enabled]
// names the ones that are on), so Dolphin's files work here and ours in Dolphin. Other
// sections of the file ([OnFrame], [Core], ...) are kept as they are when it is saved.
//
// Codes can be downloaded the way Dolphin's "Download Codes" button does: from the
// geckocodes.org mirror at codes.rc24.xyz (kGeckoDownloadUrl + game ID), a text file with
// the game ID, the title, then one code per block: its name, its lines, notes; blocks are
// separated by empty lines. Downloaded codes are added turned off.
//
// Independent of the UI and the network: tools/gecko_test checks it on made-up text.
#include <string>
#include <vector>

constexpr const char* kGeckoDownloadUrl = "https://codes.rc24.xyz/txt.php?txt=";

struct GeckoListCode
{
    std::string name;                  // without the creator
    std::string creator;               // "[...]" after the name in the INI, may be empty
    std::vector<std::string> lines;    // "XXXXXXXX YYYYYYYY", as written (may hold placeholders)
    std::vector<std::string> notes;    // "*" lines in the INI
    bool enabled = false;

    // A line with letters other than hex digits in it (e.g. "0000XXXX"): the code wants
    // values filled in before it can be used, as the database marks such codes.
    bool NeedsValues() const;
    // insert/execute assembly (C2/F2/C0/...): needs the game built with it (or isn't supported)
    bool HasAssembly() const;
};

// Parses the [Gecko] and [Gecko_Enabled] sections of a Dolphin game INI.
std::vector<GeckoListCode> GeckoList_ParseIni(const std::string& text);

// The INI text with the codes in its [Gecko] / [Gecko_Enabled] sections. The other sections
// of `original` (the file as it was) are kept, in place.
std::string GeckoList_WriteIni(const std::string& original, const std::vector<GeckoListCode>& codes);

// Parses a downloaded code file (see above). False with a message when it has no codes or
// is for another game.
bool GeckoList_ParseDownload(const std::string& text, const std::string& gameId,
                             std::vector<GeckoListCode>& out, std::string& error);

// Adds the downloaded codes the list doesn't have yet. A code with the same name and the
// same lines is the same code; one with the same name and other lines replaces the old one's
// lines (the database fixed it), keeping whether it is on. Returns how many were added and
// how many updated.
void GeckoList_Merge(std::vector<GeckoListCode>& codes, const std::vector<GeckoListCode>& downloaded,
                     int& added, int& updated);
