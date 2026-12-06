// SPDX-License-Identifier: GPL-2.0-only
#pragma once
// Names that come from outside (a disc image's file table, a mod archive, a game's own save
// paths) and become a file or folder on the PC: one name may only ever be one plain name in
// the folder it is written to. Joining such a name to a path without checking can leave that
// folder: "..", a separator, or on Windows a drive ("C:\Windows" replaces the whole path when
// joined) or a device name (CON, NUL: the console or nothing, not a file).
#include <cctype>
#include <set>
#include <string>

// Windows device names (CON, NUL, COM1, ...), alone or with an extension ("nul.txt" is NUL
// too): opened as a path they are devices, and under \\?\ paths they become real files that
// Explorer cannot delete
inline bool FileName_IsDevice(const std::string& name)
{
    std::string stem = name.substr(0, name.find('.'));
    for (char& c : stem) c = (char)tolower((unsigned char)c);
    while (!stem.empty() && stem.back() == ' ') stem.pop_back();
    static const std::set<std::string> devices = [] {
        std::set<std::string> d = { "con", "prn", "aux", "nul", "conin$", "conout$" };
        for (const char* digit : { "0", "1", "2", "3", "4", "5", "6", "7", "8", "9", "\xC2\xB9", "\xC2\xB2", "\xC2\xB3" })
        {
            d.insert(std::string("com") + digit);
            d.insert(std::string("lpt") + digit);
        }
        return d;
    }();
    return devices.count(stem) != 0;
}

// Whether a name is one plain file or folder name: not empty, not "." or "..", no '/', '\\'
// or ':' (a drive, an NTFS stream), no control characters, and on Windows not a device name
// (elsewhere "aux.szs" is an ordinary file, which a disc may well have).
// (Other characters Windows won't take in a name, such as '?' or '*', only make the write fail,
// which is reported: they can't put the file anywhere else.)
inline bool FileName_IsPlain(const std::string& name)
{
    if (name.empty() || name == "." || name == "..") return false;
    for (unsigned char c : name)
        if (c < 32 || c == 127 || c == '/' || c == '\\' || c == ':') return false;
#ifdef _WIN32
    return !FileName_IsDevice(name);
#else
    return true;
#endif
}
