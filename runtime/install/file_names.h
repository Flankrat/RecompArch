// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Names that come from outside (a disc image's file table, a mod archive, a game's own save
// paths) and become a file or folder on the PC: one name may only ever be one plain name in
// the folder it is written to. Joining such a name to a path without checking can leave that
// folder: "..", a separator, or on Windows a drive ("C:\Windows" replaces the whole path when
// joined) or a device name (CON, NUL: the console or nothing, not a file).
#include <cctype>
#include <set>
#include <string>

inline bool FileName_IsDevice(const std::string& name)
{
    // Windows treats these names as devices whatever extension follows (and ignores trailing
    // spaces): the set is built once, on first use
    static const std::set<std::string> kDevices = [] {
        std::set<std::string> s = { "con", "prn", "aux", "nul", "conin$", "conout$" };
        // COM and LPT ports: a digit, or one of the superscript digits 1-3 (UTF-8)
        const char* const suffixes[] = { "0", "1", "2", "3", "4", "5", "6", "7", "8", "9",
                                         "\xC2\xB9", "\xC2\xB2", "\xC2\xB3" };
        for (const char* port : { "com", "lpt" })
            for (const char* suffix : suffixes) s.insert(std::string(port) + suffix);
        return s;
    }();
    // the part before the first dot, in lower case (ASCII only), without trailing spaces
    std::string base = name.substr(0, name.find('.'));
    for (char& c : base)
        if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
    while (!base.empty() && base.back() == ' ') base.pop_back();
    return kDevices.count(base) != 0;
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
