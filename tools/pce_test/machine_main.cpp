// SPDX-License-Identifier: GPL-3.0-or-later
// recomparch_pce_machine_test: a whole TurboGrafx-16 (runtime/retro_mesen/pce_machine.h) with programs of our own
// (make_tests.py): what instructions leave behind against numbers worked out by hand, interpreted against recompiled code access by
// access, pads and the tap, the backup memory and its lock, the picture's widths, the sound's pitch, the timer's rate, the
// SuperGrafx, the board for large cards, the cards of two chips and those known by their checksum, a program that waits for its
// picture chip for ever, and reading .pce files.
// Usage: recomparch_pce_machine_test [--show <file.ppm>]   (writes the first program's picture)
#define PCE_CODE
#include "made_for.h"
#include "pce_code.h"
#include "pce_machine.h"
#include "pce_test_programs.inc"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <iterator>
#include <string>
#include <vector>

typedef std::vector<uint8_t> Bytes;
static int s_checks = 0, s_failed = 0;
static void Check(bool ok, const char* what)
{
    s_checks++;
    if (!ok)
        s_failed++, std::printf("FAILED: %s\n", what);
}
static void Mix(uint64_t& s, const void* p, size_t n)
{
    for (const uint8_t *b = (const uint8_t*)p, *e = b + n; b < e; b++)
        s = (s ^ *b) * 0x100000001B3ull;
}

struct Card : PceCard
{
    explicit Card(const Bytes& file)
    {
        const char* why = "";
        good = pce_card_read(file.data(), file.size(), this, &why);
        message = why;
    }
    ~Card() { pce_card_free(this); }
    Card(const Card&) = delete;
    bool good;
    std::string message;
};
template <size_t n> static Bytes File(const uint8_t (&a)[n]) { return Bytes(a, a + n); }

struct Console
{
    explicit Console(const Bytes& file, bool supergrafx = false, const uint8_t* kept = nullptr) : card(file), m(pce_machine_new(&card, supergrafx, kept, PCE_KEPT_SIZE)) {}
    ~Console() { pce_machine_free(m); }
    void Run(int pictures)
    {
        for (; pictures > 0; pictures--)
        {
            pce_machine_frame(m, &pads);
            Mix(picture, pce_machine_points(m), PCE_POINTS * (PCE_LINES + 1) * 2);
            uint32_t n;
            const int16_t* s = pce_machine_sound(m, &n);
            Mix(sound, s, n * 4);
            heard.insert(heard.end(), s, s + n * 2);
        }
    }
    uint8_t Memory(uint32_t a)
    {
        uint32_t size;
        const uint8_t* p = pce_machine_memory(m, &size);
        return p[(a - 0x2000) % size];
    }
    static void Note(void* user, uint64_t clock, uint16_t addr, uint8_t value, int what)
    {
        Console* c = (Console*)user;
        c->accesses = (c->accesses ^ (clock << 26 ^ (uint32_t)addr << 10 ^ (uint32_t)value << 2 ^ (uint32_t)what)) * 0x100000001B3ull;
        c->accesses ^= c->accesses >> 29;
        c->count++;
    }
    Card card;
    PceMachine* m;
    PcePads pads = {{}, 1, 0, 0};
    uint64_t picture = 7, sound = 7, accesses = 7, count = 0;
    std::vector<int16_t> heard;
};

// The page of results: a value and the flags N V . . D I Z C behind it. By hand from the instructions' descriptions.
static void Results()
{
    enum { N = 0x80, V = 0x40, B = 0x10, D = 0x08, I = 0x04, Z = 0x02, C = 0x01, all = B | I };
    static const struct { uint8_t value, flags; const char* what; } want[] = {
        {0x47, D, "19 + 28 as decimal numbers"},
        {0x29, D | C, "42 - 13 as decimal numbers"},
        {0x00, D | C | Z, "99 + 01 as decimal numbers"},
        {0x90, N | V, "70 + 20 runs over"},
        {0x40, 0, "SET: ADC adds to the zero page's byte at X"},
        {0x77, 0, "SET: ORA leaves A alone"},
        {0x4F, 0, "SET: ORA works on the zero page"},
        {0x05, N | V | Z, "TST: the byte's own upper bits, and nothing in common with 3E"},
        {0xCF, N, "TSB sets A's bits"},
        {0xC0, N, "TRB clears them"},
        {0x41, 0, "RMB7 and SMB0"},
        {0x03, 0, "SAX, SAY, SXY exchange registers"},
        {0x02, 0, "and X got A's"},
        {0xF7, 0, "TMA reads the memory map, without flags"},
        {0x5A, 0, "TMA of nothing: what was written last"},
        {0x21, 0, "BSR and back"},
        {0xEE, N, "BRK comes back behind its second byte"},
        {0x5C, C | Z, "TII leaves A and the flags"},
        {0x5C, C | Z, "TDD leaves A and the flags"},
        {0x5C, C | Z, "TIN leaves A and the flags"},
        {0x5C, C | Z, "TIA leaves A and the flags"},
        {0x5C, C | Z, "TAI leaves A and the flags"},
        {0x11, C, "LDA (zp,X)"},
        {0x33, C, "LDA (zp),Y"},
        {0x11, C, "LDA (zp)"},
    };
    Console c(File(show_card));
    c.Run(4);
    for (size_t k = 0; k < std::size(want); k++)
    {
        const uint8_t value = c.Memory(show_results + 2 * (uint32_t)k), flags = c.Memory(show_results + 2 * (uint32_t)k + 1);
        // (from the seventh on the flags carry what earlier ones left in C and V: looked at only where it says something)
        const uint8_t look = k < 3 ? N | Z | C | D : k == 3 ? N | V | Z | C | D : k >= 17 && k < 22 ? N | Z | C : N | Z;
        if (value != want[k].value || (flags & look) != ((want[k].flags | all) & look))
            std::printf("  %s: %02X %02X\n", want[k].what, value, flags), Check(false, "an instruction's result");
        else
            Check(true, "");
    }
    const auto copied = [&](uint32_t at, std::initializer_list<int> bytes) {
        for (int b : bytes)
            if (c.Memory(at++) != b)
                return false;
        return true;
    };
    Check(copied(0x2300, {0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88, 0}), "TII counts both up");
    Check(copied(0x2310, {0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88, 0}), "TDD counts both down");
    Check(copied(0x2320, {0x88, 0, 0}), "TIN writes to one place");
    Check(copied(0x2330, {0x77, 0x88, 0}), "TIA writes to two in turn");
    Check(copied(0x2340, {0x11, 0x22, 0x11, 0x22, 0x11, 0x22, 0x11, 0x22, 0}), "TAI reads from two in turn");
}

static void Compiled()
{
    // two pads and some buttons, 150 pictures: interpreted, recompiled, and recompiled with every second function missing
    std::vector<Huc6280Block> half(std::begin(game_blocks), std::end(game_blocks));
    for (size_t i = 0; i < half.size(); i += 2)
        half[i].run = nullptr;
    uint64_t sums[3][5];
    for (int way = 0; way < 3; way++)
    {
        Console c(File(show_card));
        if (way == 1)
            Check(pce_machine_code(c.m, game_blocks, std::size(game_blocks)) == std::size(game_blocks), "all rows of the table are taken");
        if (way == 2)
            Check(pce_machine_code(c.m, half.data(), half.size()) == half.size() / 2, "rows without a function aren't");
        pce_machine_watch(c.m, Console::Note, &c);
        for (int k = 0; k < 150; k++)
        {
            c.pads.held[0] = (uint16_t)(k * 7 & 0xFF);
            c.pads.held[1] = (uint16_t)(k * 13 & 0xFF);
            c.pads.connected = 3, c.pads.tap = 1;
            c.Run(1);
        }
        uint32_t size;
        uint64_t memory = 7;
        Mix(memory, pce_machine_memory(c.m, &size), 0x2000);
        Mix(memory, pce_machine_kept(c.m), PCE_KEPT_SIZE);
        const uint64_t s[5] = {c.accesses, c.count, c.picture, c.sound, memory};
        std::memcpy(sums[way], s, sizeof s);
        PceMachineTime t;
        pce_machine_time(c.m, &t);
        if (way == 1)
        {
            Check(t.compiled * 100 > t.all * 97, "nearly all of the time runs compiled");
            Check(t.own_bank > 100, "code that maps its own bank away");
            Check(t.in_ram > 0, "code in memory is interpreted");
            std::printf("compiled: %.2f %% of the time, %d instructions; %llu accesses\n", 100.0 * t.compiled / t.all, show_code, (unsigned long long)c.count);
            // the places it ran without compiled code: a list that is cut off holds whole lines
            std::string all(pce_machine_missed(c.m, nullptr, 0) + 1, 'x'), cut(all.size() / 2, 'x');
            pce_machine_missed(c.m, all.data(), all.size());
            pce_machine_missed(c.m, cut.data(), cut.size());
            Check(all.back() == 0 && std::strlen(cut.c_str()) <= cut.size() && all.compare(0, std::strlen(cut.c_str()), cut.c_str()) == 0, "the list of missed places, whole and cut off");
        }
        if (way == 0)
        {
            Check(t.compiled == 0 && t.all > 0, "interpreted without the table");
            Check(!pce_machine_stuck(c.m), "and never taken for one that waits for ever");
            Check(c.Memory(0x2034) > 100 && c.Memory(0x2035) > 100, "both halves of the code that maps itself away ran");
            Check(c.Memory(0x2020) > 0 && c.Memory(0x2023) > 0 && c.Memory(0x2028) > 0 && c.Memory(0x2029) > 0 && c.Memory(0x202A) > 0,
                  "jumps through tables, and code in memory");
        }
    }
    Check(!std::memcmp(sums[0], sums[1], sizeof sums[0]), "recompiled code does the same as interpreted, at the same moments");
    Check(!std::memcmp(sums[0], sums[2], sizeof sums[0]), "and so does a mixture of both");
}

static void Outside()
{
    // a program that looks at the pad at once: it is there, and what was held when the console was switched on counts
    Console early(File(early_card));
    early.pads.held[0] = PCE_I;
    early.Run(1);
    Check((early.Memory(show_results) & 15) == 0 && (early.Memory(show_results + 1) & 15) == 0x0E, "the pad is there from the first moment on");
    Console japanese(File(early_card), true);
    japanese.Run(1);
    Check(!(early.Memory(show_results) & 0x40) && (japanese.Memory(show_results) & 0x40), "a TurboGrafx-16 and a SuperGrafx say which they are");

    // pads: one alone; five on the tap; one with six buttons, whose second half comes every other time
    Console c(File(show_card));
    c.pads.held[0] = PCE_I | PCE_RUN | PCE_LEFT;
    c.Run(5);
    Check(c.Memory(0x2002) == (PCE_I | PCE_RUN | PCE_LEFT), "a pad's buttons");
    // (without a tap the same pad answers every time)
    Check(c.Memory(0x2003) == c.Memory(0x2002), "one pad without a tap");
    for (int p = 0; p < 5; p++)
        c.pads.held[p] = (uint16_t)(1 << p | PCE_UP);
    c.pads.connected = 0x17, c.pads.tap = 1;
    c.Run(3);
    Check(c.Memory(0x2002) == (1 | PCE_UP) && c.Memory(0x2003) == (2 | PCE_UP) && c.Memory(0x2004) == (4 | PCE_UP), "three pads on a tap");
    Check(c.Memory(0x2005) == 0 && c.Memory(0x2006) == PCE_UP, "an empty socket, and the fifth");
    c.pads = {{PCE_III | PCE_VI | PCE_II}, 1, 1, 0};
    bool plain = false, more = false;
    for (int k = 0; k < 6; k++)
    {
        c.Run(1);
        plain |= c.Memory(0x2002) == PCE_II;
        more |= c.Memory(0x2002) == 0xF9; // all four directions as the sign, then III and VI
    }
    Check(plain && more, "a pad with six buttons shows its halves in turn");

    // backup memory: the mark of a ready one, the program's own bytes, kept for the next start; never seen twice
    const uint8_t* kept = pce_machine_kept(c.m);
    Check(!std::memcmp(kept, "HUBM\x00\xA0\x10\x80", 8) && kept[0x10] == 1 && kept[0x14] == 1, "the backup memory of a new console, and the first start in it");
    Check(kept[0x11] == PCE_II || kept[0x11] == 0xF9, "the pad's buttons in it");
    Console again(File(show_card), false, kept);
    again.Run(3);
    Check(pce_machine_kept(again.m)[0x10] == 2 && again.Memory(0x2007) == 2, "it is there again after the next start");
    Console lock(File(lock_card));
    lock.Run(3);
    static const uint8_t seen[] = {0x11, 0xFF, 0x11, 0x44, 0xFF, 0x44, 0x37, 0xFF};
    bool same = true;
    for (uint32_t k = 0; k < std::size(seen); k++)
        same &= lock.Memory(show_results + k) == seen[k];
    Check(same, "the backup memory's lock: read as FF and not written, closed by reading 1803 and by 1807; its end");

    // the console's own time: 262 lines of 1365 clocks, 21.477 MHz; the timer every 7 x 1024 of the processor's cycles
    Console t(File(show_card));
    t.Run(10);
    const int before = t.Memory(0x2001) | t.Memory(0x200A) << 8;
    t.Run(300);
    const int ticks = (t.Memory(0x2001) | t.Memory(0x200A) << 8) - before;
    const double expected = 300.0 * 262 * 1365 / 3 / 1024 / 7;
    Check(std::fabs(ticks - expected) <= 2, "the timer's rate");
    Check(std::fabs(pce_machine_rate(t.m) - 59.94) < 0.2, "pictures a second");
    Check(t.Memory(0x2009) > 0 && std::abs(t.Memory(0x2009) - t.Memory(0x2000)) <= 1, "a line's interrupt comes once a picture");

    // sound: 3.58 MHz / (32 steps x 100): 1118.6 Hz on both sides, for five seconds and a little more
    size_t up = 0;
    const size_t from = t.heard.size() / 10 & ~(size_t)1, pairs = (t.heard.size() - from) / 2;
    int64_t sum = 0;
    for (size_t i = from; i < t.heard.size(); i += 2)
        sum += t.heard[i];
    const int middle = (int)(sum / (int64_t)pairs);
    bool high = false;
    for (size_t i = from; i < t.heard.size(); i += 2)
    {
        const int v = t.heard[i] - middle;
        if (!high && v > 600)
            high = true, up++;
        else if (high && v < -600)
            high = false;
    }
    const double pitch = (double)up * (int)PCE_SOUND_RATE / (double)pairs;
    if (std::fabs(pitch - 1118.6) > 12)
        std::printf("  %.1f Hz\n", pitch);
    Check(std::fabs(pitch - 1118.6) <= 12, "a tone's pitch");
}

static void Pictures()
{
    std::vector<uint32_t> out(PCE_MAX_WIDTH * PCE_LINES);
    const auto size = [&](const Bytes& file, int edges) {
        Console c(file);
        c.Run(5);
        return pce_machine_picture(c.m, edges, out.data());
    };
    const auto is = [](const PcePicture& p, uint32_t w, uint32_t h) { return p.width == w && p.height == h; };
    Check(is(size(File(wide_card), 0), 256, 232) && is(size(File(wide_card), 1), 292, 242), "5.4 MHz points, without and with the edges");
    Check(is(size(File(middle_card), 0), 341, 232), "7.2 MHz points");
    Check(is(size(File(narrow_card), 0), 512, 232) && is(size(File(narrow_card), 1), 584, 242), "10.7 MHz points");
    Check(is(size(File(mixed_card), 0), 1024, 232), "two widths in one picture");
    Check(std::fabs(size(File(mixed_card), 0).aspect - size(File(wide_card), 0).aspect) < 0.001, "the shape stays");

    // the pad's buttons are the first colour: green 3 bits, red 3, blue 3, each step 255 / 7
    Console c(File(show_card));
    c.pads.held[0] = PCE_I | PCE_II | PCE_SELECT | PCE_RIGHT; // 27: red 4, blue 7
    c.Run(6);
    const PcePicture p = pce_machine_picture(c.m, 0, out.data());
    const size_t all = (size_t)p.width * p.height, first = (size_t)std::count(out.begin(), out.begin() + (std::ptrdiff_t)all, 0xFF9200FFu);
    if (!(first > all / 10 && first < all / 2)) std::printf("  %zu of %zu\n", first, all);
    Check(first > all / 10 && first < all / 2, "a colour, and patterns on it");
}

static void Others()
{
    // SuperGrafx: two chips with memories of their own; on the usual console the second one's addresses are the first's
    Console two(File(super_card), true), one(File(super_card), false);
    two.Run(3), one.Run(3);
    const auto word = [](Console& c, uint32_t at) { return c.Memory(at) | c.Memory(at + 1) << 8; };
    Check(word(two, show_results) == 0x1234 && word(two, show_results + 2) == 0x5678 && two.Memory(show_results + 4) == 0x11, "a SuperGrafx has two picture chips");
    // (what was written second went to the same place, and the second read is of the word behind it)
    Check(word(one, show_results) == 0x5678 && word(one, show_results + 2) == 0, "a TurboGrafx-16 has one");
    uint32_t size1, size2;
    const uint8_t* m1 = pce_machine_memory(one.m, &size1);
    const uint8_t* m2 = pce_machine_memory(two.m, &size2);
    Check(size1 == 0x2000 && m1[show_results - 0x2000 + 8] == 0x77, "8 KB, seen again in the next bank");
    Check(size2 == 0x8000 && m2[show_results - 0x2000 + 8] == 0 && m2[0x2000 + show_results - 0x2000 + 8] == 0x77, "32 KB");

    // a card with 2.5 MB
    Bytes big = File(board_first);
    for (int b = 1; b < board_banks; b++)
    {
        big.push_back((uint8_t)b), big.push_back((uint8_t)(b >> 8));
        big.resize(big.size() + PCE_BANK - 2, 0xFF);
    }
    Console board(big);
    board.Run(3);
    bool right = board.card.good;
    for (int choice = 0; choice < 4; choice++)
        right &= word(board, show_results + choice * 8) == 1 && word(board, show_results + choice * 8 + 2) == 0x40 + choice * 0x40 &&
                 word(board, show_results + choice * 8 + 4) == 0x7F + choice * 0x40;
    Check(right, "the board for large cards");

    // cards of two chips: 384 KB are 256 KB twice and then 128 KB four times, 768 KB are 512 KB and then 256 KB twice
    const auto shows = [](uint32_t banks, const auto& bank_at) {
        Bytes file = File(banks_card);
        for (uint32_t b = 1; b < banks; b++)
            file.resize(file.size() + PCE_BANK, (uint8_t)b);
        Console c(file);
        c.Run(3);
        for (uint32_t b = 0; b < 0x80; b++)
            if (const uint32_t want = bank_at(b); c.Memory(show_results + b) != (want ? want : 0xFF))
                return false;
        return c.card.size == banks * PCE_BANK && c.card.used == c.card.size;
    };
    Check(shows(0x30, [](uint32_t b) { return b < 0x20 ? b : b < 0x40 ? b - 0x20 : 0x20 + b % 0x10; }), "what a card of 384 KB shows in every bank");
    Check(shows(0x60, [](uint32_t b) { return b < 0x60 ? b : b - 0x20; }), "and one of 768 KB");
    Check(shows(0x40, [](uint32_t b) { return b < 0x40 ? b : 0x20 + b % 0x20; }) && shows(0x80, [](uint32_t b) { return b; }), "and of 512 KB and 1 MB");

    // compiled code that chooses another bank for itself through that board
    Bytes away = File(away_first);
    away.resize((size_t)board_banks * PCE_BANK, 0xEA);
    for (size_t k = 0; k < 4; k++)
        std::copy_n(away_banks + k * PCE_BANK, PCE_BANK, away.begin() + (std::ptrdiff_t)((0x40 + 0x40 * k) * PCE_BANK));
    Console by_hand(away), compiled(away);
    pce_machine_code(compiled.m, away_blocks, std::size(away_blocks));
    for (Console* c : {&by_hand, &compiled})
        pce_machine_watch(c->m, Console::Note, c), c->Run(20);
    PceMachineTime t;
    pce_machine_time(compiled.m, &t);
    Check(t.own_bank > 1000 && t.compiled * 2 > t.all, "compiled code that the board takes its bank away from");
    Check(by_hand.accesses == compiled.accesses && !std::memcmp(pce_machine_memory(by_hand.m, &size1), pce_machine_memory(compiled.m, &size2), 0x2000),
          "it goes on in the bank it chose, as interpreted");

    Console long_copy(File(lengths_card));
    long_copy.Run(40);
    Check(long_copy.Memory(show_results) == 0xE0 && long_copy.Memory(show_results + 1) == 0x00 && long_copy.Memory(show_results + 2) == 0xE0, "a copy of length 0 is 65,536 bytes");

    Console timer(File(answered_card));
    timer.Run(200);
    Check(timer.Memory(0x2020) > 20 && timer.Memory(0x2021) == 0, "no timer interrupt when it has just been answered");
}

// The six cards known by their checksums: ours with the same ones
static void Known()
{
    bool super = true;
    for (uint32_t crc : {0xB486A8EDu, 0x1F041166u, 0x3B13AF61u, 0x4C2126B0u, 0x8C4588E2u})
    {
        const Card c(MadeFor(File(early_card), crc));
        super &= c.good && c.crc == crc && c.supergrafx && !c.memory;
    }
    Check(super, "the five SuperGrafx cards");
    const auto reads = [](const Bytes& file) {
        Console c(file);
        c.Run(3);
        return std::vector<int>{c.Memory(show_results), c.Memory(show_results + 1), c.Memory(show_results + 2), c.Memory(show_results + 3)};
    };
    const int own = memory_card[0x100];
    Check(reads(MadeFor(File(memory_card), 0x083C956A)) == std::vector<int>{0x71, 0x72, 0x71, own}, "the card with 32 KB of its own (Populous)");
    Check(reads(File(memory_card)) == std::vector<int>{own, own, own, own}, "any other has none");
}

// A program that waits for its picture chip for ever: the call for a picture comes back all the same, interpreted and recompiled,
// also when it is the SuperGrafx's second chip or in the middle of a block copy, and what the battery keeps is as the program left it
static void Stuck()
{
    uint8_t counted[2] = {};
    for (int way = 0; way < 4; way++)
    {
        Console c(way == 2 ? File(stuck2_card) : way == 3 ? File(stuck_copy_card) : File(stuck_card), way == 2);
        if (way == 1)
            pce_machine_code(c.m, stuck_blocks, std::size(stuck_blocks));
        int k = 0;
        for (; k < 30 && !pce_machine_stuck(c.m); k++)
            c.Run(1);
        Check(k < 30, "a picture that would never end ends");
        PceMachineTime t;
        pce_machine_time(c.m, &t);
        Check((t.compiled > 0) == (way == 1), "recompiled where it should be");
        const Bytes kept(pce_machine_kept(c.m), pce_machine_kept(c.m) + PCE_KEPT_SIZE);
        const uint64_t cycles = pce_machine_processor(c.m)->cycles;
        uint32_t pairs;
        pce_machine_sound(c.m, &pairs);
        Check(pairs == 0, "without a second's sound at once");
        const std::vector<uint16_t> points(pce_machine_points(c.m), pce_machine_points(c.m) + PCE_POINTS * PCE_LINES);
        c.Run(5);
        Check(std::equal(points.begin(), points.end(), pce_machine_points(c.m)) && cycles == pce_machine_processor(c.m)->cycles, "nothing goes on, the picture stays");
        Check(kept[0x20] == 0x5A && !std::memcmp(kept.data(), pce_machine_kept(c.m), PCE_KEPT_SIZE), "and the backup memory");
        if (way < 2)
            counted[way] = kept[0x21];
    }
    Check(counted[0] == counted[1], "compiled code stops at the same write");
}

static void Files()
{
    const Bytes plain = File(show_card);
    Bytes header(PCE_HEADER, 0xAA), turned = plain, both;
    header.insert(header.end(), plain.begin(), plain.end());
    for (uint8_t& v : turned)
    {
        uint8_t w = 0;
        for (int k = 0; k < 8; k++)
            w |= (v >> k & 1) << (7 - k);
        v = w;
    }
    both.assign(PCE_HEADER, 0x55);
    both.insert(both.end(), turned.begin(), turned.end());
    for (const Bytes* f : std::initializer_list<const Bytes*>{&plain, &header, &turned, &both})
    {
        Card c(*f);
        Check(c.good && c.used == plain.size() && c.size == plain.size() && !std::memcmp(c.bytes, plain.data(), plain.size()), "a card with a header, with turned bits, with both");
        Check(c.good && c.header == (f == &header || f == &both) && c.turned == (f == &turned || f == &both) && !c.supergrafx && !c.memory, "and what was done to it");
    }
    Bytes odd(plain);
    odd.resize(0x6000);
    Card filled(odd);
    Check(filled.good && filled.size == 0x8000 && filled.used == 0x6000 && filled.bytes[0x7FFF] == 0, "24 KB are filled up with zeros");
    const auto refused = [](const Bytes& f, const char* part) {
        Card c(f);
        return !c.good && !c.bytes && c.message.find(part) != std::string::npos;
    };
    Check(refused({}, "isn't"), "an empty file");
    Check(refused(Bytes(100, 1), "isn't"), "a short one");
    Check(refused(Bytes(0x8000, 0), "isn't") && refused(Bytes(0x8000, 0xFF), "isn't"), "one filled with one value");
    Bytes low(plain);
    low[0x1FFF] = 0x40;
    Check(refused(low, "isn't"), "one that would start outside of its first bank");
    Check(refused(Bytes((size_t)PCE_LARGEST + PCE_HEADER + 1, 1), "larger"), "one larger than any card");
}

// The CD drive, with a program of ours in the System Card's place and a disc made here: sixteen sectors of data, a gap, music
static void Drive()
{
    static const PceDiscTrack tracks[] = {{0, 16, 0}, {166, 916, 1}};
    PceDisc disc = {nullptr, tracks, 2,
                    [](void*, uint32_t sector, uint8_t out[2048]) -> int {
                        for (int i = 0; i < 2048; i++)
                            out[i] = (uint8_t)(sector + i);
                        if (sector == 1)
                            std::memcpy(out + 0x20, "PC Engine CD-ROM SYSTEM", 23);
                        return sector < 16;
                    },
                    [](void*, uint32_t sector, int16_t out[1176]) -> int {
                        for (int i = 0; i < 588; i++)
                            out[i * 2] = 0x1234, out[i * 2 + 1] = -0x1234;
                        return sector >= 166;
                    }};
    int super = 7;
    Check(pce_disc_is_game(&disc, &super) == 1 && super == 0, "a CD game's disc is told by its second sector");
    const PceDiscTrack music[] = {{0, 100, 1}};
    PceDisc only = disc;
    only.tracks = music, only.count = 1;
    Check(!pce_disc_is_game(&only, nullptr), "a disc with music alone isn't one");
    only.count = 0;
    const Bytes program = File(drive_card);
    Card card(program);
    Check(card.good && !pce_machine_new_cd(&card, &only, 0, 0, nullptr, 0), "a disc without tracks is refused");
    for (const bool arcade : {false, true})
    {
        PceMachine* m = pce_machine_new_cd(&card, &disc, arcade, 0, nullptr, 0);
        PcePads pads = {};
        int32_t loudest = 0;
        size_t pairs = 0;
        for (int i = 0; i < 240; i++)
        {
            pce_machine_frame(m, &pads);
            uint32_t n = 0;
            const int16_t* s = pce_machine_sound(m, &n);
            pairs += n;
            for (uint32_t k = 0; k < n * 2; k++)
                loudest = std::max<int32_t>(loudest, s[k]);
        }
        uint32_t size = 0;
        const uint8_t* r = pce_machine_memory(m, &size) + (show_results & 0x1FFF);
        const uint32_t sum = 8 * (255 * 128);   // (every value eight times)
        Check(r[18] == 0x5A, "the program came to its end");
        Check((uint16_t)(r[0] | r[1] << 8) == (uint16_t)sum && r[2] == 0 && r[3] == 8, "a sector's 2048 bytes, all of them right");
        Check(r[5] == 0 && r[6] == 0, "status and message: good");
        Check(r[10] == (uint8_t)(6 + 0x10) && r[11] == (uint8_t)(6 + 0x11), "a sector went into the sound chip's memory by itself");
        const int one = (int16_t)(r[12] | r[13] << 8), two = (int16_t)(r[14] | r[15] << 8);
        Check(one == -0x1234 && two == 0x1234, "the music's samples, one side and then the other");
        Check(r[16] == 1 && r[17] == 2, "the disc's list: tracks 1 to 2");
        Check(loudest > 0x1000 && pairs > 300000, "and the music is heard");
        pce_machine_free(m);
    }
}

int main(int argc, char** argv)
{
    if (argc == 3 && !std::strcmp(argv[1], "--show"))
    {
        Console c(File(show_card));
        c.pads.held[0] = PCE_RIGHT;
        c.Run(20);
        std::vector<uint32_t> out(PCE_MAX_WIDTH * PCE_LINES);
        const PcePicture p = pce_machine_picture(c.m, 0, out.data());
        FILE* f = std::fopen(argv[2], "wb");
        if (!f)
            return 1;
        std::fprintf(f, "P6 %u %u 255\n", p.width, p.height);
        for (uint32_t i = 0; i < p.width * p.height; i++)
            std::fputc(out[i] >> 16 & 255, f), std::fputc(out[i] >> 8 & 255, f), std::fputc(out[i] & 255, f);
        return std::fclose(f) != 0;
    }
    Files();
    Drive();
    Results();
    Compiled();
    Outside();
    Pictures();
    Others();
    Known();
    Stuck();
    if (s_failed)
        std::printf("%d of %d checks FAILED\n", s_failed, s_checks);
    else
        std::printf("all %d checks of the TurboGrafx-16 passed\n", s_checks);
    return s_failed != 0;
}
