// SPDX-License-Identifier: GPL-3.0-or-later
#include "minidump_private.h"

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#ifdef _WIN32
#include <windows.h>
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

// How many characters from this byte on still belong to a file's or folder's name
template <class C> size_t RestOfName(const std::vector<uint8_t>& d, size_t from)
{
    size_t count = 0;
    while (count < 256 && from + (count + 1) * sizeof(C) <= d.size())
    {
        const C c = At<C>(d, from + count * sizeof(C));
        if (IsSep(c) || (c >= C(0) && c < C(0x20)) || c == C('"') || c == C('<') || c == C('>') || c == C('|') || c == C(':') ||
            c == C('*') || c == C('?'))
            break;
        count++;
    }
    return count;
}

// A user folder: all of it, and all of the name of another one that only starts the same (Max, Maxine)
template <class C> void HideFolder(std::vector<uint8_t>& d, const std::basic_string<C>& folder)
{
    for (size_t at = 0; at + sizeof(C) <= d.size(); at++)
        if (const size_t n = MatchAt(d, at, folder)) Hide<C>(d, at, n + RestOfName<C>(d, at + n * sizeof(C)));
}

// A name: as a part of a path (next to a separator), or alone when it is long enough to be no accident
template <class C> void HideName(std::vector<uint8_t>& d, const std::basic_string<C>& name)
{
    const size_t bytes = name.size() * sizeof(C);
    const bool alone = sizeof(C) == 2 ? name.size() >= 4 : name.size() >= 6;
    for (size_t at = 0; at + bytes <= d.size(); at++)
    {
        const size_t n = MatchAt(d, at, name);
        if (!n) continue;
        const bool hasLeft = at >= sizeof(C), hasRight = at + (n + 1) * sizeof(C) <= d.size();
        const C left = hasLeft ? At<C>(d, at - sizeof(C)) : C(0), right = hasRight ? At<C>(d, at + n * sizeof(C)) : C(0);
        const bool inPath = (IsSep(left) || IsSep(right)) && bytes >= 3;
        if (!IsWord(left) && !IsWord(right) && (inPath || alone)) Hide<C>(d, at, n);
    }
}

// <drive>:\Users\<name>, whoever it is (and Wine's Z:\home\<name>): the name
template <class C> void HideAnyUser(std::vector<uint8_t>& d)
{
    for (const char* parent : { ":\\users\\", ":\\home\\" })
    {
        const auto pattern = Text<C>(parent);
        for (size_t at = sizeof(C); at + sizeof(C) <= d.size(); at++)
        {
            const size_t n = MatchAt(d, at, pattern);
            if (!n || !IsWord(At<C>(d, at - sizeof(C)))) continue;
            const size_t from = at + n * sizeof(C);
            Hide<C>(d, from, RestOfName<C>(d, from));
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

bool Minidump_MakePrivate(std::vector<uint8_t>& dump, const PrivateNames& names, std::string& error)
{
    Reader r{ dump };
    if (!ShortenModules(r, error)) return false;
    // 8-bit text also in capitals and small letters: its letters beyond ASCII can't be compared one by one
    auto narrow = [](const std::u16string& s) {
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
    };
    // folders first: they hold the names, and a whole path tells more surely than a name
    for (const std::u16string& f : names.folders)
    {
        if (f.size() < 4) continue;
        HideFolder<char16_t>(dump, f);
        for (const std::string& n : narrow(f)) HideFolder<char>(dump, n);
    }
    HideAnyUser<char16_t>(dump);
    HideAnyUser<char>(dump);
    for (const std::u16string& s : names.names)
    {
        if (s.empty()) continue;
        HideName<char16_t>(dump, s);
        for (const std::string& n : narrow(s)) HideName<char>(dump, n);
    }
    return true;
}

bool Minidump_MakePrivateFile(const fs::path& file, const PrivateNames& names, std::string& error)
{
    std::vector<uint8_t> before;
    {
        std::ifstream f(file, std::ios::binary);
        before.assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
        if (!f) return error = "it can't be read", false;
    }
    std::vector<uint8_t> after = before;
    if (!Minidump_MakePrivate(after, names, error)) return false;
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
    for (const wchar_t* var : { L"USERNAME", L"COMPUTERNAME" })
        if (const wchar_t* w = _wgetenv(var); w && *w) p.names.push_back((const char16_t*)w);
#else
    if (const char* h = std::getenv("HOME"); h && *h) folder(fs::path(h).u16string());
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
