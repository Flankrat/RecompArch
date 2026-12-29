// SPDX-License-Identifier: GPL-3.0-or-later
// recomparch_nes_machine_test: a whole NES (runtime/retro_mesen) with a game of our own (make_machine.py), interpreted and
// recompiled side by side: picture, sound, pads, interrupts, banks, the battery's memory, the reset button, bad files.
// No game file, no file from a console.
#define NES_CODE
#include "nes_machine.h"
#include "nes_machine_test.inc"
#include "nes_old_headers.h"
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iterator>
#include <set>
#include <string>
#include <vector>

static int g_bad, g_done;
#define CHECK(x, ...) (g_done++, (x) ? 0 : (g_bad++, printf("FAILED line %d: %s: ", __LINE__, #x), printf(__VA_ARGS__), puts("")))

typedef std::vector<uint8_t> Bytes;
static Bytes Game() { return Bytes(test_game, test_game + sizeof test_game); }

struct Seen
{
    uint64_t sum = 14695981039346656037ull, count = 0;
    void Add(uint64_t v) { sum = (sum ^ v) * 1099511628211ull, sum ^= sum >> 29, count++; }
    static void Access(void* s, uint64_t cycle, uint16_t addr, uint8_t value, int write)
    {
        ((Seen*)s)->Add(cycle << 25 | (uint64_t)addr << 9 | value << 1 | write);
    }
};

// Plays `pictures` pictures, buttons changing on the way, and keeps check numbers of everything that comes out.
static Seen Play(NesMachine* m, int pictures, std::vector<int16_t>* sound = nullptr)
{
    Seen s;
    nes_machine_watch(m, Seen::Access, &s);
    for (int k = 0; k < pictures; k++)
    {
        const uint8_t pads[2] = {(uint8_t)(k * 7), (uint8_t)(255 - k)};
        nes_machine_frame(m, pads);
        const uint16_t* p = nes_machine_picture(m);
        for (int i = 0; i < 256 * 240; i++)
            s.Add(p[i]);
        uint32_t n;
        const int16_t* w = nes_machine_sound(m, &n);
        for (uint32_t i = 0; i < n; i++)
            s.Add((uint16_t)w[i]);
        if (sound)
            sound->insert(sound->end(), w, w + n);
    }
    for (uint32_t a = 0; a < 0x800; a++)
        s.Add(nes_machine_peek(m, a));
    nes_machine_watch(m, nullptr, nullptr);
    return s;
}

static NesMachine* Start(const Bytes& file, const char** why, const NesKept* kept = nullptr, uint32_t parts = 0)
{
    return nes_machine_new(file.data(), file.size(), kept, parts, why);
}

static void Picture(NesMachine* m)
{
    const uint8_t pads[2] = {NES_A | NES_START | NES_RIGHT, NES_B | NES_UP};
    for (int k = 0; k < 3; k++)
        nes_machine_frame(m, pads);
    CHECK(nes_machine_peek(m, 0x14) == pads[0] && nes_machine_peek(m, 0x15) == pads[1], "pads %02X %02X", nes_machine_peek(m, 0x14), nes_machine_peek(m, 0x15));
    CHECK(nes_machine_peek(m, 0x20) == 0x41 && nes_machine_peek(m, 0x21) == 0x81, "banks %02X %02X", nes_machine_peek(m, 0x20), nes_machine_peek(m, 0x21));
    const int nmi = nes_machine_peek(m, 0x10), irq = nes_machine_peek(m, 0x11);
    CHECK(nmi > 50 && irq == nmi, "%d pictures, %d line interrupts", nmi, irq); // both at the same point of the picture
    const uint16_t* p = nes_machine_picture(m);
    int wrong = 0, split = 0;
    for (int y = 0; y < 240; y++)
        for (int x = 0; x < 256; x++)
        {
            const int c = p[y * 256 + x];
            const bool sprite = x >= 128 && x < 136 && y >= 150 && y < 158;
            const bool tile = x >= 16 && x < 24 && ((y >= 24 && y < 32) || (y >= 123 && y < 131)); // the page begins anew behind the switch
            if (y >= 98 && y < 102) // where the program switches the colour
                continue;
            wrong += c != (tile ? 0x30 : sprite ? 0x16 : y < 98 ? 0x0F : 0x02);
            split += c == 0x02;
        }
    CHECK(wrong == 0 && split > 20000, "%d points wrong, %d blue", wrong, split);
}

static void Sound(const std::vector<int16_t>& w)
{
    const size_t from = w.size() / 2, n = w.size() - from; // the tone runs by then
    int low = 0, high = 0, turns = 0;
    double middle = 0;
    for (size_t i = from; i < w.size(); i++)
        middle += w[i] / (double)n;
    for (size_t i = from + 1; i < w.size(); i++)
        low = w[i] < low ? w[i] : low, high = w[i] > high ? w[i] : high, turns += w[i - 1] < middle && w[i] >= middle;
    const double tone = turns * (double)NES_SOUND_RATE / n;
    CHECK(tone > 437 && tone < 443, "%.1f Hz", tone); // 440.4
    CHECK(high - low > 2000 && high < 32000 && low > -32000, "from %d to %d", low, high);
}

// Where the processor is stopped while samples play without an end: cycles are missing before that read.
struct Stopped
{
    uint64_t last = 0;
    int at_opcode = 0, elsewhere = 0;
    static void Access(void* s, uint64_t cycle, uint16_t addr, uint8_t, int)
    {
        Stopped& t = *(Stopped*)s;
        if (cycle - t.last > 1 && t.last)
            ++(addr == 0xE014 || addr == 0xE017 ? t.at_opcode : t.elsewhere);
        t.last = cycle;
    }
};
static Stopped Stops(uint8_t timing)
{
    static const uint8_t code[] = {0xA9, 0x4F, 0x8D, 0x10, 0x40, 0xA9, 0x00, 0x8D, 0x12, 0x40, 0xA9, 0xFF, 0x8D, 0x13, 0x40, // samples, over and over
                                   0xA9, 0x10, 0x8D, 0x15, 0x40, 0xEE, 0x00, 0x03, 0x4C, 0x14, 0xE0};                        // E014: INC 0300, JMP E014
    Bytes f(16 + 0x8000 + 0x2000);
    const uint8_t head[16] = {'N', 'E', 'S', 26, 2, 1, 0, 8, 0, 0, 0, 0, timing};
    memcpy(f.data(), head, 16);
    memcpy(&f[16 + 0x6000], code, sizeof code);
    f[16 + 0x7FFD] = 0xE0;
    const char* why;
    NesMachine* m = nes_machine_new(f.data(), f.size(), nullptr, 0, &why);
    Stopped s;
    const uint8_t pads[2] = {};
    nes_machine_watch(m, Stopped::Access, &s);
    for (int k = 0; k < 20; k++)
        nes_machine_frame(m, pads);
    nes_machine_free(m);
    return s;
}

// What the picture chip does between two dots (make_machine.py timing_game; runtime/retro_mesen/patches 0002 and 0003): in how many
// of 96 pictures, each with the program's step at another cycle, the full tile shows up
static int Shown(int game)
{
    const char* why;
    NesMachine* m = nes_machine_new(timing_games[game], sizeof timing_games[game], nullptr, 0, &why);
    if (!m)
        return -1;
    const uint8_t pads[2] = {};
    int shown = 0;
    for (int k = 0; k < 100; k++)
    {
        nes_machine_frame(m, pads);
        const uint16_t* p = nes_machine_picture(m);
        shown += k >= 4 && std::count(p, p + 256 * 240, (uint16_t)0x30) >= 8; // (a line of the tile; single points come from turning drawing off and on)
    }
    nes_machine_free(m);
    return shown;
}

// The sample channel's timer (patch 0001). Between two sample bytes lie eight bits. Those whose timer started before the slow rate was
// written take 54 cycles, the others 428. How long after a start may the write come so that this start still counts it?
struct Rates
{
    uint64_t before = 0, fetch = 0, written = 0;
    int64_t last = -1000; // the latest write after a start, in cycles after the fetch and the fast bits before it, that still counted
    int seen = 0, odd = 0;
    static void Access(void* s, uint64_t cycle, uint16_t addr, uint8_t value, int write)
    {
        Rates& t = *(Rates*)s;
        if (write && addr == 0x4010)
            t.written = value == 0x40 ? cycle : 0;
        const uint64_t from = t.before + 1; // (the processor stands still for the fetch: cycles are missing before this read)
        const bool stopped = t.before && cycle > from;
        t.before = cycle;
        if (!stopped)
            return;
        cycle = from;
        if (t.written > t.fetch && t.fetch)
        {
            const int64_t took = (int64_t)(cycle - t.fetch), fast = (8 * 428 - took + 187) / 374;
            t.seen++;
            t.odd += std::llabs(took - (fast * 54 + (8 - fast) * 428)) > 2;
            if (fast < 8)
                t.last = std::max(t.last, (int64_t)(t.written - t.fetch) - fast * 54);
        }
        t.fetch = cycle;
    }
};

static void Timing()
{
    static const char* const what[] = {"$2006 written between the two dots of a read", "$2007 read in the first dot of a read", "drawing off over the end of a line"};
    for (int i = 0; i < 3; i++)
    {
        const int shown = Shown(i);
        CHECK(shown > 0 && shown < 96, "%s: seen in %d of 96 pictures", what[i], shown);
        printf("%s: seen in %d of 96 pictures\n", what[i], shown);
    }
    const char* why;
    NesMachine* m = nes_machine_new(timing_games[3], sizeof timing_games[3], nullptr, 0, &why);
    Rates r;
    const uint8_t pads[2] = {};
    nes_machine_watch(m, Rates::Access, &r);
    for (int k = 0; k < 120; k++)
        nes_machine_frame(m, pads);
    nes_machine_free(m);
    // (the processor stops kFetch cycles after the first bit's timer started; a write in the very cycle of a start counts for it,
    // as AccuracyCoin's "DMC Reload Timing" measured on consoles, one cycle later is too late)
    constexpr int kFetch = 1;
    printf("sample rate: %d changes, the latest that still counted %d cycles after a start\n", r.seen, (int)r.last + kFetch);
    CHECK(r.seen > 400 && r.odd == 0 && r.last == -kFetch, "%d changes, %d odd ones, latest %d", r.seen, r.odd, (int)r.last);
}

// ---- which bank a write to a board's registers brings (what the boards do: the NESdev wiki, not MesenCE)
struct Switch
{
    int board, submapper;
    uint16_t to[3];     // (0: no more)
    uint8_t value[3];
    int low, high, tile; // the 8 KB of the program at 8000 and at C000, the 1 KB of tiles at 0000 afterwards; -1: not looked at
};
static const Switch switches[] = {
    {4, 3, {0x8000, 0x8001}, {0x06, 0x05}, 5, 30, 0},
    {46, 0, {0x6000, 0x8000}, {0x11, 0x31}, 12, 14, 88},
    {111, 0, {0x5000}, {0x02}, 8, 10, -1},
    {112, 0, {0x8000, 0xA000}, {0x00, 0x05}, 5, 30, -1},
    {112, 0, {0x8000, 0xA000}, {0x02, 0x06}, -1, 30, 6},
    {113, 0, {0x4100}, {0x4A}, 4, 6, 80},
    {133, 0, {0x4100}, {0x06}, 4, 6, 16},
    {137, 0, {0x4100, 0x4101}, {0x05, 0x02}, 8, 10, -1},
    {138, 0, {0x4100, 0x4101}, {0x05, 0x02}, 8, 10, -1},
    {139, 0, {0x4100, 0x4101}, {0x05, 0x02}, 8, 10, -1},
    {141, 0, {0x4100, 0x4101}, {0x05, 0x02}, 8, 10, -1},
    // (the same four for the tiles: number 3 is the third 2 KB on 138, the third 4 KB on 141, the third 8 KB on 139, and 1 KB on 137)
    {137, 0, {0x4100, 0x4101}, {0x00, 0x03}, 0, 2, 3},
    {138, 0, {0x4100, 0x4101}, {0x00, 0x03}, 0, 2, 6},
    {139, 0, {0x4100, 0x4101}, {0x00, 0x03}, 0, 2, 24},
    {141, 0, {0x4100, 0x4101}, {0x00, 0x03}, 0, 2, 12},
    {144, 0, {0x8001}, {0x21}, 4, 6, 16},
    {145, 0, {0x4100}, {0x80}, 0, 2, 8},
    {146, 0, {0x4100}, {0x0B}, 4, 6, 24},
    {148, 0, {0x8001}, {0x0B}, 4, 6, 24},
    {149, 0, {0x8001}, {0x80}, 0, 2, 8},
    {150, 0, {0x4100, 0x4101}, {0x05, 0x01}, 4, 6, -1},
    {156, 0, {0xC010, 0xC000}, {0x03, 0x09}, 6, 30, 9},
    {228, 0, {0x80E1}, {0x02}, 6, 6, 48},
    {240, 0, {0x4020}, {0x23}, 8, 10, 24},
    {246, 0, {0x6000, 0x6004}, {0x05, 0x07}, 5, -1, 14},
};
// A cartridge of 256 KB and 128 KB of tiles: the first byte of each 8 KB, and of each 1 KB of tiles, says which one it is. Every 8 KB
// holds the same little program near its end, which goes on in the console's memory: whatever bank comes, it stays there.
static Bytes Banks(const Switch& s, bool old_header = false)
{
    Bytes f(16 + 0x40000 + 0x20000, 0xFF);
    const uint8_t head[16] = {'N', 'E', 'S', 26, 16, 16, (uint8_t)((s.board & 15) << 4), (uint8_t)((s.board & 0xF0) | (old_header ? 0 : 8)), (uint8_t)(old_header ? 0 : s.submapper << 4)};
    memcpy(f.data(), head, 16);
    Bytes run;
    for (int k = 0; k < 3 && s.to[k]; k++)
        run.insert(run.end(), {0xA9, s.value[k], 0x8D, (uint8_t)s.to[k], (uint8_t)(s.to[k] >> 8)});
    for (const uint8_t b : {0xAD, 0x00, 0x80, 0x85, 0x10, 0xAD, 0x00, 0xC0, 0x85, 0x11,             // 10, 11: 8000 and C000
                            0xA9, 0x00, 0x8D, 0x06, 0x20, 0x8D, 0x06, 0x20, 0xAD, 0x07, 0x20, 0xAD, 0x07, 0x20, 0x85, 0x12, // 12: the first tile byte
                            0xA9, 0x5A, 0x85, 0x13})                                                // 13: got here
        run.push_back(b);
    const uint8_t at = (uint8_t)run.size();
    run.insert(run.end(), {0x4C, at, 0x03}); // (runs at 0300)
    static const uint8_t start[] = {0x78, 0xA2, 0xFF, 0x9A,                                         // SEI, LDX #FF, TXS
                                    0x2C, 0x02, 0x20, 0x10, 0xFB, 0x2C, 0x02, 0x20, 0x10, 0xFB,     // the picture chip is ready after two pictures
                                    0xA2, 0x00, 0xBD, 0x80, 0xFE, 0x9D, 0x00, 0x03, 0xE8, 0x10, 0xF7, 0x4C, 0x00, 0x03};
    for (int bank = 0; bank < 32; bank++)
    {
        uint8_t* const b = &f[16 + bank * 0x2000];
        b[0] = (uint8_t)bank;
        memcpy(b + 0x1E00, start, sizeof start);
        memcpy(b + 0x1E80, run.data(), run.size());
        b[0x1FFC] = 0x00, b[0x1FFD] = 0xFE;
    }
    for (int k = 0; k < 128; k++)
        f[16 + 0x40000 + k * 0x400] = (uint8_t)k;
    return f;
}
static void Boards()
{
    const uint8_t pads[2] = {};
    for (const Switch& s : switches)
    {
        const char* why = "";
        const Bytes f = Banks(s);
        NesMachine* m = Start(f, &why);
        CHECK(m, "board %d.%d: %s", s.board, s.submapper, why ? why : "");
        if (!m)
            continue;
        for (int k = 0; k < 6; k++)
            nes_machine_frame(m, pads);
        const int low = nes_machine_peek(m, 0x10), high = nes_machine_peek(m, 0x11), tile = nes_machine_peek(m, 0x12);
        CHECK(nes_machine_peek(m, 0x13) == 0x5A, "board %d.%d: the program didn't get to its end", s.board, s.submapper);
        CHECK((s.low < 0 || low == s.low) && (s.high < 0 || high == s.high) && (s.tile < 0 || tile == s.tile),
              "board %d.%d: %d %d %d instead of %d %d %d", s.board, s.submapper, low, high, tile, s.low, s.high, s.tile);
        nes_machine_free(m);
    }
}

// ---- saves in the program's own chip (make_machine.py flash_game): boards 111 and 30. What is kept is a list of what differs from the file
static const uint32_t flash_at[2] = {0x8000, 0x4000};
struct Found
{
    int number = -1, zeros = -1; // what the program found when it was started
    Bytes kept;                  // what is to be kept afterwards
};
static Found FlashStart(int which, const Bytes* had, uint8_t held = 0)
{
    const char* why = "";
    const NesKept part = {".ips", had ? had->data() : nullptr, had ? (uint32_t)had->size() : 0};
    NesMachine* m = nes_machine_new(flash_games[which], sizeof flash_games[which], had ? &part : nullptr, had ? 1 : 0, &why);
    Found f;
    CHECK(m, "flash game %d: %s", which, why ? why : "");
    if (!m)
        return f;
    const uint8_t pads[2] = {held, 0};
    for (int k = 0; k < 8; k++)
        nes_machine_frame(m, pads);
    CHECK(nes_machine_peek(m, 0x26) == 0x5A, "flash game %d didn't get to its end", which);
    f.number = nes_machine_peek(m, 0x20), f.zeros = nes_machine_peek(m, 0x21) | nes_machine_peek(m, 0x22) << 8;
    NesKept k = {}, more;
    if (nes_machine_kept(m, 0, &k))
        f.kept.assign(k.bytes, k.bytes + k.size), CHECK(!strcmp(k.name, ".ips") && !nes_machine_kept(m, 1, &more), "%s", k.name);
    nes_machine_free(m);
    return f;
}
static void Flash()
{
    const char* why = "";
    for (int which = 0; which < 2; which++)
    {
        // before it has saved: something, not nothing, or the family wouldn't look for the player's file
        NesMachine* fresh = nes_machine_new(flash_games[which], sizeof flash_games[which], nullptr, 0, &why);
        NesKept k = {};
        CHECK(fresh && nes_machine_kept(fresh, 0, &k) && k.size == 8 && !memcmp(k.bytes, "PATCHEOF", 8), "flash game %d: a new one keeps %u bytes", which, k.size);
        nes_machine_free(fresh);
        const Found one = FlashStart(which, nullptr), two = FlashStart(which, &one.kept), three = FlashStart(which, &two.kept);
        CHECK(one.number == 0xFF && one.zeros == 0, "flash game %d: new: %d, %d zeros", which, one.number, one.zeros);
        CHECK(two.number == 1 && three.number == 2, "flash game %d: its starts: %d, %d", which, two.number, three.number);
        CHECK(two.zeros == 300 && three.zeros == 300, "flash game %d: %d and %d of 300 equal bytes came back", which, two.zeros, three.zeros);
        // the save deleted by the game: the chip is as in the file again, and the old save mustn't come back
        const Found gone = FlashStart(which, &three.kept, NES_A), after = FlashStart(which, &gone.kept);
        CHECK(gone.number == 3 && after.number == 0xFF, "flash game %d: a deleted save: %d, then %d", which, gone.number, after.number);
        // files from elsewhere: whatever isn't whole and inside the chip is left out
        const Bytes& good = two.kept;
        const auto left_out = [&](const Bytes& bad, const char* what, int n) {
            const Found f = FlashStart(which, &bad);
            CHECK(f.number == 0xFF && f.zeros == 0, "flash game %d: %s (%d): %d", which, what, n, f.number);
        };
        for (size_t n = 0; n < good.size(); n++)
            left_out(Bytes(good.begin(), good.begin() + (std::ptrdiff_t)n), "cut off", (int)n);
        const uint8_t at = (uint8_t)(flash_at[which] >> 8);
        const Bytes begin = {'P', 'A', 'T', 'C', 'H', 0, at, 0, 0, 1, 9}, end = {'E', 'O', 'F'};
        const std::pair<const char*, Bytes> more[] = {{"the last byte and one more", {0, 0xFF, 0xFF, 0, 2, 1, 1}}, {"a run over the end", {0, 0xFF, 0, 0, 0, 0x01, 0x01, 1}}, {"far outside", {0xFF, 0, 0, 0, 1, 1}}};
        for (const auto& [what, record] : more)
        {
            Bytes bad = begin;
            bad.insert(bad.end(), record.begin(), record.end()), bad.insert(bad.end(), end.begin(), end.end());
            left_out(bad, what, 0);
        }
        Bytes shorter = begin;
        shorter.insert(shorter.end(), {'E', 'O', 'F', 0, 0, 16}); // ("the file is 16 bytes long now")
        left_out(shorter, "one that shortens the chip", 0);
        Bytes edge = begin;
        edge.insert(edge.end(), {0, 0xFF, 0xFF, 0, 1, 0xE0, 'E', 'O', 'F'}); // the chip's very last byte
        CHECK(FlashStart(which, &edge).number == 9, "flash game %d: a list up to the chip's last byte", which);
    }
}

// ---- old headers: a file whose program and tiles have the checksum of a known cartridge (nes_old_headers.h)
static uint32_t Crc(const uint8_t* p, size_t n, uint32_t crc = ~0u)
{
    while (n--)
    {
        crc ^= *p++;
        for (int i = 0; i < 8; i++)
            crc = crc >> 1 ^ (0xEDB88320u & (0u - (crc & 1)));
    }
    return crc;
}
// The last four bytes are chosen so that everything behind the header has this checksum
static void GiveSum(Bytes& f, uint32_t sum)
{
    uint32_t back = ~sum;
    for (int i = 0; i < 32; i++)
        back = back >> 31 ? (back ^ 0xEDB88320u) << 1 | 1 : back << 1;
    back ^= Crc(&f[16], f.size() - 20);
    for (int i = 0; i < 4; i++)
        f[f.size() - 4 + i] = (uint8_t)(back >> 8 * i);
}
static void OldHeaders()
{
    const auto row = [](int mapper, int submapper, bool european) {
        return *std::find_if(std::begin(nes_old_headers), std::end(nes_old_headers),
                             [&](const NesOldHeader& h) { return h.mapper == mapper && h.submapper == submapper && h.european == european; });
    };
    CHECK(std::size(nes_old_headers) > 600 && std::is_sorted(std::begin(nes_old_headers), std::end(nes_old_headers), [](auto& a, auto& b) { return a.crc < b.crc; }), "the list");
    const NesOldHeader european = row(0, 0, true), mmc6 = row(4, 1, false);
    const Switch plain = {0, 0, {}, {}, 0, 0, 0}, mmc3 = {4, 0, {0x8000, 0x8001}, {0x06, 0x05}, 5, 30, 0};
    const char* why = "";
    Bytes f = Banks(plain, true);
    f[16 + 0x4000 * 2] = 0; // (as large as any; board 0 shows its first 32 KB)
    NesMachine* m = Start(f, &why);
    CHECK(m && nes_machine_rate(m) == 60099, "a file nobody knows: %s", why ? why : "");
    nes_machine_free(m);
    GiveSum(f, european.crc);
    CHECK(~Crc(&f[16], f.size() - 16) == european.crc, "the test's own checksum");
    m = Start(f, &why);
    CHECK(m && nes_machine_rate(m) == 50007, "a European cartridge with an old header runs at %u", m ? nes_machine_rate(m) : 0);
    nes_machine_free(m);
    f[7] |= 8; // the same with a new header, which says it isn't European: that one counts
    m = Start(f, &why);
    CHECK(m && nes_machine_rate(m) == 60099, "a new header's word counts: %u", m ? nes_machine_rate(m) : 0);
    nes_machine_free(m);
    // MMC6: 1 KB inside the chip keeps the save, not the usual 8 KB
    f = Banks(mmc3, true);
    f[6] |= 2;
    for (const bool known : {false, true})
    {
        if (known)
            GiveSum(f, mmc6.crc);
        m = Start(f, &why);
        NesKept kept = {};
        CHECK(m && nes_machine_kept(m, 0, &kept) && kept.size == (known ? 0x400u : 0x2000u), "%s: %u bytes kept", known ? "MMC6" : "MMC3", kept.size);
        nes_machine_free(m);
    }
}

int main()
{
    const char* why = "";
    NesMachine* a = Start(Game(), &why);
    CHECK(a && !why, "%s", why ? why : "");
    if (!a)
        return 1;
    NesMachine* b = Start(Game(), &why);
    // every row of the table that has a function is taken, none more (one row too few or too many is seen without ASan)
    std::set<uint64_t> places;
    for (const M6502Block& r : game_blocks)
        if (r.run)
            places.insert((uint64_t)r.place << 32 | r.addr);
    const size_t taken = nes_machine_code(b, game_blocks, std::size(game_blocks));
    CHECK(taken == places.size() && places.size() > 10, "%zu of %zu places with code taken", taken, places.size());
    std::vector<int16_t> sound;
    const Seen sa = Play(a, 120, &sound), sb = Play(b, 120);
    CHECK(sa.sum == sb.sum && sa.count == sb.count, "interpreted %016llX, recompiled %016llX", (unsigned long long)sa.sum, (unsigned long long)sb.sum);
    CHECK(sa.count > 120 * (29000 + 256 * 240), "only %llu", (unsigned long long)sa.count);
    CHECK(sound.size() > 95000 && sound.size() < 96500, "%zu samples in two seconds", sound.size());
    Sound(sound);
    Picture(a);
    Picture(b);

    NesMachineTime t;
    nes_machine_time(a, &t);
    CHECK(t.all && !t.compiled, "%llu compiled without code", (unsigned long long)t.compiled);
    nes_machine_time(b, &t);
    CHECK(t.compiled > t.all / 100 * 95 && t.own_bank == 0, "%llu of %llu", (unsigned long long)t.compiled, (unsigned long long)t.all);
    std::string missed(nes_machine_missed(a, nullptr, 0) + 1, 0);
    nes_machine_missed(a, missed.data(), missed.size());
    CHECK(missed.find("8192 32768\n") != std::string::npos && missed.find("0 32768\n") != std::string::npos, "%.200s", missed.c_str());
    char few[8];
    CHECK(nes_machine_missed(a, few, sizeof few) == missed.size() - 1 && strlen(few) < sizeof few, "list cut to %zu", strlen(few));
    // a cut list is its leading whole lines, and always ends with a 0, also when not even the first line fits
    std::string half(missed.size() / 2, 'x');
    nes_machine_missed(a, half.data(), half.size());
    const std::string cut = half.c_str();
    CHECK(missed.compare(0, cut.size(), cut) == 0 && (cut.empty() || cut.back() == '\n'), "cut list %.80s", cut.c_str());
    char one[1] = { 'x' };
    nes_machine_missed(a, one, sizeof one);
    CHECK(one[0] == 0, "a 1-byte list holds %d", one[0]);

    // the battery: the game counts its starts at 6000
    NesKept kept, none;
    CHECK(nes_machine_kept(a, 0, &kept) && kept.size == 0x2000 && !strcmp(kept.name, ".sav") && kept.bytes[0] == 1, "%u bytes", kept.size);
    CHECK(!nes_machine_kept(a, 1, &none), "a second part");
    const Bytes save(kept.bytes, kept.bytes + kept.size);
    nes_machine_reset(b); // the button: starts again, everything in memory stays
    Play(b, 10);
    nes_machine_kept(b, 0, &kept);
    CHECK(kept.bytes[0] == 2, "%d starts", kept.bytes[0]);
    const NesKept again = {".sav", save.data(), (uint32_t)save.size()}, shorter = {".sav", save.data(), 1};
    for (const NesKept& k : {again, shorter})
    {
        NesMachine* c = Start(Game(), &why, &k, 1);
        nes_machine_code(c, game_blocks, std::size(game_blocks));
        Play(c, 10);
        nes_machine_kept(c, 0, &kept);
        CHECK(kept.bytes[0] == 2 && kept.size == 0x2000, "%d starts", kept.bytes[0]);
        nes_machine_free(c);
    }

    // a European console: other clocks, 50 pictures
    Bytes pal = Game();
    pal[7] |= 8, pal[12] = 1, pal[10] = 0x70, pal[11] = 7;
    NesMachine* p = Start(pal, &why), *q = Start(pal, &why);
    CHECK(p && q && nes_machine_rate(p) == 50007 && nes_machine_rate(a) == 60099, "%s", why ? why : "");
    nes_machine_code(q, game_blocks, std::size(game_blocks));
    const Seen sp = Play(p, 60), sq = Play(q, 60);
    CHECK(sp.sum == sq.sum && sp.count > sa.count / 2, "%llu, %llu", (unsigned long long)sp.count, (unsigned long long)sq.count);

    // sound samples stop the processor: a European one only at an instruction's first byte, an American one at any read
    CHECK(Stops(1).elsewhere == 0 && Stops(1).at_opcode > 500, "%d at an opcode, %d elsewhere", Stops(1).at_opcode, Stops(1).elsewhere);
    CHECK(Stops(0).elsewhere > 500 && Stops(0).at_opcode > 100, "%d at an opcode, %d elsewhere", Stops(0).at_opcode, Stops(0).elsewhere);

    Timing();
    Boards();
    Flash();
    OldHeaders();

    // files that aren't games, boards nobody knows, and any bytes as a program
    Bytes bad = Game();
    bad[0] = 0;
    CHECK(!Start(bad, &why) && why && *why, "a file without its mark");
    bad = Game();
    bad.resize(20000);
    CHECK(!Start(bad, &why) && why && *why, "a file cut off");
    for (int board : {85, 20, 99, 143, 185, 255})
    {
        bad = Game();
        bad[6] = (uint8_t)((board & 15) << 4 | 2), bad[7] = (uint8_t)(board & 0xF0);
        CHECK(!Start(bad, &why) && why && *why, "board %d", board);
    }
    static const int boards[] = {0, 1, 2, 3, 4, 5, 7, 9, 10, 11, 13, 16, 18, 19, 21, 22, 23, 24, 25, 26, 28, 29, 30, 31, 32, 33, 34, 36, 37, 46, 47, 48, 64, 65, 66, 67, 68, 69,
                                 70, 71, 72, 73, 75, 76, 77, 78, 79, 80, 82, 86, 87, 88, 89, 92, 93, 94, 95, 97, 101, 111, 112, 113, 118, 119, 132, 133, 136, 137, 138, 139, 140, 141, 144,
                                 145, 146, 147, 148, 149, 150, 152, 153, 154, 155, 156, 158, 159, 172, 173, 180, 184, 206, 207, 210, 218, 228, 232, 240, 243, 246};
    uint32_t seed = 1;
    for (int board : boards)
        for (int tiles = 0; tiles < 2; tiles++)
        {
            Bytes any(16 + 0x20000 + tiles * 0x8000);
            const uint8_t head[16] = {'N', 'E', 'S', 26, 8, (uint8_t)(tiles * 4), (uint8_t)((board & 15) << 4 | tiles << 1 | (board & 1)), (uint8_t)(board & 0xF0)};
            memcpy(any.data(), head, 16);
            for (size_t i = 16; i < any.size(); i++)
                seed = seed * 1664525 + 1013904223, any[i] = (uint8_t)(seed >> 24);
            // so that it goes on: every bank starts writing to registers and memory, and jumps
            for (size_t bank = 16; bank + 0x2000 <= 16 + 0x20000; bank += 0x1000)
                for (int i = 0; i < 0x1000 - 6; i += 7)
                {
                    static const uint8_t where[] = {0x80, 0xA0, 0xC0, 0xE0, 0x60, 0x20, 0x40, 0x50, 0x90, 0xB0, 0xD0, 0xF0};
                    seed = seed * 1664525 + 1013904223;
                    const uint8_t code[7] = {0xA9, (uint8_t)(seed >> 8), 0x8D, (uint8_t)(seed >> 16 & 7), where[(seed >> 24) % 12], 0xAE, (uint8_t)(seed >> 20)};
                    memcpy(&any[bank + i], code, 7);
                }
            NesMachine* c = Start(any, &why);
            CHECK(c != nullptr, "board %d: %s", board, why ? why : "");
            if (c)
                Play(c, 4), nes_machine_kept(c, 0, &kept), nes_machine_reset(c), Play(c, 1);
            nes_machine_free(c);
        }

    uint32_t rgb[512];
    nes_machine_colours(rgb);
    const auto red = [&](int n) { return (int)(rgb[n] >> 16); };
    const auto green = [&](int n) { return (int)(rgb[n] >> 8 & 255); };
    const auto blue = [&](int n) { return (int)(rgb[n] & 255); };
    CHECK(rgb[0x0F] == 0 && rgb[0x30] == 0xFFFFFF && red(0x16) > 150 && blue(0x16) < 60 && green(0x1A) > 130 && red(0x1A) < 30 && blue(0x12) > 200 && red(0x12) < 90,
          "red %06X green %06X blue %06X", rgb[0x16], rgb[0x1A], rgb[0x12]);
    CHECK(red(0x70) > blue(0x70) && green(0xB0) > red(0xB0) && blue(0x130) > green(0x130), "%06X %06X %06X", rgb[0x70], rgb[0xB0], rgb[0x130]);

    for (NesMachine* m : {a, b, p, q})
        nes_machine_free(m);
    printf("120 pictures, %llu things compared, %.1f %% of the time recompiled\n", (unsigned long long)sa.count, 100.0 * t.compiled / t.all);
    printf(g_bad ? "%d of %d checks FAILED\n" : "all NES machine tests passed\n", g_bad, g_done);
    return g_bad != 0;
}
