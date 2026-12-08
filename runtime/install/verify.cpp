// SPDX-License-Identifier: GPL-2.0-only
#include "verify.h"
#include "game.h"
#include "releases.h"
#include "../platform/sha1.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <format>
#include <map>
#include <span>
#include <vector>

namespace fs = std::filesystem;

namespace
{
std::string Hex(const uint8_t* d, size_t n)
{
    static const char* digits = "0123456789abcdef";
    std::string s;
    for (size_t i = 0; i < n; i++) { s += digits[d[i] >> 4]; s += digits[d[i] & 15]; }
    return s;
}

// SHA-1 of a file; false if it cannot be read (or the check was canceled)
bool HashFile(const fs::path& p, std::string& hex, VerifyProgress* progress)
{
    FILE* f = _wfopen(p.c_str(), L"rb");
    if (!f) return false;
    Sha1 h;
    if (!h.Ok()) { fclose(f); return false; }
    std::vector<uint8_t> buf(1 << 20);
    bool ok = true;
    for (;;)
    {
        size_t n = fread(buf.data(), 1, buf.size(), f);
        if (n == 0) break;
        h.Update(buf.data(), n);
        if (progress)
        {
            progress->done += n;
            if (progress->cancel) { ok = false; break; }
        }
    }
    uint8_t out[20];
    h.Final(out);
    fclose(f);
    hex = Hex(out, 20);
    return ok;
}

const KnownFile* Find(const GameRelease& rel, const char* path)
{
    for (auto& k : std::span(rel.files, rel.fileCount))
        if (strcmp(k.path, path) == 0) return &k;
    return nullptr;
}

// the release installed in data, or null with the reason
const GameRelease* Installed(const fs::path& data, std::string& problem)
{
    std::string id = Release_InstalledId(data);
    const GameRelease* rel = Release_Find(id);
    if (!rel)
        problem = id.empty() ? "sys/boot.bin is missing"
                             : "the installed game (" + id + ") is not one of the supported games: " + Game_SupportedList();
    return rel;
}
}   // namespace

DataStatus Install_QuickCheck(const fs::path& data, std::string& problem)
{
    std::error_code ec;
    // another core's game (Xbox, Xbox 360): its executable instead of main.dol
    const GameRelease* ext = Release_Find(Release_InstalledId(data));
    bool external = ext && Game_IsExternal(ext->gameInfo);
    const char* exe = external ? (strcmp(ext->gameInfo->core, "core_xbox") == 0 ? "default.xbe" : "default.xex")
                               : "sys/main.dol";
    if (!fs::exists(data / exe, ec))
    {
        // (not installed, for every core: an Xbox game's folder without its executable used to
        // read as damaged, so picking an Xbox game that wasn't installed yet offered a
        // "reinstall" with the old one-game program's message box first)
        problem = "the game data is not installed";
        return DataStatus::Missing;
    }
    const GameRelease* rel = Installed(data, problem);
    if (!rel) return DataStatus::Corrupt;
    // another revision of the disc: the same game ID, a different sys/boot.bin (it holds the
    // revision, byte 7). Told apart first, so its other file sizes don't read as damage.
    if (const KnownFile* boot = Find(*rel, "sys/boot.bin"))
    {
        std::string hex;
        if (HashFile(data / "sys" / "boot.bin", hex, nullptr) && hex != boot->sha1)
        {
            int revision = -1;
            if (FILE* f = _wfopen((data / "sys" / "boot.bin").c_str(), L"rb"))
            {
                uint8_t b[8] = {};
                if (fread(b, 1, 8, f) == 8) revision = b[7];
                fclose(f);
            }
            problem = "this is " + (revision >= 0 ? "revision " + std::to_string(revision) : std::string("another version")) +
                      " of the " + rel->name + " disc (" + rel->gameId + "); RecompArch supports another revision of it so far";
            return DataStatus::OtherVersion;
        }
    }
    int bad = 0;
    for (auto& k : std::span(rel->files, rel->fileCount))
    {
        uint64_t size = fs::file_size(data / fs::path(std::u8string((const char8_t*)k.path)), ec);
        if (ec || size != k.size)
        {
            if (bad++ == 0) problem = std::string(k.path) + (ec ? " is missing" : " has the wrong size");
        }
    }
    if (bad > 1) problem += " (and " + std::to_string(bad - 1) + " more)";
    if (bad) return DataStatus::Corrupt;
    // a release without a file manifest yet (a game being added) can't be checked further
    if (rel->fileCount == 0) return DataStatus::Ok;
    // the recompiled code only matches this exact executable
    std::string hex;
    const KnownFile* dol = Find(*rel, exe);
    if (!HashFile(data / exe, hex, nullptr) || !dol || hex != dol->sha1)
    {
        problem = std::string(exe) + " does not match the supported " + rel->name + " release";
        return DataStatus::Corrupt;
    }
    return DataStatus::Ok;
}

DataStatus Install_FullCheck(const fs::path& data, VerifyProgress& progress, std::string& problem)
{
    DataStatus quick = Install_QuickCheck(data, problem);
    if (quick != DataStatus::Ok) return quick;
    const GameRelease* rel = Installed(data, problem);
    auto files = std::span(rel->files, rel->fileCount);
    uint64_t total = 0;
    for (auto& k : files) total += k.size;
    progress.total = total;
    progress.done = 0;
    int bad = 0;
    for (auto& k : files)
    {
        std::string hex;
        if (!HashFile(data / fs::path(std::u8string((const char8_t*)k.path)), hex, &progress))
        {
            if (progress.cancel) break;
            hex.clear();
        }
        if (hex != k.sha1 && bad++ == 0) problem = std::string(k.path) + " is damaged";
    }
    if (bad > 1) problem += " (and " + std::to_string(bad - 1) + " more)";
    return bad ? DataStatus::Corrupt : DataStatus::Ok;
}

namespace
{
// Files that hold code or say which version the disc is: the system files, executables and
// code modules (Super Paper Mario's are files/rel/*.bin)
bool IsCodeFile(const std::string& path)
{
    std::string low = path;
    std::transform(low.begin(), low.end(), low.begin(), [](unsigned char c) { return (char)std::tolower(c); });
    if (low.rfind("sys/", 0) == 0) return true;
    if (low.find("/rel/") != std::string::npos) return true;
    for (const char* ext : { ".dol", ".rel", ".rso", ".sel", ".elf", ".xbe", ".xex" })
        if (low.size() > strlen(ext) && low.compare(low.size() - strlen(ext), strlen(ext), ext) == 0) return true;
    return false;
}
}   // namespace

std::string Install_Fingerprint(const fs::path& data)
{
    std::error_code ec;
    if (data.empty() || !fs::exists(data / "sys" / "boot.bin", ec)) return {};
    std::string out;
    // sys/boot.bin: game ID (0-5), disc number (6), revision (7), title (0x20, 64 bytes)
    uint8_t boot[0x60] = {};
    if (FILE* f = _wfopen((data / "sys" / "boot.bin").c_str(), L"rb"))
    {
        size_t n = fread(boot, 1, sizeof(boot), f);
        (void)n;
        fclose(f);
    }
    std::string id((const char*)boot, strnlen((const char*)boot, 6));
    std::string title((const char*)boot + 0x20, strnlen((const char*)boot + 0x20, 0x40));
    for (char& c : title)
        if ((unsigned char)c < 0x20 || (unsigned char)c > 0x7e) c = '?';
    out += std::format("Game ID:   {}\nDisc:      {}\nRevision:  {}\nTitle:     {}\n", id, boot[6] + 1, boot[7], title);
    const GameRelease* rel = Release_Find(id);
    std::map<std::string, const KnownFile*> known;
    if (rel)
        for (auto& k : std::span(rel->files, rel->fileCount)) known[k.path] = &k;
    if (!rel)
        out += "Supported: no (not one of the supported games)\n";
    else if (known.empty())
        out += std::format("Supported: unknown ({} {} has no file list to compare with yet)\n", rel->gameId, rel->name);
    else
    {
        std::string hex;
        const KnownFile* b = Find(*rel, "sys/boot.bin");
        bool same = b && HashFile(data / "sys" / "boot.bin", hex, nullptr) && hex == b->sha1;
        out += std::format("Supported: {} (the supported {} release{})\n", same ? "yes" : "no, another version",
                           rel->name, same ? "" : "'s boot.bin is another revision");
    }

    // every installed file (paths relative to the install, '/'), for the code files and the
    // comparison by size
    std::map<std::string, uint64_t> installed;
    for (auto it = fs::recursive_directory_iterator(data, ec); !ec && it != fs::recursive_directory_iterator(); it.increment(ec))
    {
        if (!it->is_regular_file(ec)) continue;
        auto u = fs::relative(it->path(), data, ec).generic_u8string();
        installed[std::string(u.begin(), u.end())] = it->file_size(ec);
    }
    out += "\nCode files: size, SHA-1 (and the supported release's, where it differs):\n";
    for (auto& [path, size] : installed)
    {
        if (!IsCodeFile(path)) continue;
        std::string hex = "(over 64 MB: not hashed)";
        if (size <= (64u << 20) && !HashFile(data / fs::path(std::u8string((const char8_t*)path.c_str())), hex, nullptr))
            hex = "(couldn't be read)";
        auto k = known.find(path);
        std::string vs = known.empty() ? ""
                         : k == known.end()
                             ? "   not in the supported release"
                             : (k->second->size == size && hex == k->second->sha1)
                                   ? "   same"
                                   : std::format("   supported: {} {}", k->second->size, k->second->sha1);
        out += std::format("  {}  {}  {}{}\n", path, size, hex, vs);
    }
    if (!known.empty())
    {
        // the rest by size only (hashing every file would read the whole disc)
        int same = 0;
        std::vector<std::string> differ, missing, extra;
        for (auto& [path, k] : known)
        {
            auto it = installed.find(path);
            if (it == installed.end()) missing.push_back(path);
            else if (it->second != k->size) differ.push_back(std::format("{} ({} -> {})", path, k->size, it->second));
            else same++;
        }
        for (auto& [path, size] : installed)
            // (the installer's own notes about the disc image, disc/, aren't the game's)
            if (!known.count(path) && path != kReleaseMarker && path.rfind("disc/", 0) != 0) extra.push_back(std::format("{} ({})", path, size));
        out += std::format("\nAll files against the supported release's list, by size: {} the same, {} of another size, "
                           "{} missing, {} not in it\n", same, differ.size(), missing.size(), extra.size());
        auto list = [&](const char* what, const std::vector<std::string>& v) {
            if (v.empty()) return;
            out += std::format("  {}:\n", what);
            for (size_t i = 0; i < v.size() && i < 100; i++) out += "    " + v[i] + "\n";
            if (v.size() > 100) out += std::format("    (and {} more)\n", v.size() - 100);
        };
        list("of another size (supported -> installed)", differ);
        list("missing", missing);
        list("not in the supported release", extra);
    }
    return out;
}
