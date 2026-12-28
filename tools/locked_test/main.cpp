// SPDX-License-Identifier: GPL-3.0-or-later
// recomparch_locked_test: encrypted games of the PlayStation 3, Vita, Wii U, 3DS and PSP from the player's file to the installed
// game (runtime/install/locked_games.h, install.h), as the hub installs them. Every game, key, licence and value is made up here
// (the makers are the key tests' own); nothing comes from a console or a game. In a build without player keys it checks that
// readable games still install and encrypted ones are left alone.
#include "locked_test.h"

#include "cafe/wiiu_console.h"
#include "install/library_consoles.h"
#include "install/releases.h"
#include "install/verify.h"
#include "n3ds/n3ds_console.h"
#include "ps3/ps3_console.h"
#include "vita/vita_console.h"

#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#ifndef __APPLE__
#include <malloc.h>
#endif
#include <new>
#include <random>

namespace fs = std::filesystem;
int g_checks = 0, g_failed = 0;

// ---- this program's own new and delete, for locked_test::Watch: a key that wasn't overwritten is still in the memory that is given back.
// (New blocks are always emptied, also before it watches: one that was given out earlier and is given back meanwhile would else be
// blamed for what somebody before its owner had left in it)
static std::vector<locked_test::Data>* s_secrets = nullptr;
static std::atomic<bool> s_watch{ false };
static std::atomic<int> s_left{ 0 };
static size_t BlockSize(void* p)
{
#ifdef _WIN32
    return _msize(p);
#elif defined(__APPLE__)
    return 0;
#else
    return malloc_usable_size(p);
#endif
}
void* operator new(size_t n)
{
    void* p = std::malloc(n ? n : 1);
    if (!p) throw std::bad_alloc();
    std::memset(p, 0, BlockSize(p));
    return p;
}
void* operator new[](size_t n) { return operator new(n); }
// (the library asks this way for the room that it sorts in)
void* operator new(size_t n, const std::nothrow_t&) noexcept
{
    void* p = std::malloc(n ? n : 1);
    if (p) std::memset(p, 0, BlockSize(p));
    return p;
}
void* operator new[](size_t n, const std::nothrow_t& t) noexcept { return operator new(n, t); }
void operator delete(void* p) noexcept
{
    if (p && s_watch)
    {
        const uint8_t* b = (const uint8_t*)p;
        const size_t size = BlockSize(p);
        for (const locked_test::Data& s : *s_secrets)
            for (const uint8_t* at = b; size >= s.size() && (at = (const uint8_t*)std::memchr(at, s[0], size - s.size() + 1 - (size_t)(at - b))) != nullptr; at++)
            {
                if (!std::memcmp(at, s.data(), s.size()))
                {
                    s_left++;
                    break;
                }
                if (at == b + (size - s.size())) break;
            }
    }
    std::free(p);
}
void operator delete[](void* p) noexcept { operator delete(p); }
void operator delete(void* p, size_t) noexcept { operator delete(p); }
void operator delete[](void* p, size_t) noexcept { operator delete(p); }

// ---- this program's library consoles, in place of library_consoles.cpp's: the same in every build, whichever libraries it makes.
// The PSP's row is a stand-in with what the installer needs of it
static bool IsPsp(const uint8_t* rom, size_t size, std::string& title)
{
    title.clear();
    return size >= 4 && !std::memcmp(rom, "\x7F" "ELF", 4);
}
static const LibraryConsole kPsp = {
    .rom = { .console = "psp", .name = "PSP", .core = "core_psp", .family = "psp", .idPrefix = "PSP", .extensions = ".pbp",
             .pads = 1, .color = {}, .recognise = IsPsp, .unfinished = true, .library = "recomparch_psp" },
    .files = "PBP",
};
static const LibraryConsole* const kAll[] = { &kLibraryConsole_ps3, &kLibraryConsole_vita, &kLibraryConsole_wiiu, &kLibraryConsole_n3ds, &kPsp };
const LibraryConsole* LibraryConsole_At(size_t i) { return i < std::size(kAll) ? kAll[i] : nullptr; }
const LibraryConsole* LibraryConsole_Find(const char* console)
{
    for (const LibraryConsole* c : kAll)
        if (console && !std::strcmp(c->rom.console, console)) return c;
    return nullptr;
}

static void ShowAll(bool on)
{
#ifdef _WIN32
    _putenv_s("RECOMP_UNFINISHED_CONSOLES", on ? "1" : "");
#else
    setenv("RECOMP_UNFINISHED_CONSOLES", on ? "1" : "", 1);
#endif
}

namespace locked_test
{
Watch::Watch(std::vector<Data> secrets)
{
    s_secrets = new std::vector<Data>(std::move(secrets));
    s_left = 0;
}
void Watch::Start() { s_watch = true; }
Watch::~Watch()
{
    s_watch = false;
    delete s_secrets;
    s_secrets = nullptr;
}
int Watch::Left() const { return s_left; }
Data Hex(const Data& value, bool upper)
{
    Data out;
    for (const uint8_t b : value)
        for (const int half : { b >> 4, b & 15 }) out.push_back((uint8_t)(upper ? "0123456789ABCDEF" : "0123456789abcdef")[half]);
    return out;
}
static fs::path s_root;
fs::path Root() { return s_root; }
fs::path Write(const fs::path& file, const Data& data)
{
    std::error_code ec;
    fs::create_directories(file.parent_path(), ec);
    std::ofstream(file, std::ios::binary | std::ios::trunc).write((const char*)data.data(), (std::streamsize)data.size());
    return file;
}
Data Read(const fs::path& file)
{
    std::ifstream in(file, std::ios::binary);
    return Data(std::istreambuf_iterator<char>(in), {});
}
bool SaveKeys(PlayerKey which, const NamedKeys& keys)
{
    std::string text, error;
    for (const auto& [name, value] : keys)
    {
        text += name + " = ";
        for (const uint8_t b : value) text += "0123456789ABCDEF"[b >> 4], text += "0123456789ABCDEF"[b & 15];
        text += "\n";
    }
    KeyBytes bytes;
    return PlayerKey_Parse(which, text, bytes) && PlayerKey_Save(which, bytes, error);
}
void NoKeys()
{
    std::error_code ec;
    fs::remove_all(PlayerKey_Path(PlayerKey::Ps3).parent_path(), ec);
}

Installed Install(const fs::path& file, const InstallAnswers& answers, bool cancel)
{
    static int s_count = 0;
    Installed out;
    InstallProgress progress;
    progress.answers = answers;
    progress.cancel = cancel;
    std::string id = Install_GameId(file);
    if (id.empty()) id = "x";
    const fs::path dest = s_root / "games" / std::to_string(++s_count) / "game" / id;
    out.result = Install_Run(file, dest, progress, out.error, true, &out.to);
    out.question = progress.question;
    out.done = progress.done, out.total = progress.total;
    return out;
}
bool Good(const Installed& i, const Data& main)
{
    std::string problem;
    if (i.result != InstallResult::Ok) return printf("  not installed: %s\n", i.error.c_str()), false;
    if (Install_QuickCheck(i.to, problem) != DataStatus::Ok) return printf("  the check says: %s\n", problem.c_str()), false;
    VerifyProgress whole;
    if (Install_FullCheck(i.to, whole, problem) != DataStatus::Ok) return printf("  the full check says: %s\n", problem.c_str()), false;
    if (Release_InstalledId(i.to) != i.to.filename().string()) return printf("  another ID than its folder\n"), false;
    RomInfo info;
    if (!Rom_ReadInstall(i.to, info) || info.title.empty()) return printf("  the marker can't be read\n"), false;
    if (i.question.what != InstallNeeds::Nothing || !i.done || i.done > i.total) return printf("  %llu of %llu bytes\n", (unsigned long long)i.done, (unsigned long long)i.total), false;
    if (Read(Rom_MainFile(i.to)) != main || Rom_ProgramFile(i.to) != Rom_MainFile(i.to)) return printf("  the main file is another\n"), false;
    return true;
}
bool Failed(const Installed& i, const std::string& words, InstallNeeds asks)
{
    std::error_code ec;
    const bool right = i.result != InstallResult::Ok && i.error.find(words) != std::string::npos && i.question.what == asks && (asks == InstallNeeds::Nothing || i.question.text == i.error);
    if (!right) printf("  result %d, asks %d: %s\n", (int)i.result, (int)i.question.what, i.error.c_str());
    const fs::path all = i.to.parent_path();
    const bool clean = !fs::exists(all, ec) || fs::is_empty(all, ec);
    if (!clean) printf("  something is left in %s\n", all.string().c_str());
    return right && clean;
}
bool WantsKey(const Installed& i, PlayerKey which)
{
    PlayerKey asked = PlayerKey::Wii;
    return Failed(i, "key file is needed") && PlayerKey_IsMissingError(i.error, &asked) && asked == which;
}
bool Holds(const fs::path& folder, const Data& secret)
{
    std::error_code ec;
    for (fs::recursive_directory_iterator it(folder, ec), end; !ec && it != end; it.increment(ec))
    {
        if (!it->is_regular_file(ec)) continue;
        const Data d = Read(it->path());
        if (std::search(d.begin(), d.end(), secret.begin(), secret.end()) != d.end()) return true;
    }
    return false;
}
Data Sfo(const std::string& title)
{
    Data b(20 + 16, 0);
    const auto put = [&](size_t at, uint32_t v) { for (int i = 0; i < 4; i++) b[at + i] = (uint8_t)(v >> 8 * i); };
    put(0, 0x46535000), put(4, 0x101), put(8, 36), put(12, 44), put(16, 1);
    b[22] = 4, b[23] = 2;
    put(24, (uint32_t)title.size() + 1), put(28, 128), put(32, 0);
    const std::string text = std::string("TITLE\0\0\0", 8) + title;
    b.insert(b.end(), text.begin(), text.end());
    b.resize(44 + 128);
    return b;
}
}   // namespace locked_test

int main()
{
    using namespace locked_test;
    s_root = fs::temp_directory_path() / ("recomparch_locked_test_" + std::to_string(std::random_device{}()));
    std::error_code ec;
    fs::create_directories(s_root, ec);
    PlayerKey_SetFolder(s_root / "player");

    // a hidden console takes no part: not its files, not their endings
    ShowAll(false);
    Data psp(0x200, 0);
    std::memcpy(psp.data(), "~PSP", 4);
    const fs::path hidden = Write(s_root / "hidden" / "EBOOT.BIN", psp);
    CHECK(!LockedGame_Is(hidden) && Install_GameId(hidden).empty());
    const std::vector<std::string> few = LockedGame_Endings();
    const auto has = [&](const char* ending) { return std::find(few.begin(), few.end(), ending) != few.end(); };
    CHECK(has("wud") && has("cia") && !has("prx"));
    // the watch itself: it sees a block that still has the bytes, and none that was overwritten
    {
        const Data secret(20, 0xA7);
        Watch watch({ secret });
        watch.Start();
        { Data copy = secret; std::memset(copy.data(), 0, copy.size()); volatile uint8_t keep = copy[3]; (void)keep; }
#ifndef __APPLE__
        const int before = watch.Left();
        { std::vector<uint8_t>* copy = new std::vector<uint8_t>(secret); volatile uint8_t keep = (*copy)[3]; (void)keep; delete copy; }
        CHECK(before == 0 && watch.Left() == 1);
#endif
    }
    // and not what was in a block before its owner got it, when he got it before the watch
    {
        const Data secret(20, 0xB6);
        uint8_t* first = new uint8_t[200];
        for (int i = 0; i < 200; i++) ((volatile uint8_t*)first)[i] = 0xB6;
        delete[] first;
        uint8_t* second = new uint8_t[200];   // (most likely the same block)
        ((volatile uint8_t*)second)[0] = 1;
        Watch watch({ secret });
        watch.Start();
        delete[] second;
        CHECK(watch.Left() == 0);
    }
    ShowAll(true);
    CHECK(LockedGame_Is(hidden) == PlayerKey_Supported());   // (the same file, once the console is shown)
    CHECK(LockedGame_Endings().size() > few.size());
    // the consoles in the hub that offer a key file (consoles.cpp takes it from the row)
    CHECK(kLibraryConsole_ps3.needsKey && kLibraryConsole_ps3.key == PlayerKey::Ps3 && kLibraryConsole_vita.needsKey && kLibraryConsole_vita.key == PlayerKey::Vita);
    CHECK(kLibraryConsole_wiiu.needsKey && kLibraryConsole_wiiu.key == PlayerKey::WiiU);
    CHECK(kLibraryConsole_n3ds.needsKey && kLibraryConsole_n3ds.key == PlayerKey::N3ds);
    // files with such names that are nothing of the kind
    for (const char* name : { "EBOOT.BIN", "title.tmd", "a.wud", "a.wux", "a.cia", "a.3ds", "a.cci", "a.cxi", "a.self", "a.iso", "a.vpk", "a.pbp", "a.prx" })
    {
        CHECK(!LockedGame_Is(Write(s_root / "other" / name, Data(0x20000, 0x41))));
        CHECK(!LockedGame_Is(Write(s_root / "empty" / name, {})) && !LockedGame_Is(s_root / "none" / name));
    }
    Ps3();
    Vita();
    WiiU();
    N3ds();
    Psp();
    fs::remove_all(s_root, ec);
    printf("%s (locked games%s, %d checks, %d failed)\n", g_failed ? "FAILED" : "OK", PlayerKey_Supported() ? "" : ", without player keys", g_checks, g_failed);
    return g_failed ? 1 : 0;
}