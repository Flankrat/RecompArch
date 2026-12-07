// SPDX-License-Identifier: GPL-2.0-only
// Updates from GitHub releases (updater.h).
#include "updater.h"
#include "../log.h"
#include "../net/http.h"
#include "../platform/compat.h"
#include "../platform/platform.h"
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
// where the releases are (the project's own repository)
constexpr const char* kReleasesApi = "https://api.github.com/repos/Flankrat/RecompArch/releases?per_page=20";

// A release's files for this platform (tools/make_update_files.py, called by
// tools/package_all.ps1 -Publish -Hub and tools/package_linux_hub.sh): the list of the
// program's files with their SHA-256, and a zip with each file stored on its own, from which
// only the changed files are downloaded
#if defined(_WIN32)
constexpr const char* kFilesSuffix = "-windows-x64-files.json";
constexpr const char* kZipSuffix = "-windows-x64.zip";
constexpr const char* kUpdaterName = "RecompArch-Updater.exe";
#else
constexpr const char* kFilesSuffix = "-linux-x86_64-files.json";
constexpr const char* kZipSuffix = "-linux-x86_64-update.zip";
constexpr const char* kUpdaterName = "RecompArch-Updater";
#endif
constexpr const char* kOwnList = "update_files.json";   // an installed program's list of its files

std::mutex s_mutex;
UpdateState s_state = UpdateState::Idle;
UpdateInfo s_info;
std::string s_error;
std::string s_installed;   // the version RecompArch-Updater installed at this start
HttpProgress s_progress;
std::atomic<bool> s_busy{ false };

void Set(UpdateState st, const std::string& error = {})
{
    std::lock_guard lk(s_mutex);
    s_state = st;
    s_error = error;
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
std::string U8(const fs::path& p)
{
    std::u8string u = p.u8string();
    return std::string(u.begin(), u.end());
}

// the version this build is (test aid: RECOMP_UPDATE_AS=<version> pretends another, to try an
// update in a development build)
std::string OurVersion()
{
    const char* as = getenv("RECOMP_UPDATE_AS");
    return as && *as ? as : g_version;
}

bool IsCommit(const std::string& s) { return s.size() == 40 && s.find_first_not_of("0123456789abcdef") == std::string::npos; }

// ------------------------------------------------------------ SHA-256 (FIPS 180-4), to check the download
struct Sha256
{
    uint32_t h[8] = { 0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19 };
    uint8_t buf[64];
    size_t used = 0;
    uint64_t bits = 0;
    static uint32_t R(uint32_t x, int n) { return (x >> n) | (x << (32 - n)); }
    void Block(const uint8_t* p)
    {
        static const uint32_t k[64] = {
            0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5, 0xd807aa98, 0x12835b01,
            0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174, 0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc,
            0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da, 0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147,
            0x06ca6351, 0x14292967, 0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
            0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070, 0x19a4c116, 0x1e376c08,
            0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3, 0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208,
            0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2 };
        uint32_t w[64];
        for (int i = 0; i < 16; i++) w[i] = (uint32_t)p[i * 4] << 24 | p[i * 4 + 1] << 16 | p[i * 4 + 2] << 8 | p[i * 4 + 3];
        for (int i = 16; i < 64; i++)
        {
            uint32_t s0 = R(w[i - 15], 7) ^ R(w[i - 15], 18) ^ (w[i - 15] >> 3);
            uint32_t s1 = R(w[i - 2], 17) ^ R(w[i - 2], 19) ^ (w[i - 2] >> 10);
            w[i] = w[i - 16] + s0 + w[i - 7] + s1;
        }
        uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4], f = h[5], g = h[6], hh = h[7];
        for (int i = 0; i < 64; i++)
        {
            uint32_t t1 = hh + (R(e, 6) ^ R(e, 11) ^ R(e, 25)) + ((e & f) ^ (~e & g)) + k[i] + w[i];
            uint32_t t2 = (R(a, 2) ^ R(a, 13) ^ R(a, 22)) + ((a & b) ^ (a & c) ^ (b & c));
            hh = g; g = f; f = e; e = d + t1; d = c; c = b; b = a; a = t1 + t2;
        }
        h[0] += a; h[1] += b; h[2] += c; h[3] += d; h[4] += e; h[5] += f; h[6] += g; h[7] += hh;
    }
    void Add(const uint8_t* p, size_t n)
    {
        bits += (uint64_t)n * 8;
        while (n)
        {
            size_t take = std::min(n, 64 - used);
            memcpy(buf + used, p, take);
            used += take;
            p += take;
            n -= take;
            if (used == 64) { Block(buf); used = 0; }
        }
    }
    std::string Hex()
    {
        uint64_t total = bits;
        uint8_t pad = 0x80;
        Add(&pad, 1);
        uint8_t zero = 0;
        while (used != 56) Add(&zero, 1);
        uint8_t len[8];
        for (int i = 0; i < 8; i++) len[i] = (uint8_t)(total >> (56 - 8 * i));
        Add(len, 8);
        std::string out;
        for (uint32_t v : h) out += std::format("{:08x}", v);
        return out;
    }
};

bool FileSha256(const fs::path& file, std::string& hex)
{
    std::ifstream f(file, std::ios::binary);
    if (!f) return false;
    Sha256 s;
    std::vector<char> buf(1 << 20);
    while (f)
    {
        f.read(buf.data(), (std::streamsize)buf.size());
        s.Add((const uint8_t*)buf.data(), (size_t)f.gcount());
    }
    hex = s.Hex();
    return true;
}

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

bool FetchFile(const std::string& url, const fs::path& file, std::string& error, HttpProgress* progress)
{
    if (!IsLocal(url)) return Http_Download(url, file, error, progress);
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

// What changed in one release, from its notes: the "## New in <version>" section. Releases up
// to 0.1.27 put a description of the program and every earlier version's changes in their
// notes too; only that release's own section is a changelog. Notes without one (later
// releases hold only it) are taken whole.
std::string OwnChanges(const std::string& notes, const std::string& tag)
{
    std::string ver = tag.starts_with("v") ? tag.substr(1) : tag;
    size_t at = notes.find("## New in " + ver);
    if (at == std::string::npos) return notes;
    size_t end = notes.find("\n## ", at + 1);   // the next section
    std::string s = notes.substr(at, end == std::string::npos ? std::string::npos : end - at);
    while (!s.empty() && (s.back() == '\n' || s.back() == '\r' || s.back() == ' ')) s.pop_back();
    return s;
}

// ------------------------------------------------------------ check
void CheckWorker(bool manual)
{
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
            best.zipName = JStr(*zip, "name");
            best.zipUrl = JStr(*zip, "browser_download_url");
            best.zipSize = JU64(*zip, "size");
            best.zipSha256 = digest(*zip);
            best.filesUrl = JStr(*files, "browser_download_url");
            best.filesSha256 = digest(*files);
        }
        best.sameVersion = cmp == 0;
    }
    (void)manual;
    std::sort(changes.begin(), changes.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
    for (const auto& [v, text] : changes)
        if (!text.empty()) best.notes += (best.notes.empty() ? "" : "\n\n") + text;
    std::lock_guard lk(s_mutex);
    if (found)
    {
        s_info = best;
        s_state = UpdateState::Available;
        LOG_INFO("update check: {} is available{}{}", best.version, best.sameVersion ? " (a rebuilt release)" : "",
                 best.filesUrl.empty() ? " (no update files: only from its page)" : "");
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

// A path from a list or a zip as a relative path with /, or "" for one that would leave the folder
std::string SafeRelative(const std::string& name)
{
    if (name.empty()) return {};
    std::string s = name;
    for (char& c : s)
        if (c == '\\') c = '/';
    if (s[0] == '/' || s.find(':') != std::string::npos) return {};
    std::string out;
    size_t pos = 0;
    while (pos <= s.size())
    {
        size_t next = s.find('/', pos);
        std::string part = s.substr(pos, next == std::string::npos ? std::string::npos : next - pos);
        if (part == "..") return {};
        if (!part.empty() && part != ".") out += (out.empty() ? "" : "/") + part;
        if (next == std::string::npos) break;
        pos = next + 1;
    }
    return out;
}

fs::path FromU8(const std::string& s) { return fs::path(std::u8string(s.begin(), s.end())); }
fs::path WorkDir() { return Platform_ExeDir() / "update"; }

std::string Sha256Of(const std::string& data)
{
    Sha256 s;
    s.Add((const uint8_t*)data.data(), data.size());
    return s.Hex();
}

struct FileEntry
{
    uint64_t size = 0;
    std::string sha256;
    bool exec = false;   // Linux: a program or library (made runnable when staged)
};

// A list of files (tools/make_update_files.py): path -> size and SHA-256
bool ParseList(const std::string& text, std::map<std::string, FileEntry>& out)
{
    nlohmann::json j = nlohmann::json::parse(text, nullptr, false);
    if (!j.is_object() || !j.contains("files") || !j.at("files").is_array()) return false;
    for (const auto& f : j.at("files"))
    {
        if (!f.is_object()) return false;
        std::string path = SafeRelative(JStr(f, "path"));
        if (path.empty()) return false;
        out[path] = { JU64(f, "size"), JStr(f, "sha256"), JBool(f, "exec") };
    }
    return !out.empty();
}

bool IsKeyList(const std::string& path) { return path.starts_with("shadercache/") && path.ends_with("_keys.bin"); }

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
    if (dirSize == 0 || dirOffset > zipSize || dirSize > zipSize - dirOffset)   // (no wrapping sum)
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
        out[rel] = { starts[i].first, i + 1 < starts.size() ? starts[i + 1].first : dirOffset };
    }
    if (out.empty())
    {
        error = "the release's zip lists no files";
        return false;
    }
    return true;
}

// Writes data to update/files/<path> after checking it against the list
bool StageFile(const std::string& path, const std::string& data, const FileEntry& want, std::string& error)
{
    if (data.size() != want.size || Sha256Of(data) != want.sha256)
    {
        error = path + " doesn't match the release's list (the download may be damaged): try again";
        return false;
    }
    fs::path out = WorkDir() / "files" / FromU8(path);
    std::error_code ec;
    fs::create_directories(out.parent_path(), ec);
    FILE* f = _wfopen(out.c_str(), L"wb");
    if (!f || fwrite(data.data(), 1, data.size(), f) != data.size())
    {
        if (f) fclose(f);
        error = "cannot write " + U8(out);
        return false;
    }
    fclose(f);
#ifndef _WIN32
    chmod(out.c_str(), want.exec ? 0755 : 0644);   // (the programs stay runnable)
#endif
    return true;
}

// Reads the files of an archive (a whole zip on disk, or parts of one in memory) and stages
// the wanted ones
bool StageFromArchive(archive* a, const std::map<std::string, FileEntry>& want, std::set<std::string>& staged,
                      std::string& error)
{
    archive_entry* e = nullptr;
    int r;
    std::string data;
    std::vector<char> buf(1 << 16);
    while ((r = archive_read_next_header(a, &e)) == ARCHIVE_OK || r == ARCHIVE_WARN)
    {
        const char* n = archive_entry_pathname_utf8(e) ? archive_entry_pathname_utf8(e) : archive_entry_pathname(e);
        std::string rel = SafeRelative(n ? n : "");
        size_t slash = rel.find('/');
        if (slash == std::string::npos || archive_entry_filetype(e) != AE_IFREG) continue;
        rel = rel.substr(slash + 1);
        auto it = want.find(rel);
        if (it == want.end() || staged.count(rel)) continue;
        data.clear();
        la_ssize_t got;
        while ((got = archive_read_data(a, buf.data(), buf.size())) > 0) data.append(buf.data(), (size_t)got);
        if (got < 0)
        {
            error = "cannot unpack " + rel + ": " + (archive_error_string(a) ? archive_error_string(a) : "?");
            return false;
        }
        if (!StageFile(rel, data, it->second, error)) return false;
        staged.insert(rel);
    }
    return true;
}

void InstallWorker(UpdateInfo info)
{
    s_progress.done = 0;
    s_progress.total = 0;
    s_progress.cancel = false;
    Set(UpdateState::Preparing);
    fs::path root = Platform_ExeDir(), work = WorkDir();
    std::error_code ec;
    fs::remove_all(work, ec);
    fs::create_directories(work / "files", ec);
    auto fail = [](const std::string& e) {
        LOG_WARN("update: {}", e);
        Set(UpdateState::Failed, s_progress.cancel ? "canceled" : e);
    };
    // the release's list of files (checked against GitHub's SHA-256 of it)
    std::string listText, error;
    if (!Fetch(info.filesUrl, listText, error)) return fail(error);
    // Without GitHub's checksum nothing vouches for the list, and the list's own SHA-256s are
    // what every file is checked against: no update then (a missing checksum used to skip the
    // check, so it protected only when GitHub happened to give one)
    if (info.filesSha256.empty())
        return fail("GitHub gave no checksum for the release's list of files, so it can't be checked: try again later");
    if (Sha256Of(listText) != info.filesSha256)
        return fail("the release's list of files doesn't match GitHub's checksum: try again");
    std::map<std::string, FileEntry> newList, oldList;
    if (!ParseList(listText, newList)) return fail("the release's list of files couldn't be read");
    // the program's own list (the release it came from), if it has one
    {
        std::ifstream f(root / kOwnList, std::ios::binary);
        std::string text((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
        if (!text.empty() && !ParseList(text, oldList)) oldList.clear();
    }
    // what changed: a file the old list has with the same SHA-256 is left alone as long as it
    // is there with its size (an edited or damaged program file is fetched again; the shader
    // key lists grow as the player plays, so for them being there is enough); one the old list
    // doesn't have is compared with the file on disk
    std::vector<std::string> plan;
    std::map<std::string, FileEntry> need;
    for (const auto& [path, want] : newList)
    {
        fs::path target = root / FromU8(path);
        bool exists = fs::is_regular_file(target, ec);
        auto old = oldList.find(path);
        if (exists && old != oldList.end() && old->second.sha256 == want.sha256 &&
            (IsKeyList(path) || fs::file_size(target, ec) == want.size))
            continue;
        if (exists && old == oldList.end() && fs::file_size(target, ec) == want.size)
        {
            std::string hex;
            if (FileSha256(target, hex) && hex == want.sha256) continue;
        }
        need[path] = want;
        // the shader key lists grow as the player plays: the release's are added to them
        plan.push_back(std::string(IsKeyList(path) && exists ? "append\t" : "put\t") + path);
    }
    // files the program's release had that the new one doesn't
    for (const auto& [path, f] : oldList)
        if (!newList.count(path) && fs::exists(root / FromU8(path), ec)) plan.push_back("remove\t" + path);
    LOG_INFO("update: {} of {} files changed, {} to remove", need.size(), newList.size(),
             std::count_if(plan.begin(), plan.end(), [](const std::string& s) { return s.starts_with("remove"); }));

    // the changed files, out of the release's zip: their parts of it when that's less than
    // most of the zip, else the whole zip
    std::set<std::string> staged;
    if (!need.empty())
    {
        std::map<std::string, ZipPart> parts;
        if (!ReadZipDirectory(info.zipUrl, info.zipSize, parts, error)) return fail(error);
        struct Range
        {
            uint64_t begin, end;
        };
        std::vector<Range> ranges;
        std::vector<ZipPart> wanted;
        for (const auto& [path, f] : need)
        {
            auto it = parts.find(path);
            if (it == parts.end()) return fail(path + " is missing from the release's zip");
            wanted.push_back(it->second);
        }
        std::sort(wanted.begin(), wanted.end(), [](const ZipPart& a, const ZipPart& b) { return a.begin < b.begin; });
        uint64_t bytes = 0;
        for (const ZipPart& p : wanted)
        {
            // (neighbours less than 256 KB apart come in one request)
            if (!ranges.empty() && p.begin <= ranges.back().end + (256 << 10)) ranges.back().end = std::max(ranges.back().end, p.end);
            else ranges.push_back({ p.begin, p.end });
        }
        for (const Range& r : ranges) bytes += r.end - r.begin;
        // (test aid: RECOMP_UPDATE_WHOLE=1 always takes the whole zip)
        bool whole = ranges.size() > 200 || bytes > info.zipSize / 10 * 6 || getenv("RECOMP_UPDATE_WHOLE");
        {
            std::lock_guard lk(s_mutex);
            s_info.changedFiles = (int)need.size();
            s_info.downloadBytes = whole ? info.zipSize : bytes;
        }
        s_progress.total = whole ? info.zipSize : bytes;
        Set(UpdateState::Downloading);
        if (whole)
        {
            fs::path zip = work / "package.zip";
            if (!FetchFile(info.zipUrl, zip, error, &s_progress)) return fail(error);
            std::string hex;
            // (no checksum from GitHub: refused, as the list above)
            if (info.zipSha256.empty()) return fail("GitHub gave no checksum for the release's zip, so it can't be checked");
            if (!FileSha256(zip, hex) || hex != info.zipSha256)
                return fail("the download doesn't match the release (it may be damaged): try again");
            archive* a = archive_read_new();
            archive_read_support_format_zip(a);
#ifdef _WIN32
            int r = archive_read_open_filename_w(a, zip.c_str(), 1 << 16);
#else
            int r = archive_read_open_filename(a, zip.c_str(), 1 << 16);
#endif
            bool ok = r == ARCHIVE_OK && StageFromArchive(a, need, staged, error);
            if (r != ARCHIVE_OK) error = "cannot open the release's zip";
            archive_read_free(a);
            fs::remove(zip, ec);
            if (!ok) return fail(error);
        }
        else
            for (const Range& rg : ranges)
            {
                std::string data;
                if (!FetchRange(info.zipUrl, rg.begin, rg.end - 1, data, error, &s_progress)) return fail(error);
                // each file's part (its local header and data) read on its own, as a zip read
                // from the start (libarchive's streaming zip reader)
                for (const ZipPart& p : wanted)
                {
                    if (p.begin < rg.begin || p.end > rg.end) continue;
                    archive* a = archive_read_new();
                    archive_read_support_format_zip_streamable(a);
                    bool ok = archive_read_open_memory(a, data.data() + (p.begin - rg.begin), (size_t)(p.end - p.begin)) == ARCHIVE_OK &&
                              StageFromArchive(a, need, staged, error);
                    archive_read_free(a);
                    if (!ok) return fail(error.empty() ? "cannot read the release's zip" : error);
                }
            }
        for (const auto& [path, f] : need)
            if (!staged.count(path)) return fail(path + " wasn't in the release's zip");
    }
    Set(UpdateState::Preparing);
    // the new list becomes the program's own
    {
        fs::path out = work / "files" / kOwnList;
        std::ofstream f(out, std::ios::binary);
        f << listText;
        plan.push_back(std::string("put\t") + kOwnList);
    }
    // the plan for RecompArch-Updater
    {
        std::ofstream f(work / "plan.txt", std::ios::binary);
        f << "recomparch-update 1\nversion\t" << info.version << "\nstart\t" << U8(Platform_ExePath().filename()) << "\n";
        for (const std::string& l : plan) f << l << "\n";
        if (!f) return fail("cannot write " + U8(work / "plan.txt"));
    }
    LOG_INFO("update: {} is ready ({} changes); RecompArch-Updater finishes it at the restart", info.version, plan.size());
    Set(UpdateState::Ready);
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

float Updater_Progress()
{
    uint64_t total = s_progress.total;
    return total ? (float)((double)s_progress.done / (double)total) : -1.0f;
}

void Updater_StartInstall()
{
    if (Updater_State() != UpdateState::Available || Updater_Info().filesUrl.empty() || s_busy.exchange(true)) return;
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
    fs::path from = work / "files" / kUpdaterName;
    std::error_code ec;
    if (!fs::exists(from, ec)) from = root / kUpdaterName;
    fs::path run = work / "run" / kUpdaterName;
    fs::create_directories(run.parent_path(), ec);
    fs::copy_file(from, run, fs::copy_options::overwrite_existing, ec);
    if (ec)
    {
        error = kUpdaterName + std::string(" is missing (") + ec.message() + "): download the release from its page";
        return false;
    }
#ifdef _WIN32
    long pid = (long)GetCurrentProcessId();
#else
    long pid = (long)getpid();   // (Linux: the updater takes this process's place, same id)
#endif
    LOG_INFO("update: starting {} to finish {}", U8(run), Updater_Info().version);
    // starts it and ends this process (returns only if it couldn't be started)
    return Platform_ExecProgram(run, { "--dir", U8(root), "--pid", std::to_string(pid) }, root, error);
}

std::string Updater_CleanUp()
{
    // what RecompArch-Updater did last time (update/result.txt), then the update folder goes
    fs::path work = WorkDir();
    std::error_code ec;
    if (!fs::exists(work, ec)) return {};
    std::string said;
    {
        std::ifstream f(work / "result.txt", std::ios::binary);
        std::getline(f, said);
    }
    std::string shown;
    if (said.starts_with("ok\t"))
    {
        LOG_INFO("update: RecompArch-Updater installed {}", said.substr(3));
        std::lock_guard lk(s_mutex);
        s_installed = said.substr(3);
    }
    else if (said.starts_with("failed\t"))
    {
        shown = "The update didn't install (" + said.substr(7) + "). RecompArch was put back as it was.";
        LOG_WARN("update: RecompArch-Updater failed: {}", said.substr(7));
        std::lock_guard lk(s_mutex);
        s_state = UpdateState::Failed;
        s_error = shown;
    }
    // (the updater's copy may still be ending: a few tries)
    for (int i = 0; i < 10; i++)
    {
        fs::remove_all(work, ec);
        if (!ec) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
    }
    if (ec) LOG_WARN("update: cannot remove {} yet: {}", U8(work), ec.message());
    return shown;
}

std::string Updater_JustInstalled()
{
    std::lock_guard lk(s_mutex);
    return s_installed;
}
