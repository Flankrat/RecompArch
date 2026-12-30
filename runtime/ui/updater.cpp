// SPDX-License-Identifier: GPL-3.0-or-later
// Updates from the project's releases (updater.h).
#include "updater.h"
#include "../log.h"
#include "../net/http.h"
#include "../platform/compat.h"
#include "../platform/platform.h"
#include "../platform/utf8_path.h"
#include "../sha256.h"
#include "../update/apply.h"
#include "../update/check.h"
#include "../version.h"

#include <archive.h>
#include <archive_entry.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <format>
#include <fstream>
#include <map>
#include <mutex>
#include <regex>
#include <set>
#include <thread>
#include <vector>
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#else
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace fs = std::filesystem;

namespace
{
// where the releases are (the project's own repository), for a build without update keys
constexpr const char* kReleasesApi = "https://api.github.com/repos/Flankrat/RecompArch/releases?per_page=20";

// A release's files for this platform (tools/make_update_files.py, called by
// tools/package_all.ps1 -Publish -Hub and tools/package_linux_hub.sh): the list of the
// program's files with their SHA-256, and a zip with each file stored on its own, from which
// only the changed files are downloaded
#if defined(_WIN32)
constexpr const char* kFilesSuffix = "-windows-x64-files.json";
constexpr const char* kZipSuffix = "-windows-x64.zip";
#elif defined(__APPLE__)
constexpr const char* kFilesSuffix = "-macos-arm64-files.json";
constexpr const char* kZipSuffix = "-macos-arm64-update.zip";
#else
constexpr const char* kFilesSuffix = "-linux-x86_64-files.json";
constexpr const char* kZipSuffix = "-linux-x86_64-update.zip";
#endif
using update::kListFile, update::kUpdaterFile, update::HashOf, update::IsKeyList, update::ListedFile, update::ParseList, update::SafeRelative;

std::mutex s_mutex;
UpdateState s_state = UpdateState::Idle;
UpdateInfo s_info;
std::string s_error;
bool s_attention = false;  // Updater_NeedsAttention
std::string s_installed;   // the version RecompArch-Updater installed at this start
bool s_wasCutOff = false;  // Updater_WasCutOff
std::string s_unfinished;  // Updater_Unfinished: why
bool s_canPutBack = false;
HttpProgress s_progress;
std::atomic<bool> s_busy{ false };

void Set(UpdateState st, const std::string& error = {})
{
    std::lock_guard lk(s_mutex);
    s_state = st;
    s_error = error;
    s_attention = false;
}

// "v1.2.3" -> {1, 2, 3}; false for anything else
bool ParseVersion(const std::string& v, int out[3], bool prefix = false)
{
    // (prefix: a development build's "v0.1.0-5-gabc1234-dirty" counts as v0.1.0)
    static const std::regex re(R"(^v(\d+)\.(\d+)\.(\d+))");
    std::smatch m;
    if (!std::regex_search(v, m, re) || (!prefix && (size_t)m.length(0) != v.size())) return false;
    // (at most 6 digits each: std::stoi throws on a number too big for an int, and this runs
    // on the update check's thread, where an exception would end the program)
    for (int i = 0; i < 3; i++)
    {
        if (m.length(i + 1) > 6) return false;
        out[i] = std::stoi(m[i + 1]);
    }
    return true;
}

int Compare(const int a[3], const int b[3])
{
    for (int i = 0; i < 3; i++)
        if (a[i] != b[i]) return a[i] < b[i] ? -1 : 1;
    return 0;
}

// a path as UTF-8 text (path::string() throws on Windows for names outside the code page)
std::string U8(const fs::path& p) { return PathToUtf8(p); }

// the version this build is (test aid: RECOMP_UPDATE_AS=<version> pretends another, to try an
// update in a development build)
std::string OurVersion()
{
    const char* as = getenv("RECOMP_UPDATE_AS");
    return as && *as ? as : g_version;
}

bool IsCommit(const std::string& s) { return s.size() == 40 && s.find_first_not_of("0123456789abcdef") == std::string::npos; }

// ---- downloads (test aid: "file:<path>" addresses read a local file instead, for a release
// list given with RECOMP_UPDATE_RELEASES=<file>, so an update can be tried without publishing one)
bool IsLocal(const std::string& url) { return url.starts_with("file:"); }
fs::path LocalPath(const std::string& url)
{
    std::string p = url.substr(5);
    return fs::path(std::u8string(p.begin(), p.end()));
}

bool Fetch(const std::string& url, std::string& body, std::string& error)
{
    if (!IsLocal(url)) return Http_Get(url, body, error);
    std::ifstream f(LocalPath(url), std::ios::binary);
    body.assign((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    if (!f.eof() && !f) error = "cannot read " + url;
    return !body.empty();
}

bool FetchRange(const std::string& url, uint64_t first, uint64_t last, std::string& body, std::string& error,
                HttpProgress* progress = nullptr)
{
    if (!IsLocal(url)) return Http_GetRange(url, first, last, body, error, progress);
    std::ifstream f(LocalPath(url), std::ios::binary);
    f.seekg((std::streamoff)first);
    std::string part(last - first + 1, '\0');
    if (!f.read(part.data(), (std::streamsize)part.size()))
    {
        error = "cannot read " + url;
        return false;
    }
    body += part;
    if (progress) progress->done += part.size();
    return true;
}

// maxBytes: the size the release says it has; a longer answer is given up there
bool FetchFile(const std::string& url, const fs::path& file, std::string& error, HttpProgress* progress, uint64_t maxBytes)
{
    if (!IsLocal(url)) return Http_Download(url, file, error, progress, maxBytes);
    std::error_code ec;
    fs::copy_file(LocalPath(url), file, fs::copy_options::overwrite_existing, ec);
    if (ec) error = ec.message();
    return !ec;
}

// GitHub's answers, read by type. json::value() throws when the key is there but holds
// another type (GitHub sends null for a release without a name or notes), and these run on
// the updater's threads: anything unexpected counts as missing.
std::string JStr(const nlohmann::json& o, const char* key, const std::string& def = "")
{
    auto it = o.find(key);
    return it != o.end() && it->is_string() ? it->get<std::string>() : def;
}
uint64_t JU64(const nlohmann::json& o, const char* key)
{
    auto it = o.find(key);
    return it != o.end() && it->is_number_unsigned() ? it->get<uint64_t>() : 0;
}
bool JBool(const nlohmann::json& o, const char* key)
{
    auto it = o.find(key);
    return it != o.end() && it->is_boolean() && it->get<bool>();
}

// The part of a release's notes about that release alone: its "## New in <version>" section
// (notes without one are taken whole)
std::string OwnChanges(const std::string& notes, const std::string& tag)
{
    std::string version = tag.starts_with('v') ? tag.substr(1) : tag;
    size_t start = notes.find("## New in " + version);
    if (start == std::string::npos) return notes;
    size_t end = notes.find("\n## ", start);
    std::string own = notes.substr(start, end == std::string::npos ? std::string::npos : end - start);
    while (!own.empty() && (own.back() == '\n' || own.back() == '\r' || own.back() == ' ')) own.pop_back();
    return own;
}

// ------------------------------------------------------------ check
// (the program's own data folder: beside the program where that can be written to, never in an app bundle)
fs::path StateFile() { return Platform_UserDir() / "update_state.json"; }

// When this program was packaged, from its own list of files (tools/make_update_files.py); 0:
// not known (a development build, or a release from before the lists said it)
uint64_t OwnBuildTime()
{
    std::ifstream f(Platform_ExeDir() / kListFile, std::ios::binary);
    const std::string text((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    const nlohmann::json j = nlohmann::json::parse(text, nullptr, false);
    return j.is_object() && JStr(j, "version") == OurVersion() ? JU64(j, "built") : 0;
}

// Test aid: RECOMP_UPDATE_ADDRESSES=<address>;<address>... asks these instead ("file:<folder>" for a
// local one). What they give must be signed all the same.
std::vector<update::Address> TestAddresses()
{
    std::vector<update::Address> out;
    const char* env = getenv("RECOMP_UPDATE_ADDRESSES");
    std::string list = env ? env : "";
    for (size_t at = 0; at < list.size();)
    {
        size_t end = std::min(list.find(';', at), list.size());
        if (end > at) out.push_back({ update::Address::Kind::Static, list.substr(at, end - at) });
        at = end + 1;
    }
    return out;
}

// The check in a build with update keys (runtime/update/check.h): nothing unsigned is believed,
// and nothing unsigned is shown to the player either
void CheckSigned(bool manual)
{
    const std::vector<update::Address> test = TestAddresses();
    const update::State state = update::LoadState(StateFile());
    update::Decision d = update::AskAddresses(test.empty() ? update::AddressesFor(state) : test, update::BuiltInKeys(), state,
                                              (uint64_t)std::time(nullptr), manual || !test.empty(), Fetch);
    for (const std::string& note : d.notes) LOG_WARN("update check: {}", note);
    if (!update::SaveState(StateFile(), d.state)) LOG_WARN("update check: cannot write {}", U8(StateFile()));
    if (d.outcome != update::Outcome::Good)
    {
        LOG_WARN("update check: {}", d.message);
        Set(UpdateState::Failed, d.message);
        std::lock_guard lk(s_mutex);
        s_attention = d.outcome != update::Outcome::Unreachable;
        return;
    }
    const update::Manifest& m = d.manifest;
    const update::Offer offer = update::OfferFor(m, OurVersion(), g_versionCommit, OwnBuildTime());
    if (offer == update::Offer::None)
    {
        Set(UpdateState::UpToDate);
        LOG_INFO("update check: {} is the newest ({} signed as number {})", OurVersion(), m.version, m.sequence);
        return;
    }
    UpdateInfo best;
    best.version = m.version;
    best.title = m.title.empty() ? m.version : m.title;
    best.notes = update::ChangesSince(m, OurVersion());
    best.pageUrl = m.page;
    best.sameVersion = offer == update::Offer::Rebuilt;
    const update::FileRecord *files = m.Find(update::kPlatform, "list"), *zip = m.Find(update::kPlatform, "zip");
    if (files && zip)
    {
        best.zipSize = zip->size;
        best.zipSha256 = zip->sha256;
        best.filesSha256 = files->sha256;
        if (!test.empty()) d.addresses.insert(d.addresses.end(), test.begin(), test.end());
        for (const update::Address& a : d.addresses)
            if (test.empty() || IsLocal(a.url))   // (a test never goes to the real addresses)
                best.sources.push_back({ update::FileUrl(a, m.version, files->name), update::FileUrl(a, m.version, zip->name) });
    }
    std::lock_guard lk(s_mutex);
    s_info = best;
    s_state = UpdateState::Available;
    LOG_INFO("update check: {} is available{}{}", best.version, best.sameVersion ? " (a rebuilt release)" : "",
             best.sources.empty() ? " (no update files: only from its page)" : "");
}

void CheckWorker(bool manual)
{
    if (!update::BuiltInKeys().empty()) return CheckSigned(manual);
    std::string body, error;
    const char* localList = getenv("RECOMP_UPDATE_RELEASES");   // (test aid, above)
    if (!Fetch(localList && *localList ? "file:" + std::string(localList) : std::string(kReleasesApi), body, error))
    {
        LOG_WARN("update check: {}", error);
        Set(UpdateState::Failed, error);
        return;
    }
    int ours[3] = {};
    bool release = ParseVersion(OurVersion(), ours);
    if (!release && !ParseVersion(OurVersion(), ours, true))
        memset(ours, 0, sizeof(ours));   // ("dev": every release is newer)
    nlohmann::json list = nlohmann::json::parse(body, nullptr, false);
    if (!list.is_array())
    {
        Set(UpdateState::Failed, "GitHub's answer couldn't be read");
        return;
    }
    // the highest version with a package for this platform; else, for a release build, the
    // same version built from another commit (a release redone under its version)
    UpdateInfo best;
    int bestV[3] = { -1, -1, -1 };
    bool found = false;
    // what changed in each release since ours (newest first), shown together: a player who
    // skipped versions sees all of their changes
    std::vector<std::pair<std::array<int, 3>, std::string>> changes;
    for (const auto& r : list)
    {
        if (!r.is_object() || JBool(r, "draft")) continue;
        std::string tag = JStr(r, "tag_name");
        int v[3];
        if (!ParseVersion(tag, v)) continue;
        // its update files; a release without them is still told about (its page has it)
        const nlohmann::json *zip = nullptr, *files = nullptr;
        if (r.contains("assets") && r.at("assets").is_array())
            for (const auto& a : r.at("assets"))
            {
                std::string name = a.is_object() ? JStr(a, "name") : "";
                if (name.ends_with(kZipSuffix)) zip = &a;
                if (name.ends_with(kFilesSuffix)) files = &a;
            }
        int cmp = Compare(v, ours);
        std::string commit = JStr(r, "target_commitish");
        bool newer = cmp > 0;
        bool rebuilt = release && cmp == 0 && IsCommit(commit) && IsCommit(g_versionCommit) && commit != g_versionCommit;
        if (!(newer || rebuilt)) continue;
        changes.push_back({ { v[0], v[1], v[2] }, OwnChanges(JStr(r, "body"), tag) });
        if (found && Compare(v, bestV) <= 0) continue;
        found = true;
        memcpy(bestV, v, sizeof(v));
        best = {};
        best.version = tag;
        best.title = JStr(r, "name", tag);
        if (best.title.empty()) best.title = tag;
        best.pageUrl = JStr(r, "html_url");
        best.published = JStr(r, "published_at").substr(0, 10);
        auto digest = [](const nlohmann::json& a) {
            std::string d = JStr(a, "digest");
            return d.rfind("sha256:", 0) == 0 ? d.substr(7) : std::string();
        };
        if (zip && files)
        {
            best.zipSize = JU64(*zip, "size");
            best.zipSha256 = digest(*zip);
            best.filesSha256 = digest(*files);
            if (std::string url = JStr(*files, "browser_download_url"); !url.empty())
                best.sources.push_back({ url, JStr(*zip, "browser_download_url") });
        }
        best.sameVersion = cmp == 0;
    }
    std::sort(changes.begin(), changes.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
    for (const auto& [v, text] : changes)
        if (!text.empty()) best.notes += (best.notes.empty() ? "" : "\n\n") + text;
    std::lock_guard lk(s_mutex);
    if (found)
    {
        s_info = best;
        s_state = UpdateState::Available;
        LOG_INFO("update check: {} is available{}{}", best.version, best.sameVersion ? " (a rebuilt release)" : "",
                 best.sources.empty() ? " (no update files: only from its page)" : "");
    }
    else
    {
        s_state = UpdateState::UpToDate;
        LOG_INFO("update check: {} is the newest", OurVersion());
    }
}

// ------------------------------------------------------------ install
// Like Dolphin's updater: the hub compares the release's list of files with the program's
// own, downloads only the files that changed (their parts of the release's zip), checks each
// against its SHA-256 and writes a plan; RecompArch-Updater (tools/recomparch_updater) carries
// out the plan once the hub has quit, and undoes it if a step fails.

}   // namespace
update::Lock g_updateLock;   // (tools/update_test lets go of it where this process would have ended)
namespace
{
fs::path FromU8(const std::string& s) { return fs::path(std::u8string(s.begin(), s.end())); }
fs::path WorkDir() { return Platform_ExeDir() / "update"; }

std::string Sha256Of(const std::string& data)
{
    Sha256 s;
    s.Add((const uint8_t*)data.data(), data.size());
    return s.Hex();
}

// ---- the release's zip, read in parts
uint16_t U16(const uint8_t* p) { return (uint16_t)(p[0] | p[1] << 8); }
uint32_t U32(const uint8_t* p) { return (uint32_t)U16(p) | (uint32_t)U16(p + 2) << 16; }
uint64_t U64(const uint8_t* p) { return (uint64_t)U32(p) | (uint64_t)U32(p + 4) << 32; }

struct ZipPart
{
    uint64_t begin = 0, end = 0;   // its local header to the next file's (or the directory)
};

// The zip's central directory (where each file is in it), read from its end: path (without
// the zip's top folder) -> its part of the zip
bool ReadZipDirectory(const std::string& url, uint64_t zipSize, std::map<std::string, ZipPart>& out, std::string& error)
{
    uint64_t tailLen = std::min<uint64_t>(zipSize, 128 * 1024);
    std::string tail;
    if (!FetchRange(url, zipSize - tailLen, zipSize - 1, tail, error)) return false;
    const uint8_t* t = (const uint8_t*)tail.data();
    // the end record (the last one: a comment after it is at most 64 KB)
    size_t at = std::string::npos;
    for (size_t i = tail.size() >= 22 ? tail.size() - 22 : 0; i != (size_t)-1 && i + 22 <= tail.size(); i--)
        if (U32(t + i) == 0x06054b50)
        {
            at = i;
            break;
        }
    if (at == std::string::npos)
    {
        error = "the release's zip has no directory";
        return false;
    }
    uint64_t dirSize = U32(t + at + 12), dirOffset = U32(t + at + 16);
    if ((dirSize == 0xFFFFFFFF || dirOffset == 0xFFFFFFFF || U16(t + at + 10) == 0xFFFF) && at >= 20 &&
        U32(t + at - 20) == 0x07064b50)
    {
        // zip64: the locator points at the zip64 end record
        uint64_t rec = U64(t + at - 20 + 8);
        uint64_t base = zipSize - tailLen;
        std::string r;
        // (compared without adding to rec: a huge value would wrap and pass, and substr would
        // then throw on the updater's thread)
        if (rec >= base && zipSize >= 56 && rec <= zipSize - 56)
            r = tail.substr((size_t)(rec - base), 56);
        else if (!FetchRange(url, rec, rec + 55, r, error))
            return false;
        const uint8_t* z = (const uint8_t*)r.data();
        if (r.size() < 56 || U32(z) != 0x06064b50)
        {
            error = "the release's zip has a damaged directory";
            return false;
        }
        dirSize = U64(z + 40);
        dirOffset = U64(z + 48);
    }
    // (no wrapping sum; the directory is read into memory: ours is under 1 MB)
    if (dirSize == 0 || dirSize > (64u << 20) || dirOffset > zipSize || dirSize > zipSize - dirOffset)
    {
        error = "the release's zip has a damaged directory";
        return false;
    }
    std::string dir;
    if (!FetchRange(url, dirOffset, dirOffset + dirSize - 1, dir, error)) return false;
    const uint8_t* d = (const uint8_t*)dir.data();
    std::vector<std::pair<uint64_t, std::string>> starts;
    size_t p = 0;
    while (p + 46 <= dir.size() && U32(d + p) == 0x02014b50)
    {
        uint16_t nameLen = U16(d + p + 28), extraLen = U16(d + p + 30), commentLen = U16(d + p + 32);
        if (p + 46 + nameLen + extraLen > dir.size()) break;
        uint64_t offset = U32(d + p + 42);
        if (offset == 0xFFFFFFFF)
        {
            // zip64 extra field (id 1): the sizes first when they are 0xFFFFFFFF, then the offset
            uint64_t usize = U32(d + p + 24), csize = U32(d + p + 20);
            size_t extraEnd = p + 46 + nameLen + extraLen;   // (inside dir: checked above)
            for (size_t e = p + 46 + nameLen; e + 4 <= extraEnd;)
            {
                uint16_t id = U16(d + e), len = U16(d + e + 2);
                if (e + 4 + len > extraEnd) break;   // (a field longer than the extra block: damaged)
                if (id == 1)
                {
                    size_t f = e + 4;
                    if (usize == 0xFFFFFFFF) f += 8;
                    if (csize == 0xFFFFFFFF) f += 8;
                    if (f + 8 <= e + 4 + len) offset = U64(d + f);
                }
                e += 4 + len;
            }
        }
        std::string name((const char*)d + p + 46, nameLen);
        starts.push_back({ offset, name });
        p += 46 + nameLen + extraLen + commentLen;
    }
    std::sort(starts.begin(), starts.end());
    for (size_t i = 0; i < starts.size(); i++)
    {
        std::string rel = SafeRelative(starts[i].second);
        size_t slash = rel.find('/');
        if (slash == std::string::npos) continue;   // (everything is under RecompArch/)
        rel = rel.substr(slash + 1);
        const ZipPart part = { starts[i].first, i + 1 < starts.size() ? starts[i + 1].first : dirOffset };
        // every file has bytes of its own, all before the directory (the sizes made from these
        // places are what is downloaded and read)
        if (part.begin >= part.end || part.end > dirOffset)
        {
            error = "the release's zip has a damaged directory";
            return false;
        }
        out[rel] = part;
    }
    if (out.empty())
    {
        error = "the release's zip lists no files";
        return false;
    }
    return true;
}

// A downloaded file, checked against the release's list and put in update/files/<path>
bool StageFile(const std::string& path, const std::string& data, const ListedFile& want, std::string& error)
{
    if (data.size() != want.size || Sha256Of(data) != want.sha256)
    {
        error = std::format("{} doesn't match the release's list of files (the download may be damaged); try again", path);
        return false;
    }
    fs::path file = WorkDir() / "files" / FromU8(path);
    std::error_code ec;
    fs::create_directories(file.parent_path(), ec);
    {
        // (opened by path: wide names on Windows, so any name works)
        std::ofstream f(file, std::ios::binary | std::ios::trunc);
        if (!f)
        {
            error = "cannot write " + U8(file);
            return false;
        }
        f.write(data.data(), (std::streamsize)data.size());
        f.close();
        if (!f)
        {
            error = "cannot write " + U8(file);
            return false;
        }
    }
#ifndef _WIN32
    chmod(file.c_str(), want.exec ? 0755 : 0644);
#endif
    return true;
}

// Stages the wanted files a zip reader holds (each under the zip's top folder) that aren't
// staged yet
bool StageFromArchive(archive* a, const std::map<std::string, ListedFile>& want, std::set<std::string>& staged,
                      std::string& error)
{
    archive_entry* entry = nullptr;
    for (;;)
    {
        int r = archive_read_next_header(a, &entry);
        if (r != ARCHIVE_OK && r != ARCHIVE_WARN) break;
        const char* raw = archive_entry_pathname_utf8(entry);
        if (!raw) raw = archive_entry_pathname(entry);
        std::string name = SafeRelative(raw ? raw : "");
        size_t slash = name.find('/');
        if (slash == std::string::npos || archive_entry_filetype(entry) != AE_IFREG) continue;
        name = name.substr(slash + 1);   // (without the top folder)
        auto it = want.find(name);
        if (it == want.end() || staged.count(name)) continue;
        std::string data;
        std::vector<char> buf(64 * 1024);
        for (;;)
        {
            la_ssize_t got = archive_read_data(a, buf.data(), buf.size());
            if (got < 0)
            {
                const char* why = archive_error_string(a);
                error = std::format("cannot unpack {}: {}", name, why ? why : "?");
                return false;
            }
            if (got == 0) break;
            data.append(buf.data(), (size_t)got);
            if (data.size() > it->second.size) break;   // (not the listed file: StageFile says so)
        }
        if (!StageFile(name, data, it->second, error)) return false;
        staged.insert(name);
    }
    return true;
}

// Downloads the changed files that aren't staged yet from one source's zip into update/files,
// each checked against the release's list. False (error) when one of them couldn't be had from
// there; the ones that were right stay staged, for the next source to go on from.
bool DownloadChanged(const std::string& zipUrl, const UpdateInfo& info, const std::map<std::string, ListedFile>& needed,
                     std::set<std::string>& staged, std::string& error)
{
    auto no = [&](const std::string& why) {
        error = why;
        return false;
    };
    std::error_code ec;
    // where each changed file is in the release's zip
    std::map<std::string, ZipPart> parts;
    if (!ReadZipDirectory(zipUrl, info.zipSize, parts, error)) return false;
    std::vector<std::pair<std::string, ZipPart>> wanted;
    for (const auto& [path, entry] : needed)
    {
        if (staged.count(path)) continue;   // (right already, from a source before this one)
        auto it = parts.find(path);
        if (it == parts.end()) return no(std::format("the release's zip doesn't have {}", path));
        wanted.push_back(*it);
    }
    // parts close together are downloaded as one range
    std::sort(wanted.begin(), wanted.end(), [](const auto& x, const auto& y) { return x.second.begin < y.second.begin; });
    std::vector<ZipPart> ranges;
    for (const auto& [path, part] : wanted)
    {
        if (!ranges.empty() && part.begin <= ranges.back().end + 256 * 1024)
            ranges.back().end = std::max(ranges.back().end, part.end);
        else
            ranges.push_back(part);
    }
    uint64_t bytes = 0;
    for (const ZipPart& r : ranges) bytes += r.end - r.begin;
    // the whole zip when the parts would be many requests or most of it anyway (test aid:
    // RECOMP_UPDATE_WHOLE=1 always)
    bool whole = ranges.size() > 200 || bytes > info.zipSize / 10 * 6 || getenv("RECOMP_UPDATE_WHOLE") != nullptr;
    uint64_t download = whole ? info.zipSize : bytes;
    {
        std::lock_guard lk(s_mutex);
        s_info.changedFiles = (int)needed.size();
        s_info.downloadBytes = download;
        s_progress.done = 0;
        s_progress.total = download;
        s_state = UpdateState::Downloading;
        s_error.clear();
    }

    if (whole)
    {
        fs::path zip = WorkDir() / "package.zip";
        if (!FetchFile(zipUrl, zip, error, &s_progress, info.zipSize)) return false;
        if (info.zipSha256.empty()) return no("the release gives no checksum for its zip; try again later");
        if (HashOf(zip) != info.zipSha256) return no("the downloaded zip doesn't match its checksum");
        archive* a = archive_read_new();
        archive_read_support_format_zip(a);
#ifdef _WIN32
        int opened = archive_read_open_filename_w(a, zip.c_str(), 64 * 1024);
#else
        int opened = archive_read_open_filename(a, zip.c_str(), 64 * 1024);
#endif
        bool ok = opened == ARCHIVE_OK && StageFromArchive(a, needed, staged, error);
        archive_read_free(a);
        fs::remove(zip, ec);
        if (opened != ARCHIVE_OK) return no("cannot open the downloaded zip");
        if (!ok) return false;
    }
    else
    {
        for (const ZipPart& range : ranges)
        {
            std::string data;
            if (!FetchRange(zipUrl, range.begin, range.end - 1, data, error, &s_progress)) return false;
            // each changed file in this range, read from its own bytes of the zip
            for (const auto& [path, part] : wanted)
            {
                if (part.begin < range.begin || part.end > range.end) continue;
                error.clear();
                archive* a = archive_read_new();
                archive_read_support_format_zip_streamable(a);
                bool ok = archive_read_open_memory(a, data.data() + (part.begin - range.begin), (size_t)(part.end - part.begin)) ==
                              ARCHIVE_OK &&
                          StageFromArchive(a, needed, staged, error);
                archive_read_free(a);
                if (!ok) return no(error.empty() ? std::string("cannot read the release's zip") : error);
            }
        }
    }
    for (const auto& [path, entry] : needed)
        if (!staged.count(path)) return no(std::format("{} wasn't in the downloaded files", path));
    return true;
}

// Downloads the update's changed files into update/files and writes update/plan.txt for
// RecompArch-Updater (then Ready)
void InstallWorker(UpdateInfo info)
{
    s_progress.done = 0;
    s_progress.total = 0;
    s_progress.cancel = false;
    Set(UpdateState::Preparing);

    // every way of failing: logged, and shown ("canceled" when the player stopped it)
    auto fail = [](const std::string& why) {
        LOG_WARN("update: {}", why);
        g_updateLock.Drop();
        Set(UpdateState::Failed, s_progress.cancel ? std::string("canceled") : why);
    };
    // only one program prepares an update here, and only when no other one is unfinished (the lock is
    // held until RecompArch-Updater takes over)
    if (!Updater_Unfinished().empty()) return fail(Updater_Unfinished());
    const update::Lock::State lock = g_updateLock.Take(Platform_ExeDir(), false);
    if (lock == update::Lock::State::Impossible) return fail("cannot write to " + U8(Platform_ExeDir()));
    if (lock != update::Lock::State::Ours) return fail("another RecompArch is installing an update; close it first");
    if (update::JournalThere(Platform_ExeDir())) return fail("another update hasn't been finished: start RecompArch again");
    std::error_code ec;
    fs::remove_all(WorkDir(), ec);
    fs::create_directories(WorkDir() / "files", ec);

    // the release's list of files, checked against its checksum (signed, or GitHub's), from the
    // first place that gives the right one
    std::string listText, error;
    if (info.filesSha256.empty()) return fail("the release gives no checksum for its list of files; try again later");
    bool haveList = false;
    for (const UpdateSource& source : info.sources)
    {
        listText.clear();
        error.clear();
        haveList = Fetch(source.filesUrl, listText, error);
        if (haveList && Sha256Of(listText) != info.filesSha256)
        {
            haveList = false;
            error = "the release's list of files doesn't match its checksum";
        }
        if (haveList || s_progress.cancel) break;
        LOG_WARN("update: {}: {}", source.filesUrl, error);
    }
    if (!haveList) return fail(error);
    std::map<std::string, ListedFile> files, own;
    if (!ParseList(listText, files)) return fail("the release's list of files can't be read");

    // the installed program's own list (none, or unreadable: every file is compared by its content)
    fs::path root = Platform_ExeDir();
    std::string ownText;
    {
        std::ifstream f(root / kListFile, std::ios::binary);
        ownText.assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
    }
    if (!ownText.empty() && !ParseList(ownText, own)) own.clear();

    // which files changed, and the plan's steps for them
    std::map<std::string, ListedFile> needed;
    std::vector<std::string> plan;
    for (const auto& [path, want] : files)
    {
        fs::path target = root / FromU8(path);
        bool isFile = fs::is_regular_file(target, ec);
        auto old = own.find(path);
        if (isFile && old != own.end() && old->second.sha256 == want.sha256)
        {
            // the same file as installed (a shader key list grows as it is used: its size doesn't count)
            if (IsKeyList(path)) continue;
            uint64_t size = fs::file_size(target, ec);
            if (!ec && size == want.size) continue;
        }
        if (isFile && old == own.end())
        {
            // not in the program's list: compared by its content
            uint64_t size = fs::file_size(target, ec);
            if (!ec && size == want.size && HashOf(target) == want.sha256) continue;
        }
        needed[path] = want;
        // a key list is appended to only over a regular file (nothing, or a directory: put)
        bool append = IsKeyList(path) && fs::is_regular_file(target, ec);
        plan.push_back((append ? "append\t" : "put\t") + path);
    }
    size_t removals = 0;
    for (const auto& [path, entry] : own)
        if (!files.count(path) && fs::exists(root / FromU8(path), ec))
        {
            plan.push_back("remove\t" + path);
            removals++;
        }
    LOG_INFO("update: {} of {} files changed, {} to remove", needed.size(), files.size(), removals);

    std::set<std::string> staged;
    if (!needed.empty())
    {
        bool complete = false;
        for (const UpdateSource& source : info.sources)
        {
            error.clear();
            complete = DownloadChanged(source.zipUrl, info, needed, staged, error);
            if (complete || s_progress.cancel) break;
            LOG_WARN("update: {}: {} ({} of {} files are right)", source.zipUrl, error, staged.size(), needed.size());
        }
        if (!complete) return fail(error);
    }

    // the new list goes in last, so the program knows its files after the update (a failed write
    // isn't fatal: it is only logged, and the plan still puts the list)
    Set(UpdateState::Preparing);
    fs::path listFile = WorkDir() / "files" / kListFile;
    {
        std::ofstream f(listFile, std::ios::binary | std::ios::trunc);
        f.write(listText.data(), (std::streamsize)listText.size());
        f.close();
        if (!f) LOG_WARN("update: cannot write {}", U8(listFile));
    }
    plan.push_back(std::string("put\t") + kListFile);

    // the plan for RecompArch-Updater (tools/recomparch_updater)
    fs::path planFile = WorkDir() / "plan.txt";
    {
        std::ofstream f(planFile, std::ios::binary | std::ios::trunc);
        f << "recomparch-update 1\n";
        f << "version\t" << info.version << '\n';
        f << "start\t" << U8(Platform_ExePath().filename()) << '\n';
        for (const std::string& line : plan) f << line << '\n';
        f.close();
        if (!f) return fail("cannot write " + U8(planFile));
    }
    LOG_INFO("update: {} is ready to install ({} steps)", info.version, plan.size());
    Set(UpdateState::Ready);
}

// ---- at the hub's start
constexpr const char* kSafe = " Your games, settings and saves aren't touched.";
constexpr const char* kByHand = " Download the release from its page and unpack it over RecompArch's folder.";

long OwnPid()
{
#ifdef _WIN32
    return (long)GetCurrentProcessId();
#else
    return (long)getpid();   // (Linux: the updater takes this process's place, same id)
#endif
}

// Starts RecompArch-Updater to finish the update that was cut off (the lock is ours), and ends this program.
// Returns only when that isn't possible, with the reason
std::string StartFinishing(update::Journal& j)
{
    const fs::path root = Platform_ExeDir(), updater = root / update::kOurFolder / kUpdaterFile;
    std::string error;
    if (HashOf(updater) != j.updater) return "the program that finishes it is missing or damaged." + std::string(kByHand);
    j.tries++;
    if (!update::WriteJournal(root, j)) return "nothing can be written to " + U8(root) + " (is the disk full?).";
    LOG_INFO("update: the update to {} was cut off: starting {} (try {})", j.version, U8(updater), j.tries);
    if (Platform_ExecProgram(updater, { "--dir", U8(root), "--pid", std::to_string(OwnPid()), "--finish" }, root, error)) return {};
    return "the program that finishes it can't be started (" + error + ")." + kByHand;
}

// A message for the player about an update: shown in its window
std::string ShowFailed(const std::string& version, const std::string& shown)
{
    LOG_WARN("update: {}", shown);
    Set(UpdateState::Failed, shown);
    std::lock_guard lk(s_mutex);
    s_info = {};
    s_info.version = version;
    return shown;
}
}   // namespace

bool Updater_IsReleaseBuild()
{
    int v[3];
    return ParseVersion(OurVersion(), v);
}

void Updater_StartCheck(bool manual)
{
    if (s_busy.exchange(true)) return;
    Set(UpdateState::Checking);
    std::thread([manual] {
        // (a last resort: anything unexpected in an answer fails the check, not the program)
        try { CheckWorker(manual); }
        catch (const std::exception& e) { Set(UpdateState::Failed, std::string("the update check failed: ") + e.what()); }
        s_busy = false;
    }).detach();
}

UpdateState Updater_State()
{
    std::lock_guard lk(s_mutex);
    return s_state;
}

UpdateInfo Updater_Info()
{
    std::lock_guard lk(s_mutex);
    return s_info;
}

std::string Updater_Error()
{
    std::lock_guard lk(s_mutex);
    return s_error;
}

bool Updater_NeedsAttention()
{
    std::lock_guard lk(s_mutex);
    return s_attention && s_state == UpdateState::Failed;
}

float Updater_Progress()
{
    uint64_t total = s_progress.total;
    return total ? (float)((double)s_progress.done / (double)total) : -1.0f;
}

void Updater_StartInstall()
{
    if (Updater_State() != UpdateState::Available || Updater_Info().sources.empty() || s_busy.exchange(true)) return;
    UpdateInfo info = Updater_Info();
    std::thread([info] {
        try { InstallWorker(info); }
        catch (const std::exception& e) { Set(UpdateState::Failed, std::string("the update failed: ") + e.what()); }
        s_busy = false;
    }).detach();
}

void Updater_Cancel() { s_progress.cancel = true; }

bool Updater_FinishAndRestart(std::string& error)
{
    if (Updater_State() != UpdateState::Ready)
    {
        error = "no update is ready";
        return false;
    }
    // a copy of the updater runs (the new release's, if it has one), so the real one can be
    // replaced too
    fs::path root = Platform_ExeDir(), work = WorkDir();
    fs::path from = work / "files" / kUpdaterFile;
    std::error_code ec;
    if (!fs::exists(from, ec)) from = root / kUpdaterFile;
    fs::path run = work / "run" / kUpdaterFile;
    fs::create_directories(run.parent_path(), ec);
    fs::copy_file(from, run, fs::copy_options::overwrite_existing, ec);
    if (ec)
    {
        error = kUpdaterFile + std::string(" is missing (") + ec.message() + "): download the release from its page";
        return false;
    }
    LOG_INFO("update: starting {} to finish {}", U8(run), Updater_Info().version);
    // starts it and ends this process (returns only if it couldn't be started)
    return Platform_ExecProgram(run, { "--dir", U8(root), "--pid", std::to_string(OwnPid()) }, root, error);
}

bool Updater_AtStart()
{
    using State = update::Lock::State;
    const fs::path root = Platform_ExeDir();
    std::error_code ec;
    s_unfinished.clear();
    s_canPutBack = false;
    if (!fs::exists(root / update::kOurFolder, ec)) return true;
    // an updater at work starts this program itself when it is done (it may be about to)
    State state = g_updateLock.Take(root, false);
    for (int i = 0; i < 30 && state == State::Updater; i++)
    {
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
        state = g_updateLock.Take(root, false);
    }
    if (state == State::Updater) return false;
    if (!update::JournalThere(root)) g_updateLock.Drop();
    // (another hub that prepares an update looked at the journal itself)
    if (state == State::Hub || !update::JournalThere(root)) return true;

    update::Journal j;
    std::string why;
    if (state == State::Impossible) why = "nothing can be written to " + U8(root) + ".";
    else if (!update::ReadJournal(root, j)) why = update::WholeRelease(root) ? "" : std::string("its notes can't be read.") + kByHand;
    else if (const update::View v = update::LookAt(root, j); !update::Settled(root, j, v))
    {
        s_canPutBack = v.canOld;
        if (!v.canNew && !v.canOld) why = std::string("files it needs are missing or damaged.") + kByHand;
        else if (j.tries >= 3) why = "finishing it didn't work three times.";
        else if (why = StartFinishing(j); why.empty()) return true;
    }
    if (!why.empty()) s_unfinished = "An update was cut off, and " + why + kSafe;
    g_updateLock.Drop();
    return true;
}

std::string Updater_Unfinished() { return s_unfinished; }
bool Updater_CanPutBack() { return s_canPutBack; }

bool Updater_Finish(bool install, std::string& error)
{
    const fs::path root = Platform_ExeDir();
    update::Journal j;
    if (g_updateLock.Take(root, false) != update::Lock::State::Ours) error = "another RecompArch is installing an update";
    else if (!update::ReadJournal(root, j)) error = "the notes of the update can't be read";
    else
    {
        j.tries = 0;
        if (!install)
        {
            j.forwards = j.finished = false;
            j.why = "you chose not to install it";
        }
        error = StartFinishing(j);
        if (error.empty()) return true;
    }
    g_updateLock.Drop();
    return false;
}

std::string Updater_CleanUp()
{
    if (!s_unfinished.empty()) return ShowFailed("the update", s_unfinished);
    const fs::path root = Platform_ExeDir(), work = WorkDir();
    std::error_code ec;
    if (!fs::exists(work, ec) && !fs::exists(root / update::kOurFolder, ec)) return {};
    if (g_updateLock.Take(root, false) != update::Lock::State::Ours) return {};   // (somebody else is at it)

    // what RecompArch-Updater did last time: its journal says it, or, when it never began, update/result.txt
    std::string shown, said;
    auto putBack = [&](const std::string& version, const std::string& why) {
        shown = ShowFailed(version, "The update didn't install (" + why + "). RecompArch is as it was before.");
    };
    if (std::ifstream f(work / "result.txt", std::ios::binary); f) std::getline(f, said);
    update::Journal j;
    if (update::ReadJournal(root, j))
    {
        const update::View v = update::LookAt(root, j);   // (once more, before the copies go)
        if (!update::Settled(root, j, v))
        {
            g_updateLock.Drop();
            return {};
        }
        if (v.allNew)
        {
            LOG_INFO("update: RecompArch-Updater installed {}", j.version);
            std::lock_guard lk(s_mutex);
            s_installed = j.version;
            s_wasCutOff = j.tries > 0;
        }
        else if (v.allOld) putBack(j.version, j.why);
        else LOG_INFO("update: the update to {} was cut off, and another release has been put here since", j.version);
    }
    else if (said.starts_with("failed\t")) putBack("the update", said.substr(7));
    // (the updater's copy may still be ending: a few tries)
    for (int i = 0; i < 10; i++)
    {
        fs::remove_all(work, ec);
        if (!ec) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
    }
    if (ec) LOG_WARN("update: cannot remove {} yet: {}", U8(work), ec.message());
    update::ClearUp(root);
    g_updateLock.Drop();
    return shown;
}

std::string Updater_JustInstalled()
{
    std::lock_guard lk(s_mutex);
    return s_installed;
}

bool Updater_WasCutOff()
{
    std::lock_guard lk(s_mutex);
    return s_wasCutOff;
}
