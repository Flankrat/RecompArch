// SPDX-License-Identifier: GPL-2.0-only
#include "install.h"
#include "game.h"
#include "releases.h"
#include "local_games.h"
#include "xbox_disc.h"
#include "../platform/sha1.h"
#include "wii_key.h"
#include "file_names.h"

#include <nod.h>
#include <rc_consoles.h>
#include <rc_hash.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <format>
#include <fstream>
#include <iterator>
#include <memory>
#include <new>
#include <span>
#include <vector>
#ifndef _WIN32
#include <cerrno>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace fs = std::filesystem;

// GameCube/Wii images (nod), Xbox/Xbox 360 images (.iso, .xiso) and an extracted Xbox game's
// executable (its folder is installed)
const wchar_t* const kInstallImageFilter = L"*.iso;*.rvz;*.wia;*.wbfs;*.ciso;*.gcz;*.nfs;*.xiso;default.xex;default.xbe";

namespace
{
constexpr uint64_t kUnencryptedSize = 0x50000;

struct NodDeleter { void operator()(NodHandle* h) const { nod_free(h); } };
using NodPtr = std::unique_ptr<NodHandle, NodDeleter>;

std::string NodError()
{
    const char* m = nod_error_message();
    return m ? m : "unknown error";
}

NodPtr OpenDisc(const fs::path& image, std::string& error)
{
    WiiKey_Apply();   // the player's Wii common key, if given (a Wii disc can't be read without it)
    NodDiscOptions opt{};
    opt.preloader_threads = 1;   // read ahead while files are written
    NodHandle* h = nullptr;
#ifndef _WIN32
    // a file given as an open descriptor (/proc/self/fd/<n>: the Android app passes the file
    // the player picked this way, as it may not open the file's own path): read through a dup
    // of the descriptor itself, as nod would otherwise open the path again by its name
    std::string path = image.string();
    if (path.starts_with("/proc/self/fd/"))
    {
        int fd = dup(atoi(path.c_str() + 14));
        if (fd < 0)
        {
            error = "the file can't be read";
            return nullptr;
        }
        NodDiscStream st{};
        st.user_data = (void*)(intptr_t)fd;
        st.read_at = [](void* u, uint64_t off, void* out, size_t len) -> int64_t {
            ssize_t n;
            do n = pread((int)(intptr_t)u, out, len, (off_t)off);
            while (n < 0 && errno == EINTR);
            return n;
        };
        st.stream_len = [](void* u) -> int64_t {
            struct stat sb;
            return fstat((int)(intptr_t)u, &sb) == 0 ? (int64_t)sb.st_size : -1;
        };
        st.close = [](void* u) { close((int)(intptr_t)u); };
        if (nod_disc_open_stream(&st, &opt, &h) != NOD_RESULT_OK)
        {
            error = NodError();
            return nullptr;
        }
        return NodPtr(h);
    }
#endif
    if (nod_disc_open((const char*)image.u8string().c_str(), &opt, &h) != NOD_RESULT_OK)
    {
        error = NodError();
        return nullptr;
    }
    return NodPtr(h);
}

bool ReadExact(NodHandle* h, uint8_t* out, size_t len)
{
    while (len)
    {
        int64_t n = nod_read(h, out, len);
        if (n <= 0) return false;
        out += n;
        len -= (size_t)n;
    }
    return true;
}

// RetroAchievements' hash of the disc (rcheevos' rc_hash, the way RA identifies GameCube and
// Wii games): read from the plain image as nod gives it (encrypted Wii partitions as on the
// disc, whatever the file's format), through rc_hash's file reader callbacks. Its own open
// callback has no user data, so the disc being hashed is this thread's.
thread_local NodHandle* t_hashDisc = nullptr;

uint32_t BE32(const uint8_t* p) { return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3]; }

bool RaHashDisc(NodHandle* disc, bool wii, std::string& hash)
{
    rc_hash_iterator_t it;
    memset(&it, 0, sizeof(it));
    it.path = "disc";
    it.callbacks.filereader.open = [](const char*) -> void* { return t_hashDisc; };
    it.callbacks.filereader.seek = [](void* h, int64_t off, int origin) { nod_seek((NodHandle*)h, off, origin); };
    it.callbacks.filereader.tell = [](void* h) -> int64_t { return nod_seek((NodHandle*)h, 0, SEEK_CUR); };
    it.callbacks.filereader.read = [](void* h, void* buf, size_t n) -> size_t {
        size_t got = 0;
        while (got < n)
        {
            int64_t r = nod_read((NodHandle*)h, (uint8_t*)buf + got, n - got);
            if (r <= 0) break;
            got += (size_t)r;
        }
        return got;
    };
    it.callbacks.filereader.close = [](void*) {};   // (the caller's handle)
    t_hashDisc = disc;
    char out[33] = {};
    bool ok = rc_hash_generate(out, wii ? RC_CONSOLE_WII : RC_CONSOLE_GAMECUBE, &it) != 0;
    t_hashDisc = nullptr;
    nod_seek(disc, 0, SEEK_SET);
    if (ok) hash = out;
    return ok;
}

bool WriteFile(const fs::path& p, const void* data, size_t len)
{
    FILE* f = _wfopen(p.c_str(), L"wb");
    if (!f) return false;
    bool ok = fwrite(data, 1, len, f) == len;
    return fclose(f) == 0 && ok;
}

bool Sha1Of(const void* data, size_t len, uint8_t out[20])
{
    return Sha1_Hash(data, len, out);
}

struct FstEntry
{
    uint32_t index;
    bool dir;
    uint32_t size;   // file size, or the end index for directories
    std::string name;
};

uint32_t CollectFst(uint32_t index, NodNodeKind kind, const char* name, uint32_t size, void* user)
{
    ((std::vector<FstEntry>*)user)->push_back({ index, kind == NOD_NODE_KIND_DIRECTORY, size, name });
    return index + 1;
}

// The disc's file names become files below the install folder (Install_Run, Install_DiffIso):
// each must be one plain name (file_names.h). A disc image from the internet, or a mod's
// whole-disc patch, could otherwise name "..", a separator or a drive and write files
// anywhere. Real discs never do. Every entry but the root (index 0, no name); false with
// error naming the first bad one.
bool FstNamesOk(const std::vector<FstEntry>& fst, std::string& error)
{
    for (const FstEntry& e : fst)
        if (e.index != 0 && !FileName_IsPlain(e.name))
        {
            error = "the disc image has a file name that can't be a file on this computer: \"" + e.name + "\"";
            return false;
        }
    return true;
}

// Moves the finished install from tmp to dest, replacing an earlier install there only once the
// new copy is complete.
bool CommitInstall(const fs::path& tmp, const fs::path& dest, std::string& error)
{
    std::error_code ec;
    fs::create_directories(dest.parent_path(), ec);
    // reinstall over an earlier (e.g. damaged) install: swap it out only once the new
    // copy is complete
    fs::path old = dest;
    old += ".old";
    bool replaced = false;
    if (fs::exists(dest, ec))
    {
        fs::remove_all(old, ec);
        fs::rename(dest, old, ec);
        if (ec)
        {
            error = "cannot replace " + dest.string() + ": " + ec.message();
            return false;
        }
        replaced = true;
    }
    fs::rename(tmp, dest, ec);
    if (ec)
    {
        error = "cannot rename " + tmp.string() + " to " + dest.string() + ": " + ec.message();
        if (replaced) { std::error_code e2; fs::rename(old, dest, e2); }
        return false;
    }
    if (replaced) fs::remove_all(old, ec);
    return true;
}

const char* CoreOf(XboxConsole c) { return c == XboxConsole::Xbox360 ? "core_x360" : "core_xbox"; }
const char* ConsoleName(XboxConsole c) { return c == XboxConsole::Xbox360 ? "Xbox 360" : "Xbox"; }

// An Xbox / Xbox 360 game (xbox_disc.h): its files as on the disc, plus kReleaseMarker
InstallResult InstallXbox(const fs::path& image, const fs::path& dest, InstallProgress& progress, std::string& error)
{
    XboxTitle t;
    if (!XboxDisc_ReadTitle(image, t, error)) return InstallResult::OpenFailed;
    const GameRelease* rel = Release_FindTitle(CoreOf(t.console), t.titleId);
    if (!rel)
    {
        // (Xbox games can't be tried like GameCube and Wii ones: only these have a program)
        std::string xbox = Game_XboxList();
        error = std::string("the disc is the ") + ConsoleName(t.console) + " game " + XboxDisc_TitleHex(t.titleId) +
                ", which RecompArch can't play: " +
                (xbox.empty() ? std::string("this version has no Xbox games") : "the Xbox games it plays are " + xbox);
        return InstallResult::WrongGame;
    }
    if (rel->titleId == 0)
        fprintf(stderr, "note: %s %s has no title ID in its recipe yet; installing title %s as it\n", rel->gameId, rel->name,
                XboxDisc_TitleHex(t.titleId).c_str());

    fs::path tmp = dest;
    tmp += ".partial";
    std::error_code ec;
    fs::remove_all(tmp, ec);   // only ever our own leftover from an interrupted install
    struct PartialGuard
    {
        fs::path p;
        ~PartialGuard() { std::error_code e; fs::remove_all(p, e); }
    } guard{ tmp };
    fs::create_directories(tmp, ec);
    if (ec)
    {
        error = "cannot create " + tmp.string() + ": " + ec.message();
        return InstallResult::WriteFailed;
    }
    bool canceled = false;
    if (!XboxDisc_Extract(image, tmp, progress, error, canceled))
        return canceled ? InstallResult::Canceled
                        : error.rfind("cannot write", 0) == 0 || error.rfind("cannot create", 0) == 0 ? InstallResult::WriteFailed
                                                                                                      : InstallResult::OpenFailed;
    // which release this is (Release_InstalledId), and the title ID the disc had
    std::string marker = std::string(rel->gameId) + "\n" + XboxDisc_TitleHex(t.titleId) + "\n";
    if (!WriteFile(tmp / kReleaseMarker, marker.data(), marker.size()))
    {
        error = "cannot write to " + tmp.string();
        return InstallResult::WriteFailed;
    }
    return CommitInstall(tmp, dest, error) ? InstallResult::Ok : InstallResult::WriteFailed;
}
}   // namespace

std::string Install_GameId(const fs::path& image)
{
    std::string error;
    if (XboxDisc_Is(image))
    {
        // the release ID of a supported game (its install folder), else the title ID
        XboxTitle t;
        if (!XboxDisc_ReadTitle(image, t, error)) return {};
        const GameRelease* r = Release_FindTitle(CoreOf(t.console), t.titleId);
        return r ? r->gameId : XboxDisc_TitleHex(t.titleId);
    }
    NodPtr disc = OpenDisc(image, error);
    NodDiscHeader h{};
    if (!disc || nod_disc_header(disc.get(), &h) != NOD_RESULT_OK) return {};
    return std::string(h.game_id, 6);
}

std::string Install_OpenError(const fs::path& image)
{
    std::string error;
    NodPtr disc = OpenDisc(image, error);
    return disc ? "" : (error.empty() ? "unknown error" : error);
}

std::string Install_GameTitle(const fs::path& image)
{
    if (XboxDisc_Is(image)) return {};
    std::string error;
    NodPtr disc = OpenDisc(image, error);
    NodDiscHeader h{};
    if (!disc || nod_disc_header(disc.get(), &h) != NOD_RESULT_OK) return {};
    // the header's name (Latin-1; a Japanese disc's is Shift JIS, of which only ASCII is kept)
    std::string s;
    for (size_t i = 0; i < sizeof(h.game_title) && h.game_title[i]; i++)
    {
        unsigned char c = (unsigned char)h.game_title[i];
        if (c < 0x80) s += (char)c;
        else if (h.game_id[3] != 'J') { s += (char)(0xC0 | c >> 6); s += (char)(0x80 | (c & 0x3F)); }
    }
    return s;
}

bool Install_ReadDiscFile(const fs::path& image, const std::string& name, std::vector<uint8_t>& out, size_t maxSize)
{
    if (XboxDisc_Is(image)) return false;
    std::string error;
    NodPtr disc = OpenDisc(image, error);
    if (!disc) return false;
    NodHandle* partRaw = nullptr;
    if (nod_disc_open_partition_kind(disc.get(), NOD_PARTITION_KIND_DATA, nullptr, &partRaw) != NOD_RESULT_OK) return false;
    NodPtr part(partRaw);
    std::vector<FstEntry> fst;
    nod_partition_iterate_fst(part.get(), CollectFst, &fst);
    // the root folder's files: those before the first folder's end that no folder holds
    uint32_t skipTo = 0;
    for (const FstEntry& e : fst)
    {
        if (e.index == 0 || e.index < skipTo) continue;   // (the root itself; inside a folder)
        if (e.dir) { skipTo = e.size; continue; }         // a folder: its contents end at index size
        if (e.name != name) continue;
        if (e.size > maxSize) return false;
        NodHandle* fileRaw = nullptr;
        if (nod_partition_open_file(part.get(), e.index, &fileRaw) != NOD_RESULT_OK) return false;
        NodPtr file(fileRaw);
        out.resize(e.size);
        return ReadExact(file.get(), out.data(), out.size());
    }
    return false;
}

InstallResult Install_Run(const fs::path& image, const fs::path& destIn, InstallProgress& progress, std::string& error,
                          bool anyGame, fs::path* installedTo)
{
    fs::path dest = destIn;   // (another revision of a supported disc goes elsewhere, below)
    if (installedTo) *installedTo = dest;
    if (XboxDisc_Is(image)) return InstallXbox(image, dest, progress, error);
    NodPtr disc = OpenDisc(image, error);
    if (!disc) return InstallResult::OpenFailed;
    NodDiscHeader header{};
    if (nod_disc_header(disc.get(), &header) != NOD_RESULT_OK)
    {
        error = NodError();
        return InstallResult::OpenFailed;
    }
    const GameRelease* rel = Release_Find(std::string(header.game_id, 6));
    if (!rel && !anyGame)
    {
        error = "the disc is " + std::string(header.game_id, 6) + ", not one of the supported games: " + Game_SupportedList();
        return InstallResult::WrongGame;
    }

    // unencrypted area (disc header, partition table, region info) for raw disc reads
    std::vector<uint8_t> raw(kUnencryptedSize);
    if (nod_seek(disc.get(), 0, 0) != 0 || !ReadExact(disc.get(), raw.data(), raw.size()))
    {
        error = "cannot read the disc header: " + NodError();
        return InstallResult::OpenFailed;
    }

    NodHandle* partRaw = nullptr;
    if (nod_disc_open_partition_kind(disc.get(), NOD_PARTITION_KIND_DATA, nullptr, &partRaw) != NOD_RESULT_OK)
    {
        error = "cannot open the data partition: " + NodError();
        return InstallResult::OpenFailed;
    }
    NodPtr part(partRaw);
    NodPartitionMeta meta{};
    if (nod_partition_meta(part.get(), &meta) != NOD_RESULT_OK || !meta.raw_dol.data)
    {
        error = "cannot read the partition headers: " + NodError();
        return InstallResult::OpenFailed;
    }
    // the recompiled code is generated from exactly this main.dol. A release without a file
    // manifest yet (a game being added: tools/gen_file_manifest.py writes it from the first
    // install) is only checked by its game ID above.
    uint8_t sha[20];
    char hex[41] = {};
    const KnownFile* dol = nullptr;
    std::string variantOf;     // another revision of this supported release's disc
    int variantRevision = 0;
    if (rel)
        for (auto& k : std::span(rel->files, rel->fileCount))
            if (strcmp(k.path, "sys/main.dol") == 0) dol = &k;
    if (Sha1Of(meta.raw_dol.data, meta.raw_dol.size, sha))
        for (int i = 0; i < 20; i++) snprintf(hex + 2 * i, 3, "%02x", sha[i]);
    if (!rel)   // a new game (anyGame): its recipe comes from this install
        fprintf(stderr, "note: %.6s is not a supported game yet; installed for tools/new_game.py (main.dol sha1 %s)\n",
                header.game_id, hex);
    else if (rel->fileCount == 0)
        fprintf(stderr, "note: %s %s has no file manifest yet; main.dol (sha1 %s) is not verified\n", rel->gameId,
                rel->name, hex);
    else if (!dol || strcmp(hex, dol->sha1) != 0)
    {
        // another revision of the disc (the same game ID, other code): in the hub it is
        // installed as a game of its own, played like an experimental game (install/
        // local_games.h "variant"); a one-game program can't play it
        int revision = raw[7];
        fs::path variant = anyGame ? LocalGames_VariantDir(*rel, revision) : fs::path();
        if (variant.empty())
        {
            error = std::string("this version of the game is not supported (main.dol differs from the ") + rel->name +
                    " release this build is made for)";
            return InstallResult::WrongVersion;
        }
        fprintf(stderr, "note: %s revision %d isn't the supported %s release: installed as another version, to %s\n",
                rel->gameId, revision, rel->name, variant.string().c_str());
        dest = variant;
        variantOf = rel->gameId;
        variantRevision = revision;
        if (installedTo) *installedTo = dest;
    }

    std::vector<FstEntry> fst;
    nod_partition_iterate_fst(part.get(), CollectFst, &fst);
    if (!FstNamesOk(fst, error)) return InstallResult::OpenFailed;
    uint64_t total = 0;
    for (auto& e : fst)
        if (!e.dir) total += e.size;
    progress.total = total;
    progress.done = 0;

    fs::path tmp = dest;
    tmp += ".partial";
    std::error_code ec;
    fs::remove_all(tmp, ec);   // only ever our own leftover from an interrupted install
    // removes the partial output on failure or cancel (after the final rename it is gone)
    struct PartialGuard
    {
        fs::path p;
        ~PartialGuard() { std::error_code e; fs::remove_all(p, e); }
    } guard{ tmp };
    fs::create_directories(tmp / "sys", ec);
    fs::create_directories(tmp / "disc", ec);
    fs::create_directories(tmp / "files", ec);
    if (ec)
    {
        error = "cannot create " + tmp.string() + ": " + ec.message();
        return InstallResult::WriteFailed;
    }

    struct Blob { const char* path; NodBlob blob; };
    const Blob blobs[] = {
        { "sys/boot.bin", meta.raw_boot },       { "sys/bi2.bin", meta.raw_bi2 },
        { "sys/apploader.img", meta.raw_apploader }, { "sys/main.dol", meta.raw_dol },
        { "sys/fst.bin", meta.raw_fst },         { "ticket.bin", meta.raw_ticket },
        { "tmd.bin", meta.raw_tmd },             { "cert.bin", meta.raw_cert_chain },
        { "h3.bin", meta.raw_h3_table },
    };
    bool ok = true;
    for (auto& b : blobs)
        if (b.blob.data) ok &= WriteFile(tmp / b.path, b.blob.data, b.blob.size);
    ok &= WriteFile(tmp / "disc/header.bin", raw.data(), 0x100);
    ok &= WriteFile(tmp / "disc/region.bin", raw.data() + 0x4E000, 0x20);
    ok &= WriteFile(tmp / "disc/unencrypted.bin", raw.data(), raw.size());
    // where the image is, for mods made as patches for the whole image (Install_SourceImage)
    std::u8string imagePath = fs::absolute(image, ec).u8string();
    ok &= WriteFile(tmp / "disc/source_image.txt", imagePath.data(), imagePath.size());
    // RetroAchievements' hash of the disc, kept for the game (Install_RaHash): a Wii disc can't
    // be hashed from the installed files, only from the image, which may be gone by then
    {
        std::string ra;
        bool wii = BE32(header.wii_magic) == 0x5D1C9EA3;
        if (RaHashDisc(disc.get(), wii, ra)) ok &= WriteFile(tmp / "disc/ra_hash.txt", ra.data(), ra.size());
    }
    if (!ok)
    {
        error = "cannot write to " + tmp.string();
        return InstallResult::WriteFailed;
    }

    // files/: directories carry the index one past their last child
    std::vector<std::pair<uint32_t, fs::path>> dirs = { { UINT32_MAX, tmp / "files" } };
    std::vector<uint8_t> buf(1 << 20);
    for (auto& e : fst)
    {
        while (dirs.size() > 1 && e.index >= dirs.back().first) dirs.pop_back();
        fs::path p = dirs.back().second / fs::path(std::u8string(e.name.begin(), e.name.end()));
        if (e.dir)
        {
            fs::create_directories(p, ec);
            dirs.push_back({ e.size, p });
            continue;
        }
        if (progress.cancel) return InstallResult::Canceled;
        NodHandle* fileRaw = nullptr;
        if (nod_partition_open_file(part.get(), e.index, &fileRaw) != NOD_RESULT_OK)
        {
            error = "cannot read " + e.name + ": " + NodError();
            return InstallResult::OpenFailed;
        }
        NodPtr file(fileRaw);
        FILE* out = _wfopen(p.c_str(), L"wb");
        if (!out)
        {
            error = "cannot write " + p.string();
            return InstallResult::WriteFailed;
        }
        uint64_t left = e.size;
        while (left)
        {
            size_t n = (size_t)std::min<uint64_t>(left, buf.size());
            if (!ReadExact(file.get(), buf.data(), n))
            {
                fclose(out);
                error = "cannot read " + e.name + ": " + NodError();
                return InstallResult::OpenFailed;
            }
            if (fwrite(buf.data(), 1, n, out) != n)
            {
                fclose(out);
                error = "cannot write " + p.string() + " (disk full?)";
                return InstallResult::WriteFailed;
            }
            left -= n;
            progress.done += n;
            if (progress.cancel)
            {
                fclose(out);
                return InstallResult::Canceled;
            }
        }
        if (fclose(out) != 0)
        {
            error = "cannot write " + p.string() + " (disk full?)";
            return InstallResult::WriteFailed;
        }
    }

    // (marked as that game's other version before it is in place: LocalGames finds it so)
    if (!variantOf.empty() && !LocalGames_MarkVariant(tmp, variantOf, variantRevision))
    {
        error = "cannot write " + (tmp / kReleaseMarker).string();
        return InstallResult::WriteFailed;
    }
    std::error_code dirEc;
    fs::create_directories(dest.parent_path(), dirEc);
    return CommitInstall(tmp, dest, error) ? InstallResult::Ok : InstallResult::WriteFailed;
}

// ---------------------------------------------------------------- patches for the whole image

bool Install_RaHash(const fs::path& image, std::string& hash, std::string& error)
{
    NodPtr disc = OpenDisc(image, error);
    if (!disc) return false;
    NodDiscHeader header{};
    if (nod_disc_header(disc.get(), &header) != NOD_RESULT_OK)
    {
        error = NodError();
        return false;
    }
    bool wii = BE32(header.wii_magic) == 0x5D1C9EA3;
    if (RaHashDisc(disc.get(), wii, hash)) return true;
    error = "the disc couldn't be read for its RetroAchievements hash";
    return false;
}

fs::path Install_SourceImage(const fs::path& installDir)
{
    std::ifstream f(installDir / "disc" / "source_image.txt", std::ios::binary);
    std::string s((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    while (!s.empty() && (s.back() == '\n' || s.back() == '\r' || s.back() == ' ')) s.pop_back();
    if (s.empty()) return {};
    fs::path p(std::u8string(s.begin(), s.end()));
    std::error_code ec;
    return fs::is_regular_file(p, ec) ? p : fs::path();   // moved or deleted since: unknown
}

bool Install_SetSourceImage(const fs::path& installDir, const fs::path& image)
{
    std::error_code ec;
    fs::create_directories(installDir / "disc", ec);
    std::u8string p = fs::absolute(image, ec).u8string();
    return WriteFile(installDir / "disc" / "source_image.txt", p.data(), p.size());
}

uint64_t Install_DiscSize(const fs::path& image)
{
    std::string error;
    NodPtr disc = OpenDisc(image, error);
    return disc ? nod_disc_size(disc.get()) : 0;   // the plain image's size, whatever the format
}

bool Install_IsPlainIso(const fs::path& image)
{
    std::u8string u = image.extension().u8string();   // (not string(): see IsGameFile, ui/library.cpp)
    std::string ext(u.begin(), u.end());
    std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) { return (char)tolower(c); });
    std::error_code ec;
    // an NKit or scrubbed .iso is smaller than the disc, so the size tells them apart
    return (ext == ".iso" || ext == ".gcm") && fs::file_size(image, ec) == Install_DiscSize(image) && !ec;
}

bool Install_ReadIsoInto(const fs::path& image, uint8_t* out, uint64_t size, std::string& error,
                         std::atomic<bool>* cancel)
{
    NodPtr disc = OpenDisc(image, error);
    if (!disc) return false;
    if (nod_disc_size(disc.get()) != size)
    {
        error = "the disc image's size changed";
        return false;
    }
    if (nod_seek(disc.get(), 0, 0) != 0)
    {
        error = NodError();
        return false;
    }
    for (uint64_t at = 0; at < size;)
    {
        size_t n = (size_t)std::min<uint64_t>(size - at, 8 << 20);
        if (!ReadExact(disc.get(), out + at, n))
        {
            error = "cannot read the disc image: " + NodError();
            return false;
        }
        at += n;
        if (cancel && *cancel)
        {
            error = "canceled";
            return false;
        }
    }
    return true;
}

bool Install_ReadIso(const fs::path& image, std::vector<uint8_t>& out, std::string& error, std::atomic<bool>* cancel)
{
    uint64_t size = Install_DiscSize(image);
    if (!size)
    {
        error = "cannot read the disc image";
        return false;
    }
    try
    {
        out.resize(size);
    }
    catch (const std::bad_alloc&)
    {
        error = std::format("not enough memory to read the {} MB disc image", size >> 20);
        return false;
    }
    return Install_ReadIsoInto(image, out.data(), size, error, cancel);
}

namespace
{
// an image held in memory (or a mapped file), read by nod (nod_disc_open_stream)
struct MemImage
{
    const uint8_t* data;
    uint64_t size;
};
int64_t MemReadAt(void* user, uint64_t offset, void* out, size_t len)
{
    auto& d = *(const MemImage*)user;
    if (offset >= d.size) return 0;
    size_t n = (size_t)std::min<uint64_t>(len, d.size - offset);
    memcpy(out, d.data + offset, n);
    return (int64_t)n;
}
int64_t MemLen(void* user) { return (int64_t)((const MemImage*)user)->size; }
void MemClose(void*) {}   // the caller owns the memory

// the file at p holds exactly data
bool SameFile(const fs::path& p, const uint8_t* data, uint64_t size)
{
    std::error_code ec;
    if (!fs::is_regular_file(p, ec) || fs::file_size(p, ec) != size) return false;
    std::ifstream f(p, std::ios::binary);
    std::vector<char> b(1 << 20);
    for (uint64_t at = 0; at < size;)
    {
        size_t n = (size_t)std::min<uint64_t>(size - at, b.size());
        f.read(b.data(), (std::streamsize)n);
        if ((size_t)f.gcount() != n || memcmp(b.data(), data + at, n) != 0) return false;
        at += n;
    }
    return true;
}
}   // namespace

bool Install_DiffIso(const uint8_t* iso, uint64_t isoSize, const fs::path& installDir, const fs::path& outDir,
                     std::vector<std::string>& changed, std::string& error, std::atomic<bool>* cancel)
{
    MemImage image{ iso, isoSize };
    NodDiscStream stream{ &image, MemReadAt, MemLen, MemClose };
    NodHandle* h = nullptr;
    WiiKey_Apply();
    if (nod_disc_open_stream(&stream, nullptr, &h) != NOD_RESULT_OK)
    {
        error = "the patched image is not a disc image: " + NodError();
        return false;
    }
    NodPtr disc(h);
    NodHandle* partRaw = nullptr;
    if (nod_disc_open_partition_kind(disc.get(), NOD_PARTITION_KIND_DATA, nullptr, &partRaw) != NOD_RESULT_OK)
    {
        error = "cannot open the patched image's data partition: " + NodError();
        return false;
    }
    NodPtr part(partRaw);
    NodPartitionMeta meta{};
    if (nod_partition_meta(part.get(), &meta) != NOD_RESULT_OK)
    {
        error = "cannot read the patched image's headers: " + NodError();
        return false;
    }
    // writes one changed file below outDir
    // "a/b" as a path with the system's separators (a \\?\ long path takes no '/')
    auto relPath = [](const std::string& rel) { return fs::path(std::u8string(rel.begin(), rel.end())).make_preferred(); };
    auto emit = [&](const std::string& rel, const uint8_t* data, size_t size) {
        fs::path p = outDir / relPath(rel);
        std::error_code ec;
        fs::create_directories(p.parent_path(), ec);
        if (!WriteFile(p, data, size))
        {
            error = "cannot write " + p.string();
            return false;
        }
        changed.push_back(rel);
        return true;
    };
    if (meta.raw_dol.data && !SameFile(installDir / "sys" / "main.dol", meta.raw_dol.data, meta.raw_dol.size) &&
        !emit("sys/main.dol", meta.raw_dol.data, meta.raw_dol.size))
        return false;

    // the data partition's files, compared with the install's (the same walk as Install_Run)
    std::vector<FstEntry> fst;
    nod_partition_iterate_fst(part.get(), CollectFst, &fst);
    if (!FstNamesOk(fst, error)) return false;
    std::vector<std::pair<uint32_t, std::string>> dirs = { { UINT32_MAX, "" } };
    std::vector<uint8_t> buf;
    for (auto& e : fst)
    {
        while (dirs.size() > 1 && e.index >= dirs.back().first) dirs.pop_back();
        std::string rel = dirs.back().second.empty() ? e.name : dirs.back().second + "/" + e.name;
        if (e.dir)
        {
            dirs.push_back({ e.size, rel });
            continue;
        }
        if (cancel && *cancel)
        {
            error = "canceled";
            return false;
        }
        NodHandle* fileRaw = nullptr;
        if (nod_partition_open_file(part.get(), e.index, &fileRaw) != NOD_RESULT_OK)
        {
            error = "cannot read " + rel + " from the patched image: " + NodError();
            return false;
        }
        NodPtr file(fileRaw);
        buf.resize(e.size);
        if (e.size && !ReadExact(file.get(), buf.data(), e.size))
        {
            error = "cannot read " + rel + " from the patched image: " + NodError();
            return false;
        }
        fs::path installed = installDir / "files" / relPath(rel);
        if (!SameFile(installed, buf.data(), buf.size()) && !emit("files/" + rel, buf.data(), buf.size())) return false;
    }
    return true;
}
