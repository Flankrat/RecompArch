// SPDX-License-Identifier: GPL-3.0-or-later
// psp_family.cpp: the PSP as a console family of the hub, a library beside the program (recomparch_psp): psp_base.h
// behind runtime/retro's RetroConsole. The game is a program (an EBOOT.PBP, alone or with its data beside it, or a plain one) or
// a disc's image; its memory stick is a folder of its own in the game's saves (psp_base_start keeps it whole).
#include "psp/psp_console_settings.h"
#include "psp/psp_disc.h"
#include "psp_base.h"
#include "retro/retro_family.h"

#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <string>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <dlfcn.h>
#endif

namespace
{
namespace fs = std::filesystem;
std::string Utf8(const std::u8string& u) { return { u.begin(), u.end() }; }
std::string Utf8(const fs::path& p) { return Utf8(p.u8string()); }
fs::path FromUtf8(const std::string& s) { return fs::path(std::u8string(s.begin(), s.end())); }

// The folder this library lies in: the console's own files are in console_files/psp beside it
fs::path OwnFolder()
{
#ifdef _WIN32
    HMODULE self = nullptr;
    wchar_t name[2048] = {};
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCWSTR)&OwnFolder, &self)) return {};
    const DWORD n = GetModuleFileNameW(self, name, 2047);
    return n ? fs::path(std::wstring(name, n)).parent_path() : fs::path();
#else
    Dl_info info = {};
    std::error_code ec;
    return dladdr((void*)&OwnFolder, &info) && info.dli_fname ? fs::absolute(info.dli_fname, ec).parent_path() : fs::path();
#endif
}

// (the interface opens one game per process; RetroGame has the file's bytes, the console wants the file itself)
std::string s_program;
std::string s_missed;
const RaHost* s_host = nullptr;
std::string s_install;

bool IsFolderName(const std::string& name)
{
    for (const char c : name)
        if ((unsigned char)c < 0x20 || std::strchr("/\\:*?\"<>|", c)) return false;
    return !name.empty() && name.size() <= 100 && name.front() != '.' && name.back() != '.';
}

// The name of the program's folder on the memory stick. Some programs have it written into them, so it is the one the player's file lay in
// (the install keeps where that was). "": a disc, which has no such folder
std::string FolderName(const fs::path& program)
{
    std::string first(8, '\0');
    std::ifstream(program, std::ios::binary).read(first.data(), 8);
    if (first.compare(0, 4, std::string("\0PBP", 4)) != 0 && first.compare(0, 4, "\x7F" "ELF") != 0) return {};
    std::string from;
    std::getline(std::ifstream(FromUtf8(s_install) / "disc" / "source_image.txt", std::ios::binary), from);
    while (!from.empty() && (from.back() == '\r' || from.back() == ' ')) from.pop_back();
    // (either kind of slash: a path of this PC, or of the one the install was made on)
    for (char& c : from)
        if (c == '\\') c = '/';
    if (from.empty()) from = Utf8(fs::absolute(program).generic_u8string());
    const size_t end = from.find_last_of('/');
    std::string name = end == std::string::npos ? std::string() : from.substr(0, end);
    name = name.substr(name.find_last_of('/') == std::string::npos ? 0 : name.find_last_of('/') + 1);
    return IsFolderName(name) ? name : "GAME";
}

class PspConsole final : public RetroConsole
{
public:
    ~PspConsole() override { Close(); }

    bool Open(const RetroGame& game, std::string& error, std::string& note) override
    {
        m_host = game.host;
        m_code = nullptr;
        if (game.library)
        {
            using Get = const void* (*)(uint32_t);
            const auto get = (Get)game.symbol(game.library, "recomp_psp_game");
            m_code = get ? get(1) : nullptr;
            if (!get) note = "the library holds no PSP code";
            else if (!m_code) note = "the code was made by another version: build the game again";
        }
        m_interpret = game.Setting("compiled") == "0";
        if (m_interpret) note = "that is what its settings ask for";
        char path[2048] = {};
        if (!m_host->path || m_host->path(m_host, RA_PATH_SAVES, path, sizeof path) != RA_OK || !path[0])
        {
            error = "There is no folder for the game's saves.";
            return false;
        }
        m_stick = Utf8(FromUtf8(path) / "memory_stick");
        m_data = Utf8(OwnFolder() / "console_files" / "psp");
        m_folder = FolderName(FromUtf8(s_program));
        m_whole = !m_folder.empty() && PspFolder(FromUtf8(s_program)) != 0;
        try { KeepFolder(); }
        catch (const std::exception&) {}     // (a name that isn't UTF-8 in a damaged file: nothing is moved)
        return Start(error);
    }

    void Run(const RaPad* pads, uint32_t count) override
    {
        m_pairs = 0;
        if (!m_open) return;
        float x = 0, y = 0;
        uint32_t down = 0;
        if (count && pads[0].connected) down = Buttons(pads[0], x, y);
        psp_base_buttons(down, x, y);
        const bool goes = psp_base_frame() != 0;
        if (psp_base_picture(m_pixels))
            for (uint32_t& p : m_pixels) p |= 0xFF000000u;
        m_pairs = (size_t)psp_base_sound(m_sound, (int)(sizeof m_sound / 4));
        Tell(m_host);
        if (!goes && !m_told)
        {
            m_told = true;
            char why[256] = "";
            const int end = psp_base_end(why, sizeof why);
            if (m_host->log) m_host->log(m_host, end == PSP_BASE_ENDED ? RA_LOG_INFO : RA_LOG_ERROR, "psp", why);
            if (m_host->notice) m_host->notice(m_host, end == PSP_BASE_ENDED ? RA_NOTICE_INFO : RA_NOTICE_WARNING, "PSP", why);
        }
    }

    RetroPicture Picture() const override { return m_picture; }
    RetroSound Sound() override { return { m_sound, m_pairs, 44100 }; }
    double PicturesPerSecond() const override { return 60.0 / 1.001; }
    void Reset() override
    {
        std::string error;
        Close();
        if (!Start(error) && m_host->notice) m_host->notice(m_host, RA_NOTICE_WARNING, "PSP", error.c_str());
    }
    RetroCounts Counts() const override
    {
        RetroCounts n = {};
        PspBaseCounts c = {};
        psp_base_counts(&c);
        n.compiled = c.compiled_cycles;
        n.missed_ram = c.interpreted_cycles;
        return n;
    }

    static void Tell(const RaHost* host)
    {
        char text[600] = "";
        while (const int kind = psp_base_notice(text, sizeof text))
        {
            if (host->log) host->log(host, kind == 2 ? RA_LOG_WARN : RA_LOG_INFO, "psp", text);
            if (host->notice) host->notice(host, kind == 2 ? RA_NOTICE_WARNING : RA_NOTICE_INFO, "PSP", text);
        }
    }

private:
    // Moves what isn't in the other folder yet; what is stays in both: nothing is written over. false: something couldn't be moved
    static bool MoveInto(const fs::path& from, const fs::path& to)
    {
        std::error_code ec;
        if (!fs::exists(fs::symlink_status(to, ec))) return fs::rename(from, to, ec), !ec;
        std::vector<fs::directory_entry> all;
        fs::directory_iterator it(from, ec);
        for (const fs::directory_iterator end; !ec && it != end; it.increment(ec)) all.push_back(*it);
        bool good = !ec;
        for (const fs::directory_entry& e : all)
        {
            const fs::path there = to / e.path().filename();
            if (!fs::exists(fs::symlink_status(there, ec))) good &= MoveInto(e.path(), there);
            else if (e.symlink_status(ec).type() == fs::file_type::directory && fs::symlink_status(there, ec).type() == fs::file_type::directory)
                good &= MoveInto(e.path(), there);
        }
        fs::remove(from, ec);      // (only if it is empty)
        return good;
    }

    // Installed again from a folder of another name, the game must still find what it wrote. Its folder on the stick keeps the name it had, which
    // lies on the stick in a file, and has the new one as a second name: some programs have one of them written into them, and nothing here can
    // tell which. Only if there is a folder of the new name already, which the program must have made (up to v0.1.64 RecompArch made none), that
    // one is the game's from now on, and what isn't in it yet is moved there
    void KeepFolder()
    {
        m_also.clear();
        if (m_folder.empty()) return;
        std::error_code ec;
        const fs::path psp = FromUtf8(m_stick) / "PSP", games = psp / "GAME", record = psp / "SYSTEM" / "RECOMPARCH_FOLDER";
        std::string had;
        std::getline(std::ifstream(record, std::ios::binary), had);
        if (had == m_folder) return;
        if (IsFolderName(had) && fs::is_directory(games / FromUtf8(had), ec))
        {
            const bool there = fs::exists(games / FromUtf8(m_folder), ec);
            if (!there) m_also = m_folder;
            // (another program of the PC may have a file open: the game stays in the old folder then, and it is tried again next time)
            if (!there || !MoveInto(games / FromUtf8(had), games / FromUtf8(m_folder)))
            {
                m_folder = had;
                return;
            }
        }
        fs::create_directories(record.parent_path(), ec);
        std::ofstream(record, std::ios::binary | std::ios::trunc) << m_folder << '\n';
    }

    bool Start(std::string& error)
    {
        PspBaseGame game = {};
        game.program = s_program.c_str();
        game.memory_stick = m_stick.c_str();
        game.data = m_data.c_str();
        game.code = m_code;
        game.interpret = m_interpret;
        game.folder = m_folder.c_str();
        game.whole_folder = m_whole;
        game.also = m_also.c_str();
        char text[400] = "";
        m_told = false;
        m_open = psp_base_start(&game, text, sizeof text) != 0;
        if (!m_open) error = text;
        return m_open;
    }
    void Close()
    {
        if (!m_open) return;
        if (!s_missed.empty()) psp_base_missed(s_missed.c_str());
        psp_base_stop();
        m_open = false;
    }

    static uint32_t Buttons(const RaPad& p, float& x, float& y)
    {
        static const struct { unsigned from; uint32_t to; } list[] = {
            { 0x0001, PSP_BASE_UP }, { 0x0002, PSP_BASE_DOWN }, { 0x0004, PSP_BASE_LEFT }, { 0x0008, PSP_BASE_RIGHT },
            { 0x0010, PSP_BASE_START }, { 0x0020, PSP_BASE_SELECT }, { 0x0100, PSP_BASE_L }, { 0x0200, PSP_BASE_R },
            { 0x1000, PSP_BASE_CROSS }, { 0x2000, PSP_BASE_CIRCLE }, { 0x4000, PSP_BASE_SQUARE }, { 0x8000, PSP_BASE_TRIANGLE } };
        uint32_t down = 0;
        for (const auto& b : list)
            if (p.buttons & b.from) down |= b.to;
        if (p.lt > 64) down |= PSP_BASE_L;
        if (p.rt > 64) down |= PSP_BASE_R;
        x = (float)p.lx / 32767.0f;
        y = (float)p.ly / 32767.0f;
        x = x < -1.0f ? -1.0f : x;
        y = y < -1.0f ? -1.0f : y;
        return down;
    }

    const RaHost* m_host = nullptr;
    const void* m_code = nullptr;
    std::string m_stick, m_data, m_folder, m_also;
    bool m_whole = false, m_open = false, m_told = false, m_interpret = false;
    uint32_t m_pixels[480 * 272] = {};
    int16_t m_sound[2 * 8192] = {};
    size_t m_pairs = 0;
    RetroPicture m_picture = { m_pixels, 480, 272, 480, 480.0f / 272.0f };       // (black before the program shows one)
};

std::unique_ptr<RetroConsole> Make() { return std::make_unique<PspConsole>(); }
constexpr RetroFamilyDef kPsp = { "psp", "PSP", "core_psp", kRaPspSettings, RA_PSP_SETTING_COUNT, Make, true };

RaGame* Open(const RaHost* host, const RaGameInfo* info, char* error, size_t size)
{
    // (the hub gives the installed file; --family gives the one on its command line)
    s_install = info->install_dir ? info->install_dir : "";
    s_program = info->disc_image && *info->disc_image ? info->disc_image : Utf8(FromUtf8(info->install_dir ? info->install_dir : "") / kRetroGameFile);
    char path[2048] = {};
    s_host = host;
    s_missed.clear();
    if (host->path && host->path(host, RA_PATH_GAME, path, sizeof path) == RA_OK && path[0]) s_missed = Utf8(FromUtf8(path) / kRetroMissedFile);
    return RetroFamily_Open(kPsp, host, info, error, size);
}
// The list of code that ran without being compiled is written, and the console is switched off: a file the game is writing is finished,
// and its threads must have ended before the process does, or Windows ends it with an error (std::thread's destructor). The process ends
// as soon as start returns (runtime/main.cpp) or stop does (the hub's link), so both do this, and the second waits for the first. No
// picture is being made any more by then, and none is begun.
std::mutex s_off;
void SwitchOff()
{
    std::lock_guard g(s_off);
    if (!s_missed.empty()) psp_base_missed(s_missed.c_str());
    s_missed.clear();
    psp_base_stop();
    if (s_host) PspConsole::Tell(s_host);       // (a last file that couldn't be saved)
}
int Start(RaGame* game)
{
    const int result = RetroFamily_Start(game);
    SwitchOff();
    return result;
}
int Stop(RaGame* game)
{
    const int result = RetroFamily_Stop(game);
    SwitchOff();
    return result;
}
}   // namespace

extern "C" RA_FAMILY_EXPORT const RaFamily* ra_family_get(uint32_t host_abi)
{
    static RaFamily table;
    const RaFamily* same = RetroFamily<kPsp>(host_abi);
    if (!same) return nullptr;
    table = *same;
    table.probe = [](const RaHost*, const RaGameInfo* g) -> int {
        return g && ((g->console && !std::strcmp(g->console, "psp")) || (g->core && !std::strcmp(g->core, "core_psp"))) ? 1 : 0;
    };
    table.open = Open;
    table.start = Start;
    table.stop = Stop;
    return &table;
}
