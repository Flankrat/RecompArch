// SPDX-License-Identifier: GPL-3.0-or-later
// The save chip that finds out by itself what it is (runtime/nds/nds_save.h), against every kind of chip
// there is: made-up games talk to a plain chip of a known kind and to ours, byte for byte the same way.
// Ours must hold the same in the end, or say that it isn't sure.
#include "nds/nds_save.h"

#include <algorithm>
#include <cstdio>
#include <functional>
#include <random>
#include <string>

namespace
{
using Bytes = std::vector<uint8_t>;
int s_checks = 0, s_failures = 0;
void Check(bool ok, const std::string& what)
{
    s_checks++;
    if (ok || s_failures++ > 20) return;
    std::printf("FAIL: save chip: %s\n", what.c_str());
}

struct Kind { const char* name; uint32_t size, width, page; bool flash; };
constexpr Kind kKinds[] = {
    { "512 bytes", 512, 1, 16, false },        { "8 KB", 8 << 10, 2, 32, false },         { "32 KB FRAM", 32 << 10, 2, 0, false },
    { "64 KB", 64 << 10, 2, 128, false },      { "128 KB", 128 << 10, 3, 256, false },    { "256 KB flash", 256 << 10, 3, 256, true },
    { "512 KB flash", 512 << 10, 3, 256, true }, { "1 MB flash", 1 << 20, 3, 256, true }, { "8 MB flash", 8 << 20, 3, 256, true },
};

// A game with its cartridge: `chip` is ours, `real` what the right chip holds
struct Game
{
    const Kind& kind;
    NdsSaveChip& chip;
    Bytes real;
    bool wrongRead = false;

    void One(uint8_t command) { chip.Select(), chip.Transfer(command), chip.Release(); }
    void Send(uint8_t command, uint32_t address, const Bytes& data, Bytes* out)
    {
        chip.Select();
        if (kind.width == 1 && address >= 0x100) command |= 8;
        chip.Transfer(command);
        for (int i = (int)kind.width - 1; i >= 0; i--) chip.Transfer((uint8_t)(address >> (8 * i)));
        for (const uint8_t b : data)
        {
            const uint8_t r = chip.Transfer(b);
            if (out) out->push_back(r);
        }
        chip.Release();
    }
    void Read(uint32_t address, uint32_t length)
    {
        while (length)
        {
            const uint32_t n = kind.width == 1 ? std::min(length, 0x100 - address % 0x100) : length;
            Bytes got;
            Send(3, address, Bytes(n), &got);
            wrongRead |= !std::equal(got.begin(), got.end(), real.begin() + address);
            address += n, length -= n;
        }
    }
    void Write(uint32_t address, const Bytes& data, bool eraseFirst = false)
    {
        for (size_t at = 0; at < data.size();)
        {
            const uint32_t to = address + (uint32_t)at, page = kind.page ? kind.page : 0x10000;
            const size_t n = std::min<size_t>(data.size() - at, page - to % page);
            const Bytes part(data.begin() + at, data.begin() + at + n);
            if (kind.flash && eraseFirst)
            {
                One(6);
                Send(0xDB, to, {}, nullptr);
                std::fill_n(real.begin() + to / 256 * 256, 256, 0xFF);
            }
            One(6);
            Send(kind.flash && !eraseFirst ? 0x0A : 2, to, part, nullptr);
            chip.Select(), chip.Transfer(5), chip.Transfer(0), chip.Release();
            std::copy(part.begin(), part.end(), real.begin() + to);
            at += n;
        }
    }
};

bool Same(const Bytes& file, const Bytes& real)
{
    return file.size() <= real.size() ? std::equal(file.begin(), file.end(), real.begin()) &&
                                            std::all_of(real.begin() + file.size(), real.end(), [](uint8_t b) { return b == 0xFF; })
                                      : std::equal(real.begin(), real.end(), file.begin());
}

// Plays from the start until the chip no longer asks to be switched off and on. -> the right chip's contents
Bytes Play(const Kind& kind, NdsSaveChip& chip, const Bytes& file, const Bytes& start, const std::function<void(Game&)>& script, int* restarts = nullptr)
{
    for (int go = 0;; go++)
    {
        Game g{ kind, chip, start };
        g.real.resize(kind.size, 0xFF);
        script(g);
        if (!chip.WantsRestart() || go == 3)
        {
            Check(!g.wrongRead || start.empty(), std::string(kind.name) + ": the game reads something wrong and isn't started again");
            if (restarts) *restarts = go;
            return g.real;
        }
        Check(chip.File() == file, std::string(kind.name) + ": a restart touched the save");
        chip.Restarted();
    }
}

Bytes Noise(std::mt19937& r, size_t n)
{
    Bytes b(n);
    for (auto& x : b) x = (uint8_t)r();
    return b;
}
}   // namespace

int NdsSave_Test(int& checks)
{
    std::mt19937 r(95);
    for (const Kind& kind : kKinds)
        for (int start = 0; start < 4; start++)      // no save; its own; filled up to 512 KB; a guess of 8 KB by an older version
        {
            if (start == 2 && kind.size >= 512 << 10) continue;
            if (start == 3 && kind.size <= 8 << 10) continue;
            for (int style = 0; style < 6; style++)
            {
                Bytes file;
                if (start == 1) file = Noise(r, kind.size);
                if (start == 2) file = Noise(r, kind.size), file.resize(512 << 10, 0xFF);
                if (start == 3) file = Bytes(8 << 10, 0xFF);
                NdsSaveChip chip(file);
                Check(chip.File() == file && !chip.Written(), "a fresh chip hands back what it was given");
                const uint32_t block = std::min<uint32_t>(kind.size / 4, 1024);
                const uint32_t seed = r();
                Bytes begin = file;
                begin.resize(kind.size, 0xFF);
                const auto script = [&](Game& g) {
                    std::mt19937 q(seed);
                    if (style == 0) g.Read(0, kind.size);                                            // all of it at once
                    if (style == 1) for (uint32_t a = 0; a < 8 * block && a < kind.size; a += block) g.Read(a, block);
                    if (style == 2) g.Read(0, 4), g.Read(kind.size / 2, 4);                          // two marks
                    if (style == 3) g.Read(0x10, 16);
                    if (style == 4) {}                                                               // writes at once
                    if (style == 5) g.Read(kind.size - block, block);
                    g.Write(0, Noise(q, block), style & 1);
                    g.Read(0, block);
                    g.Write(kind.size / 2, Noise(q, block), style & 1);
                    g.Write(kind.size - 64, Noise(q, 64), style & 1);
                    g.Read(kind.size / 2, block);
                    for (int i = 0; i < 6; i++) g.Write(q() % (kind.size / 4 - 16) * 4, Noise(q, 4 + q() % 12 * 4), true);
                };
                const std::string what = std::string(kind.name) + ", start " + std::to_string(start) + ", style " + std::to_string(style);
                const Bytes real = Play(kind, chip, file, start ? begin : Bytes(), script);
                Check(chip.Sure(), what + ": not sure");
                const Bytes now = chip.File();
                Check(Same(now, real), what + ": holds something else");
                Check(now.size() >= file.size() && NdsSaveChip::KnownSize(now.size()), what + ": " + std::to_string(now.size()) + " bytes");
                if (start == 2) Check(std::all_of(now.begin() + kind.size, now.end(), [](uint8_t b) { return b == 0xFF; }), what + ": wrote behind the small save");
                // the next start: the file it left is read right
                NdsSaveChip again(now);
                int restarts = 0;
                Play(kind, again, now, real, [&](Game& g) { g.Read(0, block), g.Read(kind.size / 2, block); }, &restarts);
                Check(restarts == 0 || now.size() != kind.size, what + ": started twice with a save of its own size");
            }
        }

    // One small write says too little: not sure, whatever is behind it, and the file stays as it was
    for (const Kind& kind : kKinds)
    {
        NdsSaveChip chip({});
        Game g{ kind, chip, Bytes(kind.size, 0xFF) };
        g.Write(0x20, { 1, 2, 3 });
        Check(!chip.Sure() && chip.Written(), std::string(kind.name) + ": sure after three bytes");
    }
    // Any lengths at all: sure and wrong must not happen once a game has saved a few times
    int unsure = 0, wrong = 0, games = 0;
    for (int n = 0; n < 1800; n++)
    {
        const Kind& kind = kKinds[n % 9];
        if (kind.size > 1 << 20) continue;
        NdsSaveChip chip({});
        Game g{ kind, chip, Bytes(kind.size, 0xFF) };
        for (int i = 0; i < 12; i++)
        {
            const uint32_t length = 1 + r() % 200, at = r() % (kind.size - length);
            if (r() & 1) g.Read(at, length);
            g.Write(at, Noise(r, length));
        }
        games++;
        if (!chip.Sure()) unsure++;
        else if (!Same(chip.File(), g.real)) wrong++, std::printf("  wrong: %s\n", kind.name);
    }
    std::printf("save chip: %d games with odd lengths: %d not sure, %d sure and wrong\n", games, unsure, wrong);
    Check(!wrong, "sure and wrong");

    for (const size_t s : { 1, 511, 513, 8191, 8193, 8192 + 122, 16 << 10, 70000, 2 << 20, 4 << 20 }) Check(!NdsSaveChip::KnownSize(s), "no such chip: " + std::to_string(s));
    checks += s_checks;
    return s_failures;
}
