// SPDX-License-Identifier: GPL-3.0-or-later
// recomparch_gci_test: checks the .gci memory card folder (runtime/hw/gci_folder.cpp) on
// made-up saves in a temporary folder of its own: building a card from .gci files, reading
// the card back, picking the newer directory copy, writing changed saves, removing deleted
// ones, leaving other games' files alone, and Dolphin's file names.
// Usage: recomparch_gci_test   (exit code 0 when every check passes)
#include "hw/gci_folder.h"

#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

namespace fs = std::filesystem;

static int s_failed = 0, s_checks = 0;
#define CHECK(cond)                                                                   \
    do {                                                                              \
        s_checks++;                                                                   \
        if (!(cond)) { s_failed++; printf("FAILED line %d: %s\n", __LINE__, #cond); } \
    } while (0)

constexpr size_t kCard = 0x200000;   // 16 Mbit

// a save with a given game ID, file name and number of blocks, each block filled with `fill`
static gci::File MakeSave(const char* id6, const char* name, int blocks, uint8_t fill)
{
    gci::File f;
    f.entry.fill(0);
    memcpy(f.entry.data(), id6, 6);
    memcpy(f.entry.data() + 8, name, strlen(name));   // names here are under 32 characters
    f.entry[0x38] = (uint8_t)(blocks >> 8);
    f.entry[0x39] = (uint8_t)blocks;
    f.data.assign((size_t)blocks * gci::kBlockSize, fill);
    for (int i = 0; i < blocks; i++) f.data[(size_t)i * gci::kBlockSize] = (uint8_t)i;   // blocks differ
    return f;
}

// a formatted card holding these saves
static std::vector<uint8_t> Card(const std::vector<gci::File>& files)
{
    std::vector<uint8_t> card(kCard, 0xFF);
    gci::FormatTables(card.data(), kCard);
    std::vector<std::string> notes;
    gci::WriteCard(card.data(), kCard, files, notes);
    return card;
}

static void WriteFile(const fs::path& p, const std::vector<uint8_t>& b)
{
    std::ofstream f(p, std::ios::binary);
    f.write((const char*)b.data(), (std::streamsize)b.size());
}

static std::vector<uint8_t> ReadFile(const fs::path& p)
{
    std::ifstream f(p, std::ios::binary);
    return std::vector<uint8_t>((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
}

// a written .gci file holds this save (the first-block field says where it sat on our card)
static bool Holds(const std::vector<uint8_t>& file, const gci::File& save)
{
    std::vector<uint8_t> want = save.Bytes();
    if (file.size() != want.size()) return false;
    want[0x36] = file[0x36];
    want[0x37] = file[0x37];
    return file == want;
}

int main()
{
    std::vector<std::string> notes;

    // 1. card round trip: what goes on the card comes back the same
    gci::File a = MakeSave("G8ME01", "mariost_save_file", 3, 0x11);
    gci::File b = MakeSave("GALE01", "SuperSmashBros0110290334", 1, 0x22);
    std::vector<uint8_t> card = Card({a, b});
    std::vector<gci::File> back;
    CHECK(gci::ReadCard(card.data(), kCard, back, notes));
    CHECK(back.size() == 2);
    if (back.size() == 2)
    {
        CHECK(back[0].Key() == a.Key() && back[0].data == a.data);
        CHECK(back[1].Key() == b.Key() && back[1].data == b.data);
        // everything in the entry before the first-block field is the same
        CHECK(memcmp(back[0].entry.data(), a.entry.data(), 0x36) == 0);
    }

    // 2. an empty, formatted card has no saves; an unformatted one is not valid
    std::vector<uint8_t> empty = Card({});
    CHECK(gci::ReadCard(empty.data(), kCard, back, notes) && back.empty());
    std::vector<uint8_t> blank(kCard, 0xFF);
    CHECK(!gci::ReadCard(blank.data(), kCard, back, notes));

    // 3. the newer directory copy wins: delete save b in the backup copy, with a higher counter
    {
        std::vector<uint8_t> c = card;
        uint8_t* dir2 = c.data() + gci::kBlockSize * 2;
        memset(dir2 + gci::kEntrySize, 0xFF, gci::kEntrySize);
        dir2[0x1FFA] = 0; dir2[0x1FFB] = 1;
        gci::Checksum(dir2, 0x1FFC, dir2 + 0x1FFC);
        CHECK(gci::ReadCard(c.data(), kCard, back, notes) && back.size() == 1);
        // a bad checksum makes that copy invalid even with the higher counter
        dir2[0x1FFC] ^= 1;
        CHECK(gci::ReadCard(c.data(), kCard, back, notes) && back.size() == 2);
    }

    // 4. a broken block chain leaves that save out, with a note
    {
        std::vector<uint8_t> c = card;
        for (int copy = 0; copy < 2; copy++)
        {
            uint8_t* bat = c.data() + gci::kBlockSize * (3 + copy);
            bat[0x0A] = 0; bat[0x0B] = 2;   // block 5 -> block 2 (a system block)
            gci::Checksum(bat + 4, gci::kBlockSize - 4, bat);
        }
        size_t before = notes.size();
        CHECK(gci::ReadCard(c.data(), kCard, back, notes) && back.size() == 1);
        CHECK(notes.size() == before + 1);
    }

    // 5. too many blocks: the save that does not fit is left out
    {
        std::vector<uint8_t> c(kCard, 0xFF);
        gci::FormatTables(c.data(), kCard);
        size_t before = notes.size();
        gci::WriteCard(c.data(), kCard, {MakeSave("G8ME01", "big", 250, 1), MakeSave("G8ME01", "big2", 2, 2)}, notes);
        CHECK(notes.size() == before + 1);
        CHECK(gci::ReadCard(c.data(), kCard, back, notes) && back.size() == 1);
    }

    // 6. Dolphin's file names, with characters Windows does not allow escaped
    CHECK(a.DolphinName() == "01-G8ME-mariost_save_file.gci");
    CHECK(MakeSave("G8ME01", "a/b:c", 1, 0).DolphinName() == "01-G8ME-a__2f__b__3a__c.gci");

    // 7. .gci parsing: the size has to match the block count
    gci::File parsed;
    std::string why;
    CHECK(gci::ParseGci(a.Bytes(), parsed, why) && parsed.Key() == a.Key() && parsed.data == a.data);
    std::vector<uint8_t> cut = a.Bytes();
    cut.pop_back();
    CHECK(!gci::ParseGci(cut, parsed, why));

    // 8. the folder: load, write changes, add, delete; another game's file stays
    fs::path dir = fs::temp_directory_path() / "recomparch_gci_test";
    std::error_code ec;
    fs::remove_all(dir, ec);   // this test's own folder from an earlier run
    fs::create_directories(dir);
    WriteFile(dir / "my old name.gci", a.Bytes());   // this game's save, not under Dolphin's name
    WriteFile(dir / "01-GALE-melee.gci", b.Bytes()); // another game's save
    WriteFile(dir / "junk.gci", {1, 2, 3});          // not a save
    gci::Folder folder;
    folder.dir = dir;
    folder.gameCode = "G8ME";
    size_t before = notes.size();
    std::vector<gci::File> loaded = folder.Load(notes);
    CHECK(loaded.size() == 1 && loaded[0].Key() == a.Key());
    CHECK(notes.size() == before + 1);   // the junk file

    // nothing changed: nothing written
    std::vector<uint8_t> c = Card(loaded);
    auto stamp = fs::last_write_time(dir / "my old name.gci");
    before = notes.size();
    folder.Sync(c.data(), kCard, notes);
    CHECK(notes.size() == before);
    CHECK(fs::last_write_time(dir / "my old name.gci") == stamp);

    // the game changed its save and made a second one: the first goes back to its own file
    gci::File a2 = MakeSave("G8ME01", "mariost_save_file", 3, 0x33);
    gci::File n = MakeSave("G8ME01", "mariost_option", 1, 0x44);
    c = Card({a2, n});
    folder.Sync(c.data(), kCard, notes);
    CHECK(Holds(ReadFile(dir / "my old name.gci"), a2));
    CHECK(Holds(ReadFile(dir / "01-G8ME-mariost_option.gci"), n));
    CHECK(!fs::exists(dir / "01-G8ME-mariost_save_file.gci"));

    // the game deleted the first save: its file goes; the other game's files stay
    c = Card({n});
    folder.Sync(c.data(), kCard, notes);
    CHECK(!fs::exists(dir / "my old name.gci"));
    CHECK(fs::exists(dir / "01-G8ME-mariost_option.gci"));
    CHECK(ReadFile(dir / "01-GALE-melee.gci") == b.Bytes());
    CHECK(fs::exists(dir / "junk.gci"));

    // a card that is not valid at the moment (being formatted) writes and removes nothing
    folder.Sync(blank.data(), kCard, notes);
    CHECK(fs::exists(dir / "01-G8ME-mariost_option.gci"));

    // two saves that don't fit on one card together (251 blocks): the second is left out of the
    // card, and stays in the folder when the game writes to the card
    {
        fs::path full = dir / "full";
        fs::create_directories(full);
        gci::File big1 = MakeSave("G8ME01", "big one", 200, 0x31), big2 = MakeSave("G8ME01", "big two", 200, 0x32);
        WriteFile(full / "a.gci", big1.Bytes());
        WriteFile(full / "b.gci", big2.Bytes());
        gci::Folder f;
        f.dir = full;
        f.gameCode = "G8ME";
        std::vector<gci::File> both = f.Load(notes);
        CHECK(both.size() == 2);
        std::vector<uint8_t> card(kCard, 0xFF);
        gci::FormatTables(card.data(), kCard);
        gci::WriteCard(card.data(), kCard, both, notes, &f.leftOut);
        CHECK(f.leftOut.size() == 1);
        f.Sync(card.data(), kCard, notes);
        CHECK(fs::exists(full / "a.gci") && fs::exists(full / "b.gci"));

        // a save whose block chain on the card is damaged: not written out, and its file not removed
        const size_t bat = gci::kBlockSize * 3;
        card[bat + 0x0A] = 0xFF;       // the first block's successor: not a block of the card
        card[bat + 0x0B] = 0x00;
        gci::Checksum(card.data() + bat + 4, gci::kBlockSize - 4, card.data() + bat);
        memcpy(card.data() + bat + gci::kBlockSize, card.data() + bat, gci::kBlockSize);
        f.Sync(card.data(), kCard, notes);
        CHECK(ReadFile(full / "a.gci") == big1.Bytes());
        CHECK(fs::exists(full / "b.gci"));
    }

    // damaged cards: every directory entry naming the same blocks (127 saves as big as the card
    // would be 127 times its size in memory), and files no card's size
    {
        std::vector<uint8_t> card = Card({ MakeSave("G8ME01", "one", 100, 0x41) });
        uint8_t* d = card.data() + gci::kBlockSize;
        for (int i = 1; i < gci::kMaxEntries; i++)
        {
            memcpy(d + i * gci::kEntrySize, d, gci::kEntrySize);
            d[i * gci::kEntrySize + 8] = (uint8_t)i;   // (another file name)
        }
        gci::Checksum(d, 0x1FFC, d + 0x1FFC);
        memcpy(d + gci::kBlockSize, d, gci::kBlockSize);
        std::vector<gci::File> got;
        CHECK(gci::ReadCard(card.data(), card.size(), got, notes));
        CHECK(got.size() == 1);   // each block belongs to one save

        std::vector<uint8_t> huge((size_t)gci::kBlockSize * 4096, 0xFF);
        gci::FormatTables(huge.data(), huge.size());
        CHECK(!gci::ReadCard(huge.data(), huge.size(), got, notes));
        CHECK(!gci::ReadCard(card.data(), gci::kBlockSize * 4, got, notes));
    }

    // no temporary files left behind
    int tmp = 0;
    for (const auto& it : fs::directory_iterator(dir)) tmp += it.path().extension() == ".tmp";
    CHECK(tmp == 0);

    // 9. regions
    CHECK(gci::RegionFolder("G8ME01") == "USA" && gci::RegionFolder("G8MJ01") == "JAP" &&
          gci::RegionFolder("G8MP01") == "EUR");

    fs::remove_all(dir, ec);   // only the folder this test made
    printf("%d of %d checks passed\n", s_checks - s_failed, s_checks);
    return s_failed ? 1 : 0;
}
