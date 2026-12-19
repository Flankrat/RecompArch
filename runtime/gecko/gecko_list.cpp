// SPDX-License-Identifier: GPL-3.0-or-later
// The player's Gecko code list: Dolphin game INI reading/writing, the code database download
// format, merging (see gecko_list.h).
#include "gecko_list.h"

#include <algorithm>
#include <cctype>
#include <cstdint>   // uint32_t (MSVC brings it in through other headers, libstdc++ doesn't)
#include <set>
#include <sstream>

namespace
{
std::string Trim(const std::string& s)
{
    size_t a = 0, b = s.size();
    while (a < b && isspace((unsigned char)s[a])) a++;
    while (b > a && isspace((unsigned char)s[b - 1])) b--;
    return s.substr(a, b - a);
}

std::string Lower(std::string s)
{
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return (char)tolower(c); });
    return s;
}

std::vector<std::string> Lines(const std::string& text)
{
    std::vector<std::string> out;
    std::istringstream in(text);
    std::string line;
    while (std::getline(in, line))
    {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        out.push_back(line);
    }
    return out;
}

// "$Name [Creator]" -> name and creator (Dolphin: the name is what's before '[')
void SplitName(const std::string& s, std::string& name, std::string& creator)
{
    size_t b = s.find('[');
    if (b == std::string::npos)
    {
        name = Trim(s);
        creator.clear();
        return;
    }
    name = Trim(s.substr(0, b));
    size_t e = s.find(']', b);
    creator = Trim(s.substr(b + 1, e == std::string::npos ? std::string::npos : e - b - 1));
}

// two 8-character words of letters and digits: a code line (possibly with placeholders)
bool CodeLine(const std::string& line, std::string& normalized)
{
    std::istringstream in(line);
    std::string a, b, extra;
    if (!(in >> a >> b) || (in >> extra) || a.size() != 8 || b.size() != 8) return false;
    for (char c : a + b)
        if (!isalnum((unsigned char)c)) return false;
    normalized = a + " " + b;
    return true;
}

bool IsHex(const std::string& s)
{
    return std::all_of(s.begin(), s.end(), [](unsigned char c) { return isxdigit(c) || c == ' '; });
}

uint32_t Word(const std::string& s)
{
    return (uint32_t)std::stoul(s, nullptr, 16);
}

// The player's copy is the database's code with its placeholders (e.g. "XXXX") filled in:
// the same lines except where the database's line has a letter that isn't a hex digit.
bool FilledIn(const GeckoListCode& mine, const GeckoListCode& db)
{
    if (mine.lines.size() != db.lines.size()) return false;
    for (size_t i = 0; i < db.lines.size(); i++)
    {
        const std::string &a = mine.lines[i], &b = db.lines[i];
        if (a.size() != b.size()) return false;
        for (size_t k = 0; k < a.size(); k++)
            if (toupper((unsigned char)a[k]) != toupper((unsigned char)b[k]) && isxdigit((unsigned char)b[k])) return false;
    }
    return true;
}
}   // namespace

bool GeckoListCode::NeedsValues() const
{
    return std::any_of(lines.begin(), lines.end(), [](const std::string& l) { return !IsHex(l); });
}

bool GeckoListCode::HasAssembly() const
{
    // walk the code's lines by their code types, skipping the data lines that follow some
    for (size_t i = 0; i < lines.size();)
    {
        if (!IsHex(lines[i]) || lines[i].size() != 17) return false;
        uint32_t hi = Word(lines[i].substr(0, 8)), lo = Word(lines[i].substr(9, 8));
        uint32_t ct = hi >> 24;
        uint32_t k = ct & 0xFE;
        if (k == 0xC0 || k == 0xC2 || k == 0xD2 || k == 0xF2 || k == 0xF4) return true;
        if (ct < 0x20 && (ct & 0xEE) == 0x06) i += 1 + (lo + 7) / 8;   // string write data
        else if (ct < 0x20 && (ct & 0xEE) == 0x08) i += 2;             // serial write
        else if (k == 0xF6) i += 1 + (hi & 0xFF);                       // search data
        else i++;
    }
    return false;
}

std::vector<GeckoListCode> GeckoList_ParseIni(const std::string& text)
{
    std::vector<GeckoListCode> codes;
    std::set<std::string> enabled;
    std::string section;
    GeckoListCode* cur = nullptr;
    for (const std::string& raw : Lines(text))
    {
        std::string line = Trim(raw);
        if (line.empty()) continue;
        if (line.front() == '[' && line.back() == ']')
        {
            section = Lower(line.substr(1, line.size() - 2));
            cur = nullptr;
            continue;
        }
        if (section == "gecko_enabled")
        {
            if (line[0] == '$')
            {
                std::string name, creator;
                SplitName(line.substr(1), name, creator);
                enabled.insert(name);
            }
            continue;
        }
        if (section != "gecko") continue;
        if (line[0] == '$')
        {
            codes.emplace_back();
            cur = &codes.back();
            SplitName(line.substr(1), cur->name, cur->creator);
            continue;
        }
        if (!cur) continue;
        std::string code;
        if (line[0] == '*') cur->notes.push_back(Trim(line.substr(1)));
        else if (CodeLine(line, code)) cur->lines.push_back(code);
        else cur->notes.push_back(line);   // anything else: keep it as a note
    }
    for (auto& c : codes) c.enabled = enabled.count(c.name) > 0;
    return codes;
}

std::string GeckoList_WriteIni(const std::string& original, const std::vector<GeckoListCode>& codes)
{
    std::string gecko = "[Gecko]\n";
    for (auto& c : codes)
    {
        gecko += "$" + c.name + (c.creator.empty() ? "" : " [" + c.creator + "]") + "\n";
        for (auto& l : c.lines) gecko += l + "\n";
        for (auto& n : c.notes) gecko += "*" + n + "\n";
    }
    std::string on = "[Gecko_Enabled]\n";
    for (auto& c : codes)
        if (c.enabled) on += "$" + c.name + "\n";

    // the original's sections, with these two replaced in place (or added at the end)
    std::string out;
    bool wroteGecko = false, wroteOn = false, skipping = false;
    for (const std::string& raw : Lines(original))
    {
        std::string t = Trim(raw);
        if (!t.empty() && t.front() == '[' && t.back() == ']')
        {
            std::string s = Lower(t.substr(1, t.size() - 2));
            skipping = s == "gecko" || s == "gecko_enabled";
            if (s == "gecko" && !wroteGecko) { out += gecko; wroteGecko = true; }
            if (s == "gecko_enabled" && !wroteOn) { out += on; wroteOn = true; }
            if (skipping) continue;
        }
        if (!skipping) out += raw + "\n";
    }
    if (!wroteGecko) out += gecko;
    if (!wroteOn) out += on;
    return out;
}

bool GeckoList_ParseDownload(const std::string& text, const std::string& gameId,
                             std::vector<GeckoListCode>& out, std::string& error)
{
    out.clear();
    std::vector<std::string> lines = Lines(text);
    size_t i = 0;
    while (i < lines.size() && Trim(lines[i]).empty()) i++;
    // first the game ID, then the title
    if (i >= lines.size() || Trim(lines[i]).substr(0, 4) != gameId.substr(0, 4))
    {
        error = "the database's answer isn't a code list for " + gameId;
        return false;
    }
    i += 2;
    // then blocks: name, code lines, notes; an empty line ends a block
    GeckoListCode cur;
    bool inNotes = false;
    auto finish = [&] {
        if (!cur.name.empty() && !cur.lines.empty()) out.push_back(cur);
        cur = GeckoListCode();
        inNotes = false;
    };
    for (; i < lines.size(); i++)
    {
        std::string line = Trim(lines[i]);
        if (line.empty()) { finish(); continue; }
        if (cur.name.empty())
        {
            if (line == "---") continue;   // separator some lists use
            SplitName(line, cur.name, cur.creator);
            continue;
        }
        std::string code;
        if (!inNotes && CodeLine(line, code)) cur.lines.push_back(code);
        else
        {
            cur.notes.push_back(line);
            inNotes = true;
        }
    }
    finish();
    if (out.empty())
    {
        error = "the database has no codes for " + gameId;
        return false;
    }
    return true;
}

void GeckoList_Merge(std::vector<GeckoListCode>& codes, const std::vector<GeckoListCode>& downloaded,
                     int& added, int& updated)
{
    added = updated = 0;
    for (auto& d : downloaded)
    {
        auto same = std::find_if(codes.begin(), codes.end(), [&](const GeckoListCode& c) { return c.name == d.name; });
        if (same == codes.end())
        {
            // the same lines under another name is the same code too (no duplicates)
            bool dup = std::any_of(codes.begin(), codes.end(), [&](const GeckoListCode& c) { return c.lines == d.lines; });
            if (dup) continue;
            GeckoListCode n = d;
            n.enabled = false;
            codes.push_back(n);
            added++;
        }
        else if (same->lines != d.lines && !FilledIn(*same, d))
        {
            same->lines = d.lines;
            same->notes = d.notes;
            if (same->creator.empty()) same->creator = d.creator;
            updated++;
        }
    }
}
