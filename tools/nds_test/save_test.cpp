// SPDX-License-Identifier: GPL-3.0-or-later
// The save chip that finds out by itself what it is (runtime/nds/nds_save.h), against every kind of chip
// there is: made-up games talk to a plain chip of a known kind and to ours, byte for byte the same way.
// A save that is there never gets a wrong byte, and nothing a game saves is ever lost: at worst it is in
// the notes beside the save, and comes out right once the kind is known.
#include "nds/nds_save.h"

#include <algorithm>
#include <cstdio>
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
                // (the rest of the page is written back, as a game has to)
                const uint32_t start = to / 256 * 256;
                Bytes whole(real.begin() + start, real.begin() + start + 256);
                std::copy(part.begin(), part.end(), whole.begin() + to % 256);
                One(6);
                Send(0xDB, start, {}, nullptr);
                One(6);
                Send(2, start, whole, nullptr);
                std::copy(whole.begin(), whole.end(), real.begin() + start);
                at += n;
                continue;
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

// What nds_family.cpp does around the chip: the save file, and the notes beside it
struct Host
{
    Bytes disk, notes;
    NdsSaveChip chip;
    size_t chosen = 0;
    int restarts = 0;

    explicit Host(const Bytes& save, size_t size = 0) : disk(save), chip(save, {}, size), chosen(size) {}
    void Write()
    {
        if (chip.Sure() || !chip.New()) disk = chip.File();
        notes = chip.Notes(disk);
    }
    void Again() { chip = NdsSaveChip(disk, notes, chosen); }   // the next start
};

Bytes Noise(std::mt19937& r, size_t n)
{
    Bytes b(n);
    uint32_t v = 0;
    for (size_t i = 0; i < n; i++, v >>= 8) b[i] = (uint8_t)(i % 4 ? v : v = r());
    return b;
}
}   // namespace


// Flash works the same way in every size, and the large ones take the time: fewer of those
static const Kind& Pick(int n) { return kKinds[n % 40 < 36 ? n % 6 : 6 + n % 2]; }

// A game's own save, of the right size: whatever lengths it uses, the file holds what the right chip would,
// or is still the old one while the game's progress is in the notes; the console is never switched off and on.
// (From the review of #95: with one odd record, 1,740 of 4,000 were misjudged and 716 spoilt.)
static void OwnSaves(std::mt19937& r)
{
    int games = 0, kept = 0;
    for (int n = 0; n < 4000; n++)
    {
        const Kind& kind = Pick(n);
        const uint32_t length = 1 + r() % 80;
        Bytes old = Noise(r, kind.size);
        const bool mostlyEmpty = n % 5 == 0;      // (looks like a small save that somebody filled up)
        const uint32_t area = mostlyEmpty ? std::max(kind.size / 16, 160u) : kind.size;
        if (mostlyEmpty) std::fill(old.begin() + area, old.end(), 0xFF);
        Host h(old);
        Game g{ kind, h.chip, old };
        const std::string what = std::string(kind.name) + ", records of " + std::to_string(length);
        for (int session = 0; session < 3; session++)
        {
            for (int i = 0; i < 10; i++) g.Read(r() % (area / length) * length, length);
            for (uint32_t i = r() % 3; i; i--)
            {
                // (one after another: in one call's arguments the order would be the compiler's)
                const uint32_t at = r() % (area / length) * length;
                const Bytes data = Noise(r, length);
                g.Write(at, data, r() & 1);
                h.Write();
                Check(h.disk == g.real || (mostlyEmpty && !h.chip.Sure() && h.disk == old), what + ": wrong bytes in a save that was right");
            }
            Check(!h.chip.WantsRestart() && !h.chip.Changes(), what + ": switched off and on though the save was right");
            Check(!g.wrongRead, what + ": read wrongly");
            h.Again();
        }
        games++;
        if (h.disk != g.real) kept++;
        // whoever knows the kind gets everything
        Check(NdsSaveChip(h.disk, h.notes, kind.size).File() == g.real, what + ": lost when the player chooses the kind");
    }
    std::printf("save chip: %d games with a save of their own: %d still kept beside it\n", games, kept);
}

// A small save that a tool filled up to a large one, with one value or by repeating it. It is never spoilt: read
// rightly from some moment on, or left as it is
static void FilledUp(std::mt19937& r)
{
    int games = 0, found = 0;
    for (int n = 0; n < 1200; n++)
    {
        const Kind& kind = kKinds[n % 4];
        const size_t full = kind.width == 1 ? (n % 3 ? 512 << 10 : 8 << 10) : n % 3 ? 512 << 10 : 128 << 10;
        const uint32_t length = 1 + r() % 200;
        const Bytes small = Noise(r, kind.size);
        Bytes old = small;
        for (size_t i = small.size(); i < full; i++) old.push_back(n % 7 == 0 ? small[i % small.size()] : 0xFF);
        const std::string what = std::string(kind.name) + " filled up to " + std::to_string(full) + ", records of " + std::to_string(length);
        for (const size_t chosen : { (size_t)0, (size_t)kind.size })
        {
            Host h(old, chosen);
            Game g{ kind, h.chip, small };
            for (int i = 0; i < 40; i++)
            {
                const uint32_t at = r() % (kind.size - length);
                if (i % 13 == 12) h.Write(), h.Again();
                else if (r() & 1) g.Read(at, length);
                else g.Write(at, Noise(r, length));
                if (h.chip.WantsRestart()) h.restarts++, h.chip.Restarted(), g.real = small, g.wrongRead = false;
                h.Write();
                const bool untouched = h.disk == old;
                Check(untouched || (std::equal(g.real.begin(), g.real.end(), h.disk.begin()) && std::equal(old.begin() + kind.size, old.end(), h.disk.begin() + kind.size)), what + ": wrong bytes");
                Check(untouched || h.chip.Sure(), what + ": written, but not sure");
            }
            Check(h.restarts <= 1 && (!chosen || (!h.restarts && h.chip.Sure() && !g.wrongRead)), what + ": the player's choice");
            games += !chosen, found += !chosen && h.chip.Sure();
        }
    }
    std::printf("save chip: %d saves that were filled up: %d recognised\n", games, found);
}

// New games of any lengths, quitting at any time: what they save is never lost, and it is right as soon as
// the kind is known
static void NewGames(std::mt19937& r)
{
    int games = 0, unsure = 0, unsureWrong = 0, wrong = 0, wrongEver = 0;
    for (int n = 0; n < 4000; n++)
    {
        const Kind& kind = Pick(n);
        const uint32_t most = n % 3 ? 200 : 40;
        const bool one = n & 8;                   // (one length for the whole game)
        const uint32_t always = 1 + r() % most;
        Host h(n % 11 ? Bytes() : Bytes(n % 2 ? 8 << 10 : 512 << 10, 0xFF));   // (an empty save from a tool)
        Game g{ kind, h.chip, Bytes(kind.size, 0xFF) };
        bool ever = false;
        const std::string what = std::string(kind.name) + ", new game " + std::to_string(n);
        for (int session = 0; session < 3; session++)
        {
            for (uint32_t i = 1 + r() % 5; i; i--)
            {
                const uint32_t length = one ? always : 1 + r() % most, at = r() % (kind.size - length);
                if (r() & 1) g.Read(at, length);
                if (h.chip.WantsRestart()) h.chip.Restarted();
                const Bytes data = Noise(r, length);
                g.Write(at, data, r() & 1);
                h.Write();
                const bool right = Same(h.chip.File(), g.real);
                ever |= h.chip.Sure() && !right;
                Check(h.chip.New() || right, what + ": beyond doubt and wrong");
            }
            Check(Same(NdsSaveChip(h.disk, h.notes, kind.size).File(), g.real), what + ": something is lost");
            h.Again();
            Check(h.chip.NotesUsed(), what + ": its own notes don't count");
        }
        games++, wrongEver += ever;
        if (!h.chip.Sure()) unsure++, unsureWrong += !Same(h.chip.File(), g.real);
        else if (!Same(h.disk, g.real)) wrong++;
    }
    std::printf("save chip: %d new games with odd lengths: %d not sure yet (%d of them guessed wrong); file wrong so far: at the end %d, at some time %d\n", games, unsure, unsureWrong, wrong, wrongEver);
}

// A new game that looks after its save the way games do: at every start it reads its records, each with a
// checksum; is one wrong, it starts afresh and writes them all. Records with gaps between them (each at the next
// multiple of 32, 64 or 256) and of any length: what it saved is there at the next start, or the player is told and
// has everything beside the save. (From the review of #95: 289 of 7,637 such games lost their progress in silence.)
struct Records
{
    const Kind& kind;
    uint32_t length, count, stride, base;
    int style;                          // of its commands: 1 reads in pieces, 2 reads back what it wrote, 4 flash by "erase" and "program"
    std::vector<int> progress;

    Bytes Make(uint32_t i, int value) const
    {
        Bytes b(length);
        uint8_t sum = 0;
        for (uint32_t j = 0; j < length; j++) b[j] = (uint8_t)(j * 13 + i * 7 + value * 31 + 0x5A);
        if (length > 1) b[1] = (uint8_t)value;
        for (uint32_t j = 0; j + 1 < length; j++) sum += b[j];
        b[length - 1] = ~sum;
        return b;
    }
    Bytes Read(NdsSaveChip& chip, uint32_t address, uint32_t n) const
    {
        Bytes out;
        for (uint32_t at = 0; at < n;)
        {
            uint32_t part = style & 1 ? std::min<uint32_t>(n - at, 24) : n - at;
            if (kind.width == 1) part = std::min(part, 0x100 - (address + at) % 0x100);
            Game g{ kind, chip, {} };
            g.Send(3, address + at, Bytes(part), &out);
            at += part;
        }
        return out;
    }
    bool Load(NdsSaveChip& chip)
    {
        bool all = true;
        std::vector<int> found(count, -1);
        for (uint32_t i = 0; i < count && !chip.WantsRestart(); i++)
        {
            const Bytes b = Read(chip, base + i * stride, length);
            for (int v = 0; v < 12 && found[i] < 0; v++) if (b == Make(i, v)) found[i] = v;
            all &= found[i] >= 0;
        }
        return all && (progress.empty() || found == progress);
    }
    void Save(NdsSaveChip& chip, Bytes& real, int value)
    {
        progress.assign(count, value);
        Game g{ kind, chip, std::move(real) };
        for (uint32_t i = 0; i < count; i++)
        {
            g.Write(base + i * stride, Make(i, value), style & 4);
            if (style & 2) Read(chip, base + i * stride, length);
        }
        real = std::move(g.real);
    }
};

static void NextStarts()
{
    int games = 0, told = 0, wrong = 0, copies = 0, guesses = 0, again = 0;
    const uint32_t strides[] = { 0, 32, 64, 256 };
    for (int k = 0; k < 7; k++)
        for (uint32_t length = 4; length <= 260; length += length < 70 ? 1 : 13)
            for (const uint32_t gap : strides)
                for (const uint32_t count : { 1u, 2u, 4u, 8u, 20u })
                {
                    const Kind& kind = kKinds[k];
                    const uint32_t stride = gap ? (length + gap - 1) / gap * gap : length, base = games % 3 == 1 ? 0x400 : 0;
                    if (gap && stride == length) continue;
                    if (base + count * stride > kind.size) continue;
                    Records g{ kind, length, count, stride, base, games % 8, {} };
                    const std::string what = std::string(kind.name) + ", " + std::to_string(count) + " records of " + std::to_string(length) + ", each at the next " + std::to_string(stride) + ", style " + std::to_string(g.style);
                    Host h{ Bytes() };
                    Bytes real(kind.size, 0xFF);
                    bool said = false, everWrong = false;
                    int value = 0;
                    for (int start = 0; start < 4; start++)
                    {
                        const Bytes before = h.notes, saved = h.disk;
                        bool there = g.Load(h.chip);
                        if (h.chip.WantsRestart()) h.chip.Restarted(), there = g.Load(h.chip), again++;
                        said |= start && !h.chip.Sure();
                        if (!there && start)
                        {
                            // (the player says what it is: everything comes back)
                            Check(NdsSaveChip(saved, before, kind.size).File() == real || Same(NdsSaveChip(saved, before, kind.size).File(), real), what + ": lost for good");
                            g.Save(h.chip, real, value = 0);
                            const bool copy = h.chip.Doubtful();
                            Check(said || copy, what + ": start " + std::to_string(start) + " doesn't find what the game saved, and nothing is said");
                            told++, copies += copy;
                            break;
                        }
                        if (!start) g.Save(h.chip, real, value);
                        for (int i = 0; i < 2; i++) g.Save(h.chip, real, ++value), h.Write();
                        said |= !h.chip.Sure();
                        everWrong |= h.chip.Sure() && !Same(h.disk, real);
                        guesses += !start && h.chip.Sure() && !h.chip.Certain();
                        Check(Same(NdsSaveChip(h.disk, h.notes, kind.size).File(), real), what + ": not everything is in the notes");
                        h.Again();
                    }
                    games++, wrong += everWrong;
                }
    // (telling the player is the last way out, not a pass: every one of these games finds its save)
    Check(told == 0, std::to_string(told) + " new games with gaps didn't find their save at a next start");
    std::printf("save chip: %d new games with gaps, four starts each: %d didn't find their save and the player was told (%d with a copy); %d had a file laid out for another kind, which the game reads all the same; %d guesses after the first start, %d started over\n", games, told, copies, wrong, guesses, again);
}

// 128 KB, two records of 15 bytes at 0 and 256. Read with two address bytes, they are blocks at 1 and 2 that tear each
// other, and the first data byte is always 0: only that rules the wrong kind out, for its 16-byte lengths get more
// points than 15 (from the review of #95: without the rule 160 of NextStarts' games didn't find their save)
static void TornRecords()
{
    const Kind& k128 = kKinds[4];
    for (int style = 0; style < 8; style++)
    {
        Records g{ k128, 15, 2, 256, 0, style, {} };
        Host h{ Bytes() };
        Bytes real(k128.size, 0xFF);
        int value = 0;
        g.Save(h.chip, real, value);
        for (int i = 0; i < 2; i++) g.Save(h.chip, real, ++value), h.Write();
        h.Again();
        bool there = g.Load(h.chip);
        if (h.chip.WantsRestart()) h.chip.Restarted(), there = g.Load(h.chip);
        Check(there, "two records of 15 bytes at 0 and 256 on 128 KB, style " + std::to_string(style) + ": not found at the next start");
    }
}

// The size the player chose: behind its end the chip wraps to 0, as on the cartridge (and in melonDS). A save file alone
// says nothing of the chip's size (RecompArch's own for a new game is as large as what it used): there the file grows
static void Wrapping(std::mt19937& r)
{
    const Kind &k8 = kKinds[1], &k128 = kKinds[4];
    for (const Kind* kind : { &k8, &k128 })
    {
        const uint32_t past = kind->size + 0x10;   // (8 KB: 2 address bytes, 0x2010; 128 KB: 3, 0x20010)
        const Bytes data{ 9, 8, 7, 6 };
        for (const size_t chosen : { (size_t)0, (size_t)kind->size })
        {
            const Bytes old = Noise(r, kind->size);
            Host h(old, chosen);
            Game g{ *kind, h.chip, old };
            g.One(6), g.Send(2, past, data, nullptr);
            h.Write();
            const std::string what = std::string(kind->name) + ", written behind the end" + (chosen ? " (chosen)" : "");
            Bytes want = old;
            if (chosen) std::copy(data.begin(), data.end(), want.begin() + 0x10);
            else want.resize(std::max<size_t>(h.disk.size(), past + 4), 0xFF), std::copy(data.begin(), data.end(), want.begin() + past);
            Check(h.disk == want, what + (chosen ? ": not wrapped to 0x10" : ": the save isn't kept with the write behind it"));
            Bytes got;
            g.Send(3, chosen ? 0x10 : past, Bytes(4), &got);
            Check(got == data, what + ": read back wrongly");
        }
    }
    {   // a new game's 8 KB file, made by RecompArch: a later write at 0x3000 is a larger chip's, nothing wraps over the save
        Host h{ Bytes() };
        Records g{ kKinds[3], 16, 8, 32, 0, 0, {} };
        Bytes real(kKinds[3].size, 0xFF);
        for (int i = 0; i < 3; i++) g.Save(h.chip, real, i), h.Write();
        h.Again();
        Game more{ kKinds[3], h.chip, real };
        more.Write(0x3000, Bytes(16, 0x42));
        h.Write();
        Check(Same(NdsSaveChip(h.disk, h.notes, kKinds[3].size).File(), more.real), "a new game's own file wrapped at its size");
    }
    const Kind &fram = kKinds[2], &k64 = kKinds[3];
    {   // a 64 KB save, the player chooses 8 KB: a write at 0x2010 is behind the choice, it mustn't wrap over 0x10
        const Bytes old = Noise(r, k64.size);
        Host h(old, k8.size);
        Game g{ k64, h.chip, old };
        g.Write(0x2010, Bytes(16, 0x42));
        h.Write();
        Check(h.disk == g.real, "64 KB save, 8 KB chosen: a write at 0x2010 wrapped over saved bytes");
    }
    {   // a new 64 KB game still only in the notes, the next start has 8 KB chosen: its first record stays
        Host h{ Bytes() };
        Bytes real(k64.size, 0xFF);
        Game g{ k64, h.chip, real };
        g.Write(0x0, Bytes(16, 0x11));
        g.Write(0x2000, Bytes(16, 0x22));
        h.Write();
        Check(h.disk.empty() && !h.notes.empty(), "new 64 KB game: (for the next check) its records should still be only in the notes");
        h.chosen = k8.size;
        h.Again();
        Game g2{ k64, h.chip, g.real };
        g2.Write(0x40, Bytes(4, 0x33));
        g2.Write(0x2040, Bytes(4, 0x44));   // (behind the choice: mustn't land on 0x40)
        h.Write();
        Check(Same(h.disk, g2.real), "new 64 KB game in the notes, 8 KB chosen next start: records lost");
    }
    {   // a write across the end of a chosen chip wraps to 0, and the file stays the chip's size (FRAM: no pages to wrap in)
        const Bytes old = Noise(r, fram.size);
        Host h(old, fram.size);
        Game g{ fram, h.chip, old };
        Bytes data(16);
        for (int i = 0; i < 16; i++) data[i] = (uint8_t)(0xA0 + i);
        g.One(6), g.Send(2, fram.size - 8, data, nullptr);
        h.Write();
        Bytes want = old;
        std::copy(data.begin(), data.begin() + 8, want.end() - 8);
        std::copy(data.begin() + 8, data.end(), want.begin());
        Check(h.disk == want, "32 KB FRAM chosen: a write across the end isn't wrapped, or the file grew");
    }
}

// Commands that contradict the save, one by one
static void Contradictions(std::mt19937& r)
{
    const Kind &k8 = kKinds[1], &k64 = kKinds[3], &flash = kKinds[5];
    {   // without "write on" first, a write does nothing
        const Bytes old = Noise(r, k8.size);
        NdsSaveChip chip(old);
        Game g{ k8, chip, old };
        g.Send(2, 0x20, { 1, 2, 3, 4 }, nullptr);
        Check(!chip.Written() && chip.File() == old, "written without write-enable");
        g.One(6), g.One(4), g.Send(2, 0x20, { 1, 2, 3, 4 }, nullptr);
        Check(!chip.Written() && chip.File() == old, "written after write-disable");
    }
    {   // a kind the player has chosen: a command it doesn't have does nothing
        const Bytes old = Noise(r, k8.size);
        NdsSaveChip chip(old, {}, k8.size);
        Game g{ k8, chip, old };
        g.One(6), g.Send(0x0A, 0x20, { 1, 2, 3, 4 }, nullptr);
        g.One(6), g.Send(0xDB, 0x20, { 1 }, nullptr);
        Check(chip.Sure() && chip.File() == old, "an EEPROM took a flash command");
    }
    {   // a new game's kind that a command contradicts isn't sure any more, whatever the points say
        NdsSaveChip chip({});
        Game g{ k64, chip, Bytes(k64.size, 0xFF) };
        for (int i = 0; i < 40 && !chip.Sure(); i++) g.Write((i * 37 % 100) * 48, Bytes(16, 1));
        Check(chip.Sure() && chip.New(), "records of 16 bytes: not sure, or beyond doubt");
        chip.Select(), chip.Transfer(3), chip.Transfer(0), chip.Release();   // (a read with half an address)
        Check(!chip.Sure(), "sure of a kind that the game contradicts");
    }
    {   // a short write over the beginning of a longer one: both count, also from the notes
        Host h{ Bytes() };
        Game g{ k64, h.chip, Bytes(k64.size, 0xFF) };
        g.Write(0x100, Bytes(40, 7));
        g.Write(0x100, { 7, 1, 2, 3 });       // (the same first byte: the same command under every reading but for its length)
        h.Write();
        Check(Same(NdsSaveChip(h.disk, h.notes, k64.size).File(), g.real), "a short write swallowed a longer one");
    }
    for (const uint32_t size : { 256u << 10, 1u << 20 })
    {   // flash's plain write only clears bits, also before the game has erased anything: FF leaves a byte alone
        const Bytes old = Noise(r, size);
        NdsSaveChip chip(old);
        Game g{ flash, chip, old };
        Bytes mark(16, 0xFF), after = old;
        mark[0] = 0, after[0x2000] = 0;
        g.One(6), g.Send(2, 0x2000, mark, nullptr);
        Check(chip.File() == after && chip.Sure(), "a flag cleared on flash took its neighbours with it");
    }
    {   // and a save of 128 KB that somebody filled up isn't flash: there the same command writes what it says, over several starts
        const Kind& k128 = kKinds[4];
        Bytes old = Noise(r, k128.size);
        old.resize(512 << 10, 0xFF);
        Host h(old);
        Game g{ k128, h.chip, old };
        for (int i = 0; i < 60; i++)
        {
            const uint32_t at = r() % 100 * 200;
            g.Write(at, Noise(r, 1 + r() % 200));
            if (i % 9 == 8) h.Write(), h.Again();
        }
        Check(h.chip.File() == g.real, "a filled-up save of 128 KB taken for flash");
    }
    {   // A game that was misread at an earlier start and has begun a new save since: when that comes out, the old one is
        // back, what was written upon the misreading is put aside, and the game starts over
        const Kind& k128 = kKinds[4];
        Host h{ Bytes() };
        Records records{ k128, 15, 2, 64, 0, 0, {} };
        Bytes real(k128.size, 0xFF);
        for (int i = 0; i < 4; i++) records.Save(h.chip, real, i), h.Write();   // (it never looks first: nothing tells it from 16 bytes on 8 KB)
        Check(h.chip.Sure() && !h.chip.Certain(), "four times two records of 15 bytes: not a guess");
        h.Again();
        Check(!h.chip.Doubtful(), "in doubt before the game has done anything");
        records.Read(h.chip, 0, 40);                                            // (more than a record: here the kinds differ)
        Bytes other = real;
        const std::vector<int> saved = records.progress;
        records.Save(h.chip, other, 0);
        Check(h.chip.Doubtful(), "saved over what it may have misread, and no doubt");
        const Bytes alone = NdsSaveChip::Alone(h.notes);
        Check(NdsSaveChip({}, alone).NotesUsed() && Same(NdsSaveChip({}, alone, k128.size).File(), real), "the notes don't stand alone");
        records.Read(h.chip, 64, 15);                                           // (an address that ends in 40: three bytes)
        Check(h.chip.WantsRestart() && Same(h.chip.File(), real), "the earlier save isn't back");
        const Bytes dropped = h.chip.TakeDropped();
        Check(!dropped.empty() && Same(NdsSaveChip({}, dropped, k128.size).File(), other), "what was put aside is lost");
        h.chip.Restarted();
        records.progress = saved;
        Check(records.Load(h.chip) && h.chip.Certain(), "and not read after starting over");
    }
    {   // another game's save: a flash game, and a file that no flash chip can have left
        const Bytes old = Noise(r, k64.size);
        Host h(old);
        Game g{ flash, h.chip, Bytes(flash.size, 0xFF) };
        for (int i = 0; i < 20; i++) g.Write(0x1000 + i * 256, Noise(r, 256), i & 1), h.Write();
        Check(h.disk == old && !h.chip.Sure() && !h.chip.WantsRestart(), "a flash game spoils a 64 KB save");
        Check(Same(NdsSaveChip(old, h.notes, 0).File(), old), "and after the next start");
    }
    {   // one sort of command isn't enough to change the kind of a save that is there, two are
        Bytes old = Noise(r, k8.size);
        old.resize(512 << 10, 0xFF);
        NdsSaveChip chip(old);
        Game g{ k8, chip, Bytes(old.begin(), old.begin() + k8.size) };
        for (int i = 0; i < 30; i++) g.Read(0x1000 + i * 32, 32);
        Check(!chip.WantsRestart() && !chip.Changes() && !chip.Sure(), "reads alone changed the kind");
        g.wrongRead = false;
        g.Write(0x1800, Noise(r, 32));
        Check(chip.WantsRestart() && chip.File() == old, "reads and a write, and still the wrong kind");
        chip.Restarted();
        std::copy_n(old.begin(), k8.size, g.real.begin());
        g.Read(0, k8.size);
        Check(!g.wrongRead && chip.Sure(), "read wrongly after the restart");
    }
    // notes that are damaged, cut short, or belong to another save count as none
    Host h{ Bytes() };
    Game g{ k64, h.chip, Bytes(k64.size, 0xFF) };
    g.Write(0x100, Noise(r, 7));
    h.Write();
    Check(h.disk.empty() && !h.notes.empty() && NdsSaveChip({}, h.notes).Written(), "no notes of a save that isn't clear");
    for (size_t i = 0; i < h.notes.size(); i++)
    {
        Bytes bad = h.notes;
        bad[i] ^= 1 << r() % 8;
        Check(!NdsSaveChip({}, bad).NotesUsed(), "damaged notes, byte " + std::to_string(i));
        Check(!NdsSaveChip({}, Bytes(h.notes.begin(), h.notes.begin() + i)).NotesUsed(), "short notes, " + std::to_string(i));
    }
    Check(!NdsSaveChip(Noise(r, 8192), h.notes).NotesUsed(), "notes of another save");
}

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
                Host h(file);
                NdsSaveChip& chip = h.chip;
                Check(chip.File() == file && !chip.Written(), "a fresh chip hands back what it was given");
                const uint32_t block = std::min<uint32_t>(kind.size / 4, 1024);
                Bytes begin = file;
                begin.resize(kind.size, 0xFF);
                Game g{ kind, chip, begin };
                const std::string what = std::string(kind.name) + ", start " + std::to_string(start) + ", style " + std::to_string(style);
                for (int go = 0; go < 2; go++)
                {
                    if (style == 0) g.Read(0, kind.size);                                            // all of it at once
                    if (style == 1) for (uint32_t a = 0; a < 8 * block && a < kind.size; a += block) g.Read(a, block);
                    if (style == 2) g.Read(0, 4), g.Read(kind.size / 2, 4);                          // two marks
                    if (style == 3) g.Read(0x10, 16);
                    if (style == 5) g.Read(kind.size - block, block);                                // (4: writes at once)
                    g.Write(0, Noise(r, block), style & 1);
                    g.Read(0, block);
                    g.Write(kind.size / 2, Noise(r, block), style & 1);
                    g.Write(kind.size - 64, Noise(r, 64), style & 1);
                    g.Read(kind.size / 2, block);
                    for (int i = 0; i < 6; i++)
                    {
                        const uint32_t at = r() % (kind.size / 4 - 16) * 4;
                        g.Write(at, Noise(r, 4 + r() % 12 * 4), true);
                    }
                    if (!chip.WantsRestart()) break;
                    Check(!go && start == 2 && chip.File() == file, what + ": a restart that isn't due, or that touched the save");
                    chip.Restarted();
                    g.real = begin, g.wrongRead = false;
                }
                h.Write();
                const Bytes now = chip.File();
                // (a small save that was filled up, and no command that rules out the large kind: left as it is)
                if (start == 2 && !chip.Sure())
                {
                    Check(kind.width == 1 && now == file && h.disk == file, what + ": not sure, and the save isn't as it was");
                    continue;
                }
                Check(chip.Sure() || !start || start == 3, what + ": not sure");
                Check(Same(now, g.real) && (h.disk == now || !chip.Sure()), what + ": holds something else");
                Check(now.size() >= file.size() && NdsSaveChip::KnownSize(now.size()), what + ": " + std::to_string(now.size()) + " bytes");
                if (start == 1) Check(!g.wrongRead && now.size() == kind.size, what + ": its own save read wrongly");
                if (start == 2) Check(std::all_of(now.begin() + kind.size, now.end(), [](uint8_t b) { return b == 0xFF; }), what + ": wrote behind the small save");
                // the next start: the file it left is read right, with the notes and, for a save of its own size, without
                h.Again();
                g.wrongRead = false;
                g.Read(0, block), g.Read(kind.size / 2, block);
                Check(!g.wrongRead && !chip.WantsRestart(), what + ": the next start reads something wrong");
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
    OwnSaves(r);
    FilledUp(r);
    NewGames(r);
    NextStarts();
    TornRecords();
    Contradictions(r);
    Wrapping(r);

    for (const size_t s : { 1, 511, 513, 8191, 8193, 8192 + 122, 16 << 10, 70000, 2 << 20, 4 << 20 }) Check(!NdsSaveChip::KnownSize(s), "no such chip: " + std::to_string(s));
    checks += s_checks;
    return s_failures;
}
