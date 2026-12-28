// SPDX-License-Identifier: GPL-3.0-or-later
// recomparch_gba_save_test: a GBA cartridge's save (runtime/hw/gba_save.cpp), alone and under mGBA with a
// cartridge of our own that does nothing: written when mGBA says so, whole or not at all, and a disk that takes
// nothing more doesn't end the program. Usage: recomparch_gba_save_test   (works in the system's temporary folder)
#include "hw/gba_save.h"

#include <algorithm>
#include <cstdint>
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
// a save write that fails on purpose at one step ("rename"; "" for none): gba_save.cpp Write()
static void Fault(const char* step)
{
#ifdef _WIN32
    _putenv_s("RECOMP_GBA_SAVE_FAULT", step);
#else
    setenv("RECOMP_GBA_SAVE_FAULT", step, 1);
#endif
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

    // Nothing can be written: a folder (not empty, so it can't be removed) has the name of the file beside it
    fs::path beside = p;
    beside += ".tmp";
    fs::create_directory(beside);
    Put(beside / "x", { 1 });
    m[5] = 2;
    Check(!vf->sync(vf, m, 0x8000) && !vf->sync(vf, m, 0x8000), "a write that failed says so");
    Check(File(p) == want, "the old save is still whole");
    Check(told == "-", "told once");
    Check(File(beside / "x") == Bytes{ 1 }, "what was in the way is left as it was");
    fs::remove_all(beside);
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
    Check(!fs::exists(beside), "nothing is left beside it");

    vf = GbaSave_Open(p);
    char line[32];
    Check(vf && vf->size(vf) == 0x8010 && vf->seek(vf, -16, SEEK_END) == 0x8000 && vf->readline(vf, line, sizeof line) == 11 && !strcmp(line, "0123456789\n") &&
              vf->read(vf, line, 32) == 5 && vf->read(vf, line, 32) == 0 && vf->seek(vf, -1, SEEK_SET) == -1, "read again");
    const auto time = fs::last_write_time(p);
    if (vf) vf->close(vf);
    Check(fs::last_write_time(p) == time, "a save nobody changed isn't written");

    // The rename that puts the new file in place fails: the old save stays whole, nothing is left beside it, and it is said
    told.clear();
    vf = GbaSave_Open(p, tell);
    m = vf ? (uint8_t*)vf->map(vf, 0x8000, MAP_WRITE) : nullptr;
    if (m)
    {
        m[8] = 5;
        Fault("rename");
        const bool said = vf->sync(vf, m, 0x8000);
        Fault("");
        Check(!said && File(p) == want && !fs::exists(beside) && told == "-", "a failed rename: the old save as it was, nothing beside it");
        want[8] = 5;
        Check(vf->sync(vf, m, 0x8000) && File(p) == want && told == "-+", "and the next try writes it");
#ifndef _WIN32
        // A link put at the .tmp name is never followed: what it points to stays as it was, the save is written
        const fs::path target = dir / "elsewhere.txt";
        Put(target, { 'k', 'e', 'e', 'p' });
        fs::create_symlink(target, beside);
        m[9] = 6;
        want[9] = 6;
        Check(vf->sync(vf, m, 0x8000) && File(p) == want, "a link at the .tmp name: the save is written all the same");
        Check(File(target) == Bytes({ 'k', 'e', 'e', 'p' }) && !fs::exists(fs::symlink_status(beside)), "and not through the link");
        fs::remove(target);
#endif
        vf->close(vf);
    }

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
    Check(File(p) == want && !fs::exists(beside), "and the old save is still whole");
#endif
}

static void UnderMgba(const fs::path& dir)
{
    static mLogger quiet{ [](mLogger*, int, mLogLevel, const char*, va_list) {}, nullptr };
    mLogSetDefaultLogger(&quiet);
    const fs::path p = dir / "game.sav", beside = dir / "game.sav.tmp";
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
        if (turn == 1) fs::create_directory(beside), Put(beside / "x", { 1 });   // (not empty: an empty folder would just be removed)
        if (turn == 2) Check(core->busRead8(core, 0x0E000010) == 0x5A, "the first save is read");
        else core->busWrite8(core, 0x0E000010, turn ? 0xA5 : 0x5A);
        for (int k = 0; k < 90; k++) core->runFrame(core);
        if (turn == 0) Check(File(p).size() >= 0x8000 && File(p)[0x10] == 0x5A, "written while the game runs");
        if (turn == 1) Check(failures == 1 && core->busRead8(core, 0x0E000010) == 0xA5, "a full disk: the game goes on with its save in memory");
        mCoreConfigDeinit(&core->config);
        core->deinit(core);
        fs::remove_all(beside);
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
