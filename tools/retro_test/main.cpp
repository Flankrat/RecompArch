// SPDX-License-Identifier: GPL-3.0-or-later
// recomparch_retro_test: the shared kit of the small consoles (runtime/retro) by itself, with a
// made-up processor: finding compiled code by place and state, RAM code by its bytes, the list of
// missed code. No console and no emulator core in it.
#include "retro/retro_code.h"

#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

namespace fs = std::filesystem;

namespace
{
int s_checks = 0, s_failed = 0;
void Check(bool ok, const char* what)
{
    s_checks++;
    if (ok) return;
    s_failed++;
    std::printf("FAILED: %s\n", what);
}

void F1() {}
void F2() {}
void F3() {}

uint8_t s_ram[0x100];
int s_reads = 0;
uint8_t At(void*, uint32_t a) { s_reads++; return a >= 0xC000 && a < 0xC100 ? s_ram[a - 0xC000] : 0xFF; }

std::string ReadAll(const fs::path& p)
{
    std::ifstream f(p, std::ios::binary);
    return { std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>() };
}

void Cartridge()
{
    static const uint32_t p1[] = { 0x100, 0x101, 0x103 }, p2[] = { 0x4000, 0x4000, 0x7FFFFF };
    static const uint8_t s2[] = { 0, 3, 0 };
    static const RetroFunc f1 = { F1, p1, nullptr, 3 }, f2 = { F2, p2, s2, 3 };
    static const RetroFunc* const funcs[] = { &f1, &f2 };
    RetroCode* c = retro_code_new("test", funcs, 2, nullptr, 0);
    RetroEntry e = retro_code_find(c, 0x101, 0);
    Check(e.func == &f1 && e.index == 1 && !e.piece, "a place in the middle of a function");
    Check(retro_code_find(c, 0x4000, 3).func == &f2 && retro_code_find(c, 0x4000, 3).index == 1, "the same place in another state");
    Check(retro_code_find(c, 0x4000, 0).index == 0, "state 0");
    Check(!retro_code_find(c, 0x4000, 1).func, "a state nothing was compiled for");
    Check(!retro_code_find(c, 0x102, 0).func && !retro_code_find(c, 0, 0).func, "places that aren't entries");
    Check(retro_code_find(c, 0x7FFFFF, 0).func == &f2, "the far end of a big cartridge");
    retro_code_free(c);

    // many entries: every one is found (the table grows with them)
    std::vector<uint32_t> places(50000);
    for (uint32_t i = 0; i < places.size(); i++) places[i] = i * 7 + 1;
    const RetroFunc big = { F1, places.data(), nullptr, (uint32_t)places.size() };
    const RetroFunc* const one[] = { &big };
    c = retro_code_new("test", one, 1, nullptr, 0);
    bool all = true;
    for (uint32_t i = 0; i < places.size(); i++) all &= retro_code_find(c, places[i], 0).index == i && !retro_code_find(c, places[i] + 1, 0).func;
    Check(all, "50,000 entries");
    retro_code_free(c);
    c = retro_code_new("test", nullptr, 0, nullptr, 0);
    Check(c && !retro_code_find(c, 0, 0).func, "a game with nothing compiled");
    retro_code_free(c);
}

void Ram()
{
    static const uint8_t bytes[] = { 1, 2, 9, 3 }, used[] = { 1, 1, 0, 1 }, other[] = { 1, 2, 9, 4 };
    static const uint32_t at[] = { 0xC010, 0xC013 };
    static const RetroPiece a = { 0xC010, 4, bytes, used, { F1, at, nullptr, 2 } };
    static const RetroPiece b = { 0xC010, 4, other, nullptr, { F2, at, nullptr, 2 } };
    static const RetroPiece* const pieces[] = { &a, &b };
    RetroCode* c = retro_code_new("test", nullptr, 0, pieces, 2);
    std::memcpy(s_ram + 0x10, bytes, 4);
    RetroEntry e = retro_code_find_ram(c, 0xC013, 0, At, nullptr);
    Check(e.func && e.func->fn == F1 && e.index == 1 && e.piece == &a, "RAM code whose bytes are there");
    s_ram[0x12] = 77;
    Check(retro_code_find_ram(c, 0xC010, 0, At, nullptr).piece == &a, "a variable between two routines may change");
    std::memcpy(s_ram + 0x10, other, 4);
    Check(retro_code_find_ram(c, 0xC010, 0, At, nullptr).piece == &b, "another routine at the same address");
    s_ram[0x11] = 0;
    Check(!retro_code_find_ram(c, 0xC010, 0, At, nullptr).func, "changed code isn't used");
    s_reads = 0;
    Check(!retro_code_find_ram(c, 0xC011, 0, At, nullptr).func && s_reads == 0, "not an entry: memory isn't even read");
    Check(!retro_code_find_ram(c, 0xC010, 1, At, nullptr).func, "another state");
    Check(retro_piece_holds(&a, 0xC011) && !retro_piece_holds(&a, 0xC012) && !retro_piece_holds(&a, 0xC014) &&
              !retro_piece_holds(&a, 0xC00F) && !retro_piece_holds(nullptr, 0xC011), "which addresses are a piece's code");
    retro_code_free(c);
}

void Missed()
{
    // (a name with letters no single Windows code page has: the path is UTF-8)
    const fs::path dir = fs::temp_directory_path() / u8"recomparch_retro_test_é_ñ_ポ";
    fs::remove_all(dir);
    fs::create_directories(dir);
    const std::u8string name = (dir / "missed.txt").u8string();
    const std::string file(name.begin(), name.end());
    RetroCode* c = retro_code_new("test", nullptr, 0, nullptr, 0);
    for (int round = 0; round < 2; round++)
        for (uint32_t i = 0; i < 3000; i++) retro_code_miss(c, i * 5, (uint8_t)(i & 1));
    Check(retro_code_missed_count(c) == 3000, "each missed place once");
    uint8_t mem[64] = {};
    mem[8] = 0x3E;
    retro_code_miss_ram(c, 0xFF88, 0, 0xFF80, mem, 64);
    mem[0] = 1;   // (a variable before the code)
    retro_code_miss_ram(c, 0xFF88, 0, 0xFF80, mem, 64);
    Check(retro_code_missed_count(c) == 3001, "the same RAM code once, whatever lies before it");
    mem[9] = 5;
    retro_code_miss_ram(c, 0xFF88, 0, 0xFF80, mem, 64);
    Check(retro_code_missed_count(c) == 3002, "other bytes at the same address are other code");
    retro_code_miss_ram(c, 0xFFF0, 0, 0xFF80, mem, 64);
    Check(retro_code_missed_count(c) == 3002, "an address outside the copy is refused");
    Check(retro_code_write_missed(c, file.c_str()) == 3002, "all are written the first time");
    const std::string first = ReadAll(dir / "missed.txt");
    Check(retro_code_write_missed(c, file.c_str()) == 0 && ReadAll(dir / "missed.txt") == first, "none twice");
    Check(first.find("test rom 5 1\n") != std::string::npos, "a cartridge line");
    Check(first.find("test ram ff88 0 ff80 00000000000000003e00") != std::string::npos, "a RAM line");
    for (int i = 0; i < 200; i++) { mem[10] = (uint8_t)i; retro_code_miss_ram(c, 0xFF88, 0, 0xFF80, mem, 64); }
    Check(retro_code_missed_count(c) == 3000 + RETRO_MAX_RAM_NOTES, "at most so many RAM copies in a run");
    retro_code_free(c);
    c = retro_code_new("other", nullptr, 0, nullptr, 0);
    retro_code_miss(c, 5, 1);
    Check(retro_code_write_missed(c, file.c_str()) == 1 && ReadAll(dir / "missed.txt").find("test rom 5 1\n") != std::string::npos,
          "another processor's lines are added, the old ones stay");
    Check(retro_code_write_missed(c, (file + "/no such folder/x").c_str()) == -1, "a file that can't be written");
    retro_code_free(c);
    // twenty sessions of a program that looks different every time, each with as many copies as a run keeps
    int lines = 0, last = 0;
    static uint8_t big[RETRO_MAX_SNAPSHOT];
    for (int session = 0; session < 20; session++)
    {
        c = retro_code_new("sound", nullptr, 0, nullptr, 0);
        for (int i = 0; i < RETRO_MAX_RAM_NOTES; i++) { big[0] = (uint8_t)i; big[1] = (uint8_t)session; retro_code_miss_ram(c, 0, 0, 0, big, sizeof big); }
        retro_code_miss(c, (uint32_t)session, 0);
        lines += last = retro_code_write_missed(c, file.c_str());
        retro_code_free(c);
    }
    const uintmax_t size = fs::file_size(dir / "missed.txt");
    Check(size >= RETRO_MAX_LIST && size < RETRO_MAX_LIST + 3 * RETRO_MAX_SNAPSHOT && lines > 200, "a list has a limit for copies of RAM");
    Check(last == 1 && ReadAll(dir / "missed.txt").find("sound rom 13 0\n") != std::string::npos, "and none for places in the cartridge");
    fs::remove_all(dir);
}
}   // namespace

int main()
{
    Cartridge();
    Ram();
    Missed();
    std::printf("%d checks, %d failed\n", s_checks, s_failed);
    return s_failed ? 1 : 0;
}
