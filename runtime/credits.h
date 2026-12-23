// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// The credits as the hub shows them (Help > Credits), read from CREDITS.md next to the program: one text
// to keep up to date. Projects linked only in its paragraphs, or further inside an entry, are listed by name
// at the end of their section, so nobody with a link is missing.
#include <string>
#include <vector>

struct CreditEntry
{
    std::string section;   // "Libraries in the program"
    std::string name;      // "Dear ImGui"
    std::string url;       // its first link ("": none)
    std::string text;      // what it is used for, as plain text
    std::string licence;   // from a table with a licence column ("": said in the text)
};

// The list items and table rows of CREDITS.md. Left out: the introduction, and tables of our own files
// (first cell a file name), which say per file what came from where: they are for the file itself.
std::vector<CreditEntry> Credits_Parse(const std::string& markdown);
