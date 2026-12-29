// SPDX-License-Identifier: GPL-3.0-or-later
// recomparch_gba_save_test: a GBA cartridge's save (runtime/hw/gba_save.cpp), alone and under mGBA with a
// cartridge of our own that does nothing: written when mGBA says so, whole or not at all, and a disk that takes
// nothing more doesn't end the program. Usage: recomparch_gba_save_test   (works in the system's temporary folder)
#include "hw/gba_save.h"

#include <algorithm>
#include <cstdint>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

#include <fcntl.h>
#include <mgba-util/vfs.h>
#include <mgba/core/core.h>
#include <mgba/core/log.h>
#ifndef _WIN32
#include <csignal>
#include <sys/resource.h>
#endif

namespace fs = std::filesystem;

static int s_checks, s_failed;
static void Check(bool good, const char* what)
{
    s_checks++;
    if (!good) s_failed++, std::printf("FAILED: %s\n", what);
}

using Bytes = std::vector<uint8_t>;
static Bytes File(const fs::path& p)
{
    std::ifstream f(p, std::ios::binary);
    return Bytes((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
}
static void Put(const fs::path& p, const Bytes& b) { std::ofstream(p, std::ios::binary).write((const char*)b.data(), (std::streamsize)b.size()); }
// a write that fails on purpose (platform/save_file.h): the disk is full, or another program has the save open
static void Full(bool on) { g_saveFileFailClose = on ? +[](const fs::path&) { return true; } : nullptr; }
static void Blocked(bool on) { g_saveFileFailRename = on ? +[](const fs::path&, const fs::path& to) { return to.extension() == ".sav"; } : nullptr; }
static int Beside(const fs::path& save)   // files that belong to this save
{
    int n = 0;
    for (const auto& e : fs::directory_iterator(save.parent_path())) n += e.path() != save && e.path().filename().native().starts_with(save.filename().native());
    return n;
}

static void Alone(const fs::path& dir)
{
    const fs::path p = dir / fs::path(u8"s\u00e4ve.sav");
    std::string told;
    const auto tell = [&](bool good) { told += good ? '+' : '-'; };
    VFile* vf = GbaSave_Open(p, tell);
    Check(vf && vf->size(vf) == 0, "no file yet: an empty save");
    if (!vf) return;
    Check(!fs::exists(p), "nothing is written before there is something");
    vf->truncate(vf, 0x8000);
    uint8_t* m = (uint8_t*)vf->map(vf, 0x8000, MAP_WRITE);
    memset(m, 0xFF, 0x8000);
    m[5] = 1;
    Check(vf->sync(vf, m, 0x8000), "sync");
    Bytes want(0x8000, 0xFF);
    want[5] = 1;
    Check(File(p) == want, "what the game wrote is in the file");
    // (held from the comparison to what is remembered, not only while the file is written: platform/save_gate.h)
    static int s_held;
    s_held = 0;
    g_saveFileFailRename = +[](const fs::path&, const fs::path&) { s_held = t_saveDepth; return false; };
    m[6] = 1, want[6] = 1;
    Check(vf->sync(vf, m, 0x8000) && File(p) == want && s_held == 2 && g_saveGate == 0, "the program can't be ended in the middle of a save");
    Blocked(false);

    // Nothing can be written
    Full(true);
    m[5] = 2;
    Check(!vf->sync(vf, m, 0x8000) && !vf->sync(vf, m, 0x8000), "a write that failed says so");
    Check(File(p) == want, "the old save is still whole");
    Check(told == "-", "told once");
    Full(false);
    want[5] = 2;
    Check(vf->sync(vf, m, 0x8000) && File(p) == want && told == "-+", "tried again: written, and told");

    // mGBA puts its clock behind the save: takes the memory back, writes there, asks for the memory again
    vf->unmap(vf, m, 0x8000);
    vf->seek(vf, 0x8000, SEEK_SET);
    Check(vf->write(vf, "0123456789\nabcde", 16) == 16 && vf->size(vf) == 0x8010, "something behind it");
    Check(File(p).size() == 0x8010, "what is written behind it goes to disk at once, not only at the close");
    Check(vf->map(vf, 0x8000, MAP_WRITE) == m && m[5] == 2, "the same memory");
    uint8_t* copy = (uint8_t*)vf->map(vf, 0x8000, MAP_READ);
    copy[5] = 9;
    vf->unmap(vf, copy, 0x8000);
    m[6] = 3;
    Check(vf->close(vf), "close");
    want[6] = 3;
    want.insert(want.end(), (const uint8_t*)"0123456789\nabcde", (const uint8_t*)"0123456789\nabcde" + 16);
    Check(File(p) == want, "closing writes what was left, and nothing from a copy");
    Check(!Beside(p), "nothing is left beside it");

    vf = GbaSave_Open(p);
    char line[32];
    Check(vf && vf->size(vf) == 0x8010 && vf->seek(vf, -16, SEEK_END) == 0x8000 && vf->readline(vf, line, sizeof line) == 11 && !strcmp(line, "0123456789\n") &&
              vf->read(vf, line, 32) == 5 && vf->read(vf, line, 32) == 0 && vf->seek(vf, -1, SEEK_SET) == -1, "read again");
    const auto time = fs::last_write_time(p);
    if (vf) vf->close(vf);
    Check(fs::last_write_time(p) == time, "a save nobody changed isn't written");

    // Another program has the save open: the old one stays whole, the new one beside it, and it is said
    told.clear();
    vf = GbaSave_Open(p, tell);
    m = vf ? (uint8_t*)vf->map(vf, 0x8000, MAP_WRITE) : nullptr;
    if (m)
    {
        m[8] = 5;
        Blocked(true);
        Check(!vf->sync(vf, m, 0x8000) && File(p) == want && Beside(p) == 1 && told == "-", "a blocked save: the old one as it was");
        want[8] = 5;
        Blocked(false);
        Check(vf->sync(vf, m, 0x8000) && File(p) == want && told == "-+" && !Beside(p), "and the next try writes it");
        // blocked, and then the game takes the change back: the newer state doesn't come back at the next start
        Blocked(true);
        m[9] = 7;
        Check(!vf->sync(vf, m, 0x8000) && Beside(p) == 1 && told == "-+-", "blocked again");
        m[9] = want[9];
        Check(vf->sync(vf, m, 0x8000) && File(p) == want && !Beside(p) && told == "-+-+", "taken back: nothing waits beside the save");
        Check(vf->sync(vf, m, 0x8000) && vf->sync(vf, m, 0x8000) && told == "-+-+", "taken back: said once");
        Blocked(false);
        // blocked until the game ends: it is the save at the next start, also when it is still blocked then
        const Bytes old = want;
        m[9] = 6;
        want[9] = 6;
        Blocked(true);
        vf->close(vf);
        Check(File(p) == old && Beside(p) == 1 && told == "-+-+-", "blocked to the end, and said again");
        std::vector<SaveFileFound> found;
        const auto finds = [&](const SaveFileFound& s) { found.push_back(s); };
        vf = GbaSave_Open(p, {}, finds);
        m = vf ? (uint8_t*)vf->map(vf, 0x8000, MAP_WRITE) : nullptr;
        Check(m && m[9] == 6 && found.size() == 1 && found[0].state == SaveFileFound::Waiting, "still blocked: the newer one is read");
        Blocked(false);
        if (vf) vf->close(vf);
        Check(File(p) == want && !Beside(p), "and written when it can be, though the game changed nothing");
    }

    // What an earlier version left beside the save when it was ended in the middle of a write goes, unless it is new
    fs::path left = p;
    left += ".tmp";
    Put(left, { 1 });
    if ((vf = GbaSave_Open(p))) vf->close(vf);
    Check(fs::exists(left), "a new .tmp file may be another program's");
    fs::last_write_time(left, fs::last_write_time(left) - std::chrono::hours(1));
    if ((vf = GbaSave_Open(p))) vf->close(vf);
    Check(!fs::exists(left) && File(p) == want, "an old one is gone, and the save as it was");

    // Cut short and grown again: what was cut off doesn't come back (128 KB, then 32 KB, then 64 KB)
    const fs::path q = dir / "shrink.sav";
    vf = GbaSave_Open(q);
    if (vf)
    {
        vf->truncate(vf, 0x20000);
        uint8_t* big = (uint8_t*)vf->map(vf, 0x20000, MAP_WRITE);
        memset(big, 0xAB, 0x20000);
        vf->sync(vf, big, 0x20000);
        vf->truncate(vf, 0x8000);
        vf->truncate(vf, 0x10000);
        Check(vf->size(vf) == 0x10000, "the size follows");
        Bytes grown(0x10000, 0xAB);
        std::fill(grown.begin() + 0x8000, grown.end(), 0);
        Check(Bytes(big, big + 0x10000) == grown, "grown again: zeros where it was cut off, in memory");
        vf->sync(vf, big, 0x10000);
        vf->close(vf);
        Check(File(q) == grown, "and in the file");
    }

    // A map larger than the file doesn't grow it: an 8 KB map over a 512-byte EEPROM save stays 512 bytes (rev-gb9's case)
    const fs::path e = dir / "eeprom.sav";
    Put(e, Bytes(512, 0x11));
    vf = GbaSave_Open(e);
    if (vf)
    {
        uint8_t* room = (uint8_t*)vf->map(vf, 0x2000, MAP_WRITE);
        room[0] = 0x22;
        vf->sync(vf, room, 0x2000);
        Check(vf->size(vf) == 512, "an 8 KB map over a 512-byte save: still 512 bytes");
        vf->close(vf);
        Bytes small(512, 0x11);
        small[0] = 0x22;
        Check(File(e) == small, "and the file too, with the change in it");
    }

    Put(dir / "big.sav", Bytes((1 << 20) + 1, 7));
    Check(!GbaSave_Open(dir / "big.sav") && fs::file_size(dir / "big.sav") == (1 << 20) + 1, "a file too big for a save is left alone");
    Check(!GbaSave_Open(dir), "a folder is no save");
#ifndef _WIN32
    // The system takes 1000 bytes and no more, as a disk that is nearly full does
    vf = GbaSave_Open(p);
    m = (uint8_t*)vf->map(vf, 0x8000, MAP_WRITE);
    m[7] = 4;
    rlimit old{}, small{};
    getrlimit(RLIMIT_FSIZE, &old);
    small = { 1000, old.rlim_max };
    signal(SIGXFSZ, SIG_IGN);
    setrlimit(RLIMIT_FSIZE, &small);
    const bool said = vf->sync(vf, m, 0x8000);
    vf->truncate(vf, 1010);     // (so few that they only go out when the file is closed)
    const bool said_small = vf->sync(vf, nullptr, 0);
    vf->close(vf);
    setrlimit(RLIMIT_FSIZE, &old);
    Check(!said && !said_small, "a file cut short is no success");
    Check(File(p) == want && !Beside(p), "and the old save is still whole");
#endif
}

static void UnderMgba(const fs::path& dir)
{
    static mLogger quiet{ [](mLogger*, int, mLogLevel, const char*, va_list) {}, nullptr };
    mLogSetDefaultLogger(&quiet);
    const fs::path p = dir / "game.sav";
    static uint8_t rom[0x200] = { 0xFE, 0xFF, 0xFF, 0xEA };     // b .
    rom[0xB2] = 0x96;
    for (int turn = 0; turn < 3; turn++)    // 0: a new save; 1: nothing can be written; 2: it's still the first
    {
        mCore* core = mCoreCreate(mPLATFORM_GBA);
        core->init(core);
        mCoreInitConfig(core, "recomparch");
        mCoreConfigSetIntValue(&core->config, "useBios", 0);
        mCoreConfigSetIntValue(&core->config, "skipBios", 1);
        std::vector<mColor> pixels(240 * 160);
        core->setVideoBuffer(core, pixels.data(), 240);
        core->loadROM(core, VFileFromConstMemory(rom, sizeof rom));
        int failures = 0;
        VFile* vf = GbaSave_Open(p, [&](bool good) { failures += !good; });
        Check(vf && core->loadSave(core, vf), "mGBA takes the save");
        core->reset(core);
        Full(turn == 1);
        if (turn == 2) Check(core->busRead8(core, 0x0E000010) == 0x5A, "the first save is read");
        else core->busWrite8(core, 0x0E000010, turn ? 0xA5 : 0x5A);
        for (int k = 0; k < 90; k++) core->runFrame(core);
        if (turn == 0) Check(File(p).size() >= 0x8000 && File(p)[0x10] == 0x5A, "written while the game runs");
        if (turn == 1) Check(failures == 1 && core->busRead8(core, 0x0E000010) == 0xA5, "a full disk: the game goes on with its save in memory");
        mCoreConfigDeinit(&core->config);
        core->deinit(core);
        Full(false);
        Check(File(p)[0x10] == 0x5A, "the save on disk");
    }
}

int main()
{
    const fs::path dir = fs::temp_directory_path() / ("recomparch-gba-save-test-" + std::to_string((uintptr_t)&s_checks ^ (uintptr_t)std::rand()) + "-" +
                                                      std::to_string((long long)fs::file_time_type::clock::now().time_since_epoch().count()));   // (libc++: a 128-bit count)
    fs::create_directories(dir);
    Alone(dir);
    UnderMgba(dir);
    std::error_code ec;
    fs::remove_all(dir, ec);
    std::printf("%d checks, %d failed\n", s_checks, s_failed);
    return s_failed != 0;
}
