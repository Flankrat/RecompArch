// SPDX-License-Identifier: GPL-3.0-or-later
// recomparch_mods_test: black-box checks of the mods subsystem (installer runtime/mods/mod_install.*,
// scan and disc overlay runtime/mods/mods.* with ios/disc.cpp, GameBanana answers
// runtime/mods/gamebanana.*) plus the helpers they rely on (file names, preview images, the
// whole-image memory rule). Written from the behaviour specification only: every check is named
// after the spec item it covers (C-FN-*, C-SCAN-*, C-OV-*, C-INS-*, C-HOST-*, C-GB-*, C-IMG-*,
// C-IP-*, C-CLI-* and the B1b-/B1c-/B1d- item for the extra checks).
//
// Usage:
//   recomparch_mods_test                 run every check; prints "PASS <id>" or "FAIL <id>: ..."
//                                        per check and exits 0 when all passed, else 1
//   recomparch_mods_test --verbose       the same, echoing every log line of the program
//   recomparch_mods_test --help          this text
//   recomparch_mods_test --install <archive | gamebanana:<id>> --data <game folder>
//                        --mods <folder> --textures <folder> [--game <ID>] [--image <disc image>]
//                        [--memory ram|disk]
//                                        one real install, no checks: exit 0 installed, 1 not
//                                        installed, 2 bad input (no disc files, download failed)
//
// Rules the checks follow: no wording checks (messages, notes and log lines are only searched for
// the values they must carry, log lines also for their level); archives are written here with
// libarchive's writer (ZIP deflate, 7-Zip LZMA2, UTF-8 names), the RAR archives come from data/;
// each group works in its own temp folder with recycle = false; no network use.
//
// Compile check without the mods code (from the B1a-tests folder, WSL):
//   clang++ -std=c++20 -fsyntax-only -include tree/runtime/platform/compat.h -Iscratch/iface \
//     -Itree/runtime -Ideps/include -DRECOMP_MODS_TEST_DATA='"tree/tools/mods_test/data"' \
//     tree/tools/mods_test/main.cpp
// The real build is the CMake target recomparch_mods_test.
#include "config.h"
#include "game.h"
#include "install/file_names.h"
#include "install/local_games.h"
#include "install/releases.h"
#include "ios/disc.h"
#include "log.h"
#include "mods/gamebanana.h"
#include "mods/image_patch.h"
#include "mods/mod_install.h"
#include "mods/mods.h"
#include "net/http.h"
#include "platform/image.h"
#include "platform/platform.h"
#ifndef _WIN32
#include "platform/self_path.h"
#endif
#include "tas/tas.h"
#include "version.h"

#include <archive.h>
#include <archive_entry.h>
#include <nlohmann/json.hpp>
#include <zlib.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <clocale>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#ifdef _WIN32
#include <windows.h>
#else
#include <sys/wait.h>
#include <unistd.h>
#endif

#ifndef RECOMP_MODS_TEST_DATA
#define RECOMP_MODS_TEST_DATA "tools/mods_test/data"
#endif

namespace fs = std::filesystem;

// ======================================================================================
// Link stubs (spec 6.1): the runtime parts this program does not link
// ======================================================================================

extern const char g_version[] = "mods_test";

void Tas_OnFileRead(const std::string&) {}

static fs::path g_selfExe;   // this program's own file (set in main)

std::filesystem::path Platform_UserDir()
{
    return g_selfExe.parent_path();
}

bool Platform_ReplaceFile(const std::string& from, const std::string& to)
{
    std::error_code ec;
    fs::rename(fs::path(std::u8string(from.begin(), from.end())), fs::path(std::u8string(to.begin(), to.end())), ec);
    return !ec;
}

// ======================================================================================
// Log sink (spec 6.1): every (level, text) pair is kept
// ======================================================================================

static std::mutex g_logLock;
static std::vector<std::pair<int, std::string>> g_log;
static bool g_echoLog = false;

void Log_Write(int level, const std::string& text)
{
    std::lock_guard g(g_logLock);
    g_log.emplace_back(level, text);
    if (g_echoLog) std::printf("  log[%d] %s\n", level, text.c_str());
}

[[noreturn]] void Fatal(const std::string& text)
{
    std::printf("FATAL %s\n", text.c_str());
    std::fflush(stdout);
    std::exit(1);
}

// Position in the log, to look only at lines written after it
static size_t LogMark()
{
    std::lock_guard g(g_logLock);
    return g_log.size();
}

static bool Contains(const std::string& text, const std::string& part)
{
    return text.find(part) != std::string::npos;
}

// Whether some line since `mark` has the level (-1: any) and contains every part
static bool LogHas(size_t mark, int level, const std::vector<std::string>& parts)
{
    std::lock_guard g(g_logLock);
    for (size_t i = mark; i < g_log.size(); i++)
    {
        if (level >= 0 && g_log[i].first != level) continue;
        bool all = true;
        for (const std::string& p : parts)
            if (!Contains(g_log[i].second, p)) { all = false; break; }
        if (all) return true;
    }
    return false;
}

// The lines since mark, for failure output: their number and levels (at most `max` of them),
// never their text (the text comes from the code under test; fix round 1 rule)
static std::string LogSince(size_t mark, size_t max = 12)
{
    std::lock_guard g(g_logLock);
    const size_t n = g_log.size() - mark;
    std::string s = " log lines since=" + std::to_string(n) + " levels [";
    for (size_t i = mark, k = 0; i < g_log.size() && k < max; i++, k++) s += (k ? "," : "") + std::to_string(g_log[i].first);
    if (n > max) s += ",...";
    return s + "]";
}

// LogSince plus, for each of my expected parts, whether some line since mark has it
static std::string LogFacts(size_t mark, const std::vector<std::string>& parts, size_t max = 30)
{
    std::string s = LogSince(mark, max);
    for (const std::string& p : parts) s += std::string(" a line has \"") + p + "\": " + (LogHas(mark, -1, { p }) ? "yes" : "no");
    return s;
}

// ======================================================================================
// Checks and small helpers
// ======================================================================================

static int g_passed = 0, g_failed = 0;

// One check: "PASS <id>" or "FAIL <id>: <detail>" (detail: expected, seen, input)
static bool Check(const std::string& id, bool ok, const std::string& detail = {})
{
    if (ok)
    {
        g_passed++;
        std::printf("PASS %s\n", id.c_str());
    }
    else
    {
        g_failed++;
        std::printf("FAIL %s: %s\n", id.c_str(), detail.c_str());
    }
    std::fflush(stdout);
    return ok;
}

// Text shown in failure lines: quoted, control bytes escaped
static std::string Q(const std::string& s)
{
    std::string o = "\"";
    for (unsigned char c : s)
    {
        if (c == '\n') o += "\\n";
        else if (c == '\r') o += "\\r";
        else if (c == '\t') o += "\\t";
        else if (c < 0x20 || c == 0x7F)
        {
            char b[8];
            std::snprintf(b, sizeof(b), "\\x%02X", c);
            o += b;
        }
        else o += (char)c;
    }
    return o + "\"";
}

static std::string Join(const std::vector<std::string>& v)
{
    std::string s = "[";
    for (size_t i = 0; i < v.size(); i++) s += (i ? ", " : "") + Q(v[i]);
    return s + "]";
}

static fs::path P(const std::string& utf8)
{
    return fs::path(std::u8string(utf8.begin(), utf8.end()));
}

static std::string U8(const fs::path& p)
{
    const std::u8string u = p.generic_u8string();
    return std::string(u.begin(), u.end());
}

static std::string Lower(std::string s)
{
    for (char& c : s)
        if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
    return s;
}

static bool WriteBytes(const fs::path& file, const std::string& data)
{
    std::error_code ec;
    if (file.has_parent_path()) fs::create_directories(file.parent_path(), ec);
    std::ofstream f(file, std::ios::binary | std::ios::trunc);
    if (!f) return false;
    f.write(data.data(), (std::streamsize)data.size());
    return (bool)f;
}

static std::optional<std::string> ReadBytes(const fs::path& file)
{
    std::ifstream f(file, std::ios::binary);
    if (!f) return std::nullopt;
    std::string s((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    return s;
}

static std::string ReadOr(const fs::path& file, const std::string& missing = "<missing>")
{
    const auto s = ReadBytes(file);
    return s ? *s : missing;
}

static bool Exists(const fs::path& p)
{
    std::error_code ec;
    return fs::exists(p, ec);
}

static bool IsDir(const fs::path& p)
{
    std::error_code ec;
    return fs::is_directory(p, ec);
}

// Names directly in a folder, sorted (empty when it does not exist)
static std::vector<std::string> ListNames(const fs::path& dir)
{
    std::vector<std::string> v;
    std::error_code ec;
    for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec))
    {
        const std::u8string u = it->path().filename().u8string();
        v.emplace_back(u.begin(), u.end());
    }
    std::sort(v.begin(), v.end());
    return v;
}

// Every path below a folder, relative, '/'-separated, sorted
static std::vector<std::string> ListTree(const fs::path& dir)
{
    std::vector<std::string> v;
    std::error_code ec;
    for (fs::recursive_directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec))
        v.push_back(U8(it->path().lexically_relative(dir)));
    std::sort(v.begin(), v.end());
    return v;
}

static bool Has(const std::vector<std::string>& v, const std::string& s)
{
    return std::find(v.begin(), v.end(), s) != v.end();
}

static bool AnyContains(const std::vector<std::string>& v, const std::vector<std::string>& parts)
{
    for (const std::string& s : v)
    {
        bool all = true;
        for (const std::string& p : parts)
            if (!Contains(s, p)) { all = false; break; }
        if (all) return true;
    }
    return false;
}

// Failure details for text the code under test produced (messages, notes, files it wrote,
// values it returned): never the text itself (fix round 1 rule), only its length and, for each
// of my own expected parts, whether it is in the text
static std::string TextFacts(const std::string& seen, const std::vector<std::string>& parts = {})
{
    std::string s = "len=" + std::to_string(seen.size());
    for (const std::string& p : parts) s += " has " + Q(p) + ": " + (Contains(seen, p) ? "yes" : "no");
    return s;
}

// A code-produced value against my expected one: the expected value (mine), whether it matched,
// and where it first differs
static std::string Vs(const std::string& seen, const std::string& want)
{
    if (seen == want) return Q(want) + " (as expected)";
    size_t i = 0;
    while (i < seen.size() && i < want.size() && seen[i] == want[i]) i++;
    return "not " + Q(want) + " (len=" + std::to_string(seen.size()) + ", first difference at byte " + std::to_string(i) + ")";
}

// Notes from the code under test: count, lengths, and per expected part whether a note has it
static std::string NotesFacts(const std::vector<std::string>& notes, const std::vector<std::string>& parts = {})
{
    std::string s = "notes=" + std::to_string(notes.size()) + " lens [";
    for (size_t i = 0; i < notes.size(); i++) s += (i ? "," : "") + std::to_string(notes[i].size());
    s += "]";
    for (const std::string& p : parts) s += " a note has " + Q(p) + ": " + (AnyContains(notes, { p }) ? "yes" : "no");
    return s;
}

static std::string Pattern(size_t n, unsigned seed)
{
    std::string s(n, '\0');
    for (size_t i = 0; i < n; i++) s[i] = (char)((seed + i * 13 + (i >> 8) * 7) & 0xFF);
    return s;
}

// Folders of TempGroups that could not be removed, each after a space (checked as C-TMP at the end)
static std::string g_tempGroupsLeft;

// A fresh folder under the system temp folder for one group, removed afterwards; one that stays is
// reported by the C-TMP check at the end of the run
struct TempGroup
{
    fs::path root;
    explicit TempGroup(const std::string& name)
    {
        const auto t = std::chrono::steady_clock::now().time_since_epoch().count();
        std::error_code ec;
        root = fs::temp_directory_path(ec) / P("recomparch_mods_test_" + name + "_" + std::to_string((uint64_t)t % 100000000));
        fs::remove_all(root, ec);
        fs::create_directories(root, ec);
    }
    ~TempGroup()
    {
        std::error_code ec;
        fs::remove_all(root, ec);
        if (!fs::exists(root, ec)) return;
        // Something inside could not be removed (a check left a folder read-only, or a file is
        // still open): give every folder back its owner's rights once and try again; a folder that
        // still stays is noted for the C-TMP check, so a run that leaves one behind fails.
        std::error_code entryError;
        for (auto it = fs::recursive_directory_iterator(root, fs::directory_options::skip_permission_denied, ec);
             !ec && it != fs::recursive_directory_iterator(); it.increment(ec))
            if (it->is_directory(entryError) && !it->is_symlink(entryError))
                fs::permissions(it->path(), fs::perms::owner_all, fs::perm_options::add, entryError);
        fs::permissions(root, fs::perms::owner_all, fs::perm_options::add, entryError);
        fs::remove_all(root, ec);
        if (fs::exists(root, ec)) g_tempGroupsLeft += " " + U8(root);
    }
};

// Same folder, compared as weakly canonical paths
static bool SamePath(const fs::path& a, const fs::path& b)
{
    std::error_code ec1, ec2;
    const fs::path x = fs::weakly_canonical(a, ec1), y = fs::weakly_canonical(b, ec2);
    return !ec1 && !ec2 && x == y;
}

// "key = value" lines of a small ini text (key lower-cased), in order
static std::vector<std::pair<std::string, std::string>> IniPairs(const std::string& text)
{
    std::vector<std::pair<std::string, std::string>> out;
    size_t at = 0;
    while (at <= text.size())
    {
        size_t nl = text.find('\n', at);
        if (nl == std::string::npos) nl = text.size();
        std::string line = text.substr(at, nl - at);
        at = nl + 1;
        const size_t eq = line.find('=');
        if (eq == std::string::npos) continue;
        auto trim = [](std::string s) {
            while (!s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '\r')) s.pop_back();
            size_t i = 0;
            while (i < s.size() && (s[i] == ' ' || s[i] == '\t')) i++;
            return s.substr(i);
        };
        out.emplace_back(Lower(trim(line.substr(0, eq))), trim(line.substr(eq + 1)));
    }
    return out;
}

static std::string IniValue(const std::string& text, const std::string& key)
{
    for (const auto& kv : IniPairs(text))
        if (kv.first == key) return kv.second;
    return "<none>";
}

// ======================================================================================
// Test archives (libarchive's writer) and disc tables
// ======================================================================================

struct AEntry
{
    std::string name;   // UTF-8 path inside the archive
    std::string data;
};

enum class AFmt { Zip, ZipStore, SevenZip, PaxTar };

static const char* AFmtName(AFmt f)
{
    switch (f)
    {
    case AFmt::Zip: return "zip";
    case AFmt::ZipStore: return "zip(store)";
    case AFmt::SevenZip: return "7z";
    case AFmt::PaxTar: return "tar(pax)";
    }
    return "?";
}

// Writes the entries (regular files) as an archive; false with the reason in err
static bool SaveArchiveFile(const fs::path& file, AFmt fmt, const std::vector<AEntry>& entries, std::string& err)
{
    std::error_code ec;
    if (file.has_parent_path()) fs::create_directories(file.parent_path(), ec);
    archive* a = archive_write_new();
    int r = ARCHIVE_OK;
    switch (fmt)
    {
    case AFmt::Zip:
        r = archive_write_set_format_zip(a);
        if (r == ARCHIVE_OK) archive_write_set_options(a, "zip:compression=deflate");
        if (r == ARCHIVE_OK) archive_write_set_options(a, "zip:hdrcharset=UTF-8");
        break;
    case AFmt::ZipStore:
        r = archive_write_set_format_zip(a);
        if (r == ARCHIVE_OK) archive_write_set_options(a, "zip:compression=store");
        break;
    case AFmt::SevenZip:
        r = archive_write_set_format_7zip(a);
        if (r == ARCHIVE_OK) archive_write_set_options(a, "7zip:compression=lzma2");
        break;
    case AFmt::PaxTar: r = archive_write_set_format_pax(a); break;
    }
    if (r != ARCHIVE_OK)
    {
        err = std::string("format: ") + (archive_error_string(a) ? archive_error_string(a) : "?");
        archive_write_free(a);
        return false;
    }
#ifdef _WIN32
    r = archive_write_open_filename_w(a, file.c_str());
#else
    r = archive_write_open_filename(a, file.c_str());
#endif
    if (r != ARCHIVE_OK)
    {
        err = std::string("open: ") + (archive_error_string(a) ? archive_error_string(a) : "?");
        archive_write_free(a);
        return false;
    }
    archive_entry* e = archive_entry_new();
    bool ok = true;
    for (const AEntry& x : entries)
    {
        archive_entry_clear(e);
        archive_entry_set_pathname_utf8(e, x.name.c_str());
        archive_entry_set_filetype(e, AE_IFREG);
        archive_entry_set_perm(e, 0644);
        archive_entry_set_size(e, (la_int64_t)x.data.size());
        archive_entry_set_mtime(e, 1700000000, 0);
        if (archive_write_header(a, e) < ARCHIVE_WARN)
        {
            err = "header " + x.name + ": " + (archive_error_string(a) ? archive_error_string(a) : "?");
            ok = false;
            break;
        }
        if (!x.data.empty() && archive_write_data(a, x.data.data(), x.data.size()) < 0)
        {
            err = "data " + x.name + ": " + (archive_error_string(a) ? archive_error_string(a) : "?");
            ok = false;
            break;
        }
    }
    archive_entry_free(e);
    if (archive_write_close(a) != ARCHIVE_OK && ok)
    {
        err = std::string("close: ") + (archive_error_string(a) ? archive_error_string(a) : "?");
        ok = false;
    }
    archive_write_free(a);
    return ok;
}

// A disc file for the FST: path below files/, byte offset, size
struct DiscFileSpec
{
    std::string path;
    uint64_t offset = 0;
    uint32_t size = 0;
};

static void StoreBigEndian32(std::string& s, size_t at, uint32_t v)
{
    s[at] = (char)(v >> 24);
    s[at + 1] = (char)(v >> 16);
    s[at + 2] = (char)(v >> 8);
    s[at + 3] = (char)v;
}

static uint32_t GetBE32(const uint8_t* p)
{
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}

// GameCube/Wii fst.bin (YAGCD layout) for the files, folders made from their paths in first-seen
// order; offsets stored >> shift (2 on Wii)
static std::string BuildFst(const std::vector<DiscFileSpec>& files, int shift)
{
    struct Node
    {
        std::string name;
        bool dir = false;
        const DiscFileSpec* file = nullptr;
        std::vector<Node> kids;
    };
    Node root;
    root.dir = true;
    for (const DiscFileSpec& f : files)
    {
        Node* at = &root;
        size_t start = 0;
        while (true)
        {
            const size_t slash = f.path.find('/', start);
            const std::string comp = f.path.substr(start, slash == std::string::npos ? std::string::npos : slash - start);
            if (slash == std::string::npos)
            {
                Node leaf;
                leaf.name = comp;
                leaf.file = &f;
                at->kids.push_back(leaf);
                break;
            }
            Node* next = nullptr;
            for (Node& k : at->kids)
                if (k.dir && k.name == comp) next = &k;
            if (!next)
            {
                Node d;
                d.name = comp;
                d.dir = true;
                at->kids.push_back(d);
                next = &at->kids.back();
            }
            at = next;
            start = slash + 1;
        }
    }
    std::vector<std::string> entries;   // 12 bytes each
    std::string names;
    std::function<void(const Node&, uint32_t)> emit = [&](const Node& n, uint32_t parent) {
        const uint32_t index = (uint32_t)entries.size();
        std::string e(12, '\0');
        const uint32_t nameOff = (uint32_t)names.size();
        names += n.name;
        names.push_back('\0');
        e[0] = n.dir ? 1 : 0;
        e[1] = (char)(nameOff >> 16);
        e[2] = (char)(nameOff >> 8);
        e[3] = (char)nameOff;
        if (!n.dir)
        {
            StoreBigEndian32(e, 4, (uint32_t)(n.file->offset >> shift));
            StoreBigEndian32(e, 8, n.file->size);
            entries.push_back(e);
            return;
        }
        StoreBigEndian32(e, 4, parent);
        entries.push_back(e);
        for (const Node& k : n.kids) emit(k, index);
        StoreBigEndian32(entries[index], 8, (uint32_t)entries.size());
    };
    // root: flags 1, name 0, parent 0, entry count
    std::string r(12, '\0');
    r[0] = 1;
    entries.push_back(r);
    names.push_back('\0');   // (offset 0: the root's empty name)
    for (const Node& k : root.kids) emit(k, 0);
    StoreBigEndian32(entries[0], 8, (uint32_t)entries.size());
    std::string out;
    for (const std::string& e : entries) out += e;
    return out + names;
}

// FST entry index of a disc path in fst bytes (0 when not found)
static uint32_t FstIndexOf(const std::vector<uint8_t>& fst, const std::string& path)
{
    if (fst.size() < 12) return 0;
    const uint32_t count = GetBE32(&fst[8]);
    if ((uint64_t)count * 12 > fst.size()) return 0;
    const size_t namesAt = (size_t)count * 12;
    struct Dir { uint32_t end; std::string prefix; };
    std::vector<Dir> dirs = { { count, "" } };
    for (uint32_t i = 1; i < count; i++)
    {
        while (dirs.size() > 1 && i >= dirs.back().end) dirs.pop_back();
        const uint8_t* e = &fst[i * 12];
        const uint32_t off = GetBE32(e) & 0xFFFFFF;
        const std::string name = (namesAt + off < fst.size()) ? std::string((const char*)&fst[namesAt + off]) : "";
        const std::string full = dirs.back().prefix + name;
        if (e[0]) dirs.push_back({ GetBE32(e + 8), full + "/" });
        else if (full == path) return i;
    }
    return 0;
}

// ======================================================================================
// Installer helpers
// ======================================================================================

static const std::string kGameId = "RENE8P";

static InstallTargets MakeTargets(const fs::path& mods, const fs::path& textures, const std::vector<std::string>& disc)
{
    InstallTargets t;
    t.modsDir = mods;
    t.texturesDir = textures;
    t.gameId = kGameId;
    t.discFiles = disc;
    t.recycle = false;
    std::error_code ec;
    fs::create_directories(mods, ec);
    fs::create_directories(textures, ec);
    return t;
}

// A GameBanana-like source: file id 10 x id, the label as name
static InstallSource MakeSource(uint64_t id, const std::string& label)
{
    InstallSource s;
    s.modId = id;
    s.fileId = id * 10;
    s.name = label;
    s.author = "Author " + std::to_string(id);
    s.version = "v" + std::to_string(id) + ".0";
    s.fileName = "file_" + std::to_string(id) + ".zip";
    s.fileAdded = 1700000000 + (int64_t)id;
    return s;
}

// A result for failure output: flags, folders, and only facts about message and notes
// (`parts`: my expected texts, each reported as in the message / in a note or not)
static std::string Describe(const InstallResult& r, const std::vector<std::string>& parts = {})
{
    std::string s = "ok=" + std::to_string(r.ok) + " needsImage=" + std::to_string(r.needsImage) + " message " + TextFacts(r.message, parts) +
                    " modFolders=" + Join(r.modFolders) + " textureFolders=" + Join(r.textureFolders) + " " + NotesFacts(r.notes, parts);
    return s;
}

// Names byte by byte: two that look the same may be spelt differently
static std::string NameBytes(const std::vector<std::string>& names)
{
    std::string s = " names in bytes:";
    for (const std::string& name : names)
    {
        s += " [";
        for (const char c : name) s += std::format("{:02X}", (unsigned)(unsigned char)c);
        s += "]";
    }
    return s;
}

static const InstalledMod* FindRecord(const std::vector<InstalledMod>& v, uint64_t id)
{
    for (const InstalledMod& m : v)
        if (m.modId == id) return &m;
    return nullptr;
}

static size_t CountRecords(const std::vector<InstalledMod>& v, uint64_t id)
{
    size_t n = 0;
    for (const InstalledMod& m : v) n += m.modId == id;
    return n;
}

static std::string RecordIds(const std::vector<InstalledMod>& v)
{
    std::string s = "[";
    for (size_t i = 0; i < v.size(); i++) s += (i ? "," : "") + std::to_string(v[i].modId);
    return s + "]";
}

// Writes the archive and installs it; a failed archive write is reported as a failed check
static InstallResult Install(const std::string& id, const fs::path& archive, AFmt fmt, const std::vector<AEntry>& entries,
                             const InstallSource& src, const InstallTargets& t)
{
    std::string err;
    if (!SaveArchiveFile(archive, fmt, entries, err))
    {
        Check(id + "/archive-written", false, std::string("could not write the test archive (") + AFmtName(fmt) + "): " + err);
        InstallResult r;
        r.message = "test archive not written";
        return r;
    }
    return ModInstall_Archive(archive, src, t);
}

// ======================================================================================
// C-FN: file-name rules (install/file_names.h)
// ======================================================================================

static void TestFileNames()
{
    for (const std::string& n : { std::string("game.bin"), std::string("my file name.txt"),
                                  std::string("\xE6\x97\xA5\xE6\x9C\xAC\xE8\xAA\x9E.bin"), std::string("caf\xC3\xA9") })
        Check("C-FN-1 IsPlain(" + Q(n) + ")", FileName_IsPlain(n), "expected true, got false");
    for (const std::string& n : { std::string(""), std::string("."), std::string(".."), std::string("a/b"),
                                  std::string("a\\b"), std::string("C:"), std::string("file.txt:stream"),
                                  std::string("a\x01" "b"), std::string("a\x7F" "b"), std::string("a\0b", 3) })
        Check("C-FN-2 IsPlain(" + Q(n) + ")", !FileName_IsPlain(n), "expected false, got true");
    Check("C-FN-3 IsDevice(\"CON\")", FileName_IsDevice("CON"), "expected true");
    Check("C-FN-3 IsDevice(\"nul.txt\")", FileName_IsDevice("nul.txt"), "expected true");
    Check("C-FN-3 IsDevice(\"com1\")", FileName_IsDevice("com1"), "expected true");
    Check("C-FN-3 IsDevice(\"console\")", !FileName_IsDevice("console"), "expected false");
    Check("C-FN-3 IsDevice(\"auxiliary.bin\")", !FileName_IsDevice("auxiliary.bin"), "expected false");
#ifdef _WIN32
    Check("C-FN-4 IsPlain(\"aux.szs\") on Windows", !FileName_IsPlain("aux.szs"), "expected false (device name)");
#else
    Check("C-FN-4 IsPlain(\"aux.szs\") off Windows", FileName_IsPlain("aux.szs"), "expected true");
#endif
}

// ======================================================================================
// C-IP: the whole-image memory rule (ImagePatch_UseDisk)
// ======================================================================================

static void TestImagePatchMemory()
{
    const auto G = [](double x) { return (uint64_t)(x * 1073741824.0); };
    struct Case { double disc, ram; bool disk; };
    const Case cases[] = { { 1.4, 8, true },     { 1.4, 11, true },  { 8.5, 16, true }, { 1, 0, true },
                           { 1.4, 11.9, false }, { 4.7, 16, false }, { 8.5, 64, false } };
    for (const Case& c : cases)
    {
        const bool got = ImagePatch_UseDisk(G(c.disc), c.ram == 0 ? 0 : G(c.ram));
        Check("C-IP-" + std::string(c.disk ? "1" : "2") + " UseDisk(" + std::format("{} GiB, {} GiB", c.disc, c.ram) + ")",
              got == c.disk, std::string("expected ") + (c.disk ? "through files (true)" : "in memory (false)") +
                                 ", got " + (got ? "true" : "false"));
    }
}

// ======================================================================================
// C-IMG: preview images (Image_Decode)
// ======================================================================================

struct Decoded
{
    bool ok = false;
    uint32_t w = 0, h = 0;
    size_t bytes = 0;
    uint8_t first[4] = {};
};

static Decoded DecodeImage(const std::string& data)
{
    Decoded d;
    std::vector<uint8_t> rgba;
    d.ok = Image_Decode(data.data(), data.size(), d.w, d.h, rgba);
    d.bytes = rgba.size();
    if (rgba.size() >= 4) std::memcpy(d.first, rgba.data(), 4);
    return d;
}

static std::string Show(const Decoded& d)
{
    return std::format("ok={} {}x{} pixelBytes={} first=({},{},{},{})", d.ok, d.w, d.h, d.bytes, d.first[0], d.first[1],
                       d.first[2], d.first[3]);
}

// Refused with no pixel data
static bool Refused(const Decoded& d)
{
    return !d.ok && d.bytes == 0;
}

// Damaged input: Linux refuses; Windows (WIC) and macOS (ImageIO) may decode part of it, within the size limit
static bool DamagedOk(const Decoded& d)
{
#if defined(_WIN32) || defined(__APPLE__)
    return !d.ok || (d.w <= 4096 && d.h <= 4096 && d.bytes == (size_t)d.w * d.h * 4);
#else
    return Refused(d);
#endif
}

static void TestImages()
{
    const fs::path data = P(RECOMP_MODS_TEST_DATA);
    const auto png = ReadBytes(data / "preview.png");
    const auto jpg = ReadBytes(data / "preview.jpg");
    if (!Check("C-IMG-0 data images present", png && jpg, "cannot read " + U8(data / "preview.png") + " / preview.jpg"))
        return;
    for (const auto& [name, bytes] : { std::pair<std::string, std::string>("png", *png), { "jpg", *jpg } })
    {
        const Decoded d = DecodeImage(bytes);
        Check("C-IMG-1 " + name + " decodes 64x48 RGBA", d.ok && d.w == 64 && d.h == 48 && d.bytes == 64 * 48 * 4,
              "expected ok 64x48 with 12288 bytes, got " + Show(d));
        Check("C-IMG-1 " + name + " first pixel red", d.ok && d.first[0] > 180 && d.first[1] < 70 && d.first[2] < 70 &&
                                                          d.first[3] == 255,
              "expected R>180 G<70 B<70 A=255, got " + Show(d));
        const Decoded half = DecodeImage(bytes.substr(0, bytes.size() / 2));
        Check("C-IMG-2 " + name + " cut in half", DamagedOk(half), "expected refused (Windows: or sane size), got " + Show(half));
    }
    // PNG with one IDAT data byte changed
    {
        std::string b = *png;
        const size_t at = b.find("IDAT");
        if (Check("C-IMG-2 png has IDAT", at != std::string::npos && at >= 4, "no IDAT chunk in preview.png"))
        {
            const uint32_t len = GetBE32((const uint8_t*)&b[at - 4]);
            const size_t pos = at + 4 + std::min<size_t>(len / 2, len ? len - 1 : 0);
            b[pos] = (char)(b[pos] ^ 0x5A);
            const Decoded d = DecodeImage(b);
            Check("C-IMG-2 png IDAT byte changed", DamagedOk(d), "byte at " + std::to_string(pos) + " changed; got " + Show(d));
        }
    }
    // JPEG with marker bytes written over its entropy-coded data
    {
        std::string b = *jpg;
        const size_t sos = b.find("\xFF\xDA");
        if (Check("C-IMG-2 jpg has SOS", sos != std::string::npos && sos + 4 < b.size(), "no SOS marker in preview.jpg"))
        {
            const size_t len = ((uint8_t)b[sos + 2] << 8) | (uint8_t)b[sos + 3];
            const size_t start = sos + 2 + len;
            const size_t pos = start + (b.size() > start + 16 ? (b.size() - start) / 2 : 0);
            const char marks[] = "\xFF\xD8\xFF\xD8\xFF\xD8\xFF\xD8";
            for (size_t i = 0; i < 8 && pos + i < b.size(); i++) b[pos + i] = marks[i];
            const Decoded d = DecodeImage(b);
            Check("C-IMG-2 jpg markers over entropy data", DamagedOk(d), "SOI markers at " + std::to_string(pos) + "; got " + Show(d));
        }
    }
    Check("C-IMG-3 20-byte PNG prefix", Refused(DecodeImage(png->substr(0, 20))), "expected refused, got " + Show(DecodeImage(png->substr(0, 20))));
    Check("C-IMG-3 4-byte JPEG prefix", Refused(DecodeImage(jpg->substr(0, 4))), "expected refused, got " + Show(DecodeImage(jpg->substr(0, 4))));
    // PNG IHDR with other dimensions, CRC fixed
    const auto pngSized = [&](uint32_t w, uint32_t h) {
        std::string b = *png;
        if (b.size() < 33 || b.compare(12, 4, "IHDR") != 0) return std::string();
        StoreBigEndian32(b, 16, w);
        StoreBigEndian32(b, 20, h);
        StoreBigEndian32(b, 29, (uint32_t)crc32(0L, (const Bytef*)&b[12], 17));
        return b;
    };
    {
        const std::string b = pngSized(30000, 30000);
        const Decoded d = DecodeImage(b);
        Check("C-IMG-4 png IHDR 30000x30000", !b.empty() && Refused(d), "expected refused with no pixels, got " + Show(d));
        const std::string b2 = pngSized(4097, 48);
        const Decoded d2 = DecodeImage(b2);
        Check("C-IMG-4 png 4097 wide", !b2.empty() && !d2.ok, "expected refused, got " + Show(d2));
    }
    {
        std::string b = *jpg;
        size_t sof = b.find("\xFF\xC0");
        if (sof == std::string::npos) sof = b.find("\xFF\xC2");
        if (Check("C-IMG-4 jpg has SOF", sof != std::string::npos && sof + 9 < b.size(), "no SOF0/SOF2 in preview.jpg"))
        {
            b[sof + 5] = (char)(60000 >> 8);
            b[sof + 6] = (char)(60000 & 0xFF);
            b[sof + 7] = (char)(60000 >> 8);
            b[sof + 8] = (char)(60000 & 0xFF);
            const Decoded d = DecodeImage(b);
            Check("C-IMG-4 jpg SOF 60000x60000", Refused(d), "expected refused with no pixels, got " + Show(d));
        }
    }
    Check("C-IMG-5 empty input", Refused(DecodeImage("")), "expected refused, got " + Show(DecodeImage("")));
    const std::string html = "<!DOCTYPE html><html><body>not a picture</body></html>";
    Check("C-IMG-5 HTML text", Refused(DecodeImage(html)), "expected refused, got " + Show(DecodeImage(html)));
#ifndef _WIN32
    const std::string gif("GIF89a\x01\x00\x01\x00\x80\x00\x00\xFF\xFF\xFF\x00\x00\x00\x21\xF9\x04\x01\x00\x00\x00\x00"
                          "\x2C\x00\x00\x00\x00\x01\x00\x01\x00\x00\x02\x02\x44\x01\x00\x3B",
                          43);
    Check("C-IMG-5 1x1 GIF refused on Linux", Refused(DecodeImage(gif)), "expected refused, got " + Show(DecodeImage(gif)));
#endif
}

// ======================================================================================
// The five mods of C-SCAN / C-OV and the synthetic disc
// ======================================================================================
// Titles are chosen so that none is part of another title, a path or a file name.
//  (a) alpha_mod     top-level layout, [Mod] Name/Author/Version      title Amberwolf
//  (b) bravo_mod     files/ layout, no mod.ini                         title bravo_mod
//  (c) charlie_mod   mod.ini title                                     title Cobaltfinch (disabled)
//  (d) delta_mod     Releases = RENP8P only                            title Duskheron (other release)
//  (e) echo_wrap/echo_inner/mod.ini "Title=Emberlynx", no section      title Emberlynx

// Disc layout (byte offsets; Wii: stored / 4)
constexpr uint64_t kDolAt = 0x4000, kFstAt = 0x5000;
constexpr uint32_t kDolSize = 0x800, kApploaderSize = 0x100;
static const std::vector<DiscFileSpec> kDiscFiles = {
    { "top_one.bin", 0x8000, 0x1000 },   // (a) larger, (b) smaller
    { "top_two.bin", 0x9100, 0x300 },    // (c), (d), (e): the "fourth" file
    { "grp/g_one.bin", 0xA000, 0x1000 }, // (a) smaller, named GRP/G_ONE.BIN
    { "grp/g_two.bin", 0xB100, 0x600 },  // (b) equal size
};
static unsigned SeedOf(const std::string& path)
{
    return path == "top_one.bin" ? 0x11 : path == "top_two.bin" ? 0x22 : path == "grp/g_one.bin" ? 0x33 : 0x44;
}
// The mods' files: size and pattern seed
constexpr uint32_t kA_T1 = 0x1800, kA_G1 = 0x800, kB_T1 = 0xC00, kB_G2 = 0x600, kE_T2 = 0x200, kC_T2 = 0x300;

static void MakeFiveMods(const fs::path& mods)
{
    WriteBytes(mods / "alpha_mod" / "mod.ini", "[Mod]\nName = Amberwolf\nAuthor = Ash Penwright\nVersion = 3.1\n");
    WriteBytes(mods / "alpha_mod" / "top_one.bin", Pattern(kA_T1, 0xA1));
    WriteBytes(mods / "alpha_mod" / "GRP" / "G_ONE.BIN", Pattern(kA_G1, 0xA2));
    WriteBytes(mods / "alpha_mod" / "extras" / "notes_qz.txt", "not a game file");
    WriteBytes(mods / "bravo_mod" / "files" / "top_one.bin", Pattern(kB_T1, 0xB1));
    WriteBytes(mods / "bravo_mod" / "files" / "grp" / "g_two.bin", Pattern(kB_G2, 0xB2));
    WriteBytes(mods / "charlie_mod" / "mod.ini", "title = Cobaltfinch\n");
    WriteBytes(mods / "charlie_mod" / "top_two.bin", Pattern(kC_T2, 0xC1));
    WriteBytes(mods / "delta_mod" / "mod.ini", "[Mod]\ntitle = Duskheron\nReleases = RENP8P\n");
    WriteBytes(mods / "delta_mod" / "top_two.bin", Pattern(kC_T2, 0xD1));
    WriteBytes(mods / "echo_wrap" / "echo_inner" / "mod.ini", "Title=Emberlynx\n");
    WriteBytes(mods / "echo_wrap" / "echo_inner" / "top_two.bin", Pattern(kE_T2, 0xE1));
}

static const std::vector<ModSetting> kFiveSettings = { { "ALPHA_MOD", true }, { "bravo_mod", true }, { "charlie_mod", false } };

static std::string Folders(const std::vector<ModInfo>& v)
{
    std::vector<std::string> f;
    for (const ModInfo& m : v) f.push_back(m.folder + (m.enabled ? "" : "(off)") + (m.forRelease ? "" : "(other)"));
    return Join(f);
}

static const ModInfo* FindMod(const std::vector<ModInfo>& v, const std::string& folder)
{
    for (const ModInfo& m : v)
        if (m.folder == folder) return &m;
    return nullptr;
}

// ======================================================================================
// C-SCAN: scanning (B1c-10 to B1c-21)
// ======================================================================================

static void TestScan()
{
    TempGroup g("scan");
    const fs::path mods = g.root / "mods";
    MakeFiveMods(mods);
    const std::vector<ModInfo> v = Mods_Scan({ mods }, kFiveSettings, kGameId);
    const std::vector<std::string> want = { "alpha_mod", "bravo_mod", "charlie_mod", "delta_mod", "echo_wrap" };
    std::vector<std::string> got;
    for (const ModInfo& m : v) got.push_back(m.folder);
    Check("C-SCAN-1 five mods in settings then name order", got == want, "expected " + Join(want) + ", got " + Folders(v));
    if (v.size() != 5 || got != want) return;
    Check("C-SCAN-2 (a) title/author/version from mod.ini",
          v[0].title == "Amberwolf" && v[0].author == "Ash Penwright" && v[0].version == "3.1",
          "title " + Vs(v[0].title, "Amberwolf") + " author " + Vs(v[0].author, "Ash Penwright") + " version " + Vs(v[0].version, "3.1"));
    Check("C-SCAN-2 (a) enabled, root is its folder", v[0].enabled && SamePath(v[0].root, mods / "alpha_mod"),
          "root=" + U8(v[0].root));
    Check("C-SCAN-2 (b) title is the folder name", v[1].title == "bravo_mod", "title " + Vs(v[1].title, "bravo_mod"));
    Check("C-SCAN-2 (b) root is files/", SamePath(v[1].root, mods / "bravo_mod" / "files"), "root=" + U8(v[1].root));
    Check("C-SCAN-2 (b) dir is its folder", SamePath(v[1].dir, mods / "bravo_mod"), "dir=" + U8(v[1].dir));
    Check("C-SCAN-3 (c) disabled", !v[2].enabled && v[2].title == "Cobaltfinch",
          "enabled=" + std::to_string(v[2].enabled) + " title " + Vs(v[2].title, "Cobaltfinch"));
    Check("C-SCAN-3 (d) enabled but not for this release", v[3].enabled && !v[3].forRelease,
          "enabled=" + std::to_string(v[3].enabled) + " forRelease=" + std::to_string(v[3].forRelease));
    Check("B1c-12 (d) Releases key upper-cased", v[3].releases == std::vector<std::string>{ "RENP8P" }, "releases=" + std::to_string(v[3].releases.size()) + (v[3].releases.empty() ? std::string() : " first " + Vs(v[3].releases[0], "RENP8P")));
    Check("C-SCAN-3 (a),(b),(e) for this release", v[0].forRelease && v[1].forRelease && v[4].forRelease, Folders(v));
    Check("C-SCAN-4 (e) title from inner mod.ini", v[4].title == "Emberlynx", "title " + Vs(v[4].title, "Emberlynx"));
    Check("C-SCAN-4 (e) root is the inner folder", SamePath(v[4].root, mods / "echo_wrap" / "echo_inner"), "root=" + U8(v[4].root));
    Check("B1c-20 fileCount", v[0].fileCount == 4 && v[1].fileCount == 2 && v[4].fileCount == 2,
          std::format("expected 4/2/2 (a)/(b)/(e), got {}/{}/{}", v[0].fileCount, v[1].fileCount, v[4].fileCount));
    const std::vector<ModSetting> s = Mods_Settings(v);
    bool same = s.size() == 5;
    for (size_t i = 0; same && i < 5; i++) same = s[i].folder == want[i] && s[i].enabled == (i != 2);
    std::vector<std::string> sf;
    for (const ModSetting& x : s) sf.push_back(x.folder + (x.enabled ? "=on" : "=off"));
    Check("C-SCAN-5 Mods_Settings same order, (c) off", same, "got " + Join(sf));
    const std::vector<ModInfo> none = Mods_Scan({ g.root / "does_not_exist" }, {}, kGameId);
    Check("C-SCAN-6 missing root gives nothing", none.empty(), "got " + Folders(none));
    // B1c-13: a region name of the release counts as the release
    WriteBytes(mods / "golf_mod" / "mod.ini", "title = Glintmoor\nreleases = usa\n");
    WriteBytes(mods / "golf_mod" / "x.bin", "x");
    const std::vector<ModInfo> v2 = Mods_Scan({ mods }, {}, kGameId);
    const ModInfo* golf = FindMod(v2, "golf_mod");
    Check("B1c-13 region name USA matches RENE8P", golf && golf->forRelease, golf ? "forRelease=false" : "golf_mod not found");
    const std::vector<ModInfo> v3 = Mods_Scan({ mods }, {}, "RENP8P");
    const ModInfo* golf3 = FindMod(v3, "golf_mod");
    Check("B1c-13 region name USA does not match RENP8P", golf3 && !golf3->forRelease, golf3 ? "forRelease=true" : "golf_mod not found");
    // B1c-22
    Mods_SetLoaded(v);
    Check("B1c-22 Mods_SetLoaded/Mods_Loaded", Mods_Loaded().size() == 5 && Mods_Loaded()[0].folder == "alpha_mod",
          "loaded=" + Folders(Mods_Loaded()));
    Mods_SetLoaded({});
}

// ======================================================================================
// C-OV: the disc overlay (ios/disc.cpp with Mods_BuildOverlay)
// ======================================================================================

// Writes the synthetic Wii disc folder; returns the fst.bin bytes
static std::string MakeDisc(const fs::path& data)
{
    const std::string fst = BuildFst(kDiscFiles, 2);
    std::string boot(0x440, '\0');
    std::memcpy(&boot[0], "RENE8P", 6);
    StoreBigEndian32(boot, 0x18, 0x5D1C9EA3);   // Wii magic word
    StoreBigEndian32(boot, 0x420, (uint32_t)(kDolAt >> 2));
    StoreBigEndian32(boot, 0x424, (uint32_t)(kFstAt >> 2));
    StoreBigEndian32(boot, 0x428, (uint32_t)((fst.size() + 3) >> 2));
    StoreBigEndian32(boot, 0x42C, (uint32_t)((fst.size() + 3) >> 2));
    WriteBytes(data / "sys" / "boot.bin", boot);
    WriteBytes(data / "sys" / "bi2.bin", Pattern(0x2000, 0x5B));
    WriteBytes(data / "sys" / "apploader.img", Pattern(kApploaderSize, 0x5A));
    WriteBytes(data / "sys" / "main.dol", Pattern(kDolSize, 0x5D));
    WriteBytes(data / "sys" / "fst.bin", fst);
    for (const DiscFileSpec& f : kDiscFiles) WriteBytes(data / "files" / P(f.path), Pattern(f.size, SeedOf(f.path)));
    return fst;
}

static std::string ReadPart(uint64_t offset, uint32_t len)
{
    std::string s(len, '\0');
    Disc_ReadPartition(offset, len, (uint8_t*)s.data());
    return s;
}

// Offset (bytes) and size of a file's FST entry as the disc layer hands it out
static bool FstEntry(const std::string& path, uint64_t& offset, uint32_t& size)
{
    const std::vector<uint8_t>& fst = Disc_Fst();
    const uint32_t i = FstIndexOf(fst, path);
    if (!i) return false;
    offset = (uint64_t)GetBE32(&fst[i * 12 + 4]) << 2;
    size = GetBE32(&fst[i * 12 + 8]);
    return true;
}

static std::string Hex(uint64_t v)
{
    return std::format("{:#x}", v);
}

// Where two byte strings first differ (for failure lines)
static std::string Diff(const std::string& want, const std::string& got)
{
    if (want == got) return "equal";
    size_t i = 0;
    while (i < want.size() && i < got.size() && want[i] == got[i]) i++;
    return std::format("sizes {} / {}, first difference at {:#x}", want.size(), got.size(), i);
}

static std::string Ips(const std::vector<std::pair<uint32_t, std::string>>& records)
{
    std::string s = "PATCH";
    for (const auto& [off, data] : records)
    {
        s += (char)(off >> 16);
        s += (char)(off >> 8);
        s += (char)off;
        s += (char)(data.size() >> 8);
        s += (char)data.size();
        s += data;
    }
    return s + "EOF";
}

static std::string ApplyIps(std::string base, uint32_t off, const std::string& data)
{
    if (base.size() < off + data.size()) base.resize(off + data.size(), '\0');
    base.replace(off, data.size(), data);
    return base;
}

static std::map<std::string, fs::file_time_type::rep> CacheState(const fs::path& dir)
{
    std::map<std::string, fs::file_time_type::rep> m;
    std::error_code ec;
    for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec))
        if (it->is_regular_file()) m[U8(it->path().filename())] = fs::last_write_time(it->path(), ec).time_since_epoch().count();
    return m;
}

static std::string Names(const std::map<std::string, fs::file_time_type::rep>& m)
{
    std::vector<std::string> v;
    for (const auto& kv : m) v.push_back(kv.first);
    return Join(v);
}

static void TestOverlay()
{
    TempGroup g("overlay");
    const fs::path data = g.root / "data", mods = g.root / "mods";
    const std::string fstBytes = MakeDisc(data);
    MakeFiveMods(mods);
    const std::string dataText = U8(data);
    const auto T1 = kDiscFiles[0], T2 = kDiscFiles[1], G1 = kDiscFiles[2], G2 = kDiscFiles[3];

    std::vector<ModInfo> list = Mods_Scan({ mods }, kFiveSettings, kGameId);
    size_t mark = LogMark();
    const bool opened = Disc_Open(dataText, "", list);
    if (!Check("C-OV-1 Disc_Open with the five mods", opened, "data=" + dataText + " mods=" + Folders(list) + LogSince(mark)))
        return;
    // 2. the larger replacement
    uint64_t off = 0;
    uint32_t size = 0;
    bool found = FstEntry(T1.path, off, size);
    Check("C-OV-2 larger file: new size, offset on 32 KiB past the data",
          found && size == kA_T1 && off % 0x8000 == 0 && off >= 0x10000,
          "expected size " + Hex(kA_T1) + " at a 32 KiB multiple >= 0x10000, got " + (found ? "size " + Hex(size) + " offset " + Hex(off) : "no entry"));
    if (found)
    {
        const std::string a = Pattern(kA_T1, 0xA1);
        Check("C-OV-2 larger file read whole", ReadPart(off, kA_T1) == a, Diff(a, ReadPart(off, kA_T1)));
        Check("C-OV-2 larger file middle part", ReadPart(off + 0x700, 0x300) == a.substr(0x700, 0x300), "read at +0x700");
        const std::string tail = ReadPart(off + kA_T1 - 0x100, 0x200);
        Check("C-OV-2 read past its end gives zeros", tail == a.substr(kA_T1 - 0x100) + std::string(0x100, '\0'),
              Diff(a.substr(kA_T1 - 0x100) + std::string(0x100, '\0'), tail));
        Check("C-OV-2 old location reads zeros", ReadPart(T1.offset, T1.size) == std::string(T1.size, '\0'),
              "old extent " + Hex(T1.offset) + " not zero");
    }
    // 3. the smaller replacement (named in other case in the mod)
    found = FstEntry(G1.path, off, size);
    Check("C-OV-3 smaller file keeps offset, new size", found && off == G1.offset && size == kA_G1,
          "expected offset " + Hex(G1.offset) + " size " + Hex(kA_G1) + ", got " + (found ? Hex(off) + " / " + Hex(size) : "no entry"));
    {
        const std::string want = Pattern(kA_G1, 0xA2) + std::string(G1.size - kA_G1, '\0');
        const std::string got = ReadPart(G1.offset, G1.size);
        Check("C-OV-3 old extent: mod bytes then zeros", got == want, Diff(want, got));
    }
    // 4. the equal-size replacement
    found = FstEntry(G2.path, off, size);
    Check("C-OV-4 equal-size file keeps offset and size", found && off == G2.offset && size == G2.size,
          found ? Hex(off) + " / " + Hex(size) : "no entry");
    Check("C-OV-4 read inside gives (b)'s bytes", ReadPart(G2.offset + 0x100, 0x100) == Pattern(kB_G2, 0xB2).substr(0x100, 0x100),
          "read at " + Hex(G2.offset + 0x100));
    // 5. the fourth file from (e)
    found = FstEntry(T2.path, off, size);
    const std::string e = Pattern(kE_T2, 0xE1);
    Check("C-OV-5 fourth file from (e)", found && off == T2.offset && size == kE_T2 && ReadPart(T2.offset, kE_T2) == e,
          found ? "entry " + Hex(off) + " / " + Hex(size) + ", " + Diff(e, ReadPart(T2.offset, kE_T2)) : "no entry");
    // 6. the FST and main.dol regions
    {
        const std::vector<uint8_t>& f = Disc_Fst();
        const std::string fst(f.begin(), f.end());
        Check("C-OV-6 FST region reads Disc_Fst()", ReadPart(kFstAt, (uint32_t)fst.size()) == fst, Diff(fst, ReadPart(kFstAt, (uint32_t)fst.size())));
        Check("C-OV-6 main.dol region", ReadPart(kDolAt, kDolSize) == Pattern(kDolSize, 0x5D), "main.dol bytes differ");
    }
    // 7. by path, other case
    {
        std::string out;
        const bool ok = Disc_ReadFileByPath("GRP/g_ONE.bin", out);
        Check("C-OV-7 Disc_ReadFileByPath other case gives the mod's file", ok && out == Pattern(kA_G1, 0xA2),
              "ok=" + std::to_string(ok) + " " + Diff(Pattern(kA_G1, 0xA2), out));
    }
    // 8-10. log lines
    Check("C-OV-8 L18 warning names the file and both titles", LogHas(mark, 2, { "top_one.bin", "Amberwolf", "bravo_mod" }), LogFacts(mark, { "top_one.bin", "Amberwolf", "bravo_mod" }));
    Check("C-OV-9 L17 info names (a) and its non-game file", LogHas(mark, 1, { "Amberwolf", "extras/notes_qz.txt" }), LogFacts(mark, { "Amberwolf", "extras/notes_qz.txt" }));
    Check("C-OV-10 L14 info names (d)", LogHas(mark, 1, { "Duskheron" }), LogFacts(mark, { "Duskheron" }));
    Check("C-OV-10 no line names (c)", !LogHas(mark, -1, { "Cobaltfinch" }), LogFacts(mark, { "Cobaltfinch" }));
    // 11. rename a loaded mod file away and back while the disc is open
    {
        std::error_code ec1, ec2;
        const fs::path f = mods / "alpha_mod" / "top_one.bin", away = mods / "alpha_mod" / "top_one.bin.away";
        fs::rename(f, away, ec1);
        if (!ec1) fs::rename(away, f, ec2);
        Check("C-OV-11 a loaded mod file can be renamed away and back", !ec1 && !ec2 && Exists(f),
              "rename: " + ec1.message() + " / back: " + ec2.message());
    }
    // 12. (a) and (b) swapped
    {
        const std::vector<ModSetting> swapped = { { "bravo_mod", true }, { "alpha_mod", true }, { "charlie_mod", false } };
        list = Mods_Scan({ mods }, swapped, kGameId);
        mark = LogMark();
        const bool ok = Disc_Open(dataText, "", list);
        found = ok && FstEntry(T1.path, off, size);
        Check("C-OV-12 swapped: top file from (b) keeps offset with (b)'s size", found && off == T1.offset && size == kB_T1,
              found ? Hex(off) + " / " + Hex(size) : "open=" + std::to_string(ok) + " no entry");
        const std::string want = Pattern(kB_T1, 0xB1) + std::string(T1.size - kB_T1, '\0');
        Check("C-OV-12 swapped: reads (b)'s bytes then zeros", ReadPart(T1.offset, T1.size) == want, Diff(want, ReadPart(T1.offset, T1.size)));
        Check("C-OV-12 swapped: warning names file and both titles", LogHas(mark, 2, { "top_one.bin", "Amberwolf", "bravo_mod" }), LogFacts(mark, { "top_one.bin", "Amberwolf", "bravo_mod" }));
    }
    // 13. no mods
    {
        const bool ok = Disc_Open(dataText, "", {});
        const std::vector<uint8_t>& f = Disc_Fst();
        Check("C-OV-13 no mods: Disc_Fst() equals fst.bin", ok && std::string(f.begin(), f.end()) == fstBytes,
              "open=" + std::to_string(ok) + " " + Diff(fstBytes, std::string(f.begin(), f.end())));
        Check("C-OV-13 no mods: file reads as installed", ReadPart(T1.offset, T1.size) == Pattern(T1.size, SeedOf(T1.path)), "top_one.bin differs");
        const uint64_t from = T1.offset, to = G1.offset;
        std::string want = Pattern(T1.size, SeedOf(T1.path));
        want += std::string(T2.offset - (T1.offset + T1.size), '\0');
        want += Pattern(T2.size, SeedOf(T2.path));
        want += std::string(G1.offset - (T2.offset + T2.size), '\0');
        const std::string got = ReadPart(from, (uint32_t)(to - from));
        Check("C-OV-13 no mods: span file, gap, file, gap", got == want, Diff(want, got));
        std::string out;
        Check("C-OV-13 no mods: Disc_ReadFileByPath", Disc_ReadFileByPath("grp/g_two.bin", out) && out == Pattern(G2.size, SeedOf(G2.path)),
              Diff(Pattern(G2.size, SeedOf(G2.path)), out));
    }
    // 14-19. patches (sixth mod), cache in <temp>/cache
    const fs::path cache = g.root / "cache";
    std::error_code ec;
    fs::create_directories(cache, ec);
    Mods_SetCacheDir(cache);
    const std::string ipsG2a = "IPSA", ipsT1 = "IPST", ipsG2b = "IPSB";
    WriteBytes(mods / "foxtrot_mod" / "mod.ini", "title = Fernquill\n");
    WriteBytes(mods / "foxtrot_mod" / "grp" / "g_two.bin.ips", Ips({ { 0x10, ipsG2a } }));
    WriteBytes(mods / "foxtrot_mod" / "patches" / "top_one.bin.ips", Ips({ { 0x1000, ipsT1 } }));
    WriteBytes(mods / "foxtrot_mod" / "top_two.bin.ups", std::string("UPS1") + "\x7F\x13nonsense body that is no patch at all");
    const std::vector<ModSetting> patchSettings = { { "alpha_mod", true }, { "foxtrot_mod", true }, { "bravo_mod", false },
                                                    { "charlie_mod", false }, { "delta_mod", false }, { "echo_wrap", false } };
    list = Mods_Scan({ mods }, patchSettings, kGameId);
    mark = LogMark();
    bool ok = Disc_Open(dataText, "", list);
    const std::string g2Installed = Pattern(G2.size, SeedOf(G2.path));
    {
        std::string out;
        const std::string want = ApplyIps(g2Installed, 0x10, ipsG2a);
        Check("C-OV-14 folder file = installed file with the patch", ok && Disc_ReadFileByPath(G2.path, out) && out == want,
              "open=" + std::to_string(ok) + " " + Diff(want, out) + LogSince(mark, 20));
        Check("C-OV-14 same size", FstEntry(G2.path, off, size) && size == G2.size, "size " + Hex(size));
        std::string t1;
        const std::string wantT1 = ApplyIps(Pattern(kA_T1, 0xA1), 0x1000, ipsT1);
        Check("C-OV-15 top file = (a)'s file with the patch", Disc_ReadFileByPath(T1.path, t1) && t1 == wantT1, Diff(wantT1, t1));
        Check("C-OV-15 size stays (a)'s", FstEntry(T1.path, off, size) && size == kA_T1, "size " + Hex(size));
        std::string t2;
        Check("C-OV-16 fourth file is the installed one", Disc_ReadFileByPath(T2.path, t2) && t2 == Pattern(T2.size, SeedOf(T2.path)),
              Diff(Pattern(T2.size, SeedOf(T2.path)), t2));
        Check("C-OV-16 warning names the damaged patch", LogHas(mark, 2, { "top_two.bin.ups" }), LogFacts(mark, { "top_two.bin.ups" }));
        Check("C-OV-17 no info line names the mod with the damaged patch", !LogHas(mark, 1, { "Fernquill", "top_two.bin.ups" }), LogFacts(mark, { "Fernquill", "top_two.bin.ups" }));
    }
    const auto before = CacheState(cache);
    ok = Disc_Open(dataText, "", list);
    const auto again = CacheState(cache);
    Check("C-OV-18 reopening reuses the cache (names and times unchanged)", ok && !before.empty() && before == again,
          "before " + Names(before) + ", after " + Names(again));
    std::this_thread::sleep_for(std::chrono::milliseconds(2100));
    WriteBytes(mods / "foxtrot_mod" / "grp" / "g_two.bin.ips", Ips({ { 0x20, ipsG2b } }));
    ok = Disc_Open(dataText, "", list);
    {
        std::string out;
        const std::string want = ApplyIps(g2Installed, 0x20, ipsG2b);
        Check("C-OV-19 changed patch applied", ok && Disc_ReadFileByPath(G2.path, out) && out == want, Diff(want, out));
        const auto after = CacheState(cache);
        Check("C-OV-19 cache holds exactly two files", after.size() == 2, "cache: " + Names(after));
    }
    Disc_Open(U8(g.root / "no_disc_here"), "", {});   // (closes the files the disc layer keeps open)
}

// ======================================================================================
// C-INS: installing (B1b)
// ======================================================================================

// A stand-in for ImagePatch_Convert: refuses the patches named in `refuse`, else writes `writes`
// (relative path -> "JOB:<patch file name>") into the job's folder
struct StandIn
{
    int calls = 0;
    std::map<std::string, std::string> refuse;
    std::vector<std::string> writes;
    std::string note;
    std::string progress = "stand-in progress 4471";
    bool patchesExisted = true;
    int writeFailures = 0;   // files of `writes` the stand-in could not write
    std::vector<ImagePatchJob> jobs;
};

static std::function<ImagePatchResult(const std::vector<ImagePatchJob>&, std::atomic<bool>*, const ImagePatchStatus&)>
Converter(std::shared_ptr<StandIn> s)
{
    return [s](const std::vector<ImagePatchJob>& jobs, std::atomic<bool>*, const ImagePatchStatus& status) {
        s->calls++;
        s->jobs = jobs;
        ImagePatchResult r;
        if (status) status(s->progress);
        for (const ImagePatchJob& j : jobs)
        {
            if (!Exists(j.patch)) s->patchesExisted = false;
            const std::string name = U8(j.patch.filename());
            const auto it = s->refuse.find(name);
            if (it != s->refuse.end())
            {
                r.why.push_back(it->second);
                continue;
            }
            // make_preferred: on Windows the job's folder may be an extended-length path
            // (\\?\X:\..., B1c-40), where the system takes '/' as part of a name rather than
            // as a separator, so the relative path must use '\' there (no-op elsewhere)
            for (const std::string& w : s->writes)
                if (!WriteBytes(j.outDir / P(w).make_preferred(), "JOB:" + name)) s->writeFailures++;
            r.why.push_back("");
        }
        r.note = s->note;
        return r;
    };
}

static const std::vector<std::string> kInsDisc = { "common.bin",          "item.bin",    "obj/chara.bin",
                                                   "obj/stage/map01.bin", "snd/bgm.bin", "movie.thp" };

static void TestInstall()
{
    TempGroup g("install");
    const fs::path mods = g.root / "mods", tex = g.root / "textures", arc = g.root / "archives";
    const InstallTargets t = MakeTargets(mods, tex, kInsDisc);
    std::error_code ec;
    fs::create_directories(mods / ".image_patch", ec);   // a dot folder: never a mod (C-INS-24)
    const std::string tid = kGameId;

    // 1. storybook layout
    {
        const InstallSource src = MakeSource(101, "Storybook");
        const InstallResult r = Install("C-INS-1", arc / "storybook.zip", AFmt::Zip,
                                        { { "Storybook Mod/mod.ini", "[Mod]\nname = Storybook\nauthor = Quill Writer\n" },
                                          { "Storybook Mod/common.bin", "MAIN-COMMON" },
                                          { "Storybook Mod/Alternative Files/common.bin", "ALT-COMMON" },
                                          { "Storybook Mod/preview.png", "PNGDATA" },
                                          { "Install Instructions.txt", "read me first" } },
                                        src, t);
        const fs::path d = mods / "Storybook Mod";
        Check("C-INS-1 ok, one folder named as the archive's folder, no textures",
              r.ok && r.modFolders == std::vector<std::string>{ "Storybook Mod" } && r.textureFolders.empty(), Describe(r));
        Check("C-INS-1 disc file holds the main copy", ReadOr(d / "common.bin") == "MAIN-COMMON", "common.bin " + Vs(ReadOr(d / "common.bin"), "MAIN-COMMON"));
        Check("C-INS-1 alternative sub-folder came along", ReadOr(d / "Alternative Files" / "common.bin") == "ALT-COMMON",
              "tree: " + Join(ListTree(d)));
        Check("C-INS-1 mod.ini kept (author text present)", Contains(ReadOr(d / "mod.ini"), "Quill Writer"), "mod.ini " + TextFacts(ReadOr(d / "mod.ini"), { "Quill Writer" }));
        Check("C-INS-1 instructions file not installed",
              !Exists(mods / "Install Instructions.txt") && !Exists(d / "Install Instructions.txt"), "mods: " + Join(ListTree(mods)));
    }
    // 2. 7-Zip, mirror at the top level, label with ':' and '?'
    {
        const InstallSource src = MakeSource(102, "Mod: Two?");
        const InstallResult r = Install("C-INS-2", arc / "two.7z", AFmt::SevenZip,
                                        { { "item.bin", "TWO-ITEM" }, { "obj/chara.bin", "TWO-CHARA" }, { "readme.txt", "hello" } },
                                        src, t);
        const fs::path d = mods / "Mod_ Two_";
        Check("C-INS-2 ok, folder is the label with ':' and '?' as '_'",
              r.ok && r.modFolders == std::vector<std::string>{ "Mod_ Two_" }, Describe(r));
        Check("C-INS-2 file contents", ReadOr(d / "item.bin") == "TWO-ITEM" && ReadOr(d / "obj" / "chara.bin") == "TWO-CHARA",
              "tree: " + Join(ListTree(d)));
        const std::string ini = ReadOr(d / "mod.ini");
        Check("C-INS-2 generated mod.ini name = label", IniValue(ini, "name") == src.name, "name " + Vs(IniValue(ini, "name"), src.name));
        Check("C-INS-2 generated mod.ini author = source author", IniValue(ini, "author") == src.author, "author " + Vs(IniValue(ini, "author"), src.author));
    }
    // 3. generic top folder with files/ and a mod.ini
    const std::string gammaIni = "; packed by hand\r\ntitle = Gamma Title\r\nauthor = G\r\n";
    {
        const InstallSource src = MakeSource(103, "Gamma Pack");
        const InstallResult r = Install("C-INS-3", arc / "gamma.zip", AFmt::Zip,
                                        { { "mod/files/obj/stage/map01.bin", "GAMMA-MAP" }, { "mod/mod.ini", gammaIni } }, src, t);
        const fs::path d = mods / "Gamma Pack";
        Check("C-INS-3 folder named after the label", r.ok && r.modFolders == std::vector<std::string>{ "Gamma Pack" }, Describe(r));
        Check("C-INS-3 file under files/", ReadOr(d / "files" / "obj" / "stage" / "map01.bin") == "GAMMA-MAP", "tree: " + Join(ListTree(d)));
        Check("C-INS-3 mod.ini byte-identical", ReadOr(d / "mod.ini") == gammaIni, "mod.ini " + Vs(ReadOr(d / "mod.ini"), gammaIni));
    }
    // 4. Dolphin texture pack under <a>/<b>/<ID>/ with a sub-folder, plus a controller profile
    {
        const InstallSource src = MakeSource(104, "Delta Textures");
        const InstallResult r = Install("C-INS-4", arc / "delta.zip", AFmt::Zip,
                                        { { "Pack Root/textures/" + tid + "/tex1_64x64_aaaa1111_0.png", "TEXA" },
                                          { "Pack Root/textures/" + tid + "/ui/tex1_32x32_bbbb2222_0.dds", "TEXB" },
                                          { "Profiles/GCPad/MyPadQz.ini", "[Profile]\nDevice = XInput/0/Gamepad\n" } },
                                        src, t);
        const fs::path d = tex / tid / "Delta Textures";
        Check("C-INS-4 ok, no mod folders, one texture folder <ID>/<label>",
              r.ok && r.modFolders.empty() && r.textureFolders == std::vector<std::string>{ tid + "/Delta Textures" }, Describe(r));
        Check("C-INS-4 both textures at their relative paths",
              ReadOr(d / "tex1_64x64_aaaa1111_0.png") == "TEXA" && ReadOr(d / "ui" / "tex1_32x32_bbbb2222_0.dds") == "TEXB",
              "tree: " + Join(ListTree(tex)));
        Check("C-INS-4 exactly one note, naming the profile", r.notes.size() == 1 && AnyContains(r.notes, { "MyPadQz.ini" }), NotesFacts(r.notes, { "MyPadQz.ini" }));
    }
    // 5. a pack with no ID folder
    {
        const InstallSource src = MakeSource(105, "Epsilon Tex");
        const InstallResult r = Install("C-INS-5", arc / "eps.zip", AFmt::Zip,
                                        { { "MyTex/tex1_16x16_cccc3333_0.png", "TEXC" } }, src, t);
        Check("C-INS-5 texture folder <gameId>/<label>",
              r.ok && r.textureFolders == std::vector<std::string>{ tid + "/Epsilon Tex" } &&
                  ReadOr(tex / tid / "Epsilon Tex" / "tex1_16x16_cccc3333_0.png") == "TEXC",
              Describe(r) + " tree: " + Join(ListTree(tex)));
    }
    // 6. nested ID folders: the innermost is the pack folder
    {
        const InstallSource src = MakeSource(106, "Zeta Tex");
        const InstallResult r = Install("C-INS-6", arc / "zeta.zip", AFmt::Zip,
                                        { { "Outer/" + Lower(tid) + "/" + tid + "/tex1_8x8_dddd4444_0.png", "TEXD" } }, src, t);
        Check("C-INS-6 files directly in <ID>/<label>/",
              r.ok && r.textureFolders == std::vector<std::string>{ tid + "/Zeta Tex" } &&
                  ReadOr(tex / tid / "Zeta Tex" / "tex1_8x8_dddd4444_0.png") == "TEXD",
              Describe(r) + " tree: " + Join(ListTree(tex / tid / "Zeta Tex")));
    }
    // 7. a code mod
    {
        const InstallSource src = MakeSource(107, "Eta Code");
        const InstallResult r = Install("C-INS-7", arc / "source_tree.zip", AFmt::Zip,
                                        { { "Code Mod/sys/main.dol", "DOLBYTES" }, { "Code Mod/snd/bgm.bin", "CODE-BGM" },
                                          { "Code Mod/hooks/speedqz.cpp", "// hook" } },
                                        src, t);
        const fs::path d = mods / "Code Mod";
        Check("C-INS-7 ok, sys/main.dol and the hook in the mod folder",
              r.ok && r.modFolders == std::vector<std::string>{ "Code Mod" } && Exists(d / "sys" / "main.dol") &&
                  Exists(d / "hooks" / "speedqz.cpp"),
              Describe(r) + " tree: " + Join(ListTree(d)));
        Check("C-INS-7 a note names the first code part (the hook)", AnyContains(r.notes, { "speedqz.cpp" }), NotesFacts(r.notes, { "speedqz.cpp" }));
        Check("C-INS-7 the note names tools/build_generated.py", AnyContains(r.notes, { "build_generated.py" }), NotesFacts(r.notes, { "build_generated.py" }));
    }
    // 8. main.dol.xdelta in a folder
    {
        const InstallSource src = MakeSource(108, "Theta Dol");
        const InstallResult r = Install("C-INS-8", arc / "dol.zip", AFmt::Zip, { { "Dol Patch/main.dol.xdelta", "not really vcdiff" } }, src, t);
        Check("C-INS-8 ok, kept in the folder named as the archive's",
              r.ok && r.modFolders == std::vector<std::string>{ "Dol Patch" } && Exists(mods / "Dol Patch" / "main.dol.xdelta"),
              Describe(r) + " tree: " + Join(ListTree(mods / "Dol Patch")));
    }
    // 9. file patches
    {
        const InstallSource src = MakeSource(109, "Iota Recolor");
        const InstallResult r = Install("C-INS-9", arc / "recolor.zip", AFmt::Zip,
                                        { { "Recolor/files/snd/bgm.bin.bps", "patch-a" }, { "Recolor/patches/movie.thp.ups", "patch-b" } },
                                        src, t);
        const fs::path d = mods / "Recolor";
        Check("C-INS-9 ok, both patches at their paths, no notes",
              r.ok && r.modFolders == std::vector<std::string>{ "Recolor" } && Exists(d / "files" / "snd" / "bgm.bin.bps") &&
                  Exists(d / "patches" / "movie.thp.ups") && r.notes.empty(),
              Describe(r) + " tree: " + Join(ListTree(d)));
    }
    // 10-11. a whole-image patch: no converter, then a converter but no image
    const std::vector<AEntry> imageArc = { { "Hack Image (USA).xdelta", "VCD-not-really" }, { "readme.txt", "how to" } };
    {
        const std::vector<std::string> before = ListNames(mods);
        const InstallResult r = Install("C-INS-10", arc / "image.zip", AFmt::Zip, imageArc, MakeSource(110, "Kappa Image"), t);
        Check("C-INS-10 no converter: not ok, not needsImage", !r.ok && !r.needsImage, Describe(r));
        Check("C-INS-10 message names the patch", Contains(r.message, "Hack Image (USA).xdelta"), Describe(r, { "Hack Image (USA).xdelta" }));
        Check("C-INS-10 no folder made", r.modFolders.empty() && ListNames(mods) == before, "mods: " + Join(ListNames(mods)));
    }
    {
        InstallTargets t2 = t;
        auto s = std::make_shared<StandIn>();
        t2.imagePatch = Converter(s);
        const std::vector<std::string> before = ListNames(mods);
        const InstallResult r = Install("C-INS-11", arc / "image.zip", AFmt::Zip, imageArc, MakeSource(110, "Kappa Image"), t2);
        Check("C-INS-11 converter, no image: not ok, needsImage", !r.ok && r.needsImage && s->calls == 0,
              Describe(r) + " converter calls=" + std::to_string(s->calls));
        Check("C-INS-11 no folder made", r.modFolders.empty() && ListNames(mods) == before, "mods: " + Join(ListNames(mods)));
    }
    // 12. with a disc image path set: the stand-in converts
    {
        InstallTargets t2 = t;
        auto s = std::make_shared<StandIn>();
        s->writes = { "files/snd/bgm.bin", "sys/main.dol" };
        s->note = "Stand-in converter note 7731 (kept verbatim)";
        t2.imagePatch = Converter(s);
        t2.discImage = g.root / "never_read.iso";
        std::vector<std::string> progress;
        t2.status = [&progress](const std::string& text) { progress.push_back(text); };
        const InstallResult r = Install("C-INS-12", arc / "image_folder.zip", AFmt::Zip,
                                        { { "Image Hack/Hack Image (USA).xdelta", "VCD-not-really" }, { "Image Hack/readme.txt", "how to" } },
                                        MakeSource(111, "Lambda Image"), t2);
        const fs::path d = mods / "Image Hack";
        Check("C-INS-12 converter called once, the job's patch existed", s->calls == 1 && s->patchesExisted && s->jobs.size() == 1,
              "calls=" + std::to_string(s->calls) + " jobs=" + std::to_string(s->jobs.size()));
        Check("C-INS-12 ok, one folder named as the archive's folder", r.ok && r.modFolders == std::vector<std::string>{ "Image Hack" },
              Describe(r, { "main.dol", "Hack Image (USA).xdelta" }) + " stand-in write failures=" + std::to_string(s->writeFailures));
        Check("C-INS-12 written files are there",
              ReadOr(d / "files" / "snd" / "bgm.bin") == "JOB:Hack Image (USA).xdelta" && Exists(d / "sys" / "main.dol"),
              "tree: " + Join(ListTree(d)) + " stand-in write failures=" + std::to_string(s->writeFailures));
        Check("C-INS-12 the patch file is not", !Exists(d / "Hack Image (USA).xdelta"), "tree: " + Join(ListTree(d)));
        Check("C-INS-12 code-part note names main.dol", AnyContains(r.notes, { "main.dol" }), NotesFacts(r.notes, { "main.dol" }));
        Check("C-INS-12 a note names the patch", AnyContains(r.notes, { "Hack Image (USA).xdelta" }), NotesFacts(r.notes, { "Hack Image (USA).xdelta" }));
        Check("C-INS-12 the stand-in's note unchanged", Has(r.notes, s->note), NotesFacts(r.notes, { s->note }) + " one note is exactly it: " + (Has(r.notes, s->note) ? "yes" : "no"));
        Check("C-INS-12 progress text reached the caller's status", Has(progress, s->progress), "status texts=" + std::to_string(progress.size()) + " stand-in text among them: " + (Has(progress, s->progress) ? "yes" : "no"));
    }
    // 13. two whole-image patches, one refused
    {
        InstallTargets t2 = t;
        auto s = std::make_shared<StandIn>();
        s->writes = { "files/snd/bgm.bin" };
        s->refuse["Quest Saga (EUR).xdelta"] = "region mismatch 5512";
        t2.imagePatch = Converter(s);
        t2.discImage = g.root / "never_read.iso";
        const InstallResult r = Install("C-INS-13", arc / "two_regions.zip", AFmt::Zip,
                                        { { "Quest Saga (USA).xdelta", "VCD-usa" }, { "Quest Saga (EUR).xdelta", "VCD-eur" } },
                                        MakeSource(112, "Mu Quest"), t2);
        Check("C-INS-13 ok, one folder named after the applied patch's target",
              r.ok && r.modFolders == std::vector<std::string>{ "Quest Saga (USA)" }, Describe(r, { "Quest Saga (EUR).xdelta" }) + " stand-in write failures=" + std::to_string(s->writeFailures));
        Check("C-INS-13 its files from that job",
              ReadOr(mods / "Quest Saga (USA)" / "files" / "snd" / "bgm.bin") == "JOB:Quest Saga (USA).xdelta",
              "tree: " + Join(ListTree(mods / "Quest Saga (USA)")) + " stand-in write failures=" + std::to_string(s->writeFailures));
        Check("C-INS-13 a note names the refused patch with the reason",
              AnyContains(r.notes, { "Quest Saga (EUR).xdelta", "region mismatch 5512" }),
              NotesFacts(r.notes, { "Quest Saga (EUR).xdelta", "region mismatch 5512" }));
    }
    // 14. one whole-image patch, refused
    {
        InstallTargets t2 = t;
        auto s = std::make_shared<StandIn>();
        s->refuse["Lone Hack.xdelta"] = "checksum differs 9031";
        t2.imagePatch = Converter(s);
        t2.discImage = g.root / "never_read.iso";
        const std::vector<std::string> before = ListNames(mods);
        const InstallResult r = Install("C-INS-14", arc / "lone.zip", AFmt::Zip, { { "Lone Hack.xdelta", "VCD" } },
                                        MakeSource(113, "Nu Lone"), t2);
        Check("C-INS-14 not ok, message has the reason", !r.ok && Contains(r.message, "checksum differs 9031"), Describe(r, { "checksum differs 9031" }));
        Check("C-INS-14 no folder made", ListNames(mods) == before, "mods: " + Join(ListNames(mods)));
    }
    // 15. only a Dolphin GameSettings ini with cheats
    {
        const InstallResult r = Install("C-INS-15", arc / "cheats.zip", AFmt::Zip,
                                        { { tid + ".ini", "[Gecko]\n$Infinite Health\n04000000 00000000\n" } },
                                        MakeSource(114, "Xi Cheats"), t);
        Check("C-INS-15 not ok, a note names the ini, message names the label",
              !r.ok && !r.notes.empty() && AnyContains(r.notes, { tid + ".ini" }) && Contains(r.message, "Xi Cheats"), Describe(r, { "Xi Cheats", tid + ".ini" }));
    }
    // 16. only a readme
    {
        const InstallResult r = Install("C-INS-16", arc / "readme.zip", AFmt::Zip, { { "readme.txt", "nothing here" } },
                                        MakeSource(115, "Omicron Readme"), t);
        Check("C-INS-16 not ok, no notes, message names the label", !r.ok && r.notes.empty() && Contains(r.message, "Omicron Readme"),
              Describe(r, { "Omicron Readme" }));
    }
    // 17. a garbage file named .rar
    {
        WriteBytes(arc / "garbage.rar", "this is not an archive at all, just text pretending to be one");
        const InstallResult r = ModInstall_Archive(arc / "garbage.rar", MakeSource(116, "Pi Garbage"), t);
        Check("C-INS-17 not ok, message names the label", !r.ok && Contains(r.message, "Pi Garbage"), Describe(r, { "Pi Garbage" }));
    }
    // 17b. names the archive says are UTF-8 and that aren't: the rest is installed, and the player is told
    {
        auto damaged = [&](const char* file, const std::vector<AEntry>& entries, uint64_t id, const char* label) {
            std::string err;
            Check("C-INS-17b archive written", SaveArchiveFile(arc / file, AFmt::Zip, entries, err), err);
            // (each \xC3\x9F of the names in the finished file, marked as UTF-8, becomes two bytes that aren't. That letter
            // has no form in two parts: on a Mac libarchive writes \xC3\xA9 as e and an accent, and it wouldn't be found)
            std::string bytes = ReadBytes(arc / file).value_or("");
            size_t damagedNames = 0;
            for (size_t at = 0; (at = bytes.find("\xC3\x9F", at)) != std::string::npos; at += 2, damagedNames++) bytes.replace(at, 2, "\xE9\xE9");
            size_t wanted = 0;                              // (a zip has each name twice: at the file and in the directory)
            for (const AEntry& entry : entries) wanted += entry.name.find("\xC3\x9F") != std::string::npos ? 2 : 0;
            Check("C-INS-17b the archive's names are damaged", damagedNames == wanted,
                  std::format("{} of {} places, the archive:", damagedNames, wanted) + NameBytes({ bytes.substr(0, 400) }));
            WriteBytes(arc / file, bytes);
            return ModInstall_Archive(arc / file, MakeSource(id, label), t);
        };
        const InstallResult r = damaged("names.zip", { { "Nu Mod/common.bin", "NU" }, { "Nu Mod/caf\xC3\x9F.bin", "1" },
                                                       { "Nu Mod/snd/\xC3\x9F.bin", "2" } }, 130, "Nu Names");
        Check("C-INS-17b installed, one note with the number of files left out",
              r.ok && r.modFolders.size() == 1 && r.notes.size() == 1 && AnyContains(r.notes, { "2" }),
              Describe(r, { "2" }) + NameBytes(ListTree(mods / "Nu Mod")));
        const InstallResult none = damaged("only_names.zip", { { "\xC3\x9F/common.bin", "NU" } }, 131, "Nu Nothing");
        Check("C-INS-17b nothing left to install: not ok, and the note is there",
              !none.ok && none.notes.size() == 1 && Contains(none.message, "Nu Nothing"),
              Describe(none, { "Nu Nothing" }) + NameBytes(none.modFolders));
        // (removed again: checks 23 and 24 look at what all the other checks installed, common.bin's owner among it)
        std::string msg;
        const bool gone = ModInstall_Remove(t, 130, msg);
        Check("C-INS-17b removed again", gone && !Exists(mods / "Nu Mod"), "result " + std::to_string(gone) + " message " + TextFacts(msg, { "Nu Mod" }));
    }
    // 18. long paths
    {
        const std::string a(90, 'a'), b(90, 'b'), alt = "Alternative variant with a rather long descriptive folder name " + std::string(30, 'x');
        const InstallResult r = Install("C-INS-18", arc / "nested_dirs.zip", AFmt::Zip,
                                        { { a + "/" + b + "/Deep Mod/snd/bgm.bin", "DEEP-BGM" },
                                          { a + "/" + b + "/Deep Mod/" + alt + "/snd/bgm.bin", "DEEP-ALT" } },
                                        MakeSource(117, "Rho Deep"), t);
        Check("C-INS-18 ok, one folder named as the innermost folder", r.ok && r.modFolders == std::vector<std::string>{ "Deep Mod" },
              Describe(r));
        Check("C-INS-18 disc file readable", ReadOr(mods / "Deep Mod" / "snd" / "bgm.bin") == "DEEP-BGM", "tree: " + Join(ListTree(mods / "Deep Mod")));
    }
    // 19. two top-level folders with the same disc file
    {
        const InstallResult r = Install("C-INS-19", arc / "layout_forms.zip", AFmt::Zip,
                                        { { "Variant Red/snd/bgm.bin", "RED" }, { "Variant Blue/snd/bgm.bin", "BLUE" } },
                                        MakeSource(118, "Sigma Variants"), t);
        Check("C-INS-19 two mod folders in name order",
              r.ok && r.modFolders == std::vector<std::string>{ "Variant Blue", "Variant Red" }, Describe(r));
    }
    // 20. escaping entries
    {
        const InstallResult r = Install("C-INS-20", arc / "escape.zip", AFmt::Zip,
                                        { { "../escape_q7.bin", "ESC" }, { "Safe Folder/snd/bgm.bin", "SAFE" }, { "C:/drive_q7.bin", "DRV" } },
                                        MakeSource(119, "Tau Safe"), t);
        Check("C-INS-20 ok", r.ok && r.modFolders == std::vector<std::string>{ "Safe Folder" }, Describe(r));
        // anywhere in this group's folder, or next to it (where "../" from the group would land)
        std::string where;
        for (const std::string& rel : ListTree(g.root))
            if (Contains(rel, "escape_q7.bin") || Contains(rel, "drive_q7.bin")) where += " " + rel;
        for (const fs::path& p : { g.root.parent_path() / "escape_q7.bin", g.root.parent_path() / "drive_q7.bin" })
            if (Exists(p)) where += " " + U8(p);
#ifdef _WIN32
        if (Exists(P("C:/drive_q7.bin"))) where += " C:/drive_q7.bin";
#endif
        Check("C-INS-20 nothing written for the escaping entries", where.empty(), "found:" + where);
    }
    // 21. a hand-made folder of the same name
    {
        WriteBytes(mods / "Upsilon Folder" / "hand.txt", "HAND");
        const InstallResult r = Install("C-INS-21", arc / "upsilon.zip", AFmt::Zip, { { "Upsilon Folder/snd/bgm.bin", "UPS" } },
                                        MakeSource(120, "Upsilon Mod"), t);
        Check("C-INS-21 installed to <name> (2)", r.ok && r.modFolders == std::vector<std::string>{ "Upsilon Folder (2)" }, Describe(r));
        Check("C-INS-21 hand-made folder unchanged",
              ReadOr(mods / "Upsilon Folder" / "hand.txt") == "HAND" && ListTree(mods / "Upsilon Folder") == std::vector<std::string>{ "hand.txt" },
              "tree: " + Join(ListTree(mods / "Upsilon Folder")));
    }
    // 22. update of check 1's mod
    {
        InstallSource src = MakeSource(101, "Storybook");
        src.fileId = 1011;
        src.fileAdded = 1800000000;
        const InstallResult r = Install("C-INS-22", arc / "storybook2.zip", AFmt::Zip,
                                        { { "Storybook Renamed/common.bin", "UPDATED-COMMON" } }, src, t);
        Check("C-INS-22 ok, same folder name as before", r.ok && r.modFolders == std::vector<std::string>{ "Storybook Mod" }, Describe(r));
        Check("C-INS-22 new content", ReadOr(mods / "Storybook Mod" / "common.bin") == "UPDATED-COMMON" &&
                                          !Exists(mods / "Storybook Mod" / "Alternative Files"),
              "tree: " + Join(ListTree(mods / "Storybook Mod")));
        Check("C-INS-22 no folder of the new archive name", !Exists(mods / "Storybook Renamed"), "mods: " + Join(ListNames(mods)));
    }
    // recommended: top-level mirror with a tex1_ file (B1b-33)
    {
        const InstallResult r = Install("B1b-33", arc / "mixed.zip", AFmt::Zip,
                                        { { "movie.thp", "PHI-MOVIE" }, { "tex1_4x4_eeee5555_0.png", "TEXE" } },
                                        MakeSource(121, "Phi Mixed"), t);
        Check("B1b-33 top-level mirror takes the tex1_ file",
              r.ok && r.modFolders == std::vector<std::string>{ "Phi Mixed" } && Exists(mods / "Phi Mixed" / "tex1_4x4_eeee5555_0.png"),
              Describe(r) + " tree: " + Join(ListTree(mods / "Phi Mixed")));
        Check("B1b-33 empty texture folder made and recorded",
              r.textureFolders == std::vector<std::string>{ tid + "/Phi Mixed" } && IsDir(tex / tid / "Phi Mixed") &&
                  ListNames(tex / tid / "Phi Mixed").empty(),
              Describe(r));
        const auto recs = ModInstall_Records(mods);
        const InstalledMod* m = FindRecord(recs, 121);
        Check("B1b-38 the empty pack folder is in the record", m && m->textures == std::vector<std::string>{ tid + "/Phi Mixed" },
              m ? "textures " + Join(m->textures) : "no record 121");
    }
    // 23. records
    {
        const auto recs = ModInstall_Records(mods);
        const std::set<uint64_t> want = { 101, 102, 103, 104, 105, 106, 107, 108, 109, 111, 112, 117, 118, 119, 120, 121 };
        std::set<uint64_t> got;
        for (const InstalledMod& m : recs) got.insert(m.modId);
        Check("C-INS-23 one record per successful install, none for refused ones", got == want && recs.size() == want.size(),
              "ids " + RecordIds(recs));
        const InstalledMod* up = FindRecord(recs, 101);
        Check("C-INS-23 the updated mod once, new file id and time, one mods entry",
              CountRecords(recs, 101) == 1 && up && up->fileId == 1011 && up->fileAdded == 1800000000 &&
                  up->mods == std::vector<std::string>{ "Storybook Mod" } && up->textures.empty(),
              up ? std::format("count={} file={} added={} mods={}", CountRecords(recs, 101), up->fileId, up->fileAdded, Join(up->mods))
                 : "no record 101");
        const InstalledMod* pack = FindRecord(recs, 104);
        Check("C-INS-23 the pack: one textures entry, no mods",
              pack && pack->mods.empty() && pack->textures == std::vector<std::string>{ tid + "/Delta Textures" },
              pack ? "mods " + Join(pack->mods) + " textures " + Join(pack->textures) : "no record 104");
        const InstalledMod* two = FindRecord(recs, 102);
        Check("B1b-38 record fields from the source",
              two && two->name == "Mod: Two?" && two->fileId == 1020 && two->version == "v102.0" && two->fileName == "file_102.zip" &&
                  two->fileAdded == 1700000102 && two->date.size() == 10 && two->date[4] == '-' && two->date[7] == '-',
              two ? "name " + Vs(two->name, "Mod: Two?") + " file " + std::to_string(two->fileId) + " version " + Vs(two->version, "v102.0") + " file name " +
                        Vs(two->fileName, "file_102.zip") + " added " + std::to_string(two->fileAdded) + " date " + TextFacts(two->date, { "-" }) : "no record 102");
        Check("B1b-52 gamebanana.json written, no .tmp left",
              Exists(mods / "gamebanana.json") && !Exists(mods / "gamebanana.json.tmp"), "mods: " + Join(ListNames(mods)));
    }
    // 24. the game's view
    {
        const fs::path cache = g.root / "cache";
        fs::create_directories(cache, ec);
        Mods_SetCacheDir(cache);
        const std::vector<ModInfo> list = Mods_Scan({ mods }, {}, kGameId);
        const ModInfo* gamma = FindMod(list, "Gamma Pack");
        Check("C-INS-24 scan has check 3's mod with its mod.ini title and files/ root",
              gamma && gamma->title == "Gamma Title" && SamePath(gamma->root, mods / "Gamma Pack" / "files"),
              gamma ? "title " + Vs(gamma->title, "Gamma Title") + " root " + U8(gamma->root) : "not found in " + Folders(list));
        bool dot = false;
        for (const ModInfo& m : list) dot = dot || (!m.folder.empty() && m.folder[0] == '.');
        Check("C-INS-24 no folder starting with '.'", !dot, Folders(list));
        const auto overlay = Mods_BuildOverlay(list, kInsDisc);
        const auto it = overlay.find("common.bin");
        Check("C-INS-24 check 1's disc file maps to the updated content",
              it != overlay.end() && ReadOr(it->second.host) == "UPDATED-COMMON" && it->second.size == 14,
              it == overlay.end() ? "common.bin not in the overlay" : "host " + U8(it->second.host) + " holds " + Vs(ReadOr(it->second.host), "UPDATED-COMMON"));
        Check("C-INS-24 checks 2's and 3's disc files included",
              overlay.count("item.bin") && overlay.count("obj/chara.bin") && overlay.count("obj/stage/map01.bin"),
              std::format("item.bin {} obj/chara.bin {} obj/stage/map01.bin {}", overlay.count("item.bin"), overlay.count("obj/chara.bin"),
                          overlay.count("obj/stage/map01.bin")));
        if (it != overlay.end() && it->second.mod < list.size())
            Check("B1c-34 override's mod index is the winner's position", list[it->second.mod].folder == "Storybook Mod",
                  "mod index " + std::to_string(it->second.mod) + " is " + list[it->second.mod].folder);
    }
    // 25. removal
    {
        const size_t before = ModInstall_Records(mods).size();
        std::string msg;
        const bool r1 = ModInstall_Remove(t, 104, msg);
        Check("C-INS-25 Remove of the pack's id succeeds, its folder is gone", r1 && !Exists(tex / tid / "Delta Textures"),
              "result " + std::to_string(r1) + " message " + TextFacts(msg, { "Delta Textures" }));
        Check("B1b-55 R2 message names the record's name", Contains(msg, "Delta Textures"), "message " + TextFacts(msg, { "Delta Textures" }));
        std::string msg2;
        const bool r2 = ModInstall_RemoveFolder(t, "Storybook Mod", msg2);
        Check("C-INS-25 RemoveFolder of check 1's folder succeeds, it is gone", r2 && !Exists(mods / "Storybook Mod"),
              "result " + std::to_string(r2) + " message " + TextFacts(msg2, { "Storybook Mod" }));
        std::string m3, m4;
        const bool r3 = ModInstall_RemoveFolder(t, "", m3), r4 = ModInstall_RemoveFolder(t, "..", m4);
        Check("C-INS-25 RemoveFolder \"\" and \"..\" fail, mods folder still there", !r3 && !r4 && IsDir(mods) && IsDir(tex),
              "\"\" -> " + std::to_string(r3) + ", \"..\" -> " + std::to_string(r4));
        Check("B1b-56 R4 message has the folder text", Contains(m4, ".."), "message " + TextFacts(m4, { ".." }));
        const auto recs = ModInstall_Records(mods);
        Check("C-INS-25 two fewer records, those ids gone",
              recs.size() + 2 == before && !FindRecord(recs, 101) && !FindRecord(recs, 104), "ids " + RecordIds(recs));
        Check("C-INS-25 hand-made folder untouched", ReadOr(mods / "Upsilon Folder" / "hand.txt") == "HAND", "tree: " + Join(ListTree(mods / "Upsilon Folder")));
        Check("C-INS-25 no .staging folder left", !Exists(mods / ".staging"), "mods: " + Join(ListNames(mods)));
        std::string m5;
        const bool r5 = ModInstall_Remove(t, 999999, m5);
        Check("B1b-55 Remove of an unknown id is false", !r5, "message " + TextFacts(m5));
        // B1b-56: a hand-made folder, not in any record
        WriteBytes(mods / "Loose Folder" / "x.txt", "x");
        std::string m6;
        const bool r6 = ModInstall_RemoveFolder(t, "Loose Folder", m6);
        Check("B1b-56 RemoveFolder of an unrecorded folder", r6 && !Exists(mods / "Loose Folder") && Contains(m6, "Loose Folder"),
              "result " + std::to_string(r6) + " message " + TextFacts(m6, { "Loose Folder" }));
        // B1b-56: a folder of a record with two mods entries goes alone, the record keeps the other
        std::string m7;
        const bool r7 = ModInstall_RemoveFolder(t, "Variant Red", m7);
        const auto recs2 = ModInstall_Records(mods);
        const InstalledMod* v = FindRecord(recs2, 118);
        Check("B1b-56 one folder of a two-folder record", r7 && !Exists(mods / "Variant Red") && Exists(mods / "Variant Blue") && v &&
                                                              v->mods == std::vector<std::string>{ "Variant Blue" },
              "result " + std::to_string(r7) + (v ? " record mods " + Join(v->mods) : " record 118 gone"));
    }
}

// ======================================================================================
// C-HOST: hostile input (B1b)
// ======================================================================================

static void TestHostile()
{
    TempGroup g("hostile");
    const fs::path mods = g.root / "mods", tex = g.root / "textures", arc = g.root / "archives";
    const std::vector<std::string> disc = { "test.txt", "testdir/test.txt", "test.bin", "common.bin" };
    const InstallTargets t = MakeTargets(mods, tex, disc);
    const fs::path sentinel = g.root / "outside" / "sentinel.txt", texSentinel = tex / "sentinel.txt";
    WriteBytes(sentinel, "SENTINEL-OUTSIDE");
    WriteBytes(texSentinel, "SENTINEL-TEXTURES");
    const auto sentinelsIntact = [&] {
        return ReadOr(sentinel) == "SENTINEL-OUTSIDE" && ReadOr(texSentinel) == "SENTINEL-TEXTURES";
    };
    const std::string tid = kGameId;
    std::error_code ec;

    // 1. untrusted source text
    InstallSource evil = MakeSource(201, "x");
    evil.name = "Evil\nName [1]\r\nmod = ..\\..\\escape \"quoted\" {\"id\": 5, \"mods\": [\"..\"]}";
    evil.version = "1.0\n[Mod]\nname = injected";
    evil.fileName = "..\\..\\evil\n\"file\".zip";
    evil.author = "Bad \"Author\"\nmod = ..\\..\\x\r\n[1]";
    {
        const InstallResult r = Install("C-HOST-1", arc / "host1.zip", AFmt::Zip, { { "Host Folder/common.bin", "HOST" } }, evil, t);
        Check("C-HOST-1 ok, one folder named as the archive's folder", r.ok && r.modFolders == std::vector<std::string>{ "Host Folder" },
              Describe(r));
        const auto recs = ModInstall_Records(mods);
        const InstalledMod* m = FindRecord(recs, 201);
        Check("C-HOST-1 record name/version/file name exactly as given",
              m && m->name == evil.name && m->version == evil.version && m->fileName == evil.fileName,
              m ? "name " + Vs(m->name, evil.name) + " version " + Vs(m->version, evil.version) + " file " + Vs(m->fileName, evil.fileName) : "no record 201");
        Check("C-HOST-1 record mods = the folder, no textures",
              m && m->mods == std::vector<std::string>{ "Host Folder" } && m->textures.empty(),
              m ? "mods " + Join(m->mods) + " textures " + Join(m->textures) : "no record");
        Check("C-HOST-1 gamebanana.json exists, gamebanana.ini does not",
              Exists(mods / "gamebanana.json") && !Exists(mods / "gamebanana.ini"), "mods: " + Join(ListNames(mods)));
        const std::string ini = ReadOr(mods / "Host Folder" / "mod.ini");
        std::vector<std::string> lines;
        size_t at = 0;
        while (at < ini.size())
        {
            size_t nl = ini.find('\n', at);
            if (nl == std::string::npos) nl = ini.size();
            lines.push_back(ini.substr(at, nl - at));
            at = nl + 1;
        }
        bool clean = lines.size() == 4 && lines[0] == "[Mod]";
        for (const std::string& l : lines) clean = clean && l.find('\r') == std::string::npos;
        Check("C-HOST-1 generated mod.ini has exactly four lines", clean, "mod.ini " + TextFacts(ini, { "\r" }) + " lines=" + std::to_string(lines.size()) + " first is [Mod]: " + (!lines.empty() && lines[0] == "[Mod]" ? "yes" : "no"));
        Check("C-HOST-1 mod.ini keys name, author, version",
              lines.size() == 4 && IniPairs(ini).size() == 3 && IniPairs(ini)[0].first == "name" && IniPairs(ini)[1].first == "author" &&
                  IniPairs(ini)[2].first == "version",
              "lines=" + std::to_string(lines.size()) + " pairs=" + std::to_string(IniPairs(ini).size()) + " " + TextFacts(ini, { "name", "author", "version" }));
        Check("C-HOST-1 nothing outside mods", sentinelsIntact() && ListNames(g.root) == std::vector<std::string>{ "archives", "mods", "outside", "textures" },
              "root: " + Join(ListNames(g.root)));
    }
    const fs::path recordsPath = mods / "gamebanana.json";
    const std::string goodRecords = ReadOr(recordsPath);
    // 2. hand-edited records
    {
        nlohmann::json doc = nlohmann::json::parse(goodRecords, nullptr, false);
        if (!Check("C-HOST-2 records file is JSON with records", doc.is_object() && doc.contains("records") && doc["records"].is_array(),
                   "records file " + TextFacts(goodRecords, { "records" })))
            return;
        nlohmann::json a = { { "id", 202 }, { "file", 2020 }, { "name", "Hostile A" }, { "version", "1" }, { "file_name", "a.zip" },
                             { "file_added", 5 }, { "date", "2026-01-01" } };
        a["mods"] = nlohmann::json::array({ "../escape", "/abs/path", "x/..", "a/b", "CON", ".", "..", "C:\\evil", "C:", 5, nullptr,
                                            nlohmann::json::array({ "nested" }) });
        a["textures"] = nlohmann::json::array({ "../../tex", tid + "\\pack", tid, tid + "/Valid Pack", "C:/tex/pack" });
        doc["records"].push_back(a);
        doc["records"].push_back({ { "id", "203" }, { "name", "String id" }, { "mods", nlohmann::json::array({ "Host Folder" }) } });
        doc["records"].push_back({ { "id", 204 }, { "name", "String mods" }, { "mods", "Host Folder" } });
        doc["records"].push_back({ { "id", 205 }, { "name", "All invalid" }, { "mods", nlohmann::json::array({ "..", "a\\b" }) },
                                   { "textures", nlohmann::json::array({ "x" }) } });
        doc["records"].push_back(42);
        WriteBytes(recordsPath, doc.dump(2));
        const size_t mark = LogMark();
        const auto recs = ModInstall_Records(mods);
        std::vector<uint64_t> ids;
        for (const InstalledMod& m : recs) ids.push_back(m.modId);
        Check("C-HOST-2 four records (original, first, string-mods, all-invalid)", ids == std::vector<uint64_t>{ 201, 202, 204, 205 },
              "ids " + RecordIds(recs));
        const InstalledMod* m = FindRecord(recs, 202);
        Check("C-HOST-2 first: no mods, exactly the valid texture entry",
              m && m->mods.empty() && m->textures == std::vector<std::string>{ tid + "/Valid Pack" },
              m ? "mods " + Join(m->mods) + " textures " + Join(m->textures) : "no record 202");
        const InstalledMod* m4 = FindRecord(recs, 204);
        const InstalledMod* m5 = FindRecord(recs, 205);
        Check("C-HOST-2 the others: no mods, no textures",
              m4 && m5 && m4->mods.empty() && m4->textures.empty() && m5->mods.empty() && m5->textures.empty(),
              (m4 ? "204 mods " + Join(m4->mods) : std::string("no 204")) + (m5 ? " 205 mods " + Join(m5->mods) + " textures " + Join(m5->textures) : " no 205"));
        Check("B1b-53 L11 warnings name the records file", LogHas(mark, 2, { "gamebanana.json" }), LogFacts(mark, { "gamebanana.json" }));
    }
    // 3. an update for the first hostile record
    {
        const InstallResult r = Install("C-HOST-3", arc / "host3.zip", AFmt::Zip,
                                        { { "Host Update/test.bin", "UPDATE" }, { "Tex Side/" + tid + "/tex1_2x2_ffff6666_0.png", "TEXF" } },
                                        MakeSource(202, "Hostile A"), t);
        Check("C-HOST-3 ok, mod folder named as the archive's", r.ok && r.modFolders == std::vector<std::string>{ "Host Update" }, Describe(r));
        Check("C-HOST-3 texture folder is the record's valid entry", r.textureFolders == std::vector<std::string>{ tid + "/Valid Pack" } &&
                                                                         Exists(tex / tid / "Valid Pack" / "tex1_2x2_ffff6666_0.png"),
              Describe(r) + " tree: " + Join(ListTree(tex)));
        Check("C-HOST-3 sentinels intact", sentinelsIntact(), "outside " + TextFacts(ReadOr(sentinel)) + " textures " + TextFacts(ReadOr(texSentinel)));
    }
    // 4. removing the other hostile records, then the updated one
    {
        std::string msg;
        ModInstall_Remove(t, 204, msg);
        ModInstall_Remove(t, 205, msg);
        const bool r = ModInstall_Remove(t, 202, msg);
        Check("C-HOST-4 last removal succeeds, its folders gone",
              r && !Exists(mods / "Host Update") && !Exists(tex / tid / "Valid Pack"), "result " + std::to_string(r) + " message " + TextFacts(msg));
        Check("C-HOST-4 sentinels intact, check 1's mod still there", sentinelsIntact() && Exists(mods / "Host Folder" / "common.bin"),
              "mods: " + Join(ListNames(mods)));
        const auto recs = ModInstall_Records(mods);
        Check("C-HOST-4 one record left", recs.size() == 1 && recs[0].modId == 201, "ids " + RecordIds(recs));
    }
    // 5. broken records files
    {
        const std::string good = ReadOr(recordsPath);
        int n = 0;
        for (const std::string& bad : { std::string("{\"records\": [ {\"id\": 1"), std::string("[1, 2, 3]"),
                                        std::string("{\"records\": 5, \"comment\": \"x\"}"), std::string("") })
        {
            WriteBytes(recordsPath, bad);
            const size_t mark = LogMark();
            const auto recs = ModInstall_Records(mods);
            Check("C-HOST-5 broken records file #" + std::to_string(++n) + " gives no records", recs.empty(),
                  "file " + Q(bad) + " gave ids " + RecordIds(recs));
            Check("B1b-53 L10 warning for broken records file #" + std::to_string(n), LogHas(mark, 2, { "gamebanana.json" }), LogFacts(mark, { "gamebanana.json" }));
        }
        WriteBytes(recordsPath, good);
    }
    // 6. legacy gamebanana.ini in another mods folder
    {
        const fs::path mods2 = g.root / "mods2", tex2 = g.root / "textures2";
        const InstallTargets t2 = MakeTargets(mods2, tex2, disc);
        WriteBytes(mods2 / "Legacy Mod" / "a.bin", "A");
        WriteBytes(tex2 / tid / "Legacy Pack" / "tex1_1x1_0000_0.png", "T");
        WriteBytes(mods2 / "gamebanana.ini", "; records of installed mods\n"
                                             "\n"
                                             "[301]\n"
                                             "name = Legacy Name\n"
                                             "file = 3010\n"
                                             "version = 2.5\n"
                                             "mod = Legacy Mod\n"
                                             "mod = ../../outside\n"
                                             "texture = " + tid + "/Legacy Pack\n"
                                             "texture = ../outside/x\n");
        const size_t mark = LogMark();
        const auto recs = ModInstall_Records(mods2);
        const InstalledMod* m = recs.size() == 1 ? &recs[0] : nullptr;
        Check("C-HOST-6 legacy ini gives one record with its fields",
              m && m->modId == 301 && m->fileId == 3010 && m->name == "Legacy Name" && m->version == "2.5" &&
                  m->mods == std::vector<std::string>{ "Legacy Mod" } && m->textures == std::vector<std::string>{ tid + "/Legacy Pack" },
              m ? std::format("id {} file {} name {} version {} mods {} textures {}", m->modId, m->fileId, Vs(m->name, "Legacy Name"), Vs(m->version, "2.5"),
                              Join(m->mods), Join(m->textures))
                : "ids " + RecordIds(recs));
        Check("B1b-54 L12 warning names the dropped value", LogHas(mark, 2, { "../../outside" }), LogFacts(mark, { "../../outside" }));
        Check("C-HOST-6 afterwards: json exists, ini gone, .bak exists",
              Exists(mods2 / "gamebanana.json") && !Exists(mods2 / "gamebanana.ini") && Exists(mods2 / "gamebanana.ini.bak"),
              "mods2: " + Join(ListNames(mods2)));
        Check("C-HOST-6 reading again: one record", ModInstall_Records(mods2).size() == 1, "ids " + RecordIds(ModInstall_Records(mods2)));
        std::string msg;
        const bool r = ModInstall_Remove(t2, 301, msg);
        Check("C-HOST-6 removing it succeeds, both folders gone, sentinel intact",
              r && !Exists(mods2 / "Legacy Mod") && !Exists(tex2 / tid / "Legacy Pack") && sentinelsIntact(),
              "result " + std::to_string(r) + " message " + TextFacts(msg) + " mods2: " + Join(ListNames(mods2)));
        Check("C-HOST-6 no records remain", ModInstall_Records(mods2).empty(), "ids " + RecordIds(ModInstall_Records(mods2)));
    }
    // 7. device names
    {
        const std::string sup1 = "\xC2\xB9";
        const InstallResult r = Install("C-HOST-7", arc / "reserved_names.zip", AFmt::Zip,
                                        { { "nul/common.bin", "N" }, { "nul/con.txt", "c" }, { "nul/Aux.Tar.gz", "a" },
                                          { "nul/lpt" + sup1 + ".txt", "l" }, { "nul/com1 .txt", "m" }, { "nul/console.txt", "k" } },
                                        MakeSource(206, "Device Names"), t);
        const fs::path d = mods / "nul_";
        Check("C-HOST-7 ok, folder nul_", r.ok && r.modFolders == std::vector<std::string>{ "nul_" }, Describe(r));
        const std::vector<std::string> tree = ListTree(d);
        Check("C-HOST-7 renamed device names present",
              Has(tree, "common.bin") && Has(tree, "con_.txt") && Has(tree, "Aux_.Tar.gz") && Has(tree, "lpt" + sup1 + "_.txt") &&
                  Has(tree, "console.txt"),
              "tree: " + Join(tree));
        const InstallResult r2 = Install("C-HOST-7b", arc / "com1.zip", AFmt::Zip, { { "common.bin", "COM" } }, MakeSource(207, "COM1"), t);
        Check("C-HOST-7 label COM1 gives folder COM1_", r2.ok && r2.modFolders == std::vector<std::string>{ "COM1_" } &&
                                                            ReadOr(mods / "COM1_" / "common.bin") == "COM",
              Describe(r2));
    }
    // 8. tar (pax)
    {
        const std::vector<std::string> before = ListNames(mods);
        const InstallResult r = Install("C-HOST-8", arc / "tarred.tar", AFmt::PaxTar, { { "Tar Mod/common.bin", "TAR" } },
                                        MakeSource(208, "Tar Label"), t);
        Check("C-HOST-8 tar refused, message names the label, nothing installed",
              !r.ok && Contains(r.message, "Tar Label") && ListNames(mods) == before, Describe(r, { "Tar Label" }) + " mods: " + Join(ListNames(mods)));
    }
    // 9. mtree pointing at a file elsewhere
    {
        const std::vector<std::string> before = ListNames(mods);
        const std::string mt = "#mtree\n./common.bin type=file mode=0644 contents=" + U8(sentinel) + "\n";
        WriteBytes(arc / "evil.mtree", mt);
        const InstallResult r = ModInstall_Archive(arc / "evil.mtree", MakeSource(209, "Mtree Label"), t);
        Check("C-HOST-9 mtree refused, no folder made", !r.ok && ListNames(mods) == before && sentinelsIntact(),
              Describe(r) + " mods: " + Join(ListNames(mods)));
    }
    // 10. RAR 4 and RAR 5 from data/
    {
        const fs::path data = P(RECOMP_MODS_TEST_DATA);
        InstallSource s4;
        s4.name = "Archive Gen4";
        const InstallResult r = ModInstall_Archive(data / "rar4.rar", s4, t);
        const fs::path d = mods / "Archive Gen4";
        const std::string twenty = "test text document\r\n";
        Check("C-HOST-10 rar4 ok, one folder", r.ok && r.modFolders == std::vector<std::string>{ "Archive Gen4" }, Describe(r));
        Check("C-HOST-10 rar4 both text files hold their 20 bytes",
              ReadOr(d / "test.txt") == twenty && ReadOr(d / "testdir" / "test.txt") == twenty, "tree: " + Join(ListTree(d)));
        std::error_code e2;
        Check("C-HOST-10 rar4 no testlink", !fs::exists(fs::symlink_status(d / "testlink", e2)), "tree: " + Join(ListTree(d)));
        InstallSource s5;
        s5.name = "Archive Gen5";
        const InstallResult r5 = ModInstall_Archive(data / "rar5.rar", s5, t);
        const auto bin = ReadBytes(mods / "Archive Gen5" / "test.bin");
        Check("C-HOST-10 rar5 ok, test.bin is 1200 bytes", r5.ok && bin && bin->size() == 1200,
              Describe(r5) + " size " + (bin ? std::to_string(bin->size()) : std::string("missing")));
    }
    // 11. 100001 entries
    {
        std::vector<AEntry> many;
        many.reserve(100001);
        for (int i = 0; i < 100001; i++) many.push_back({ "../" + std::to_string(i), "" });
        const InstallResult r = Install("C-HOST-11", arc / "entry_flood.zip", AFmt::ZipStore, many, MakeSource(210, "Many Entries"), t);
        Check("C-HOST-11 100001 entries refused, message has 100000", !r.ok && Contains(r.message, "100000"), Describe(r, { "100000" }));
    }
    // 12. Http_Download refuses non-https before any network use
    {
        std::string err;
        const fs::path out = g.root / "dl" / "probe.zip";
        const bool ok = Http_Download("http://example.invalid/probe.zip", out, err);
        Check("C-HOST-12 http:// refused, error mentions https", !ok && Contains(Lower(err), "https"), "ok=" + std::to_string(ok) + " error " + TextFacts(Lower(err), { "https" }));
        std::string err2;
        const fs::path out2 = g.root / "dl" / "y.bin";
        const bool ok2 = Http_Download("file://" + U8(sentinel), out2, err2);
        fs::path part = out2;
        part += ".part";
        Check("C-HOST-12 file:// refused, no output file", !ok2 && !Exists(out2) && !Exists(part), "ok=" + std::to_string(ok2) + " error " + TextFacts(err2));
    }
    // 13. no staging left
    Check("C-HOST-13 no .staging folder left", !Exists(mods / ".staging") && !Exists(g.root / "mods2" / ".staging"),
          "mods: " + Join(ListNames(mods)));
    Check("B1b-41 sentinels intact at the end", sentinelsIntact(), "");
}

// ======================================================================================
// C-GB: GameBanana answers (B1d), offline, from data/gb_*.json (spec 7)
// ======================================================================================

static void TestGameBanana()
{
    const fs::path data = P(RECOMP_MODS_TEST_DATA);
    const auto list = ReadBytes(data / "gb_list.json"), details = ReadBytes(data / "gb_details.json");
    const auto incomplete = ReadBytes(data / "gb_list_incomplete.json"), nometa = ReadBytes(data / "gb_list_nometa.json");
    const auto busy = ReadBytes(data / "gb_busy.html");
    if (!Check("C-GB-0 recorded answers present", list && details && incomplete && nometa && busy, "missing data/gb_*.json or gb_busy.html"))
        return;
    const std::string img = "https://images.gamebanana.com/img/ss/mods/";

    // 1. the list answer
    std::vector<GbMod> out;
    bool complete = false;
    const bool ok = Gb_ParseList(*list, out, complete);
    Check("C-GB-1 list parses: true, complete, exactly one mod", ok && complete && out.size() == 1,
          std::format("ok={} complete={} mods={}", ok, complete, out.size()));
    if (out.size() != 1) return;
    GbMod m = out[0];
    Check("C-GB-1 id, author, category from the root category, views",
          m.id == 512345 && m.author == "Quillsmith" && m.category == "Skins" && m.views == 4321,
          std::format("id {} author {} category {} views {}", m.id, Vs(m.author, "Quillsmith"), Vs(m.category, "Skins"), m.views));
    Check("C-GB-1 thumb is <_sBaseUrl>/<_sFile220>", m.thumb == img + "220-90_lantern_a.jpg", Vs(m.thumb, img + "220-90_lantern_a.jpg"));
    Check("B1d-12 model, name, url, version, added", m.model == "Mod" && m.name == "Lantern Knight Recolor" &&
                                                         m.url == "https://gamebanana.com/mods/512345" && m.version == "1.2" && m.added == 1765000000,
          std::format("model {} name {} url {} version {} added {}", Vs(m.model, "Mod"), Vs(m.name, "Lantern Knight Recolor"), Vs(m.url, "https://gamebanana.com/mods/512345"), Vs(m.version, "1.2"), m.added));
    Check("B1d-12 modified is the later of modified/updated", m.modified == 1765200000, std::to_string(m.modified));
    Check("B1d-12 likes from the list", m.likes == 17, std::to_string(m.likes));
    Check("B1d-12 images are the _sFile530 URLs in order",
          m.images == std::vector<std::string>{ img + "530-90_lantern_a.jpg", img + "530-90_lantern_b.jpg" },
          "images=" + std::to_string(m.images.size()) + (m.images.size() == 2 ? " first " + Vs(m.images[0], img + "530-90_lantern_a.jpg") + " second " + Vs(m.images[1], img + "530-90_lantern_b.jpg") : std::string()));
    Check("B1d-12 list answer: details false", !m.details && m.files.empty(), "details " + std::to_string(m.details));

    // B1d-20: incomplete page, appended, model Sound, number read from a string; no metadata
    {
        bool c2 = true;
        std::vector<GbMod> more = out;
        const bool ok2 = Gb_ParseList(*incomplete, more, c2);
        Check("B1d-20 incomplete listing: complete false, appended (not cleared), only the Sound kept",
              ok2 && !c2 && more.size() == 2 && more[1].id == 512346 && more[1].model == "Sound",
              std::format("ok={} complete={} mods={}", ok2, c2, more.size()));
        if (more.size() == 2) Check("B1d-10 number field from a string (leading digits)", more[1].views == 77, std::to_string(more[1].views));
        bool c3 = false;
        std::vector<GbMod> v3;
        const bool ok3 = Gb_ParseList(*nometa, v3, c3);
        Check("B1d-20 no metadata: complete true", ok3 && c3 && v3.size() == 1, std::format("ok={} complete={} mods={}", ok3, c3, v3.size()));
    }

    // 2. the details answer
    const bool okd = Gb_ParseDetails(*details, m);
    Check("C-GB-2 details parse: true, details set", okd && m.details, std::format("ok={} details={}", okd, m.details));
    Check("C-GB-2 likes, downloads, summary as given",
          m.likes == 23 && m.downloads == 456 && m.summary == "Brighter lantern colours for the knight.",
          std::format("likes {} downloads {} summary {}", m.likes, m.downloads, Vs(m.summary, "Brighter lantern colours for the knight.")));
    Check("B1d-21 model kept when the answer has none", m.model == "Mod", Vs(m.model, "Mod"));
    Check("B1d-12 category kept once set (only filled while empty)", m.category == "Skins", Vs(m.category, "Skins"));
    Check("B1d-12 modified from the details answer", m.modified == 1765300000 && m.views == 5000 && m.version == "1.3",
          std::format("modified {} views {} version {}", m.modified, m.views, Vs(m.version, "1.3")));
    std::vector<uint64_t> ids;
    for (const GbFile& f : m.files) ids.push_back(f.id);
    Check("C-GB-2 three files ordered current, flagged, archived", ids == std::vector<uint64_t>{ 900003, 900002, 900001 },
          [&] { std::string s; for (uint64_t i : ids) s += std::to_string(i) + " "; return "ids " + s; }());
    if (m.files.size() == 3)
    {
        const GbFile& cur = m.files[0];
        Check("C-GB-2 current file's id, version, size, clean",
              cur.id == 900003 && cur.version == "2.0" && cur.size == 2048000 && cur.clean && !cur.archived,
              std::format("id {} version {} size {} clean {} archived {}", cur.id, Vs(cur.version, "2.0"), cur.size, cur.clean, cur.archived));
        Check("B1d-21 current file's name, url, md5, added, description",
              cur.name == "lantern_v2.zip" && cur.url == "https://gamebanana.com/dl/900003" &&
                  cur.md5 == "0123456789abcdef0123456789abcdef" && cur.added == 1765150000 && cur.description == "current release",
              std::format("name {} url {} md5 {} added {}", Vs(cur.name, "lantern_v2.zip"), Vs(cur.url, "https://gamebanana.com/dl/900003"), Vs(cur.md5, "0123456789abcdef0123456789abcdef"), cur.added));
        Check("C-GB-2 flagged file not clean", !m.files[1].clean, "clean=true");
        Check("C-GB-2 last file archived", m.files[2].archived, "archived=false");
    }
    const std::string wantText = "Brighter lantern colours & new glow.\n\n- Red\n- Blue\nSnow \xE2\x98\x83 and A.";
    Check("C-GB-2 text is the plain text of the HTML", m.text == wantText, "text " + Vs(m.text, wantText));

    // 3. a non-answer
    {
        std::vector<GbMod> v;
        v.push_back(GbMod{});
        bool c = true;
        Check("C-GB-3 HTML page: Gb_ParseList false, out and complete untouched", !Gb_ParseList(*busy, v, c) && v.size() == 1 && c,
              std::format("mods {} complete {}", v.size(), c));
        GbMod d = m;
        Check("B1d-21 HTML page: Gb_ParseDetails false, mod unchanged", !Gb_ParseDetails(*busy, d) && d.text == m.text && d.files.size() == m.files.size(),
              "mod changed");
        Check("B1d-21 _idRow 0: Gb_ParseDetails false", !Gb_ParseDetails("{\"_idRow\": 0, \"_sName\": \"x\"}", d) && d.name == m.name, std::string("name unchanged: ") + (d.name == m.name ? "yes" : "no"));
    }

    // B1d-22 examples and edge rules
    const std::vector<std::pair<std::string, std::string>> html = {
        { "<p>Fast &lt;b&gt; mode</p><br><br><br>x&#x2603;", "Fast <b> mode\n\nx\xE2\x98\x83" },
        { "a</p>\n<br>\nb", "a\n\nb" },
        { "A & B", "A & B" },
        { "<ol><li>a</li><li>b</li></ol>", "- a\n- b" },
        { "x<br/>y<br />z", "x\ny\nz" },
        { "a&nbsp;&nbsp; b", "a b" },
        { "&#65x;&quot;&apos;&amp;", "A\"'&" },
        { "&unknown; &#0; &", "&unknown; &#0; &" },
        { "keep <unterminated tag", "keep" },
        { "  \n<br>lead and trail  <br>\n ", "lead and trail" },
        { "one<hr>two<h1>t</h1>three", "one\ntwot\nthree" },
    };
    for (const auto& [in, want] : html)
    {
        const std::string got = Gb_HtmlToText(in);
        Check("B1d-22 HtmlToText(" + Q(in) + ")", got == want, "got " + Vs(got, want));
    }
    // a long text of nothing but '&' is read in one go, not searched to its end again at each of them
    const std::string many(3000000, '&');
    const auto began = std::chrono::steady_clock::now();
    const bool same = Gb_HtmlToText(many) == many;
    const double took = std::chrono::duration<double>(std::chrono::steady_clock::now() - began).count();
    Check("B1d-22 HtmlToText of 3 MB of '&'", same && took < 10, std::format("same={} seconds={:.1f}", same, took));
}

// ======================================================================================
// Command-line mode (spec 6.2): one real install, no checks
// ======================================================================================

static int RunInstallMode(int argc, char** argv)
{
    static const std::set<std::string> known = { "--install", "--data", "--mods", "--textures", "--game", "--image", "--memory" };
    std::map<std::string, std::string> opt;
    for (int i = 1; i < argc; i++)
    {
        const std::string a = argv[i];
        if (!known.count(a)) continue;   // unrecognised: skipped on its own
        if (i + 1 >= argc) break;        // an option in the last position is ignored
        opt[a] = argv[++i];
    }
    for (const char* need : { "--install", "--data", "--mods", "--textures" })
        if (!opt.count(need))
        {
            std::printf("missing %s (see --help)\n", need);
            return 2;
        }
    const fs::path data = P(opt["--data"]), mods = P(opt["--mods"]), textures = P(opt["--textures"]);
    InstallTargets t;
    t.modsDir = mods;
    t.texturesDir = textures;
    t.gameId = opt.count("--game") ? opt["--game"] : kGameId;
    t.discFiles = ModInstall_DiscFiles(data);
    t.recycle = false;
    if (t.discFiles.empty())
    {
        std::printf("no disc files: %s/sys/fst.bin is missing or empty\n", U8(data).c_str());
        return 2;
    }
    std::printf("disc files: %zu\n", t.discFiles.size());
    if (opt.count("--image")) t.discImage = P(opt["--image"]);
    t.status = [](const std::string& text) { std::printf("progress: %s\n", text.c_str()); std::fflush(stdout); };
    ImagePatchMemory memory = ImagePatchMemory::Auto;
    if (opt.count("--memory") && opt["--memory"] == "disk") memory = ImagePatchMemory::Disk;
    if (opt.count("--memory") && opt["--memory"] == "ram") memory = ImagePatchMemory::Ram;
    const fs::path image = t.discImage;
    t.imagePatch = [image, data, mods, memory](const std::vector<ImagePatchJob>& jobs, std::atomic<bool>* cancel,
                                               const ImagePatchStatus& status) {
        return ImagePatch_Convert(image, data, mods / ".image_patch", jobs, cancel, status, memory);
    };

    const std::string what = opt["--install"];
    InstallSource src;
    fs::path archive;
    bool downloaded = false;
    if (what.rfind("gamebanana:", 0) == 0)
    {
        GbMod mod;
        mod.id = std::strtoull(what.c_str() + 11, nullptr, 10);
        std::string err;
        if (!Gb_FetchDetails(mod, err))
        {
            std::printf("GameBanana: %s\n", err.c_str());
            return 2;
        }
        if (mod.files.empty())
        {
            std::printf("GameBanana: mod %llu has no files\n", (unsigned long long)mod.id);
            return 2;
        }
        const GbFile& f = mod.files[0];
        std::printf("GameBanana mod name=%s author=%s first_file=%s size=%llu md5=%s\n", mod.name.c_str(), mod.author.c_str(), f.name.c_str(),
                    (unsigned long long)f.size, f.md5.c_str());
        fs::path name = P(f.name).filename();
        if (name.empty() || name == "." || name == "..") name = "download.bin";
        archive = mods / name;
        std::error_code ec;
        fs::create_directories(mods, ec);
        if (!Http_Download(f.url, archive, err))
        {
            std::printf("download failed: %s\n", err.c_str());
            return 2;
        }
        std::printf("downloaded %llu bytes\n", (unsigned long long)fs::file_size(archive, ec));
        downloaded = true;
        src.modId = mod.id;
        src.fileId = f.id;
        src.name = mod.name;
        src.author = mod.author;
        src.version = f.version;
        src.fileName = f.name;
        src.fileAdded = f.added;
    }
    else
    {
        archive = P(what);
        src.name = U8(archive.stem());
    }
    const InstallResult r = ModInstall_Archive(archive, src, t);
    if (downloaded)
    {
        std::error_code ec;
        fs::remove(archive, ec);
    }
    std::printf("%s: %s\n", r.ok ? "OK" : "not installed", r.message.c_str());
    for (const std::string& n : r.notes) std::printf("note: %s\n", n.c_str());
    for (const std::string& f : r.modFolders) std::printf("mods/%s\n", f.c_str());
    for (const std::string& f : r.textureFolders) std::printf("textures/%s\n", f.c_str());
    return r.ok ? 0 : 1;
}

// Runs this program with the arguments; output (stdout and stderr) into `out`; the exit code
static int RunSelf(const std::vector<std::string>& args, const fs::path& outFile, std::string& out)
{
    std::string cmd = "\"" + U8(g_selfExe) + "\"";
    for (const std::string& a : args) cmd += " \"" + a + "\"";
    cmd += " > \"" + U8(outFile) + "\" 2>&1";
#ifdef _WIN32
    cmd = "\"" + cmd + "\"";   // (cmd /c drops the outer pair)
    std::fflush(stdout);
    const int code = std::system(cmd.c_str());
#else
    std::fflush(stdout);
    const int status = std::system(cmd.c_str());
    const int code = (status != -1 && WIFEXITED(status)) ? WEXITSTATUS(status) : -1;
#endif
    out = ReadOr(outFile, "");
    return code;
}

// ======================================================================================
// B1b-61 (ModInstall_DiscFiles) and C-CLI: the command-line mode, run as a child process
// ======================================================================================

static std::vector<DiscFileSpec> CliDiscFiles()
{
    std::vector<DiscFileSpec> v;
    for (int i = 0; i < 13; i++)
    {
        const std::string name = std::format("cli_{:02}.bin", i);
        v.push_back({ i < 5 ? name : (i < 10 ? "dir/" + name : "dir/sub/" + name), (uint64_t)0x10000 + (uint64_t)i * 0x100, 0x40 });
    }
    return v;
}

static void TestDiscFilesAndCli()
{
    TempGroup g("cli");
    const fs::path data = g.root / "data";
    const std::vector<DiscFileSpec> files = CliDiscFiles();
    const std::string fst = BuildFst(files, 2);
    WriteBytes(data / "sys" / "fst.bin", fst);
    std::vector<std::string> want;
    for (const DiscFileSpec& f : files) want.push_back(f.path);
    const std::vector<std::string> got = ModInstall_DiscFiles(data);
    Check("B1b-61 DiscFiles: every file in table order", got == want, "expected " + Join(want) + ", got " + Join(got));
    Check("B1b-61 DiscFiles: missing fst.bin gives nothing", ModInstall_DiscFiles(g.root / "nothing").empty(), "");
    WriteBytes(g.root / "short" / "sys" / "fst.bin", fst.substr(0, 11));
    Check("B1b-61 DiscFiles: fst.bin under 12 bytes gives nothing", ModInstall_DiscFiles(g.root / "short").empty(), "");
    WriteBytes(g.root / "cut" / "sys" / "fst.bin", fst.substr(0, 12 * 5));
    Check("B1b-61 DiscFiles: N x 12 beyond the file gives nothing", ModInstall_DiscFiles(g.root / "cut").empty(), "");

    if (g_selfExe.empty() || !Exists(g_selfExe))
    {
        Check("C-CLI-0 own program found", false, "cannot find this program's file: " + U8(g_selfExe));
        return;
    }
    const fs::path mods = g.root / "mods", tex = g.root / "textures", arc = g.root / "archives";
    std::error_code ec;
    fs::create_directories(mods, ec);
    fs::create_directories(tex, ec);
    std::string err, out;
    // 1. a local archive; an unrecognised argument first, an option in the last position
    SaveArchiveFile(arc / "cli_one.zip", AFmt::Zip, { { "Cli Mod/dir/cli_05.bin", "CLI" } }, err);
    int code = RunSelf({ "--bogus", "--install", U8(arc / "cli_one.zip"), "--data", U8(data), "--mods", U8(mods), "--textures", U8(tex),
                         "--game" },
                       g.root / "out1.txt", out);
    Check("C-CLI-1 local archive installs: exit 0", code == 0, "exit " + std::to_string(code) + ", output " + TextFacts(out, { "13", "mods/Cli Mod", "textures/RENP8P/clitex", "PASS ", "FAIL " }));
    Check("C-CLI-1 prints the disc file count", Contains(out, "13"), "output " + TextFacts(out, { "13", "mods/Cli Mod", "textures/RENP8P/clitex", "PASS ", "FAIL " }));
    Check("C-CLI-1 prints mods/<folder>, folder made", Contains(out, "mods/Cli Mod") && ReadOr(mods / "Cli Mod" / "dir" / "cli_05.bin") == "CLI",
          "output " + TextFacts(out, { "13", "mods/Cli Mod", "textures/RENP8P/clitex", "PASS ", "FAIL " }));
    Check("C-CLI-1 no tests run in this mode", !Contains(out, "PASS ") && !Contains(out, "FAIL "), "output " + TextFacts(out, { "13", "mods/Cli Mod", "textures/RENP8P/clitex", "PASS ", "FAIL " }));
    // 2. no disc files: exit 2
    code = RunSelf({ "--install", U8(arc / "cli_one.zip"), "--data", U8(g.root / "nothing"), "--mods", U8(mods), "--textures", U8(tex) },
                   g.root / "out2.txt", out);
    Check("C-CLI-2 empty disc set: exit 2", code == 2, "exit " + std::to_string(code) + ", output " + TextFacts(out, { "13", "mods/Cli Mod", "textures/RENP8P/clitex", "PASS ", "FAIL " }));
    // 3. nothing usable: exit 1
    SaveArchiveFile(arc / "cli_readme.zip", AFmt::Zip, { { "readme.txt", "nothing" } }, err);
    code = RunSelf({ "--install", U8(arc / "cli_readme.zip"), "--data", U8(data), "--mods", U8(mods), "--textures", U8(tex) },
                   g.root / "out3.txt", out);
    Check("C-CLI-3 nothing usable: exit 1", code == 1, "exit " + std::to_string(code) + ", output " + TextFacts(out, { "13", "mods/Cli Mod", "textures/RENP8P/clitex", "PASS ", "FAIL " }));
    // 4. --game, options in another order: a texture pack lands under the given ID, named after the stem
    SaveArchiveFile(arc / "clitex.zip", AFmt::Zip, { { "tex1_8x8_abcd1234_0.png", "TEXCLI" } }, err);
    code = RunSelf({ "--data", U8(data), "--game", "RENP8P", "--textures", U8(tex), "--install", U8(arc / "clitex.zip"), "--mods", U8(mods) },
                   g.root / "out4.txt", out);
    Check("C-CLI-4 --game: exit 0, textures/RENP8P/<stem> printed and made",
          code == 0 && Contains(out, "textures/RENP8P/clitex") && ReadOr(tex / "RENP8P" / "clitex" / "tex1_8x8_abcd1234_0.png") == "TEXCLI",
          "exit " + std::to_string(code) + ", output " + TextFacts(out, { "13", "mods/Cli Mod", "textures/RENP8P/clitex", "PASS ", "FAIL " }));
    // 5. local archives leave no records
    Check("C-CLI-5 local installs write no records", ModInstall_Records(mods).empty(), "ids " + RecordIds(ModInstall_Records(mods)));
}

// ======================================================================================
// Platform-only behaviours (ruling Q8)
// ======================================================================================

static void TestPlatform()
{
#ifdef _WIN32
    // config.ini on a Windows whose code page isn't UTF-8 (this test has no manifest): a path in the
    // system's encoding is right as it is and stays so. (recomparch_config_test has the manifest and checks
    // the other case. Windows can be set to UTF-8 as a whole: then this is that case too.)
    if (GetACP() != CP_UTF8)
    {
        Config c;
        Config_ParseText("[Paths]\ndata = C:\\Spiele\\Pok\xE9mon\n", c);
        Check("B1c-41 config path in the system's code page unchanged", c.dataDir == "C:\\Spiele\\Pok\xE9mon", Q(c.dataDir));
    }
    // B1c-40: extended-length path forms
    {
        const fs::path a = Mods_LongPath(L"C:\\Games\\x\\..\\mods\\a");
        Check("B1c-40 LongPath drive path", a.native() == L"\\\\?\\C:\\Games\\mods\\a", Vs(U8(a), U8(fs::path(L"\\\\?\\C:\\Games\\mods\\a"))));
        const fs::path u = Mods_LongPath(L"\\\\server\\share\\mods");
        Check("B1c-40 LongPath UNC path", u.native() == L"\\\\?\\UNC\\server\\share\\mods", Vs(U8(u), U8(fs::path(L"\\\\?\\UNC\\server\\share\\mods"))));
        const fs::path k = Mods_LongPath(L"\\\\?\\C:\\already\\there");
        Check("B1c-40 LongPath already prefixed: unchanged", k.native() == L"\\\\?\\C:\\already\\there", Vs(U8(k), U8(fs::path(L"\\\\?\\C:\\already\\there"))));
    }
    // B1b-42: Recycle Bin removal (puts one tiny test folder into the Recycle Bin)
    {
        TempGroup g("recycle");
        InstallTargets t = MakeTargets(g.root / "mods", g.root / "textures", { "common.bin" });
        t.recycle = true;
        WriteBytes(t.modsDir / "Recycle Me" / "x.txt", "x");
        std::string msg;
        const bool ok = ModInstall_RemoveFolder(t, "Recycle Me", msg);
        Check("B1b-42 Windows: recycle = true removes the folder", ok && !Exists(t.modsDir / "Recycle Me"), "message " + TextFacts(msg, { "Recycle Bin" }));
        Check("B1b-56 Windows: R5 mentions the Recycle Bin", Contains(msg, "Recycle Bin"), "message " + TextFacts(msg, { "Recycle Bin" }));
    }
#else
    const fs::path p = "/some/where/../mods";
    Check("B1c-40 LongPath unchanged off Windows", Mods_LongPath(p) == p, Vs(U8(Mods_LongPath(p)), U8(p)));
#endif
}

// ======================================================================================
// Follow-up cases (B1 follow-up batch 1): a separate file, compiled as part of this one
// ======================================================================================

#include "followups.inc"

// ======================================================================================
// main
// ======================================================================================

// Installed games without a recipe (install/local_games.h), looked up on two threads while a third one installs
// more, as the Android app does: no half-made entry is seen, and each game is there once
static void TestLocalGames()
{
    if (kGameCount < 2) { std::printf("  (this build has one game: such games aren't looked for)\n"); return; }
    TempGroup t("games");
    constexpr int kInstalls = 60;
    const auto idOf = [](int i) { return "Z" + std::to_string(10 + i) + "E01"; };
    LocalGames_SetHubDir(t.root);
    std::atomic<bool> done{ false };
    std::atomic<int> halfMade{ 0 }, looks{ 0 };
    const auto look = [&](bool alsoSets) {
        while (!done)
        {
            for (size_t i = 0, n = LocalGames_Count(); i < n; i++)
            {
                const GameInfo* g = LocalGames_Game(i);
                const GameRelease* r = LocalGames_Release(i);
                if (!g || !g->title || std::strncmp(g->title, "Made Up", 7) != 0 || !r || !r->gameId || std::strlen(r->gameId) != 6 || r->gameInfo != g) halfMade++;
            }
            Release_Find("ZZZE01");   // (goes through all of them, comparing IDs)
            if (alsoSets) LocalGames_SetHubDir(t.root);
            looks++;
        }
    };
    std::thread a(look, false), b(look, true);
    bool written = true;
    for (int i = 0; i < kInstalls; i++)
    {
        std::string boot(0x80, '\0');
        const std::string id = idOf(i), title = "Made Up " + std::to_string(i);
        std::copy(id.begin(), id.end(), boot.begin());
        std::copy(title.begin(), title.end(), boot.begin() + 0x20);
        StoreBigEndian32(boot, 0x1C, 0xC2339F3D);   // a GameCube disc's mark
        written &= WriteBytes(t.root / "games" / ("MadeUp" + std::to_string(i)) / "game" / id / "sys" / "boot.bin", boot);
        LocalGames_SetHubDir(t.root);
        LocalGames_Rescan();
    }
    done = true;
    a.join();
    b.join();
    int once = 0;
    for (int i = 0; i < kInstalls; i++)
    {
        int n = 0;
        for (size_t k = 0; k < LocalGames_Count(); k++) n += LocalGames_Release(k)->gameId == idOf(i);
        once += n == 1 && Release_Find(idOf(i)) != nullptr;
    }
    Check("LG-1 no half-made game is seen from another thread", written && halfMade == 0 && looks > 0,
          std::to_string(halfMade) + " in " + std::to_string(looks) + " looks");
    Check("LG-2 every installed game is found, once", once == kInstalls && LocalGames_Count() == (size_t)kInstalls,
          std::to_string(once) + " of " + std::to_string(kInstalls) + ", " + std::to_string(LocalGames_Count()) + " entries");
    LocalGames_SetHubDir({});
}

static void RunGroup(const char* name, void (*fn)())
{
    std::printf("== %s\n", name);
    std::fflush(stdout);
    try
    {
        fn();
    }
    catch (const std::exception& e)
    {
        Check(std::string(name) + " (group)", false, std::string("exception: ") + e.what());
    }
    catch (...)
    {
        Check(std::string(name) + " (group)", false, "unknown exception");
    }
}

static fs::path FindSelf(const char* argv0)
{
#ifdef _WIN32
    wchar_t buf[32768];
    const DWORD n = GetModuleFileNameW(nullptr, buf, 32768);
    if (n > 0 && n < 32768) return fs::path(std::wstring(buf, n));
#else
    if (const fs::path p = Platform_SelfPath(); !p.empty()) return p;
#endif
    std::error_code ec2;
    return fs::absolute(fs::path(argv0 ? argv0 : ""), ec2);
}

int main(int argc, char** argv)
{
#ifndef _WIN32
    // libarchive's writer needs a UTF-8 locale to store UTF-8 entry names
    setenv("LC_CTYPE", "C.UTF-8", 1);
    std::setlocale(LC_CTYPE, "C.UTF-8");
#endif
    g_selfExe = FindSelf(argc > 0 ? argv[0] : nullptr);
    for (int i = 1; i < argc; i++)
    {
        const std::string a = argv[i];
        if (a == "--help" || a == "-h")
        {
            std::printf("recomparch_mods_test: checks of the mods subsystem (installer, scan, disc overlay, GameBanana answers)\n"
                        "  (no arguments)   run every check: PASS/FAIL line per check, exit 0 when all passed, else 1\n"
                        "  --verbose        also echo the program's log lines\n"
                        "  --install <archive|gamebanana:<id>> --data <game folder> --mods <folder> --textures <folder>\n"
                        "      [--game <ID>] [--image <disc image>] [--memory ram|disk]\n"
                        "                   one real install, no checks: exit 0 installed, 1 not installed, 2 bad input\n");
            return 0;
        }
    }
    for (int i = 1; i < argc; i++)
        if (std::string(argv[i]) == "--install") return RunInstallMode(argc, argv);
    for (int i = 1; i < argc; i++)
        if (std::string(argv[i]) == "--verbose") g_echoLog = true;

    RunGroup("C-FN file names", TestFileNames);
    RunGroup("C-IP whole-image memory rule", TestImagePatchMemory);
    RunGroup("C-IMG preview images", TestImages);
    RunGroup("C-SCAN scanning", TestScan);
    RunGroup("C-OV disc overlay", TestOverlay);
    RunGroup("C-INS installing", TestInstall);
    RunGroup("C-HOST hostile input", TestHostile);
    RunGroup("C-GB GameBanana answers", TestGameBanana);
    RunGroup("B1b-61 / C-CLI command-line mode", TestDiscFilesAndCli);
    RunGroup("platform-only checks", TestPlatform);
    RunGroup("FU-INS installer safety rules", TestFollowupSafety);
    RunGroup("FU-INS installer sorting, naming, records", TestFollowupInstaller);
    RunGroup("FU-SCAN scan, roots, settings", TestFollowupScan);
    RunGroup("FU-SCAN overlay", TestFollowupOverlay);
    RunGroup("FU-SCAN overlay (Linux file names)", TestFollowupOverlayLinux);
    RunGroup("FU-GB GameBanana fields", TestFollowupGameBanana);
    RunGroup("LG installed games from several threads", TestLocalGames);
    Check("C-TMP every group's temporary folder is gone after the run", g_tempGroupsLeft.empty(),
          "left behind:" + g_tempGroupsLeft);

    std::printf("%d passed, %d failed\n", g_passed, g_failed);
    return g_failed == 0 ? 0 : 1;
}
