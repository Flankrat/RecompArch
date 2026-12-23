// SPDX-License-Identifier: GPL-3.0-or-later
// "Add to Steam" (steam_shortcuts.h): Steam's shortcuts.vdf read, changed and written back.
// The format as Steam writes it (and as Steam ROM Manager, Heroic and Lutris write it too):
//   0x00 key 0x00 ...children... 0x08      an object
//   0x01 key 0x00 value 0x00               a string
//   0x02 key 0x00 <4 bytes, little-endian> a 32-bit number
//   0x07 key 0x00 <8 bytes, little-endian> a 64-bit number
// and the file's own keys end with one more 0x08. shortcuts.vdf holds one object,
// "shortcuts", whose children "0", "1", ... are the non-Steam games.
#include "steam_shortcuts.h"
#include "platform/utf8_path.h"

#include <algorithm>
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>

#ifdef _WIN32
#include <windows.h>
#else
#include <csignal>
#include <unistd.h>
#endif

namespace fs = std::filesystem;

namespace steam
{
namespace
{
bool SameKey(const std::string& a, const std::string& b)
{
    return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(), [](char x, char y) {
               return std::tolower((unsigned char)x) == std::tolower((unsigned char)y);
           });
}

// One node at data[pos] (its type byte read already), into n; false: the file ends early or
// has a type this doesn't know
bool ParseNode(const std::vector<uint8_t>& d, size_t& pos, uint8_t type, Node& n, int depth)
{
    auto cstr = [&](std::string& out) {
        const auto end = std::find(d.begin() + (std::ptrdiff_t)pos, d.end(), 0);
        if (end == d.end()) return false;
        out.assign((const char*)d.data() + pos, (size_t)(end - d.begin()) - pos);
        pos = (size_t)(end - d.begin()) + 1;
        return true;
    };
    if (!cstr(n.key)) return false;
    switch (type)
    {
    case 0:
        n.type = Node::Type::Object;
        if (depth > 32) return false;   // (a damaged file, not one Steam wrote)
        while (pos < d.size())
        {
            uint8_t t = d[pos++];
            if (t == 8) return true;
            Node kid;
            if (!ParseNode(d, pos, t, kid, depth + 1)) return false;
            n.kids.push_back(std::move(kid));
        }
        return false;
    case 1: n.type = Node::Type::String; return cstr(n.str);
    case 2:
        n.type = Node::Type::Int32;
        if (pos + 4 > d.size()) return false;
        memcpy(&n.i32, d.data() + pos, 4);   // (little-endian, as every machine this runs on)
        pos += 4;
        return true;
    case 7:
        n.type = Node::Type::UInt64;
        if (pos + 8 > d.size()) return false;
        memcpy(&n.u64, d.data() + pos, 8);
        pos += 8;
        return true;
    }
    return false;
}

void WriteNode(const Node& n, std::vector<uint8_t>& out)
{
    out.push_back((uint8_t)n.type);
    out.insert(out.end(), n.key.begin(), n.key.end());
    out.push_back(0);
    switch (n.type)
    {
    case Node::Type::Object:
        for (const Node& k : n.kids) WriteNode(k, out);
        out.push_back(8);
        break;
    case Node::Type::String:
        out.insert(out.end(), n.str.begin(), n.str.end());
        out.push_back(0);
        break;
    case Node::Type::Int32:
    {
        uint8_t b[4];
        memcpy(b, &n.i32, 4);
        out.insert(out.end(), b, b + 4);
        break;
    }
    case Node::Type::UInt64:
    {
        uint8_t b[8];
        memcpy(b, &n.u64, 8);
        out.insert(out.end(), b, b + 8);
        break;
    }
    }
}

// CRC-32 (the zlib / PNG one: reflected, polynomial 0xEDB88320)
uint32_t Crc32(const std::string& s)
{
    uint32_t c = 0xFFFFFFFFu;
    for (unsigned char ch : s)
    {
        c ^= ch;
        for (int k = 0; k < 8; k++) c = (c >> 1) ^ (0xEDB88320u & (0u - (c & 1)));
    }
    return ~c;
}

// A new key of that type (its value empty / 0)
Node MakeNode(Node::Type type, std::string key)
{
    Node n;
    n.type = type;
    n.key = std::move(key);
    return n;
}

std::string Quoted(const std::string& s) { return "\"" + s + "\""; }

bool ReadFile(const fs::path& p, std::vector<uint8_t>& out)
{
    std::ifstream f(p, std::ios::binary);
    if (!f) return false;
    out.assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
    return true;
}

// Written whole to a file next to it, then put in its place, so Steam never finds half a file
bool WriteFile(const fs::path& p, const std::vector<uint8_t>& data)
{
    fs::path tmp = p;
    tmp += ".recomparch-new";
    {
        std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
        if (!f) return false;
        f.write((const char*)data.data(), (std::streamsize)data.size());
        if (!f) return false;
    }
    std::error_code ec;
    fs::rename(tmp, p, ec);
    if (ec) fs::remove(tmp, ec);
    return !ec;
}

std::vector<fs::path> SteamRoots()
{
    std::vector<fs::path> roots;
    if (const char* env = getenv("RECOMP_STEAM_DIR")) return { fs::path(env) };
#ifdef _WIN32
    // (Steam's own note of where it is; the usual folder if there's none)
    wchar_t buf[MAX_PATH];
    DWORD size = sizeof(buf);
    if (RegGetValueW(HKEY_CURRENT_USER, L"Software\\Valve\\Steam", L"SteamPath", RRF_RT_REG_SZ, nullptr, buf, &size) ==
        ERROR_SUCCESS)
        roots.push_back(fs::path(buf));
    roots.push_back(L"C:\\Program Files (x86)\\Steam");
#else
    if (const char* home = getenv("HOME"))
    {
        fs::path h = home;
        // ~/.steam/steam: a link to wherever this Steam keeps its files (Steam Deck, the
        // distributions' packages); then the usual folder, and the Flatpak's
        roots.push_back(h / ".steam" / "steam");
        roots.push_back(h / ".local" / "share" / "Steam");
        roots.push_back(h / ".var" / "app" / "com.valvesoftware.Steam" / "data" / "Steam");
        roots.push_back(h / ".var" / "app" / "com.valvesoftware.Steam" / ".local" / "share" / "Steam");
    }
#endif
    return roots;
}
}   // namespace

Node* Node::Find(const std::string& k)
{
    for (Node& n : kids)
        if (SameKey(n.key, k)) return &n;
    return nullptr;
}

const Node* Node::Find(const std::string& k) const
{
    for (const Node& n : kids)
        if (SameKey(n.key, k)) return &n;
    return nullptr;
}

Node& Node::Set(const std::string& k, const std::string& v)
{
    Node* n = Find(k);
    if (!n)
    {
        kids.push_back(MakeNode(Node::Type::String, k));
        n = &kids.back();
    }
    n->type = Node::Type::String;
    n->str = v;
    return *n;
}

Node& Node::SetInt(const std::string& k, uint32_t v)
{
    Node* n = Find(k);
    if (!n)
    {
        kids.push_back(MakeNode(Node::Type::Int32, k));
        n = &kids.back();
    }
    n->type = Node::Type::Int32;
    n->i32 = v;
    return *n;
}

bool ParseVdf(const std::vector<uint8_t>& data, std::vector<Node>& top, std::string& why)
{
    top.clear();
    size_t pos = 0;
    while (pos < data.size())
    {
        uint8_t t = data[pos++];
        if (t == 8) break;   // (the file's own end)
        Node n;
        if (!ParseNode(data, pos, t, n, 0))
        {
            why = "it isn't a binary VDF file this program can read (a damaged or newer file)";
            top.clear();
            return false;
        }
        top.push_back(std::move(n));
    }
    return true;
}

std::vector<uint8_t> WriteVdf(const std::vector<Node>& top)
{
    std::vector<uint8_t> out;
    for (const Node& n : top) WriteNode(n, out);
    out.push_back(8);
    return out;
}

uint32_t ShortcutAppId(const Shortcut& s) { return Crc32(Quoted(s.exe) + s.name) | 0x80000000u; }

uint32_t AddShortcut(std::vector<Node>& top, const Shortcut& s, bool& updated)
{
    Node* list = nullptr;
    for (Node& n : top)
        if (n.type == Node::Type::Object && SameKey(n.key, "shortcuts")) list = &n;
    if (!list)
    {
        top.push_back(MakeNode(Node::Type::Object, "shortcuts"));
        list = &top.back();
    }
    const uint32_t appId = ShortcutAppId(s);
    // the same program with the same arguments: that entry (Steam may have written the exe
    // without quotes, or another case of the drive letter)
    auto unquote = [](std::string v) {
        if (v.size() >= 2 && v.front() == '"' && v.back() == '"') v = v.substr(1, v.size() - 2);
        return v;
    };
    Node* entry = nullptr;
    for (Node& e : list->kids)
    {
        const Node* exe = e.Find("Exe");
        const Node* args = e.Find("LaunchOptions");
        if (exe && args && SameKey(unquote(exe->str), s.exe) && args->str == s.launchOptions) entry = &e;
    }
    updated = entry != nullptr;
    if (!entry)
    {
        // the next number after the others ("0", "1", ...: Steam renumbers them itself later)
        int next = 0;
        for (const Node& e : list->kids) next = (std::max)(next, atoi(e.key.c_str()) + 1);   // (parentheses: windows.h's max macro)
        list->kids.push_back(MakeNode(Node::Type::Object, std::to_string(next)));
        entry = &list->kids.back();
        // the keys Steam writes for a new non-Steam game, in its order
        entry->SetInt("appid", appId);
        entry->Set("AppName", s.name);
        entry->Set("Exe", Quoted(s.exe));
        entry->Set("StartDir", Quoted(s.startDir));
        entry->Set("icon", s.icon);
        entry->Set("ShortcutPath", "");
        entry->Set("LaunchOptions", s.launchOptions);
        entry->SetInt("IsHidden", 0);
        entry->SetInt("AllowDesktopConfig", 1);
        entry->SetInt("AllowOverlay", 1);
        entry->SetInt("OpenVR", 0);
        entry->SetInt("Devkit", 0);
        entry->Set("DevkitGameID", "");
        entry->SetInt("DevkitOverrideAppID", 0);
        entry->SetInt("LastPlayTime", 0);
        entry->Set("FlatpakAppID", "");
        entry->kids.push_back(MakeNode(Node::Type::Object, "tags"));
        return appId;
    }
    // already there: its name, folder and picture brought up to date; the player's own changes
    // in Steam (hidden, tags, time played, its own app id) kept
    entry->Set("AppName", s.name);
    entry->Set("StartDir", Quoted(s.startDir));
    if (!s.icon.empty()) entry->Set("icon", s.icon);
    const Node* id = entry->Find("appid");
    return id && id->type == Node::Type::Int32 ? id->i32 : appId;
}

std::vector<fs::path> UserConfigDirs()
{
    std::vector<fs::path> out;
    std::error_code ec;
    for (const fs::path& root : SteamRoots())
    {
        fs::path users = root / "userdata";
        if (!fs::is_directory(users, ec)) continue;
        for (const auto& u : fs::directory_iterator(users, ec))
        {
            // (numbered folders, one per account; "0" is Steam's own, not a player's)
            std::string id = PathShown(u.path().filename());
            if (!u.is_directory(ec) || id == "0" || id.empty() ||
                !std::all_of(id.begin(), id.end(), [](char c) { return c >= '0' && c <= '9'; }))
                continue;
            fs::path cfg = u.path() / "config";
            fs::create_directories(cfg, ec);
            out.push_back(cfg);
        }
        if (!out.empty()) break;   // (the first Steam found: ~/.steam/steam and the folder it links to are one)
    }
    return out;
}

bool SteamRunning()
{
    if (getenv("RECOMP_STEAM_DIR")) return getenv("RECOMP_STEAM_RUNNING") != nullptr;   // (tests)
#ifdef _WIN32
    // Steam notes its process id while it runs (and 0 when it exits; a crash can leave it)
    DWORD pid = 0, size = sizeof(pid);
    if (RegGetValueW(HKEY_CURRENT_USER, L"Software\\Valve\\Steam\\ActiveProcess", L"pid", RRF_RT_REG_DWORD, nullptr, &pid,
                     &size) != ERROR_SUCCESS || pid == 0)
        return false;
    HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!h) return false;
    DWORD code = 0;
    bool alive = GetExitCodeProcess(h, &code) && code == STILL_ACTIVE;
    CloseHandle(h);
    return alive;
#else
    // ~/.steam/steam.pid (Steam's Linux client writes it at start)
    const char* home = getenv("HOME");
    if (!home) return false;
    std::ifstream f(fs::path(home) / ".steam" / "steam.pid");
    long pid = 0;
    if (!(f >> pid) || pid <= 0) return false;
    return kill((pid_t)pid, 0) == 0 || errno == EPERM;
#endif
}

AddResult AddToAll(const Shortcut& s, const std::vector<fs::path>& configDirs, const fs::path& portrait)
{
    AddResult r;
    r.appId = ShortcutAppId(s);
    for (const fs::path& cfg : configDirs)
    {
        fs::path file = cfg / "shortcuts.vdf";
        std::error_code ec;
        std::vector<uint8_t> data;
        std::vector<Node> top;
        if (fs::exists(file, ec))
        {
            std::string why;
            if (!ReadFile(file, data) || !ParseVdf(data, top, why))
            {
                r.error = PathShown(file) + ": " + (why.empty() ? "can't be read" : why);
                continue;
            }
            // the player's file as it was: once before the first change ever, and before this one
            fs::path first = file;
            first += ".before-recomparch";
            if (!fs::exists(first, ec)) fs::copy_file(file, first, ec);
            fs::path bak = file;
            bak += ".bak";
            fs::copy_file(file, bak, fs::copy_options::overwrite_existing, ec);
        }
        bool updated = false;
        uint32_t id = AddShortcut(top, s, updated);
        if (!WriteFile(file, WriteVdf(top)))
        {
            r.error = PathShown(file) + ": can't be written";
            continue;
        }
        r.users++;
        (updated ? r.updated : r.added)++;
        r.appId = id;
        // the cover, by the name Steam looks for (config/grid/<app id>p.<ext>: the portrait the
        // library shows), unless the player picked one of their own already
        if (!portrait.empty() && fs::exists(portrait, ec))
        {
            fs::path grid = cfg / "grid";
            fs::create_directories(grid, ec);
            fs::path dst = grid / (std::to_string(id) + "p" + PathShown(portrait.extension()));
            if (!fs::exists(dst, ec)) fs::copy_file(portrait, dst, ec);
        }
    }
    if (configDirs.empty()) r.error = "Steam isn't installed, or no one has signed in to it on this computer yet";
    return r;
}
}   // namespace steam
