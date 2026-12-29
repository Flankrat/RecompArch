// SPDX-License-Identifier: GPL-3.0-or-later
// recomparch_sms_machine_test: a whole Master System, Game Gear and SG-1000 (runtime/retro_mesen/sms_machine.h) with programs of our own
// (make_tests.py): interpreted against recompiled code access by access, code that switches its own bank away, pads and Pause, the
// picture, its colours and the limit of sprites, the sound's pitch and sides, both speeds, the memory a cartridge keeps, every
// board, and reading game files.
// Usage: recomparch_sms_machine_test [--show <file.ppm>]   (writes the first program's picture)
#define SMS_CODE
#include "sms_code.h"
#include "sms_machine.h"
#include "sms_test_programs.inc"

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
template <size_t n> static Bytes File(const uint8_t (&a)[n]) { return Bytes(a, a + n); }

struct Console
{
    explicit Console(const Bytes& bytes, int console = SMS_MASTER_SYSTEM, SmsOptions options = {}, const Bytes& kept = {}) : kind(console)
    {
        const char* why = "";
        good = sms_file_read(bytes.data(), bytes.size(), console, &file, &why);
        message = why;
        if (good)
            m = sms_machine_new(&file, console, &options, kept.empty() ? nullptr : kept.data(), (uint32_t)kept.size());
    }
    ~Console()
    {
        if (m)
            sms_machine_free(m);
        sms_file_free(&file);
    }
    Console(const Console&) = delete;
    void Run(int pictures)
    {
        for (; pictures > 0; pictures--)
        {
            sms_machine_frame(m, pad[0], pad[1]);
            size = sms_machine_picture(m, out.data());
            Mix(picture, out.data(), (size_t)size.width * size.height * 4);
            uint32_t n;
            const int16_t* s = sms_machine_sound(m, &n);
            Mix(sound, s, n * 4);
            heard.insert(heard.end(), s, s + n * 2);
        }
    }
    uint8_t Memory(uint32_t a)
    {
        uint32_t n;
        return sms_machine_memory(m, &n)[(a - 0xC000) % n];
    }
    Bytes Kept()
    {
        uint32_t used;
        const uint8_t* k = sms_machine_kept(m, &used);
        return used ? Bytes(k, k + used) : Bytes();
    }
    size_t Count(uint32_t colour) { return (size_t)std::count(out.begin(), out.begin() + (std::ptrdiff_t)((size_t)size.width * size.height), colour); }
    static void Note(void* user, uint64_t cycle, uint16_t addr, uint8_t value, int what)
    {
        Console* c = (Console*)user;
        c->accesses = (c->accesses ^ (cycle << 26 ^ (uint32_t)addr << 10 ^ (uint32_t)value << 2 ^ (uint32_t)what)) * 0x100000001B3ull;
        c->accesses ^= c->accesses >> 29;
        c->count++;
    }
    int kind;
    SmsFile file = {};
    SmsMachine* m = nullptr;
    bool good = false;
    std::string message;
    uint8_t pad[2] = {};
    std::vector<uint32_t> out = std::vector<uint32_t>(SMS_WIDTH * SMS_LINES);
    SmsPicture size = {};
    uint64_t picture = 7, sound = 7, accesses = 7, count = 0;
    std::vector<int16_t> heard;
};

// How often a side's sound goes up through its middle, a second
static double Pitch(const std::vector<int16_t>& s, int side)
{
    const size_t from = s.size() / 10 & ~(size_t)1, pairs = (s.size() - from) / 2;
    int low = 32767, high = -32768;
    for (size_t i = from + (size_t)side; i < s.size(); i += 2)
        low = std::min<int>(low, s[i]), high = std::max<int>(high, s[i]);
    if (high - low < 1000)
        return 0;
    bool up = false;
    size_t times = 0;
    for (size_t i = from + (size_t)side; i < s.size(); i += 2)
        if (!up && s[i] > low + (high - low) * 2 / 3)
            up = true, times++;
        else if (up && s[i] < low + (high - low) / 3)
            up = false;
    return (double)times * (int)SMS_SOUND_RATE / (double)pairs;
}

template <size_t n, size_t k> static void Same(const uint8_t (&file)[n], const SmsBlock (&blocks)[k], int kind, const char* name)
{
    // some buttons, 150 pictures: interpreted, recompiled, and recompiled with every second function missing
    std::vector<SmsBlock> half(std::begin(blocks), std::end(blocks));
    for (size_t i = 0; i < half.size(); i += 2)
        half[i].run = nullptr;
    uint64_t sums[3][5];
    for (int way = 0; way < 3; way++)
    {
        Console c(File(file), kind);
        if (way == 1)
            Check(sms_machine_code(c.m, blocks, k) == k, "all rows of the table are taken");
        if (way == 2)
            Check(sms_machine_code(c.m, half.data(), half.size()) == half.size() / 2, "rows without a function aren't");
        sms_machine_watch(c.m, Console::Note, &c);
        for (int i = 0; i < 150; i++)
        {
            c.pad[0] = (uint8_t)(i * 7 & 0x7F);
            c.pad[1] = (uint8_t)(i * 13 & 0x3F);
            c.Run(1);
        }
        uint32_t size;
        uint64_t memory = 7;
        Mix(memory, sms_machine_memory(c.m, &size), 0x2000);
        const Bytes kept = c.Kept();
        Mix(memory, kept.data(), kept.size());
        const uint64_t s[5] = {c.accesses, c.count, c.picture, c.sound, memory};
        std::memcpy(sums[way], s, sizeof s);
        SmsMachineTime t;
        sms_machine_time(c.m, &t);
        if (way == 0)
            Check(t.compiled == 0 && t.all > 150 * 59000, "interpreted without the table");
        if (way == 1)
        {
            const uint64_t code = t.all - t.waiting - t.in_ram;
            Check(t.compiled * 100 > code * 95, "nearly all of the cartridge's code runs compiled");
            if (kind == SMS_MASTER_SYSTEM && k > 20)
            {
                Check(t.own_bank > 100, "code that switches its own bank away");
                Check(t.in_ram > 0, "code in memory is interpreted");
                // the places it ran without compiled code: a list that is cut off holds whole lines
                std::string all(sms_machine_missed(c.m, nullptr, 0) + 1, 'x'), cut(all.size() - 3, 'x');
                sms_machine_missed(c.m, all.data(), all.size());
                sms_machine_missed(c.m, cut.data(), cut.size());
                Check(all.find("8208 8208\n") != std::string::npos, "a jump nobody could foresee is noted");
                Check(all.back() == 0 && std::strlen(cut.c_str()) < std::strlen(all.c_str()) && all.compare(0, std::strlen(cut.c_str()), cut.c_str()) == 0,
                      "the list of missed places, whole and cut off");
            }
        }
    }
    if (std::memcmp(sums[0], sums[1], sizeof sums[0]) || std::memcmp(sums[0], sums[2], sizeof sums[0]))
        std::printf("  in %s\n", name);
    Check(!std::memcmp(sums[0], sums[1], sizeof sums[0]), "recompiled code does the same as interpreted, at the same moments");
    Check(!std::memcmp(sums[0], sums[2], sizeof sums[0]), "and so does a mixture of both");
}

static void Compiled()
{
    Same(show_file, show_blocks, SMS_MASTER_SYSTEM, "show");
    Same(gear_file, gear_blocks, SMS_GAME_GEAR, "gear");
    Same(sg_file, sg_blocks, SMS_SG1000, "sg");
    Same(switched_off_file, switched_off_blocks, SMS_MASTER_SYSTEM, "switched_off");
    Same(restless_file, restless_blocks, SMS_MASTER_SYSTEM, "restless");
    Same(codemasters_file, codemasters_blocks, SMS_MASTER_SYSTEM, "codemasters");
    Same(msx_file, msx_blocks, SMS_MASTER_SYSTEM, "msx");
    Same(nemesis_file, nemesis_blocks, SMS_MASTER_SYSTEM, "nemesis");
    Same(korean_file, korean_blocks, SMS_MASTER_SYSTEM, "korean");
}

static void MasterSystem()
{
    Console c(File(show_file));
    c.pad[0] = SMS_1 | SMS_UP | SMS_LEFT; // 15h as a colour: one step each of red, green, blue
    c.pad[1] = SMS_2 | SMS_DOWN | SMS_RIGHT;
    c.Run(10);
    Check(c.Memory(0xC000) >= 7 && c.Memory(0xC000) <= 10, "an interrupt a picture");
    Check(c.Memory(0xC004) >= 12 * 7 && c.Memory(0xC004) <= 12 * 10 && c.Memory(0xC004) / 12 >= c.Memory(0xC000) - 1, "twelve line interrupts a picture");
    Check(c.Memory(0xC002) == (0xFF & ~(SMS_1 | SMS_UP | SMS_LEFT | 0x80)) && c.Memory(0xC003) == (0xFF & ~(0x08 | 0x02)), "both pads, as their ports show them");
    Check(c.Memory(0xC005) == 0, "Pause isn't pressed");
    c.pad[1] |= SMS_PAUSE;
    c.Run(5);
    Check(c.Memory(0xC005) == 1, "Pause: one interrupt, however long it is held");
    Check(c.Memory(0xC012) > 5 && c.Memory(0xC012) == c.Memory(0xC013) && c.Memory(0xC014) + c.Memory(0xC015) == c.Memory(0xC012), "code in both banks, and code that goes on in the other");
    Check(c.Memory(0xC018) > 3 && c.Memory(0xC019) > 3 && c.Memory(0xC01C) > 5 && c.Memory(0xC01D) > 5, "a jump table, code in memory, a jump by an address out of memory");
    // The picture: 256 x 192, the pad's buttons as the ground, eight of twelve sprites of 8 x 8
    Check(c.size.width == 256 && c.size.height == 192 && std::fabs(c.size.aspect - 256.f * 8 / 7 / 192) < 0.001, "the picture's size and shape");
    const uint32_t ground = 0xFF525252, sprites = 0xFF00 << 16 | 0xAD << 8 | 0xFF;
    Check(c.Count(ground) == 256 * 192 - 8 * 64 - 8 * 192, "a colour everywhere else, but for the column the program hides");
    Check(c.Count(sprites) == 8 * 64, "eight sprites in a line");
    SmsOptions more = {};
    more.sprites = 1;
    sms_machine_options(c.m, &more);
    c.Run(3);
    Check(c.Count(sprites) == 12 * 64, "all twelve without the limit, from the next picture on");

    // 3.58 MHz / 32 / 254: 440.4 Hz on both sides
    Console t(File(show_file));
    t.Run(300);
    Check(std::fabs(Pitch(t.heard, 0) - 440.4) < 3 && std::fabs(Pitch(t.heard, 1) - 440.4) < 3, "a tone's pitch, on both sides");
    Check(std::fabs(sms_machine_rate(t.m) - 59.922) < 0.01, "pictures a second");
    Check(std::fabs((double)t.heard.size() / 2 / 300 - (int)SMS_SOUND_RATE / 59.922) < 3, "as much sound as the pictures last");
    SmsOptions pal = {};
    pal.pal = 1;
    Console e(File(show_file), SMS_MASTER_SYSTEM, pal);
    e.Run(300);
    Check(std::fabs(sms_machine_rate(e.m) - 49.70) < 0.01 && std::fabs((double)e.heard.size() / 2 / 300 - (int)SMS_SOUND_RATE / 49.70) < 3, "a European console: 50 pictures a second");
}

// A program that makes the picture chip miss the end of every picture: they come all the same, at the console's speed
static void Restless()
{
    Console c(File(restless_file));
    c.Run(10);
    const uint8_t before = c.Memory(0xC000);
    const uint64_t cycles = sms_machine_processor(c.m)->cycles;
    c.heard.clear();
    c.Run(100);
    const double each = (double)(sms_machine_processor(c.m)->cycles - cycles) / 100;
    Check(std::fabs(each - 262 * 228) < 30 && std::fabs((double)c.heard.size() / 2 / 100 - (int)SMS_SOUND_RATE / 59.922) < 4, "pictures that the chip never ends");
    Check(c.Memory(0xC000) != before && (c.size.height == 192 || c.size.height == 240), "and the program goes on");
}

// Sprites read in one mode and drawn in another: one of the 16 colours, not whatever lies behind them in the PC's memory
static void Mixed()
{
    Console c(File(mixed_file));
    c.Run(5);
    Check(c.Count(0xFF0000FF) >= 40, "a mode changed in the middle of a line");
    if (c.Count(0xFF0000FF) < 40)
        for (uint32_t y = 98; y < 104; y++)
            std::printf("  line %u: %08X %08X\n", y, c.out[y * 256 + 0x90], c.out[y * 256 + 0xC0]);
}

static void Saves()
{
    Console c(File(show_file));
    Check(c.Kept().empty(), "nothing is kept before the program has written");
    c.pad[0] = SMS_2;
    c.Run(5);
    Bytes kept = c.Kept();
    Check(kept.size() == 0x2000 && kept[0] == 1 && kept[1] == (0xFF & ~SMS_2), "8 KB: the first start, and the pad");
    kept[0x18] = 2;
    Console again(File(show_file), SMS_MASTER_SYSTEM, {}, kept);
    again.Run(60);
    kept = again.Kept();
    Check(kept.size() == 0x2000 && kept[0] == 2 && std::count(kept.begin() + 0x100, kept.end(), 2) == 0x1F00, "it is there again after the next start, and a long save arrives whole");
    // each part of the memory by itself: 8, 16 and 32 KB; and when the game has taken its byte back, the save is there all the same, empty
    const struct { const Bytes file; size_t size, at; } parts[] = {{File(keeps8_file), 0x2000, 0x10}, {File(keeps16_file), 0x4000, 0x2010}, {File(keeps32_file), 0x8000, 0x4010}};
    for (const auto& p : parts)
    {
        Console k(p.file);
        k.Run(5);
        Bytes b = k.Kept();
        Check(b.size() == p.size && b[p.at] == 0x77, "a save as long as what the game uses");
        k.Run(70);
        b = k.Kept();
        Check(b == Bytes(p.size, 0), "a save the game deletes doesn't disappear: it is empty");
    }
    Console large(File(show_file), SMS_MASTER_SYSTEM, {}, Bytes(0x8000, 0x55));
    Check(large.Kept() == Bytes(0x8000, 0x55), "a save of 32 KB doesn't shrink");
    Console sg(File(sg_file), SMS_SG1000);
    sg.Run(3);
    Check(sg.Kept().empty(), "the SG-1000 keeps nothing");
}

static void Others()
{
    Console g(File(gear_file), SMS_GAME_GEAR);
    g.pad[0] = SMS_1 | SMS_RIGHT;
    g.pad[1] = SMS_2;
    g.Run(5);
    Check(g.Memory(0xC002) == 0xC0 && g.Memory(0xC003) == (0xFF & ~(SMS_1 | SMS_RIGHT)), "a Game Gear: not a Japanese one, Start isn't pressed, one pad");
    g.pad[0] = SMS_PAUSE;
    g.Run(3);
    Check(g.Memory(0xC002) == 0x40, "Start");
    SmsOptions japan = {};
    japan.japan = 1;
    Console j(File(gear_file), SMS_GAME_GEAR, japan);
    j.Run(3);
    Check(j.Memory(0xC002) == 0x80, "a Japanese one says so");
    Check(g.size.width == 160 && g.size.height == 144 && g.size.aspect > 1.33f && g.size.aspect < 1.34f, "the Game Gear's own screen");
    // 12 bits: red 8, green F, blue 4, each through five bits
    Check(g.Count(0xFF8CFF42) == 160 * 144 - 64, "a colour of the Game Gear");
    bool corner = g.Count(0xFFFF0000) == 64;
    for (uint32_t i = 0; i < 64; i++)
        corner &= g.out[i / 8 * 160 + i % 8] == 0xFFFF0000;
    Check(corner, "its screen shows the middle of the picture: a sprite at 48, 24 is in the corner");
    if (!corner)
        std::printf("  %zu red points, the first point %08X\n", g.Count(0xFFFF0000), g.out[0]);
    g.Run(200);
    Check(std::fabs(Pitch(g.heard, 0) - 440.4) < 3 && Pitch(g.heard, 1) == 0, "sound on the left side alone");

    Console s(File(sg_file), SMS_SG1000), plain(File(sg_plain_file), SMS_SG1000);
    s.pad[0] = 8; // right: colour 8, medium red
    s.pad[1] = SMS_1;
    s.Run(5), plain.Run(5);
    Check(s.Memory(0xC002) == 0xF7 && s.Memory(0xC003) == 0xFB, "an SG-1000's pads");
    Check(s.Memory(0xC006) == 0x5A && plain.Memory(0xC006) == 0x11, "memory in a cartridge that leaves its place empty, and none in others");
    const uint32_t own = s.out[0];
    SmsOptions other = {};
    other.sms_colours = 1;
    sms_machine_options(s.m, &other);
    s.pad[0] |= SMS_PAUSE;
    s.Run(4);
    Check(s.Memory(0xC005) == 1, "its Pause button");
    const auto red = [](uint32_t c) { return (c >> 16 & 255) > 150 && (c >> 8 & 255) < 140 && (c & 255) < 140; };
    Check(red(own) && red(s.out[0]) && own != s.out[0], "its own colours, and the Master System's for the same");
    Check(s.Count(s.out[0]) == 256 * 192, "over the whole picture");
}

static void Boards()
{
    const auto sees = [](const Bytes& file, std::initializer_list<int> want, int board) {
        Console c(file);
        if (!c.good || c.file.board != board)
            return false;
        c.Run(2);
        uint32_t at = test_results;
        bool same = true;
        for (int v : want)
            same &= c.Memory(at++) == v;
        if (!same)
            for (uint32_t i = 0; i < want.size(); i++)
                std::printf(" %d%s", c.Memory(test_results + i), i + 1 == want.size() ? "\n" : "");
        return same;
    };
    Check(sees(File(sega_file), {0, 1, 2, 3, 10, 11, 0, 1, 12, 13, 10, 11, 6, 7, 12, 13, 10, 11, 6, 7, 12, 13, 0, 1}, SMS_BOARD_SEGA), "Sega's board");
    Check(sees(File(codemasters_file), {0, 1, 2, 3, 10, 11, 0, 1, 12, 13, 10, 11, 0, 1, 12, 13, 10, 11, 0, 1, 12, 13, 2, 3}, SMS_BOARD_CODEMASTERS), "Codemasters'");
    Check(sees(File(msx_file), {0, 1, 0, 0, 6, 0, 0, 1, 0, 0, 6, 7, 0, 1, 4, 0, 6, 7, 0, 1, 4, 5, 6, 7, 0, 1, 4, 5, 1, 7}, SMS_BOARD_MSX), "the one with four windows");
    Check(sees(File(nemesis_file), {7, 1, 0, 0, 6, 0, 7, 1, 0, 0, 6, 7, 7, 1, 4, 0, 6, 7, 7, 1, 4, 5, 6, 7, 7, 1, 4, 5, 1, 7}, SMS_BOARD_NEMESIS), "the one that starts in its last piece");
    Check(sees(File(korean_file), {0, 1, 2, 3, 14, 15, 0, 1, 2, 3, 4, 5}, SMS_BOARD_KOREAN), "the one with a single window");
}

static void Files()
{
    const Bytes plain = File(gear_file);
    Bytes header(SMS_HEADER, 0xAA);
    header.insert(header.end(), plain.begin(), plain.end());
    Console h(header);
    Check(h.good && h.file.header && h.file.used == plain.size() && !std::memcmp(h.file.bytes, plain.data(), plain.size()), "512 bytes in front are left out");
    Bytes odd = File(show_file);
    odd.resize(0xE000);
    Console filled(odd);
    Check(filled.good && filled.file.size == 0x10000 && filled.file.used == 0xE000 && filled.file.bytes[0xFFFF] == 0, "56 KB are filled up with zeros");
    const auto refused = [](const Bytes& f, int console, const char* part) {
        Console c(f, console);
        return !c.good && !c.file.bytes && c.message.find(part) != std::string::npos;
    };
    Check(refused({}, SMS_MASTER_SYSTEM, "Master System"), "an empty file");
    Check(refused(Bytes(100, 1), SMS_GAME_GEAR, "Game Gear") && refused(Bytes(SMS_HEADER + 100, 1), SMS_GAME_GEAR, "Game Gear"), "a short one");
    Check(refused(Bytes(0x8000, 0), SMS_SG1000, "SG-1000") && refused(Bytes(0x8000, 0xFF), SMS_MASTER_SYSTEM, "isn't"), "one filled with one value");
    Bytes text;
    while (text.size() < 0x8000)
        for (const char c : std::string("This is a text, no game.\r\n"))
            text.push_back((uint8_t)c);
    Check(refused(text, SMS_MASTER_SYSTEM, "Master System") && refused(text, SMS_GAME_GEAR, "Game Gear"), "a text");
    Check(refused(File(show_file), SMS_SG1000, "SG-1000"), "one too large for an SG-1000");
    Check(refused(Bytes((size_t)SMS_LARGEST + SMS_HEADER + 1, 1), SMS_MASTER_SYSTEM, "larger"), "one larger than any cartridge");
    char name[64];
    const Bytes show = File(show_file);
    Check(sms_name(show.data(), show.size(), name, sizeof name) && !std::strcmp(name, "Own Show"), "homebrew's name");
    Check(!sms_name(plain.data(), plain.size(), name, sizeof name), "no name");
    Bytes bad = show;
    bad[0x7FEC] = 0xFE, bad[0x7FED] = 0xFF; // at the end of the file: nothing ends it
    bad.resize(0xFFFF);
    Check(!sms_name(bad.data(), bad.size(), name, sizeof name), "a name that doesn't end");
}

int main(int argc, char** argv)
{
    if (argc == 3 && !std::strcmp(argv[1], "--show"))
    {
        Console c(File(show_file));
        c.pad[0] = SMS_1;
        c.Run(20);
        FILE* f = std::fopen(argv[2], "wb");
        if (!f)
            return 1;
        std::fprintf(f, "P6 %u %u 255\n", c.size.width, c.size.height);
        for (uint32_t i = 0; i < c.size.width * c.size.height; i++)
            std::fputc(c.out[i] >> 16 & 255, f), std::fputc(c.out[i] >> 8 & 255, f), std::fputc(c.out[i] & 255, f);
        return std::fclose(f) != 0;
    }
    Files();
    Compiled();
    MasterSystem();
    Restless();
    Mixed();
    Saves();
    Others();
    Boards();
    if (s_failed)
        std::printf("%d of %d checks FAILED\n", s_failed, s_checks);
    else
        std::printf("all %d checks of the Master System, Game Gear and SG-1000 passed\n", s_checks);
    return s_failed != 0;
}
