// SPDX-License-Identifier: GPL-3.0-or-later
// recomparch_damaged_test: files a stranger may have made (disc images, banners, saves, mods, FIFO
// recordings), damaged on purpose, through the runtime's own readers. Each must refuse the file or
// read what is there: no crash, nothing read outside the file, nothing written outside the folder
// it belongs in, no endless work. All data is made here; no game's.
// Usage: recomparch_damaged_test   (exit code 0 when every check passes)
#include "../test_harness/test_harness.h"

#include "config.h"
#include "game_folder.h"
#include "gx/fifo_file.h"
#include "gx/graphics_mods.h"
#include "gx/texture_decode.h"
#include "hw/gci_folder.h"
#include "install/install.h"
#include "install/releases.h"
#include "install/library_consoles.h"
#include "install/rom_games.h"
#include "install/room.h"
#include "install/xbox_disc.h"
#include "ios/disc.h"
#include "mods/code_mods.h"
#include "mods/mods.h"
#include "n3ds/n3ds_console.h"
#include "platform/platform.h"
#include "platform/save_file.h"
#include "platform/self_path.h"
#include "platform/utf8_path.h"
#include "ios/host_utf8.h"
#include "region.h"
#include "save_import.h"
#include "ui/game_art.h"
#include "ui/library.h"

#include <chrono>
#include <cstring>
#include <cwctype>
#include <iterator>
#include <thread>
#ifdef _WIN32
#include <windows.h>
#else
#include <csignal>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>
extern char** environ;
#endif

namespace fs = std::filesystem;
using Bytes = std::vector<uint8_t>;

#include "stand_ins.h"
#include "make_files.h"

struct Seconds
{
    std::chrono::steady_clock::time_point t0 = std::chrono::steady_clock::now();
    double Now() const { return std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count(); }
};

// ---- Xbox discs (install/xbox_disc.cpp)
static void TestXbox()
{
    XboxTitle t;
    std::string error;
    const fs::path xex = s_root / "x" / "default.xex", xbe = s_root / "x" / "default.xbe", iso = s_root / "x.iso";
    Put(xex, Xex(0x100));
    CHECK(XboxDisc_ReadTitle(xex, t, error) && t.titleId == 0x12345678 && t.console == XboxConsole::Xbox360);
    CHECK(!t.encrypted);
    // an encrypted program: its ID is read without any key (the list shows the game, the install asks for the key)
    Bytes locked = Xex(0x100);
    Be32(locked, 0x08, 0x200), Be32(locked, 0x14, 2), Be32(locked, 0x20, 0x3FF), Be32(locked, 0x24, 0x180);
    Be32(locked, 0x180, 0x24), Be32(locked, 0x184, 0x00010001);
    Put(xex, locked);
    t = {};
    CHECK(XboxDisc_ReadTitle(xex, t, error) && t.titleId == 0x12345678 && t.encrypted);
    Put(xbe, Xbe(0x10000, 0x10200));
    CHECK(XboxDisc_ReadTitle(xbe, t, error) && t.titleId == 0x9ABCDEF0 && t.console == XboxConsole::Xbox);
    // places outside the file, also ones whose end wraps around in 32 bits
    for (uint32_t off : { 0x1F8u, 0x200u, 0x7FFFFFFFu, 0xFFFFFFF0u, 0xFFFFFFF8u, 0xFFFFFFFFu })
    {
        Put(xex, Xex(off));
        CHECK(!XboxDisc_ReadTitle(xex, t, error));
        Put(xbe, Xbe(0x10000, 0x10000 + off + 0x200));
        CHECK(!XboxDisc_ReadTitle(xbe, t, error) || off + 0x200 + 0x0C <= 0x400);
    }

    // a small whole disc installs
    InstallProgress progress;
    bool canceled = false;
    Bytes image = XboxImage(40);
    PutDirectory(image, 33, { { "default.xex", 34, 0x200, false }, { "media", 35, kSector, true } });
    memcpy(&image[34 * kSector], Xex(0x100).data(), 0x200);
    PutDirectory(image, 35, { { "a.bin", 36, 5, false } });
    memcpy(&image[36 * kSector], "hello", 5);
    Put(iso, image);
    CHECK(XboxDisc_ReadTitle(iso, t, error) && t.titleId == 0x12345678);
    CHECK(XboxDisc_Extract(iso, s_root / "xout", progress, error, canceled));
    CHECK(ReadHostFile(s_root / "xout" / "media" / "a.bin") == "hello");

    // a folder that holds itself, and folders that each name the next one three times
    Seconds time;
    Bytes loop = image;
    PutDirectory(loop, 35, { { "again", 35, kSector, true }, { "more", 35, kSector, true } });
    Put(iso, loop);
    CHECK(!XboxDisc_Extract(iso, s_root / "xout2", progress, error, canceled) && error.find("damaged") != std::string::npos);
    Bytes fan = XboxImage(80);
    for (uint32_t i = 0; i < 30; i++)
        PutDirectory(fan, 33 + i, { { "a", 34 + i, kSector, true }, { "b", 34 + i, kSector, true }, { "c", 34 + i, kSector, true } });
    PutDirectory(fan, 63, { { "f", 64, 4, false } });
    Put(iso, fan);
    CHECK(!XboxDisc_Extract(iso, s_root / "xout3", progress, error, canceled) && error.find("damaged") != std::string::npos);
    CHECK(time.Now() < 60);

    // one large directory without a file in it, named again and again: not read each time
    Bytes same = XboxImage(40);
    const uint32_t large = 4u << 20;
    std::vector<Entry> names;
    for (int i = 0; i < 20; i++) names.push_back({ "d" + std::to_string(i), 40, large, true });
    PutDirectory(same, 33, names);
    same.resize(same.size() + large, 0xFF);
    Put(iso, same);
    error.clear();
    CHECK(!XboxDisc_Extract(iso, s_root / "xout6", progress, error, canceled) && error.find("damaged") != std::string::npos);
    names.resize(2);   // (large ones alone are no fault)
    PutDirectory(same, 33, names);
    Put(iso, same);
    CHECK(XboxDisc_Extract(iso, s_root / "xout7", progress, error, canceled));

    // many big files over the same data: more than a disc holds
    Bytes much = XboxImage(40);
    std::vector<Entry> big;
    for (int i = 0; i < 20; i++) big.push_back({ "f" + std::to_string(i), 34, 0xF0000000u, false });
    PutDirectory(much, 33, big);
    Put(iso, much);
    error.clear();
    CHECK(!XboxDisc_Extract(iso, s_root / "xout4", progress, error, canceled));
    CHECK(error.find("more than a disc holds") != std::string::npos);
    CHECK(!fs::exists(s_root / "xout4" / "f0"));
    CHECK(Install_RoomFor(s_root / "not" / "there" / "yet", 1, error));

    for (const char* bad : { "..", ".", "a/b", "a\\b", "C:x", "" })
    {
        Bytes named = XboxImage(40);
        PutDirectory(named, 33, { { bad, 34, 4, false } });
        Put(iso, named);
        CHECK(!XboxDisc_Extract(iso, s_root / "xout5", progress, error, canceled));
    }
}

// ---- names outside ASCII, on the disc and in the player's own folders
// (this program has no manifest: its code page is the system's, as on Windows before 1903. The fuzz
// program has RecompArch's own, UTF-8. A reader must be right in both.)
static void TestNames()
{
    CHECK(Utf8_IsValid("") && Utf8_IsValid("abc") && Utf8_IsValid(kOddNames[0]) && Utf8_IsValid(kOddNames[1]));
    for (size_t i = 2; i < std::size(kOddNames); i++) CHECK(!Utf8_IsValid(kOddNames[i]) && Utf8_IsValid(Utf8_FromForeign(kOddNames[i])));
    CHECK(Utf8_FromForeign(kOddNames[0]) == kOddNames[0]);
    CHECK(Utf8_FromForeign("Pok\xE9mon") == "Pok\xC3\xA9mon");
    CHECK(Utf8_FromForeign("a.\x99in") == "a.\xE2\x84\xA2in" && Utf8_FromForeign("\x80\x81") == "\xE2\x82\xAC\xC2\x81");
    std::string all;
    for (int c = 1; c < 256; c++) all += (char)c;
    const std::string allUtf8 = Utf8_FromForeign(all);
    CHECK(Utf8_IsValid(allUtf8) && PathShown(PathFromUtf8("x" + allUtf8.substr(127))) == "x" + allUtf8.substr(127));
#ifdef _WIN32
    // the same table as Windows' own
    std::wstring w(all.size(), L'\0');
    CHECK(MultiByteToWideChar(1252, 0, all.data(), (int)all.size(), w.data(), (int)w.size()) == (int)all.size());
    CHECK(fs::path(w) == PathFromUtf8(allUtf8));
    // half a UTF-16 pair: no UTF-8 form, and still something to show
    CHECK(PathShown(fs::path(L"a\xD800" L"b")) == "a\xEF\xBF\xBD" "b" && IOS::HLE::PathUtf8(fs::path(L"\xD83C\xDFAE")) == "\xF0\x9F\x8E\xAE");
#endif

    // a disc with such names, in a folder with one, installed into another
    XboxTitle t;
    std::string error;
    InstallProgress progress;
    bool canceled = false;
    const fs::path home = s_root / PathFromUtf8("\xE3\x82\xB2\xE3\x83\xBC\xE3\x83\xA0 \xF0\x9F\x8E\xAE");
    const fs::path iso = home / PathFromUtf8("Pok\xC3\xA9mon \xE6\x97\xA5\xE6\x9C\xAC.iso"), out = home / "out";
    // (the input of CI's first failure is "a.\x99in": one byte changed in "a.bin")
    std::vector<Entry> files = { { "default.xex", 34, 0x200, false }, { "a.\x99in", 36, 5, false } };
    for (const char* n : kOddNames) files.push_back({ n, 36, 5, false });
    files.push_back({ "f\xF6lder", 35, kSector, true });
    Bytes image = XboxImage(40);
    PutDirectory(image, 33, files);
    memcpy(&image[34 * kSector], Xex(0x100).data(), 0x200);
    PutDirectory(image, 35, { { "\xFC.bin", 36, 5, false } });
    memcpy(&image[36 * kSector], "hello", 5);
    Put(iso, image);
    // the name a file gets: on Windows and macOS (whose disks take UTF-8 names only) the text its bytes
    // stand for, on Linux the bytes themselves
    auto onPc = [](const char* name) {
#if defined(_WIN32) || defined(__APPLE__)
        return PathFromUtf8(Utf8_FromForeign(name));
#else
        return fs::path(name);
#endif
    };
    CHECK(XboxDisc_Is(iso) && XboxDisc_ReadTitle(iso, t, error) && t.titleId == 0x12345678);
    CHECK(XboxDisc_Extract(iso, out, progress, error, canceled));
    for (const Entry& f : files)
        if (!f.dir && f.size == 5) CHECK(ReadHostFile(out / onPc(f.name.c_str())) == "hello");
    CHECK(ReadHostFile(out / onPc("f\xF6lder") / onPc("\xFC.bin")) == "hello");
    CHECK((size_t)std::distance(fs::directory_iterator(out), fs::directory_iterator()) == files.size());

    // the game's folder instead of an image: the same files
    CHECK(XboxDisc_ReadTitle(out / "default.xex", t, error) && XboxDisc_Extract(out / "default.xex", home / "copy", progress, error, canceled));
    CHECK((size_t)std::distance(fs::directory_iterator(home / "copy"), fs::directory_iterator()) == files.size());

    // the messages name such files and folders, and nothing throws while they are made
    CHECK(!XboxDisc_ReadTitle(home / "gone" / "default.xex", t, error) && error == "cannot open " + PathShown(home / "gone" / "default.xex"));
    Bytes shortened = image;
    PutDirectory(shortened, 33, { { "\xE3\x82\xB2.bin", 39, 3 * kSector, false } });
    Put(iso, shortened);
    CHECK(!XboxDisc_Extract(iso, home / "short", progress, error, canceled) && error.find("cannot read \xE3\x82\xB2.bin") == 0);
    PutDirectory(shortened, 33, { { "\xE3\x82\xB2", 36, 5, false }, { "\xE3\x82\xB2", 35, kSector, true } });
    Put(iso, shortened);
    CHECK(!XboxDisc_Extract(iso, home / "both", progress, error, canceled) && error.find("cannot create ") == 0);
    PutDirectory(shortened, 33, { { "\xE3\x82\xB2", 35, kSector, true }, { "\xE3\x82\xB2", 36, 5, false } });
    Put(iso, shortened);
    CHECK(!XboxDisc_Extract(iso, home / "both2", progress, error, canceled) && error.find("cannot write ") == 0);
#ifdef _WIN32
    // a name that only becomes a device name on its way to a path (COM and a superscript 1)
    for (const char* device : { "com\xB9", "LPT\xB3.txt", "com\xC2\xB2" })
    {
        PutDirectory(shortened, 33, { { device, 36, 5, false } });
        Put(iso, shortened);
        CHECK(!XboxDisc_Extract(iso, home / "device", progress, error, canceled) && error.find("invalid file name") != std::string::npos);
    }
#endif
}

// ---- the hub's game folders (ui/library.cpp), with an old encoding's letter in the names
#ifdef _WIN32
uint32_t Platform_ProcessId() { return GetCurrentProcessId(); }
bool Platform_ProcessAlive(uint32_t pid)
{
    const HANDLE h = OpenProcess(SYNCHRONIZE, FALSE, pid);
    const bool alive = h && WaitForSingleObject(h, 0) == WAIT_TIMEOUT;
    if (h) CloseHandle(h);
    return alive;
}
#else
uint32_t Platform_ProcessId() { return (uint32_t)getpid(); }
bool Platform_ProcessAlive(uint32_t pid) { return kill((pid_t)pid, 0) == 0; }
#endif
static fs::path NoteOf(uint32_t pid) { return Platform_UserDir() / ("library_reading." + std::to_string(pid) + ".txt"); }
static int Notes()
{
    int n = 0;
    for (const auto& e : fs::directory_iterator(Platform_UserDir())) n += PathShown(e.path().filename()).rfind("library_reading.", 0) == 0;
    return n;
}
// A second hub (this program again, see AnotherHub): what it does when its search reads s_childFile
static fs::path s_childFile;
static std::string s_childDoes;
static void InChild(const fs::path& file)
{
    if (file != s_childFile) return;
    if (s_childDoes == "dies") _exit(3);
    if (s_childDoes != "hangs") return;
    WriteHostFile(Platform_UserDir() / "at", "there");
    for (int i = 0; i < 600; i++) std::this_thread::sleep_for(std::chrono::milliseconds(100));   // (until it is killed)
    _exit(4);
}
static int s_opened = 0;   // how many images the scan opened
static int s_small = 0;    // how many of them went to the small consoles' reader, not to the one for GameCube and Wii discs
static std::atomic<bool> s_long{ false }, s_reading{ false };   // a file of gigabytes: read until it is canceled
static bool s_haveKey = false;   // whether the made-up "WII" files can be read
std::string Install_GameId(const fs::path& image)
{
    s_opened++;
    InChild(image);
    // (a small console's file, as the real one does it: that reader says whether it is a game. The first letters below would make a damaged one a game)
    if (Rom_IsFile(image))
    {
        s_small++;
        RomInfo rom;
        std::string why;
        return Rom_Read(image, rom, why) ? rom.id : std::string();
    }
    const std::string s = ReadHostFile(image);
    if (s.rfind("NOGAME", 0) == 0 || (s.rfind("WII", 0) == 0 && !s_haveKey)) return "";
    return s.rfind("WII", 0) == 0 ? "RZZE01" : s.substr(0, 6);
}
std::string Install_NeedsKey(const fs::path& image, std::string& id, std::string& title)
{
    const std::string s = ReadHostFile(image);
    if (s.rfind("WII", 0) != 0 || s_haveKey) return "";
    id = s == "WII packed" ? "" : "RZZE01";
    title = id.empty() ? "" : "W";
    return "Wii";
}
std::string Install_GameId(const fs::path& image, std::atomic<uint64_t>*, const std::atomic<bool>* cancel)
{
    if (!s_long) return Install_GameId(image);
    s_reading = true;
    for (int i = 0; i < 2000 && !(cancel && *cancel); i++) std::this_thread::sleep_for(std::chrono::milliseconds(5));
    return {};
}
std::string Install_GameTitle(const fs::path&) { return "T"; }
static fs::path s_odd;                      // a file only this reader is asked about: how often, and whether the hub had noted its name before
static int s_oddAsked = 0, s_oddNoted = 0;
bool LockedGame_Is(const fs::path& file)
{
    InChild(file);
    if (file.extension() == ".locked") return true;   // (a game that is asked about at every search)
    if (s_odd.empty() || file != s_odd) return false;
    s_oddAsked++;
    std::string noted = ReadHostFile(NoteOf(Platform_ProcessId()));
    noted.resize(std::min(noted.size(), noted.find('\n')));
    std::error_code ec;
    s_oddNoted += !noted.empty() && fs::equivalent(PathFromUtf8(noted), file, ec);
    return false;
}
static int s_reports = 0;   // crash reports the search made
fs::path CrashReport_Write(const char*, const std::string&, void*) { s_reports++; return {}; }

// Another hub on the same folder of settings: this program again, which searches the game folders once
class AnotherHub
{
public:
    AnotherHub(const char* does, const fs::path& file)
    {
        fs::remove(Platform_UserDir() / "at");
#ifdef _WIN32
        wchar_t self[MAX_PATH];
        GetModuleFileNameW(nullptr, self, MAX_PATH);
        std::wstring line = L"\"" + std::wstring(self) + L"\" --search " + fs::path(does).wstring() + L" \"" + s_root.wstring() + L"\" \"" + file.wstring() + L"\"";
        STARTUPINFOW si{ sizeof si };
        started_ = CreateProcessW(self, line.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi_);
#else
        const std::string self = Platform_SelfPath().string(), root = s_root.string(), name = file.string();
        const char* args[] = { self.c_str(), "--search", does, root.c_str(), name.c_str(), nullptr };
        started_ = posix_spawn(&pid_, self.c_str(), nullptr, nullptr, (char**)args, environ) == 0;
#endif
    }
    // It is in the middle of that file now
    bool There() const
    {
        for (int i = 0; started_ && i < 3000; i++, std::this_thread::sleep_for(std::chrono::milliseconds(10)))
            if (fs::exists(Platform_UserDir() / "at")) return true;
        return false;
    }
    // Waits for its end, or ends it: its exit code (-1: killed)
    int End(bool kill = false)
    {
        if (!started_) return -2;
#ifdef _WIN32
        if (kill) TerminateProcess(pi_.hProcess, 99);
        DWORD code = 0;
        WaitForSingleObject(pi_.hProcess, 60000);
        GetExitCodeProcess(pi_.hProcess, &code);
        CloseHandle(pi_.hThread), CloseHandle(pi_.hProcess);
        return kill ? -1 : (int)code;
#else
        if (kill) ::kill(pid_, SIGKILL);
        int status = 0;
        waitpid(pid_, &status, 0);
        return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
#endif
    }
private:
    bool started_ = false;
#ifdef _WIN32
    PROCESS_INFORMATION pi_{};
#else
    pid_t pid_ = 0;
#endif
};
static int SearchAsAnotherHub(const char* does, const fs::path& root, const fs::path& file)
{
    s_root = root, s_childDoes = does, s_childFile = file;
    Library_StartScan();
    while (Library_Scanning()) std::this_thread::sleep_for(std::chrono::milliseconds(5));
    Library_Stop();
    return 0;
}

// The hub ends in the middle of a search. Killed, without power or beside a second hub: no file is blamed and none is
// hidden. A file that really ends the program each time is skipped, at the latest at the third start.
static void TestEndedSearch()
{
    const fs::path dir = s_root / "ended", game = dir / "1" / "a.iso", known = dir / "1" / "b.locked", other = dir / "2" / "c.txt";
    const fs::path cache = Platform_UserDir() / "library_cache.txt";
    fs::remove(cache);
    WriteHostFile(game, "GZZE01 made up");
    WriteHostFile(known, "GZZE02 made up");
    WriteHostFile(other, "no game");
    Library_SetFolders({ dir / "1", dir / "2" }, true);   // (two: `other` is always the last)
    s_reports = 0;
    auto scan = [] {
        Library_StartScan();
        while (Library_Scanning()) std::this_thread::sleep_for(std::chrono::milliseconds(5));
        std::vector<LibraryImage> found;
        Library_Poll(found);
        return found.size();
    };
    auto fine = [&](size_t games) { return scan() == games && Library_Crashed().empty() && s_reports == 0; };
    CHECK(fine(2) && Notes() == 0);

    // killed: in a game it opens, in one it knows already and in a file that is none, each again and again
    for (int again = 0; again < 3; again++)
        for (const fs::path& at : { game, known, other })
        {
            if (at == game) WriteHostFile(game, "GZZE01 made up" + std::string(again + 1, '!'));   // (changed: it is opened)
            AnotherHub hub("hangs", at);
            CHECK(hub.There() && Notes() == 1);
            CHECK(hub.End(true) == -1 && Notes() == 1);
            CHECK(fine(2) && Notes() == 0);
        }
    // killed in one file, then in another when that one was read, then in the first again, and no search came to its end
    for (const fs::path& at : { known, other, known })
    {
        AnotherHub hub("hangs", at);
        CHECK(hub.There() && hub.End(true) == -1);
    }
    CHECK(fine(2));

    // a second hub beside one that is still searching: neither blames the other's file, nor takes its note away
    {
        AnotherHub hub("hangs", other);
        CHECK(hub.There());
        CHECK(fine(2) && fine(2) && fine(2) && Notes() == 1);
        CHECK(ReadHostFile(cache).find("!once") == std::string::npos);
        // (nor does it count as the second time)
        WriteHostFile(cache, ReadHostFile(cache) + PathShown(other) + "\t" + std::to_string(fs::file_size(other)) + "\t" +
                                 std::to_string((int64_t)fs::last_write_time(other).time_since_epoch().count()) + "\t\t!once\n");
        CHECK(fine(2) && Notes() == 1);
        CHECK(hub.End(true) == -1 && fine(2) && Notes() == 0);
    }

    // no power: the notes of two hubs in the same file, one that never reached the disk, and one of a file that isn't there
    AnotherHub gone("nothing", other);
    CHECK(gone.End() == 0 && Notes() == 0);
    for (int again = 0; again < 2; again++)
    {
        WriteHostFile(Platform_UserDir() / "library_reading.txt", PathShown(other) + "\n");   // (also an older version's)
        WriteHostFile(NoteOf(Platform_ProcessId()), PathShown(other) + "\n");
        WriteHostFile(NoteOf(4000000001u), std::string(200, '\0'));
        WriteHostFile(NoteOf(4000000002u), PathShown(dir / "gone.iso") + "\n");
        CHECK(Notes() == 4 && fine(2) && Notes() == 0);
    }

    // the program really ends in a file: the third start skips it, and only it, and says so once. A kill elsewhere in between changes nothing
    for (const fs::path& bad : { other, game })
    {
        s_reports = 0;
        const size_t before = Library_Crashed().size();
        if (bad == game) WriteHostFile(game, "GZZE01 changed again");
        CHECK(AnotherHub("dies", bad).End() == 3);
        WriteHostFile(NoteOf(4000000001u), PathShown(known) + "\n");
        CHECK(AnotherHub("dies", bad).End() == 3);
        CHECK(AnotherHub("dies", bad).End() == 0);   // (the third: it isn't asked for)
        CHECK(scan() == (bad == game ? 1u : 2u) && s_reports == 0);
        const std::vector<fs::path> crashed = Library_Crashed();
        CHECK(crashed.size() == before + 1 && std::count(crashed.begin(), crashed.end(), bad) == 1);
    }
    // changed: looked at again, with both chances
    WriteHostFile(game, "GZZE01 mended now");
    CHECK(AnotherHub("dies", game).End() == 3 && scan() == 2 && Library_Crashed() == std::vector<fs::path>{ other } && s_reports == 0);
    Library_SetFolders({}, false);
    Library_Stop();
    fs::remove(cache);
    fs::remove_all(dir);
}
static void TestLibrary()
{
    auto scan = [] {
        s_opened = s_small = 0;
        Library_StartScan();
        while (Library_Scanning()) std::this_thread::sleep_for(std::chrono::milliseconds(5));
        std::vector<LibraryImage> found;
        Library_Poll(found);
        return found;
    };
    // On Windows the folder's name is text, and the list has it as an old editor saves it. Elsewhere
    // the byte is the name: the folder must be looked for by exactly that. (A Mac's disk takes only UTF-8
    // names: there, as on Windows, the folder is the letter the byte stands for.)
    const std::string name = "Pok\xE9mon";
#ifdef _WIN32
    const fs::path dir = s_root / "library" / L"Pok\x00E9mon";
#elif defined(__APPLE__)
    const fs::path dir = s_root / "library" / PathFromUtf8("Pok\xC3\xA9mon");
#else
    const fs::path dir = s_root / "library" / name;
#endif
    const fs::path image = dir / (dir.filename() += ".iso");
    WriteHostFile(image, "GZZE01 made up");
    WriteHostFile(Platform_UserDir() / "library.txt", "subfolders=true\n" + PathShown(s_root / "library") + "/" + name + "\n");
    CHECK(Library_Folders().size() == 1 && fs::is_directory(Library_Folders()[0]));
    std::vector<LibraryImage> found = scan();
    CHECK(found.size() == 1 && found[0].id == "GZZE01" && fs::equivalent(found[0].path, image) && s_opened == 1);
    // the list as the hub itself writes it (on Windows with "\\" where the one above has "/": the same file)
    Library_SetFolders({ dir }, true);
    CHECK(Library_Folders() == std::vector<fs::path>{ dir });
    CHECK(scan().size() == 1 && s_opened == 0);   // (known from the first scan)
    // the same folder written in other ways is the same folder; for each, a mark that the image ended the program counts too
    {
        const fs::path cache = Platform_UserDir() / "library_cache.txt";
        const fs::path::string_type plain = dir.native(), last = dir.filename().native(), before = dir.parent_path().native();
        const fs::path::string_type two(2, fs::path::preferred_separator);
        std::vector<fs::path> ways = { before + two + last, plain + two };
#ifdef _WIN32
        std::wstring capitals = before;
        for (wchar_t& c : capitals) if (c < 128) c = (wchar_t)std::towupper(c);
        ways.push_back(capitals + L"\\" + last);
        ways.push_back(before + L"\\POK\x00C9MON");   // (a letter outside ASCII too)
        ways.push_back(L"\\\\?\\" + plain);
#endif
        const std::string known = ReadHostFile(cache);
        const std::string crashed = PathShown(image) + "\t" + std::to_string(fs::file_size(image)) + "\t" +
                                    std::to_string((int64_t)fs::last_write_time(image).time_since_epoch().count()) + "\t!crashed\t\n";
        for (const fs::path& way : ways)
        {
            Library_SetFolders({ way }, true);
            WriteHostFile(cache, known);
            CHECK(fs::equivalent(way, dir) && scan().size() == 1 && s_opened == 0);
            WriteHostFile(cache, crashed);
            CHECK(scan().empty() && s_opened == 0 && Library_Crashed().size() == 1);
        }
        // an older version's cache can have it twice: the mark counts, whichever comes last
        WriteHostFile(cache, crashed + PathShown(ways[0] / image.filename()) + known.substr(known.find('\t')));
        CHECK(scan().empty() && s_opened == 0 && Library_Crashed().size() == 1);
#ifdef __linux__
        // capitals are another name here: two folders, two games
        const fs::path small = s_root / "case" / "games" / "a.iso", large = s_root / "case" / "GAMES" / "a.iso";
        for (const fs::path& p : { small, large }) WriteHostFile(p, "GZZE01 made up");
        fs::last_write_time(large, fs::last_write_time(small));
        Library_SetFolders({ s_root / "case" }, true);
        fs::remove(cache);
        CHECK(scan().size() == 2 && s_opened == 2 && scan().size() == 2 && s_opened == 0);
        fs::remove_all(s_root / "case");
#endif
        WriteHostFile(cache, known);
        Library_SetFolders({ dir }, true);
    }
    // what was no game is asked about again, and a list of tracks always: a version that plays more, a track file that came meanwhile
    {
        const fs::path unknown = dir / "Unknown.iso";
        WriteHostFile(unknown, "");   // (Install_GameId above: the first six letters)
        CHECK(scan().size() == 1 && s_opened == 1 && Library_Unknown() == std::vector<fs::path>{ unknown });
        CHECK(scan().size() == 1 && s_opened == 1);
        fs::remove(unknown);
        CHECK(scan().size() == 1 && s_opened == 0);
    }
    // stopped while it reads a large file: at once, and the file isn't noted as no game
    WriteHostFile(image, "GZZE01 made up, larger now");
    s_long = true;
    Library_StartScan();
    while (!s_reading) std::this_thread::sleep_for(std::chrono::milliseconds(5));
    const auto asked = std::chrono::steady_clock::now();
    Library_Stop();
    CHECK(std::chrono::steady_clock::now() - asked < std::chrono::seconds(5) && Notes() == 0);
    s_long = false;
    CHECK(scan().size() == 1 && s_opened == 1);
    // an image that ended the program twice while it was read stays closed
    std::string reading = PathShown(image);
#ifdef _WIN32
    std::replace(reading.begin(), reading.end(), '\\', '/');   // (noted while the list had "/")
#endif
    const fs::path note = Platform_UserDir() / "library_reading.txt";   // (as an older version left it)
    for (const char* mark : { "", "!once" })   // (the second time before the search has read it)
    {
        std::string line = PathShown(image) + "\t" + std::to_string(fs::file_size(image)) + "\t" +
                           std::to_string((int64_t)fs::last_write_time(image).time_since_epoch().count()) + "\t\t" + mark + "\n";
        WriteHostFile(Platform_UserDir() / "library_cache.txt", line);
        WriteHostFile(note, reading + "\n");
        s_reports = 0;
        if (!*mark) CHECK(scan().size() == 1 && s_opened == 1 && Library_Crashed().empty() && s_reports == 0);
    }
    CHECK(scan().empty() && s_opened == 0 && s_reports == 1 && Library_Crashed() == std::vector<fs::path>{ image });
    CHECK(scan().empty() && s_opened == 0);

    // the same for a file that ended it while the hub only asked whether it is a game: its name was noted by then, and it isn't asked again
    s_odd = dir / "z.odd";
    WriteHostFile(s_odd, "made up");
    CHECK(scan().empty() && s_oddAsked == 1 && s_oddNoted == 1 && Notes() == 0);
    WriteHostFile(Platform_UserDir() / "library_cache.txt", ReadHostFile(Platform_UserDir() / "library_cache.txt") + PathShown(s_odd) + "\t" + std::to_string(fs::file_size(s_odd)) +
                  "\t" + std::to_string((int64_t)fs::last_write_time(s_odd).time_since_epoch().count()) + "\t\t!once\n");
    WriteHostFile(note, PathShown(s_odd) + "\n");
    for (int again = 0; again < 2; again++)
    {
        CHECK(scan().empty() && s_oddAsked == 1);
        std::vector<fs::path> ended = Library_Crashed();
        std::sort(ended.begin(), ended.end());
        CHECK(ended.size() == 2 && ended[1] == s_odd);
    }
    WriteHostFile(s_odd, "made up, another one now");   // (changed: looked at again)
    CHECK(scan().empty() && s_oddAsked == 2 && Library_Crashed() == std::vector<fs::path>{ image });
    fs::remove(s_odd);
    s_odd.clear();

    // a Wii disc without its key file: found, and said to need it. Nothing of that is remembered, so once the
    // key is there the unchanged file is an ordinary game, and only then known without opening it
    const fs::path wii = dir / "a.wbfs", packed = dir / "b.gcz", other = dir / "c.iso", cache = Platform_UserDir() / "library_cache.txt";
    WriteHostFile(wii, "WII disc");
    WriteHostFile(packed, "WII packed");
    WriteHostFile(other, "NOGAME");
    auto of = [&](const fs::path& p) {
        for (const LibraryImage& i : found)
            if (i.path == p) return i;
        return LibraryImage{};
    };
    for (int again = 0; again < 2; again++)
    {
        found = scan();
        CHECK(found.size() == 2 && s_opened == 3 && of(wii).needsKey == "Wii" && of(wii).id == "RZZE01" && of(wii).title == "W");
        CHECK(of(packed).needsKey == "Wii" && of(packed).id.empty() && Library_Unknown() == std::vector<fs::path>{ other });
        CHECK(Library_Crashed() == std::vector<fs::path>{ image });   // (that mark stays)
    }
    // what an older version left behind for them: the size and time are right, and there is no ID
    std::string old = ReadHostFile(cache);
    for (const fs::path& p : { wii, packed, other })
        old += PathShown(p) + "\t" + std::to_string(fs::file_size(p)) + "\t" + std::to_string((int64_t)fs::last_write_time(p).time_since_epoch().count()) + "\t\t\n";
    WriteHostFile(cache, old);
    s_haveKey = true;
    found = scan();
    CHECK(found.size() == 2 && s_opened == 3 && of(wii).needsKey.empty() && of(wii).id == "RZZE01" && of(packed).needsKey.empty());
    CHECK(Library_Unknown() == std::vector<fs::path>{ other } && ReadHostFile(cache).find("c.iso") == std::string::npos);
    CHECK(scan().size() == 2 && s_opened == 1 && Library_Crashed() == std::vector<fs::path>{ image });
    // a damaged disc of a small console (a PSP's here, cut off in the middle of a sector) is listed, so that the player reads what is wrong
    // with it, and its own console's reader is asked, not the one for GameCube and Wii discs; another program's file with the same ending
    // isn't opened at all. (Like c.iso it is no game that could be noted: opened once at each search, as it may be whole the next time)
    const fs::path hidden = dir / "d.bin", others = dir / "e.bin", plain = dir / "f.bin";
    WriteHostFile(hidden, std::string(16 * 2048, '\0') + "\1CD001\1" + std::string(1, '\0') + "PSP GAME                        " + std::string(0x200, '\0'));
    WriteHostFile(others, "SEGA SOMETHING  " + std::string(0x200, '\0'));
    WriteHostFile(plain, std::string(0x9000, 'x'));
    for (int again = 0; again < 2; again++) CHECK(scan().size() == 2 && s_opened == 2 && s_small == 1);
    std::vector<fs::path> listed = Library_Unknown();
    std::sort(listed.begin(), listed.end());
    CHECK(listed == std::vector<fs::path>({ other, hidden }) && Rom_Instead(hidden).find("PSP disc is damaged or cut off") != std::string::npos);
    // an Xbox game's program says nothing about what lies around it, in its own folder or in the scanned one; half an install is no game
    {
        const fs::path box = dir / "box" / "default.xbe", loose = dir / "default.xex";
        WriteHostFile(box, "XBOX01"), WriteHostFile(dir / "box" / "movies" / "g.iso", "GMOVIE"), WriteHostFile(dir / "box" / "h.iso", "NOGAME");
        found = scan();
        CHECK(found.size() == 4 && of(box).id == "XBOX01" && Library_Unknown().size() == 3);
        WriteHostFile(dir / "hub" / "game" / "X1.partial" / "half.iso", "GHALF1"), WriteHostFile(dir / "hub" / "game" / "X1.old" / "half.iso", "GHALF1");
        WriteHostFile(loose, "XBOX02");
        found = scan();
        CHECK(found.size() == 5 && of(loose).id == "XBOX02" && of(wii).id == "RZZE01");
        fs::remove(loose), fs::remove_all(dir / "box"), fs::remove_all(dir / "hub");
    }
    // a game that is a folder is listed once, whatever program of it is found besides; and with another file in it, the list knows it by its new
    // ID at the next search, as the installer does, though its main file is the same
    if (LibraryConsole_Find("psp"))
    {
        const auto word = [](uint32_t v) { return std::string{ (char)v, (char)(v >> 8), (char)(v >> 16), (char)(v >> 24) }; };
        std::string module(64, '\0');
        module.replace(0, 7, "\x7F" "ELF\1\1\1"), module[16] = '\xA0', module[17] = '\xFF', module[18] = 8;
        std::string package = std::string("\0PBP\0\0\1\0", 8);
        for (int i = 0; i < 8; i++) package += word(i < 7 ? 40 : 40 + 64);
        const fs::path pbp = dir / "kite" / "EBOOT.PBP";
        WriteHostFile(pbp, package + module), WriteHostFile(dir / "kite" / "a_part.prx", module + "1"), WriteHostFile(dir / "kite" / "data" / "z_part.prx", module + "2");
        found = scan();
        const std::string id = of(pbp).id;
        CHECK(found.size() == 3 && id.size() == 11 && Library_Unknown().size() == 2);
        WriteHostFile(dir / "kite" / "data" / "more.bin", "more");
        found = scan();
        RomInfo now;
        std::string why;
        CHECK(found.size() == 3 && Rom_Read(pbp, now, why) && of(pbp).id == now.id && now.id != id);
        fs::remove_all(dir / "kite");
    }
    // a disc's track that is called .iso isn't an unknown game beside the list that names it; one that no list names is
    {
        const fs::path list = dir / "disc" / "Own.cue", loose = dir / "disc" / "Loose.iso";
        WriteHostFile(list, "FILE \"Own (Track 1).iso\" BINARY\n  TRACK 01 MODE1/2048\n    INDEX 01 00:00:00\n");
        WriteHostFile(dir / "disc" / "Own (Track 1).iso", "NOGAME"), WriteHostFile(loose, "NOGAME");
        scan();
        const std::vector<fs::path> strange = Library_Unknown();
        CHECK(std::count(strange.begin(), strange.end(), list) == 1 && std::count(strange.begin(), strange.end(), loose) == 1 && strange.size() == 4);   // (with c.iso and d.bin)
        fs::remove_all(dir / "disc");
    }
    // thousands of files that aren't games stay cheap to look at each time
    for (int i = 0; i < 3000; i++) WriteHostFile(dir / "many" / (std::to_string(i) + ".iso"), "NOGAME");
    Seconds time;
    CHECK(scan().size() == 2 && s_opened == 3002 && s_small == 1);   // (c.iso and d.bin are still there)
    printf("library: 3001 files that aren't games looked at in %.2f s\n", time.Now());
    CHECK(time.Now() < 60);
    fs::remove_all(dir / "many");

    // The program ends, or the disk is full, while the hub's two lists are written: the old ones stay whole
    // (looked at in that moment: the new text is written, but not yet in the old one's place)
    fs::remove_all(dir);
    static fs::path list, cached;
    static std::string listBefore, cacheBefore;
    static int writes, whole;
    list = Platform_UserDir() / "library.txt", cached = cache;
    WriteHostFile(dir / "first.iso", "GALE01 made up");
    CHECK(scan().size() == 1);
    listBefore = ReadHostFile(list);
    cacheBefore = ReadHostFile(cached);
    CHECK(!listBefore.empty() && cacheBefore.find("first.iso") != std::string::npos);
    writes = whole = 0;
    g_saveFileFailClose = [](const fs::path&) {
        writes++;
        whole += ReadHostFile(list) == listBefore && ReadHostFile(cached) == cacheBefore;
        return true;
    };
    Library_SetFolders({}, false);
    CHECK(writes > 0 && whole == writes && ReadHostFile(list) == listBefore);
    writes = whole = 0;
    WriteHostFile(dir / "second.iso", "GALE02 made up");
    CHECK(scan().size() == 2);   // (the scan itself goes on without its cache)
    CHECK(writes > 0 && whole == writes && ReadHostFile(cached) == cacheBefore);
    g_saveFileFailClose = nullptr;
    CHECK(scan().size() == 2 && s_opened == 1);   // (the second file wasn't noted: opened again, then noted)
    CHECK(scan().size() == 2 && s_opened == 0);
    // another program holds the list all the time: the old one stays, and the hub's window isn't held up for long
    g_saveFileFailRename = [](const fs::path&, const fs::path&) { return true; };
    Seconds held;
    Library_SetFolders({}, false);
    const double waited = held.Now();
    g_saveFileFailRename = nullptr;
    printf("library: a list that can't be replaced takes %.2f s\n", waited);
    CHECK(waited < 1 && ReadHostFile(list) == listBefore);
    // many new games in one search: the list of what was learnt isn't written anew for each of them
    static int renames;
    renames = 0;
    for (int i = 0; i < 300; i++) WriteHostFile(dir / "new" / (std::to_string(i) + ".iso"), "GALE03 made up");
    g_saveFileFailRename = [](const fs::path&, const fs::path&) { renames++; return false; };
    Seconds took;
    CHECK(scan().size() == 302 && s_opened == 300);
    g_saveFileFailRename = nullptr;
    printf("library: 300 new games, the list written %d times in %.2f s\n", renames, took.Now());
    CHECK(renames >= 1 && renames <= 2 + (int)took.Now());
    CHECK(scan().size() == 302 && s_opened == 0);
    fs::remove_all(dir / "new");
    Library_SetFolders({}, false);
    CHECK(Library_Folders().empty() && !Library_Subfolders());
    Library_Stop();
}

// ---- the hub's look at a game file that is larger than what is held of it (n3ds/n3ds_console.h)
static void TestLargeGame()
{
    Bytes first(kRomWhole);
    std::string title;
    memcpy(&first[0], "3DSX\x2C", 5);
    const auto icon = [&](uint32_t at) { memcpy(&first[0x20], &at, 4); };
    icon((uint32_t)kRomWhole + 0x1000);   // its icon lies behind that
    CHECK(IsN3ds(first.data(), kRomWhole + 0x100000, title) && title.empty());
    icon((uint32_t)kRomWhole - 0x210);    // ... or goes on behind it
    memcpy(&first[kRomWhole - 0x210], "SMDH", 4);
    CHECK(IsN3ds(first.data(), kRomWhole + 0x100000, title) && title.empty());
    icon(0x1000);
    memcpy(&first[0x1000], "SMDH", 4), memcpy(&first[0x1208], "O\0w\0n", 5);
    CHECK(IsN3ds(first.data(), kRomWhole + 0x100000, title) && title == "Own");
}

// ---- Wii banners (ui/game_art.cpp)
static void TestBanner()
{
    uint32_t w = 0, h = 0;
    Bytes rgba;
    // a whole palette, then ones the file cuts short (the decoder may ask for any entry)
    for (auto [fmt, full] : { std::pair<uint32_t, size_t>{ TF_C4, 32 }, { TF_C8, 512 }, { TF_C14X2, 32768 } })
        for (size_t have : { full, full / 2, (size_t)2, (size_t)1 })
        {
            const Bytes tpl = Tpl(fmt, 32, 32, have);
            const Bytes bnr = Banner(U8({ { "logo.tpl", 0, (uint32_t)tpl.size() } }, tpl));
            CHECK(GameArt_DecodeWiiIcon(bnr, false, w, h, rgba) && w == 32 && h == 32 && rgba.size() == 32 * 32 * 4);
        }
    // thousands of entries over the same bytes; a picture list that repeats a big picture
    Seconds time;
    const Bytes tpl = Tpl(TF_C8, 1024, 1024, 512);
    std::vector<U8File> many;
    for (int i = 0; i < 20000; i++) many.push_back({ std::to_string(i) + ".tpl", 0, (uint32_t)tpl.size() });
    CHECK(!GameArt_DecodeWiiIcon(Banner(U8(many, tpl)), false, w, h, rgba));
    many.resize(40);
    GameArt_DecodeWiiIcon(Banner(U8(many, tpl)), false, w, h, rgba);
    CHECK(time.Now() < 60);
    // the pictures of a banner together have a limit, 16 times 1024x1024: the logo, which would be taken
    // before all others, is still read behind 15 of them, and no longer behind 16
    Bytes both = tpl;
    const Bytes logo = Tpl(TF_C8, 32, 32, 512);
    both.insert(both.end(), logo.begin(), logo.end());
    for (int big : { 15, 16 })
    {
        std::vector<U8File> files;
        for (int i = 0; i < big; i++) files.push_back({ "a" + std::to_string(10 + i) + ".tpl", 0, (uint32_t)tpl.size() });
        files.push_back({ "logo.tpl", (uint32_t)tpl.size(), (uint32_t)logo.size() });
        CHECK(GameArt_DecodeWiiIcon(Banner(U8(files, both)), false, w, h, rgba) && w == (big == 15 ? 32u : 1024u));
    }
}

// ---- saves (save_import.cpp, hw/gci_folder.cpp)
static void TestSaves()
{
    const fs::path waiting = s_root / "deep" / "saves_waiting";
    fs::create_directories(waiting);
    auto count = [&] {
        size_t n = 0;
        for (const auto& e : fs::recursive_directory_iterator(s_root / "deep")) n += e.is_regular_file();
        return n;
    };
    // a save of a game that isn't installed waits in a folder with its game's code
    Put(s_root / "in" / "good.gci", Save("GZZE01", "fine").Bytes());
    SaveImportResult r = SaveImport_All(s_root / "in" / "good.gci", {}, false, waiting);
    CHECK(r.imported == 1 && fs::exists(waiting / "GZZE" / "nand"));
    const size_t before = count();
    // a code that isn't a game's: no folder is made from it
    for (const char* id : { "../x01", "..\\x01", "/tmp01", "C:/x01", "a/..01", "\xFF\xFE\x80\x81" "01", "...." "01" })
    {
        const fs::path in = s_root / "in" / "bad.gci";
        Put(in, Save(id, "bad").Bytes());
        r = SaveImport_All(in, {}, false, waiting);
        CHECK(r.imported == 0);
    }
    CHECK(count() == before);
    CHECK(std::distance(fs::directory_iterator(waiting), fs::directory_iterator()) == 1);
    CHECK(std::distance(fs::directory_iterator(s_root / "deep"), fs::directory_iterator()) == 1);
    // the same for a Wii folder's name (its hex digits)
    Put(s_root / "wii" / "2e2e2f78" / "data" / "save.bin", Bytes(4));
    r = SaveImport_All(s_root / "wii", {}, true, waiting);
    CHECK(r.imported == 0 && count() == before);
}

// ---- graphics mods (gx/graphics_mods.cpp)
static void PutText(const fs::path& p, const std::string& s) { WriteHostFile(p, s); }
static void TestGraphicsMods()
{
    s_release.gameId = "GZZE01";
    const fs::path mods = GraphicsMods_UserDir(GameFolder_Current());
    auto list = [] {
        size_t user = 0;
        for (const GraphicsModInfo& m : GraphicsMods_List("GZZE01", GameFolder_Current())) user += m.source == "user";
        return user;
    };
    auto target = [](const std::string& name) {
        return R"({"meta":{"title":"T"},"groups":[{"name":"g","targets":[{"type":"efb","texture_filename":")" + name +
               R"("}]}],"features":[{"group":"g","action":"skip"}]})";
    };
    auto put = [&](const std::string& json) {
        fs::remove_all(mods);
        PutText(mods / "GZZE01" / "m" / "metadata.json", json);
        PutText(GameFolder_Current() / "graphic_mods.json",
                R"({"mods":[{"source":"user","path":"GZZE01/m/metadata.json","enabled":true,"weight":1}]})");
    };
    // names an EFB target may have, by the copy each acts on
    struct Name { const char* name; uint32_t w, h, f; };
    for (const Name& n : { Name{ "efb1_n000000_32x64_1", 32, 64, 1 }, { "efb1_640x480_6", 640, 480, 6 }, { "efb1_8x8_4_more", 8, 8, 4 },
                           { "efb1_1x2_x_16x16_5", 16, 16, 5 } })
    {
        put(target(n.name));
        CHECK(list() == 1);
        GraphicsMods_Load(true);
        uint32_t w = 1, h = 1;
        CHECK(GraphicsMods_BeforeEFB(n.w, n.h, n.f, w, h));
    }
    // ones it can't have: the mod isn't loaded, and nothing else happens
    for (const std::string& n : { std::string("efb1_32x"), std::string("efb1_99999999999999999999999x1_1"), std::string("x"),
                                  "efb1_" + std::string(300000, '1') + "x1_1", std::string("efb1_8x8_4b") })
    {
        put(target(n));
        CHECK(list() == 0);
        GraphicsMods_Load(true);
    }
    // a scale no texture can have
    put(R"({"groups":[{"name":"g","targets":[{"type":"efb","texture_filename":"efb1_8x8_4"}]}],)"
        R"("features":[{"group":"g","action":"scale","action_data":{"X":2,"Y":1e30,"Z":1}}]})");
    GraphicsMods_Load(true);
    uint32_t scaledW = 8, scaledH = 8;
    CHECK(!GraphicsMods_BeforeEFB(8, 8, 4, scaledW, scaledH) && scaledW == 16 && scaledH == 16384);
    // values of another type than they should be
    PutText(s_root / "game" / "secret.glsl", "OUTSIDE");
    auto pipeline = [](const std::string& assetName, const std::string& file, const std::string& type) {
        return R"({"groups":[{"name":"g","targets":[{"type":"efb","texture_filename":"efb1_8x8_4"}]}],)"
               R"("features":[{"group":"g","action":"custom_pipeline","action_data":{"material_asset":"mat"}}],)"
               R"("assets":[{"name":)" + assetName + R"(,"data":{}},{"name":"mat","data":{"metadata":"mat.json"}},)"
               R"({"name":"sh","data":{"metadata":"sh.json","pixel_shader":")" + file + R"("}}],"unused":)" + type + "}";
    };
    auto load = [&](const std::string& meta, const std::string& mat, const std::string& sh) {
        put(meta);
        PutText(mods / "GZZE01" / "m" / "mat.json", mat);
        PutText(mods / "GZZE01" / "m" / "sh.json", sh);
        PutText(mods / "GZZE01" / "m" / "p.glsl", "INSIDE");
        GraphicsMods_Load(true);
        return GraphicsMods_AfterEFB(8, 8, 4);
    };
    const std::string mat = R"({"shader_asset":"sh"})";
    auto good = load(pipeline("\"other\"", "p.glsl", "0"), mat, "{}");
    CHECK(good.size() == 1 && good[0]->pixel == "INSIDE");
    CHECK(load(pipeline("5", "p.glsl", "0"), mat, "{}").size() == 1);
    CHECK(load(pipeline("\"other\"", "p.glsl", "0"), mat, R"({"properties":[{"type":3,"code_name":[]}]})").empty());
    CHECK(load(pipeline("\"other\"", "p.glsl", "0"), R"({"shader_asset":"sh","textures":[{"asset":7}]})",
               R"({"samplers":[{"name":"a","type":1}]})").size() == 1);
    CHECK(load(pipeline("\"other\"", "p.glsl", "0"), mat, R"({"samplers":[{"name":{},"type":1}]})").empty());
    // a file of the mod is inside the mods folder
    for (const char* out : { "../../../secret.glsl", "../../../../game/secret.glsl" })
        CHECK(load(pipeline("\"other\"", out, "0"), mat, "{}").empty());
    CHECK(load(pipeline("\"other\"", ".", "0"), mat, "{}").empty());   // (a folder)
    // the list of mods that are on, with values of another type
    put(target("efb1_8x8_4"));
    PutText(GameFolder_Current() / "graphic_mods.json", R"({"mods":[{"source":1,"path":[],"enabled":"yes","weight":"x"},7]})");
    CHECK(list() == 1);
    CHECK(GraphicsMods_SetEnabled("GZZE01", GameFolder_Current(), "user", "GZZE01/m/metadata.json", true));
}

// ---- a mod's own list of code parts (mods/code_mods.cpp)
static void TestCodeMods()
{
    const fs::path mod = s_root / "mods" / "m";
    PutText(s_root / "mods" / "outside.cpp", "//");
    PutText(mod / "hooks" / "a.cpp", "//");
    PutText(mod / "mod.json", R"({"code":{"hooks":["hooks/a.cpp","../outside.cpp","/etc/hostname","C:\\x.cpp"]}})");
    const CodeModInfo info = CodeMods_Scan(mod);
    CHECK(info.parts.size() == 1 && info.parts[0].find("hooks/a.cpp") != std::string::npos);
    CHECK(info.unsupported.size() == 3);
    // a folder where a file should be
    PutText(mod / "mod.json", R"({"code":{"hooks":["hooks","hooks/a.cpp"]}})");
    CHECK(CodeMods_Scan(mod).parts.size() == 2);
}

// ---- FIFO recordings (gx/fifo_file.h)
static void TestFifo()
{
    const fs::path p = s_root / "r.rafifo";
    auto record = [](std::string& s, char type, uint32_t size, uint32_t comp, const std::string& data) {
        s += type;
        s.append((const char*)&size, 4);
        s.append((const char*)&comp, 4);
        s += data;
    };
    auto read = [&](const std::string& s, std::vector<FifoFileRecord>& out) {
        out.clear();
        PutText(p, s);
        FILE* f = fopen(p.string().c_str(), "rb");
        const int frames = FifoFile_ReadRecords(f, out);
        fclose(f);
        return frames;
    };
    std::string raw(100000, 'x'), packed(compressBound(100000), '\0');
    uLongf n = (uLongf)packed.size();
    compress2((Bytef*)packed.data(), &n, (const Bytef*)raw.data(), (uLong)raw.size(), 1);
    packed.resize(n);
    std::string good;
    record(good, 'C', 100000, (uint32_t)n, packed);
    record(good, 'F', 0, 0, "");
    std::vector<FifoFileRecord> records;
    Bytes data;
    CHECK(read(good, records) == 1 && records.size() == 2 && FifoFile_Unpack(records[0], data) && data.size() == 100000);
    // a record that says it is bigger than the file, or unpacks to more than it can: what is before it plays
    for (auto [size, comp] : { std::pair<uint32_t, uint32_t>{ 8, 0xFFFFFFF0u }, { 0xFFFFFFFFu, 4 }, { 1u << 28, 4 } })
    {
        std::string bad = good;
        record(bad, 'C', size, comp, "abcd");
        CHECK(read(bad, records) == 1 && records.size() == 2);
    }
}

// ---- an installed game's file table (ios/disc.cpp)
static void TestDisc()
{
    const fs::path data = s_root / "disc";
    Bytes boot(0x440);
    memcpy(boot.data(), "GZZE01", 6);
    Be32(boot, 0x1C, 0xC2339F3D);
    Put(data / "sys" / "boot.bin", boot);
    // count folders, each inside the one before, and a file in the last
    auto open = [&](uint32_t count) {
        Bytes f((count + 2) * 12);
        Be32(f, 0, 0x01000000);
        Be32(f, 8, count + 2);
        for (uint32_t i = 1; i <= count; i++)
        {
            Be32(f, i * 12, 0x01000000);
            Be32(f, i * 12 + 4, i - 1);
            Be32(f, i * 12 + 8, count + 2);
        }
        f.push_back('d');
        f.push_back(0);
        Put(data / "sys" / "fst.bin", f);
        return Disc_Open(data.string(), "", {});
    };
    CHECK(open(0) && open(20));
    CHECK(!open(5000));
}

#ifdef _WIN32
int wmain(int count, wchar_t** values)
#else
int main(int count, char** values)
#endif
{
    if (count == 5 && fs::path(values[1]) == "--search") return SearchAsAnotherHub(fs::path(values[2]).string().c_str(), values[3], values[4]);
    s_root = FreshTestRoot("recomparch_damaged_test_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    TestXbox();
    TestNames();
    TestLibrary();
    TestEndedSearch();
    TestLargeGame();
    TestBanner();
    TestSaves();
    TestGraphicsMods();
    TestCodeMods();
    TestFifo();
    TestDisc();
    std::error_code ec;
    fs::remove_all(s_root, ec);   // only the folder this test made
    return TestSummary();
}
