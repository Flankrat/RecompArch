// SPDX-License-Identifier: GPL-3.0-or-later
#include "minidump_private.h"

#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <type_traits>
#include <unordered_map>
#ifdef _WIN32
#include <windows.h>
#else
#include <unistd.h>
#endif

namespace fs = std::filesystem;

namespace
{
// ---------------------------------------------------------------- letters
char16_t Upper(char16_t c)
{
    if (c < 0x80) return c >= 'a' && c <= 'z' ? (char16_t)(c - 32) : c;
#ifdef _WIN32
    // (a value under 65536 means "this one character"; Windows' own table, as its file names use)
    return (char16_t)(uintptr_t)CharUpperW((LPWSTR)(uintptr_t)c);
#else
    return c;
#endif
}
char Upper(char c) { return c >= 'a' && c <= 'z' ? (char)(c - 32) : c; }

template <class C> bool IsSep(C c) { return c == C('\\') || c == C('/'); }
template <class C> bool IsWord(C c)   // (letters and digits of ASCII; anything else ends a name)
{
    return (c >= C('0') && c <= C('9')) || (c >= C('A') && c <= C('Z')) || (c >= C('a') && c <= C('z'));
}

// The text in the 8-bit encodings a program's strings can be in
std::vector<std::string> Narrow(const std::u16string& s)
{
    std::vector<std::string> out;
    auto add = [&](std::string n) {
        if (!n.empty() && std::find(out.begin(), out.end(), n) == out.end()) out.push_back(std::move(n));
    };
    const std::u8string u = fs::path(s).u8string();
    add(std::string(u.begin(), u.end()));
#ifdef _WIN32
    // (the system's own code pages, not this program's, which may be UTF-8)
    for (LCTYPE which : { LOCALE_IDEFAULTANSICODEPAGE, LOCALE_IDEFAULTCODEPAGE })
    {
        DWORD cp = 0;
        GetLocaleInfoW(LOCALE_SYSTEM_DEFAULT, which | LOCALE_RETURN_NUMBER, (LPWSTR)&cp, sizeof(cp) / sizeof(wchar_t));
        if (!cp || cp == CP_UTF8) continue;
        char buf[1024];
        BOOL lost = FALSE;
        const int n = WideCharToMultiByte(cp, WC_NO_BEST_FIT_CHARS, (LPCWCH)s.data(), (int)s.size(), buf, sizeof(buf), nullptr, &lost);
        if (n > 0 && !lost) add(std::string(buf, n));
    }
#endif
    return out;
}

// The same, also in capitals and small letters: letters beyond ASCII can't be compared one by one in 8-bit text
std::vector<std::string> AnyCase(const std::u16string& s)
{
    std::vector<std::string> out = Narrow(s);
    std::u16string up = s, low = s;
    for (char16_t& c : up) c = Upper(c);
#ifdef _WIN32
    CharLowerBuffW((LPWSTR)low.data(), (DWORD)low.size());
#endif
    for (const std::u16string& v : { up, low })
        for (std::string& n : Narrow(v))
            if (std::find(out.begin(), out.end(), n) == out.end()) out.push_back(std::move(n));
    return out;
}

// ---------------------------------------------------------------- looking for text at any byte
template <class C> C At(const std::vector<uint8_t>& d, size_t byte)
{
    C c;
    std::memcpy(&c, d.data() + byte, sizeof(C));
    return c;
}

// How many characters from this byte on match the pattern (0: it isn't here). Any letter case; a
// separator matches one or more of either kind.
template <class C> size_t MatchAt(const std::vector<uint8_t>& d, size_t byte, const std::basic_string<C>& pattern)
{
    const size_t room = (d.size() - byte) / sizeof(C);
    size_t n = 0;
    for (C want : pattern)
    {
        if (n >= room) return 0;
        C have = At<C>(d, byte + n * sizeof(C));
        if (!IsSep(want))
        {
            if (Upper(have) != Upper(want)) return 0;
            n++;
            continue;
        }
        if (!IsSep(have)) return 0;
        while (n < room && IsSep(At<C>(d, byte + n * sizeof(C)))) n++;
    }
    return n;
}

template <class C> void Hide(std::vector<uint8_t>& d, size_t byte, size_t count)
{
    const C mark = C('~');
    for (size_t i = 0; i < count; i++) std::memcpy(d.data() + byte + i * sizeof(C), &mark, sizeof(C));
}

template <class C> std::basic_string<C> Text(const char* ascii)
{
    return std::basic_string<C>(ascii, ascii + std::strlen(ascii));
}

// A separator as an address writes it (%5C, %2F) at this byte
template <class C> bool IsEncodedSep(const std::vector<uint8_t>& d, size_t byte)
{
    if (byte + 3 * sizeof(C) > d.size() || At<C>(d, byte) != C('%')) return false;
    const C a = At<C>(d, byte + sizeof(C)), b = Upper(At<C>(d, byte + 2 * sizeof(C)));
    return (a == C('5') && b == C('C')) || (a == C('2') && b == C('F'));
}

// How many characters from this byte on still belong to a file's or folder's name (encoded: a %5C or %2F
// ends it too, for a path written as an address)
template <class C> size_t RestOfName(const std::vector<uint8_t>& d, size_t from, bool encoded = false)
{
    size_t count = 0;
    while (count < 256 && from + (count + 1) * sizeof(C) <= d.size())
    {
        const C c = At<C>(d, from + count * sizeof(C));
        if (IsSep(c) || (c >= C(0) && c < C(0x20)) || c == C('"') || c == C('<') || c == C('>') || c == C('|') || c == C(':') ||
            c == C('*') || c == C('?') || (encoded && IsEncodedSep<C>(d, from + count * sizeof(C))))
            break;
        count++;
    }
    return count;
}

// The rest of a name from this byte on. A UTF-16 name cut off by the end of the dump in the middle of a
// character leaves one byte that is no whole character: it goes too when it is a name's (its low half)
template <class C> void HideRest(std::vector<uint8_t>& d, size_t from, bool encoded = false)
{
    const size_t n = RestOfName<C>(d, from, encoded), end = from + n * sizeof(C);
    Hide<C>(d, from, n);
    if (sizeof(C) == 2 && n < 256 && end + 1 == d.size() && d[end] >= 0x20) d[end] = '~';
}

// A user folder: all of it, and all of the name of another one that only starts the same (Max, Maxine)
template <class C> void HideFolder(std::vector<uint8_t>& d, const std::basic_string<C>& folder)
{
    for (size_t at = 0; at + sizeof(C) <= d.size(); at++)
        if (const size_t n = MatchAt(d, at, folder))
        {
            Hide<C>(d, at, n);
            HideRest<C>(d, at + n * sizeof(C));
        }
}

// The names: each as a part of a path (next to a separator), or alone when it is long enough to be no accident.
// One walk over the dump finds them all, however many there are (every installed game's can be among them): at each
// byte only the names with the two characters there are compared. Then they are hidden in the order of `names`
template <class C> void HideNames(std::vector<uint8_t>& d, const std::vector<std::basic_string<C>>& names, const std::atomic<bool>* stop)
{
    std::unordered_map<uint32_t, std::vector<uint32_t>> byStart;   // the first two characters, in capitals: the names
    const auto key = [](C a, C b) { return (uint32_t)(char16_t)Upper(a) << 16 | (uint16_t)(char16_t)Upper(b); };
    for (uint32_t i = 0; i < names.size(); i++)
        if (names[i].size() * sizeof(C) >= 3) byStart[key(names[i][0], names[i][1])].push_back(i);   // (shorter ones are never hidden)
    std::vector<uint8_t> first((size_t)1 << (8 * sizeof(C)));      // whether a name starts with this character
    for (size_t c = 0; c < first.size(); c++)
        for (const auto& [k, unused] : byStart) first[c] |= (k >> 16) == (uint16_t)(char16_t)Upper((C)c);
    struct Hit { size_t at; uint32_t name; };
    std::vector<Hit> hits;
    for (size_t at = 0; at + 2 * sizeof(C) <= d.size(); at++)
    {
        if (stop && at % 65536 == 0 && *stop) return;
        const C c = At<C>(d, at);
        if (!first[(std::make_unsigned_t<std::conditional_t<sizeof(C) == 1, char, uint16_t>>)c]) continue;
        const auto found = byStart.find(key(c, At<C>(d, at + sizeof(C))));
        if (found == byStart.end()) continue;
        for (const uint32_t i : found->second)
            if (MatchAt(d, at, names[i])) hits.push_back({ at, i });
    }
    std::stable_sort(hits.begin(), hits.end(), [](const Hit& a, const Hit& b) { return a.name < b.name; });
    for (const Hit& hit : hits)
    {
        const std::basic_string<C>& name = names[hit.name];
        const size_t at = hit.at, n = MatchAt(d, at, name);   // (0: a longer name's, hidden by now)
        if (!n) continue;
        const bool hasLeft = at >= sizeof(C), hasRight = at + (n + 1) * sizeof(C) <= d.size();
        const C left = hasLeft ? At<C>(d, at - sizeof(C)) : C(0), right = hasRight ? At<C>(d, at + n * sizeof(C)) : C(0);
        const bool alone = sizeof(C) == 2 ? name.size() >= 4 : name.size() >= 6;
        if (!IsWord(left) && !IsWord(right) && (IsSep(left) || IsSep(right) || alone)) Hide<C>(d, at, n);
    }
}

// Is the \home\ or \media\ (kind: 'h' or 'm') that starts at this byte one that Linux or Wine wrote, and not a
// game's own folder (d:\media\x.wmv on an original Xbox, game:\media\bgm.xma on a 360, files\Home\menu.arc,
// data/media/intro.bik, ./media/x)? Wine's root drive Z: in any letter case; else only in small letters as
// Linux writes them, and media only at a path's start (no letter, digit, '.' or ':' before it) or after /run/.
// What stands before is read from before all of the separators, so data//media/ is the same as data/media/
template <class C> bool UnixParent(const std::vector<uint8_t>& d, size_t at, char kind)
{
    size_t start = at, h = at;   // start: where the separators begin; h: the folder's first letter
    while (start >= sizeof(C) && IsSep(At<C>(d, start - sizeof(C)))) start -= sizeof(C);
    while (IsSep(At<C>(d, h))) h += sizeof(C);
    auto back = [&](size_t chars) { return start >= chars * sizeof(C) ? At<C>(d, start - chars * sizeof(C)) : C(0); };
    C before = back(1);
    if (before == C(':') && Upper(back(2)) == C('Z') && !IsWord(back(3))) return true;   // Wine's Z:\home\, Z:\media\ ...
    // A colon followed by two forward slashes is an address's scheme (file:///home/bob, smb://), not a drive:
    // the path starts there. A backslash run after a colon (JSON's d:\\media\\x) stays a drive.
    if (before == C(':') && At<C>(d, start) == C('/') && start + sizeof(C) < h && At<C>(d, start + sizeof(C)) == C('/'))
        before = C(0);
    if (At<C>(d, h) != C(kind)) return false;                                         // (small letters only from here)
    if (kind == 'h') return before != C(':');   // (\\wsl$\Debian\home\bob too, but not game:\home\x)
    const bool afterRun = start >= 4 * sizeof(C) && MatchAt(d, start - 3 * sizeof(C), Text<C>("run")) == 3 && IsSep(back(4));
    return afterRun || (!IsWord(before) && before != C('.') && before != C(':'));
}

// \Users\<name>, whoever it is and whatever stands before it (and Wine's \home\<name>): the name.
// Nothing before it is asked for: a dump holds memory as it was, and a path's start can have been written
// over by something else (a drive letter that is no letter any more, as recomparch_minidump_test found in
// one Windows dump of six) or never have been copied in. Text_MakePrivate does the same for texts.
// The same for \Documents and Settings\ (older Windows' name, still a link), Linux's \media\ and
// \run\media\ (removable disks, by the user's name; Wine shows them as Z:\media\...), paths written as an
// address (%5CUsers%5C), and the organisation's name in a work OneDrive's folder ("OneDrive - Contoso").
template <class C> void HideAnyUser(std::vector<uint8_t>& d)
{
    struct Parent { const char* text; bool unixOnly, encoded; };   // unixOnly: only as Linux or Wine writes it (UnixParent)
    for (const Parent& parent : { Parent{ "\\users\\", false, false }, Parent{ "\\documents and settings\\", false, false },
                                  Parent{ "\\onedrive - ", false, false }, Parent{ "\\home\\", true, false },
                                  Parent{ "\\media\\", true, false }, Parent{ "%5cusers%5c", false, true },
                                  Parent{ "%2fusers%2f", false, true }, Parent{ "%5cusers%2f", false, true },
                                  Parent{ "%2fusers%5c", false, true } })
    {
        const auto pattern = Text<C>(parent.text);
        for (size_t at = 0; at + sizeof(C) <= d.size(); at++)
        {
            const size_t n = MatchAt(d, at, pattern);
            if (!n) continue;
            // (home and media only as Linux or Wine writes them, not a game's own files: see UnixParent)
            if (parent.unixOnly && !UnixParent<C>(d, at, parent.text[1])) continue;
            HideRest<C>(d, at + n * sizeof(C), parent.encoded);
        }
    }
}

// ---------------------------------------------------------------- the file's structure
// (minidumpapiset.h's layout, by offset, so that it can be read anywhere)
struct Reader
{
    std::vector<uint8_t>& d;
    bool Has(uint64_t at, uint64_t size) const { return at <= d.size() && size <= d.size() - at; }
    uint32_t U32(size_t at) const
    {
        uint32_t v;
        std::memcpy(&v, d.data() + at, 4);
        return v;
    }
};

template <class C> std::basic_string<C> FileName(const std::basic_string<C>& path)
{
    size_t from = path.size();
    while (from > 0 && !IsSep(path[from - 1])) from--;
    return path.substr(from);
}

// "C:\Windows\...", or the same as the system writes it to itself ("\SystemRoot\...")
bool IsWindowsOwn(const std::u16string& path)
{
    auto starts = [&](size_t at, const char* with) {
        for (size_t i = 0; with[i]; i++)
            if (at + i >= path.size() || Upper(path[at + i]) != Upper((char16_t)with[i])) return false;
        return true;
    };
    return starts(1, ":\\windows\\") || starts(0, "\\systemroot\\");
}

// A MINIDUMP_STRING (its length in bytes, then UTF-16 with an ending 0) made its file name only; the
// room it had stays, filled with zeros
bool ShortenString(Reader& r, uint32_t rva)
{
    if (!rva) return true;
    if (!r.Has(rva, 4)) return false;
    const uint32_t bytes = r.U32(rva);
    if (bytes % 2 || !r.Has((uint64_t)rva + 4, bytes)) return false;
    std::u16string path(bytes / 2, u'\0');
    std::memcpy(path.data(), r.d.data() + rva + 4, bytes);
    if (IsWindowsOwn(path)) return true;
    const std::u16string name = FileName(path);
    const uint32_t left = (uint32_t)name.size() * 2;
    std::memset(r.d.data() + rva + 4, 0, bytes);
    std::memcpy(r.d.data() + rva + 4, name.data(), left);
    std::memcpy(r.d.data() + rva, &left, 4);
    return true;
}

// A module's CodeView record: "RSDS", the debug file's GUID and age (24 bytes), then its path as built
bool ShortenDebugFile(Reader& r, uint32_t size, uint32_t rva)
{
    if (!size) return true;
    if (!r.Has(rva, size)) return false;
    if (size <= 24 || std::memcmp(r.d.data() + rva, "RSDS", 4) != 0) return true;
    char* text = (char*)r.d.data() + rva + 24;
    const size_t room = size - 24;
    const std::string name = FileName(std::string(text, strnlen(text, room)));
    std::memset(text, 0, room);
    std::memcpy(text, name.data(), name.size());
    return true;
}

bool ShortenModules(Reader& r, std::string& error)
{
    constexpr uint32_t kModules = 4, kUnloadedModules = 14;   // MINIDUMP_STREAM_TYPE
    if (!r.Has(0, 32) || std::memcmp(r.d.data(), "MDMP", 4) != 0) return error = "it isn't a minidump", false;
    const uint32_t streams = r.U32(8), directory = r.U32(12);
    if (!r.Has(directory, (uint64_t)streams * 12)) return error = "its directory is cut off", false;
    bool found = false;
    for (uint32_t i = 0; i < streams; i++)
    {
        const size_t e = directory + (size_t)i * 12;
        const uint32_t type = r.U32(e), size = r.U32(e + 4), rva = r.U32(e + 8);
        if (type != kModules && type != kUnloadedModules) continue;
        const bool loaded = type == kModules;
        if (!r.Has(rva, size) || size < (loaded ? 4u : 12u)) return error = "its list of files is cut off", false;
        const uint64_t head = loaded ? 4 : r.U32(rva), each = loaded ? 108 : r.U32(rva + 4), count = r.U32(loaded ? rva : rva + 8);
        if (each < 24 || head > size || count > (size - head) / each) return error = "its list of files doesn't fit", false;
        for (uint64_t m = 0; m < count; m++)
        {
            const size_t at = (size_t)(rva + head + m * each);
            if (!ShortenString(r, r.U32(at + 20)) || (loaded && !ShortenDebugFile(r, r.U32(at + 76), r.U32(at + 80))))
                return error = "a file's name is cut off", false;
        }
        found |= loaded;
    }
    if (!found) error = "it has no list of files";
    return found;
}
}   // namespace

// ---------------------------------------------------------------- text files
namespace
{
constexpr const char* kUser = "<user>";
constexpr const char* kOrg = "<org>";   // (a work OneDrive's organisation)

// Account and computer names that say nothing about anybody, and are ordinary words in a log
bool NamesNobody(const std::string& name)
{
    static constexpr const char* kWords[] = {
        "user",    "users",  "root",   "data",   "home",   "admin",     "administrator", "owner",   "player",    "guest",
        "default", "public", "game",   "games",  "test",   "desktop",   "laptop",        "computer", "localhost", "android",
        "windows", "linux",  "debian", "ubuntu", "fedora", "archlinux", "steamdeck",     "deck",    "steamos",   "recomparch", "azuread", "workgroup"
    };
    for (const char* w : kWords)
        if (name.size() == std::strlen(w) && std::equal(name.begin(), name.end(), w, [](char a, char b) { return Upper(a) == Upper(b); }))
            return true;
    return false;
}

bool IsHex(char c) { return (c >= '0' && c <= '9') || (Upper(c) >= 'A' && Upper(c) <= 'F'); }

struct TextCleaner
{
    const std::string& s;

    // The characters of a separator here: 1, 3 as an address writes it (%5C, %2F), or 0
    size_t Sep(size_t at) const
    {
        if (at >= s.size()) return 0;
        if (IsSep(s[at])) return 1;
        if (s[at] != '%' || at + 2 >= s.size()) return 0;
        const char a = s[at + 1], b = Upper(s[at + 2]);
        return (a == '5' && b == 'C') || (a == '2' && b == 'F') ? 3 : 0;
    }
    size_t Seps(size_t at) const
    {
        size_t n = 0;
        while (const size_t one = Sep(at + n)) n += one;
        return n;
    }
    // The characters of a forward slash here: 1 ('/'), 3 (%2F), or 0
    size_t Slash(size_t at) const
    {
        if (at < s.size() && s[at] == '/') return 1;
        return Sep(at) == 3 && s[at + 1] == '2' ? 3 : 0;
    }
    bool WordAt(size_t at) const { return at < s.size() && IsWord(s[at]); }
    bool WordBefore(size_t at) const   // (the "5C" of a %5C isn't one)
    {
        return at > 0 && IsWord(s[at - 1]) && !(at >= 3 && s[at - 3] == '%' && IsHex(s[at - 2]) && IsHex(s[at - 1]));
    }
    // The \home\ or \media\ (kind 'h' or 'm') whose separators start here: Linux's or Wine's, as UnixParent has it
    bool UnixParent(size_t at, char kind) const
    {
        size_t start = at;   // where the separators begin (also ones written as %5C or %2F)
        while (true)
            if (start >= 1 && IsSep(s[start - 1])) start--;
            else if (start >= 3 && Sep(start - 3) == 3) start -= 3;
            else break;
        auto back = [&](size_t chars) { return start >= chars ? s[start - chars] : '\0'; };
        char before = back(1);
        if (before == ':' && Upper(back(2)) == 'Z' && !IsWord(back(3))) return true;   // Wine's Z:\home\, Z:\media\ ...
        // A colon followed by two forward slashes (also written %2F) is an address's scheme (file:///home/bob),
        // not a drive: the path starts there. A backslash run after a colon (JSON's d:\\media\\x) stays a drive
        const size_t first = Slash(start);
        if (before == ':' && first && Slash(start + first)) before = '\0';
        if (s[at + Seps(at)] != kind) return false;                                     // (small letters only from here)
        if (kind == 'h') return before != ':';
        const bool afterRun = start >= 4 && Match(start - 3, "run") == 3 && (Sep(start - 4) || (start >= 6 && Sep(start - 6) == 3));
        return afterRun || (!IsWord(before) && before != '.' && before != ':');
    }
    // How many characters from here on match the pattern (0: it isn't here), as MatchAt has it
    size_t Match(size_t at, const std::string& pattern) const
    {
        size_t n = 0;
        for (char want : pattern)
        {
            if (IsSep(want))
            {
                const size_t seps = Seps(at + n);
                if (!seps) return 0;
                n += seps;
            }
            else if (at + n < s.size() && Upper(s[at + n]) == Upper(want)) n++;
            else return 0;
        }
        return n;
    }
    // How many characters from here on still belong to a folder's name. Punctuation ends it unless the name
    // goes on right after it: 'C:\Users\Max' in quotes, but Miles O'Brien's whole name
    size_t NameLength(size_t at) const
    {
        size_t n = 0;
        for (; at + n < s.size() && n < 256; n++)
        {
            const char c = s[at + n];
            if (Sep(at + n) || (unsigned char)c < 0x20 || std::strchr("\"<>|:*?`", c)) break;
            const bool goesOn = WordAt(at + n + 1) || (at + n + 1 < s.size() && (unsigned char)s[at + n + 1] >= 0x80);
            if (std::strchr("',;)]}", c) && !goesOn) break;
        }
        return n;
    }
};
}   // namespace

std::string Text_MakePrivate(const std::string& text, const PrivateNames& names)
{
    struct Folder { std::string path; size_t parent; bool nobody; };       // parent: where its last part starts
    struct Name { std::string name; bool alone, exact; };                  // alone: also when not in a path
    std::vector<Folder> folders;
    std::vector<Name> people;
    for (const std::u16string& f : names.folders)
        for (std::string& n : f.size() >= 4 ? AnyCase(f) : std::vector<std::string>())
        {
            const std::string last = FileName(n);
            folders.push_back({ n, n.size() - last.size(), NamesNobody(last) });
        }
    for (const std::u16string& who : names.names)
        for (std::string& n : AnyCase(who))
        {
            if (n.size() < 3 || NamesNobody(n)) continue;
            // three letters alone only as the account writes them: Max, but not "max 8 threads"
            people.push_back({ n, n.size() > 3 || n == Narrow(who)[0], n.size() == 3 });
        }

    const TextCleaner t{ text };
    std::string out;
    out.reserve(text.size());
    for (size_t at = 0; at < text.size();)
    {
        size_t used = 0;   // characters of the text that `out` has something else for
        // the player's own folder: ~. Another one that only starts the same (Max, Maxine): its name hidden
        for (const Folder& f : folders)
        {
            const size_t n = t.Match(at, f.path);
            if (!n || (IsSep(f.path[0]) && t.WordBefore(at))) continue;
            const size_t rest = t.NameLength(at + n);
            if (rest && f.nobody) continue;   // (/data, /database)
            if (rest) out.append(text, at, t.Match(at, f.path.substr(0, f.parent))).append(kUser);
            else out += '~';
            used = n + rest;
            break;
        }
        // anybody's folder, whatever stands before it (a drive, a device, another PC, /c, /mnt/c): the name
        for (const char* parent : { "\\users\\", "\\documents and settings\\", "\\home\\", "\\media\\" })
        {
            if (used || !t.Sep(at)) break;
            const size_t n = t.Match(at, parent), name = n ? t.NameLength(at + n) : 0;
            if (!name) continue;
            // (home and media only as Linux or Wine writes them, as UnixParent has it for dumps)
            if ((parent[1] == 'h' || parent[1] == 'm') && !t.UnixParent(at, parent[1])) continue;
            out.append(text, at, n).append(kUser);
            used = n + name;
        }
        // a work OneDrive's folder: "OneDrive - Contoso Ltd", the organisation's name, up to the next separator
        if (!used && t.Sep(at))
            if (const size_t n = t.Match(at, "\\onedrive - "))
            {
                size_t org = 0;
                while (at + n + org < text.size() && org < 256 && !t.Sep(at + n + org) && (unsigned char)text[at + n + org] >= 0x20 &&
                       !std::strchr("\"<>|:*?`", text[at + n + org]))
                    org++;
                if (org)
                {
                    out.append(text, at, n).append(kOrg);
                    used = n + org;
                }
            }
        // the names of the account, its folder and the computer, as whole words
        for (const Name& p : people)
        {
            if (used || t.WordBefore(at)) break;
            const size_t n = t.Match(at, p.name);
            if (!n || t.WordAt(at + n)) continue;
            const bool inPath = t.Sep(at + n) || (at >= 1 && t.Sep(at - 1) == 1) || (at >= 3 && t.Sep(at - 3) == 3);
            if (!inPath && (!p.alone || (p.exact && text.compare(at, n, p.name) != 0))) continue;
            out += kUser;
            used = n;
        }
        if (!used) out += text[at], used = 1;
        at += used;
    }
    return out;
}

bool Minidump_MakePrivate(std::vector<uint8_t>& dump, const PrivateNames& names, std::string& error, const std::atomic<bool>* stop)
{
    Reader r{ dump };
    if (!ShortenModules(r, error)) return false;
    // folders first: they hold the names, and a whole path tells more surely than a name
    for (const std::u16string& f : names.folders)
    {
        if (f.size() < 4) continue;
        HideFolder<char16_t>(dump, f);
        for (const std::string& n : AnyCase(f)) HideFolder<char>(dump, n);
    }
    // then the player's names, before anybody's folder: in the 8-bit code pages of Japanese and Chinese Windows
    // (932, 936, 950) the second byte of a letter can be 0x5C, a backslash. Hiding anybody's folder first would
    // stop at it and blank half the name, and the name would no longer be found to hide its rest
    HideNames<char16_t>(dump, names.names, stop);
    std::vector<std::string> narrow;
    for (const std::u16string& s : names.names)
        for (std::string& n : AnyCase(s)) narrow.push_back(std::move(n));
    HideNames<char>(dump, narrow, stop);
    if (!stop || !*stop) HideAnyUser<char16_t>(dump);
    if (!stop || !*stop) HideAnyUser<char>(dump);
    if (stop && *stop) return error = "it took too long", false;
    return true;
}

namespace
{
// Reads a file, has `clean` change what was read (false: refused), and puts the result in its place
template <class T, class F> bool MakeFilePrivate(const fs::path& file, std::string& error, F clean)
{
    T before;
    {
        std::ifstream f(file, std::ios::binary);
        before.assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
        if (!f) return error = "it can't be read", false;
    }
    T after = before;
    if (!clean(after)) return false;
    if (after == before) return true;
    std::error_code ec;
    fs::path part = file;
    part += ".part";
    {
        std::ofstream f(part, std::ios::binary | std::ios::trunc);
        f.write((const char*)after.data(), (std::streamsize)after.size());
        f.close();
        if (!f)
        {
            fs::remove(part, ec);
            return error = "it can't be written", false;
        }
    }
    fs::rename(part, file, ec);
    if (!ec) return true;
    error = "it can't be replaced (" + ec.message() + ")";
    fs::remove(part, ec);
    return false;
}
}   // namespace

bool Minidump_MakePrivateFile(const fs::path& file, const PrivateNames& names, std::string& error, const std::atomic<bool>* stop)
{
    return MakeFilePrivate<std::vector<uint8_t>>(file, error,
                                                 [&](std::vector<uint8_t>& d) { return Minidump_MakePrivate(d, names, error, stop); });
}

bool Text_MakePrivateFile(const fs::path& file, const PrivateNames& names, std::string& error)
{
    return MakeFilePrivate<std::string>(file, error, [&](std::string& s) { return s = Text_MakePrivate(s, names), true; });
}

PrivateNames PrivateNames_Here()
{
    PrivateNames p;
    auto folder = [&](std::u16string f) {
        while (!f.empty() && IsSep(f.back())) f.pop_back();
        if (f.size() < 4) return;   // ("C:": everything)
        p.folders.push_back(f);
        p.names.push_back(FileName(f));
    };
#ifdef _WIN32
    if (const wchar_t* w = _wgetenv(L"USERPROFILE"); w && *w)
    {
        folder((const char16_t*)w);
        wchar_t shortForm[MAX_PATH];
        const DWORD n = GetShortPathNameW(w, shortForm, MAX_PATH);
        if (n && n < MAX_PATH) folder((const char16_t*)shortForm);
    }
    if (const wchar_t* w = _wgetenv(L"HOME"); w && *w) folder((const char16_t*)w);   // (set by hand, or by a shell)
    // (USERDOMAIN, USERDNSDOMAIN: a work PC's domain names the employer; at home they are the computer's name or unset)
    for (const wchar_t* var : { L"USERNAME", L"COMPUTERNAME", L"USERDOMAIN", L"USERDNSDOMAIN" })
        if (const wchar_t* w = _wgetenv(var); w && *w) p.names.push_back((const char16_t*)w);
    // (COMPUTERNAME holds its first 15 letters only)
    wchar_t host[256];
    DWORD size = 256;
    if (GetComputerNameExW(ComputerNamePhysicalDnsHostname, host, &size) && size) p.names.push_back((const char16_t*)host);
#else
    if (const char* h = std::getenv("HOME"); h && *h) folder(fs::path(h).u16string());
    for (const char* var : { "USER", "LOGNAME" })
        if (const char* v = std::getenv(var); v && *v) p.names.push_back(fs::path(v).u16string());
    char host[256] = {};
    if (gethostname(host, sizeof(host) - 1) == 0 && host[0])
    {
        const std::string all = host;
        for (const std::string& h : { all, all.substr(0, all.find('.')) })   // (with and without its domain)
            if (!h.empty()) p.names.push_back(fs::path(h).u16string());
    }
#endif
    // the longest first: a short name can be the start of a longer one
    auto longest = [](std::vector<std::u16string>& v) {
        std::sort(v.begin(), v.end(), [](const std::u16string& a, const std::u16string& b) {
            return a.size() != b.size() ? a.size() > b.size() : a < b;
        });
        v.erase(std::unique(v.begin(), v.end()), v.end());
    };
    longest(p.folders);
    longest(p.names);
    return p;
}
