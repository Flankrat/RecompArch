#include "verify.h"
#include "game.h"
#include "releases.h"
#include "../platform/sha1.h"

#include <cstdio>
#include <cstring>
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
        problem = external ? std::string(exe) + " is missing" : "the game data is not installed";
        return external ? DataStatus::Corrupt : DataStatus::Missing;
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
