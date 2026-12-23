// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// nds_save.h: the save memory of a Nintendo DS cartridge, whichever kind it is.
//
// Cartridges have very different chips for their saves: 512 bytes to 8 MB, EEPROM, FRAM or flash. The
// game knows which one it has, its file doesn't say. (melonDS keeps a table of games for that; where
// its entries come from isn't recorded, so RecompArch doesn't use it.) What matters is how many bytes
// of address a command carries:
//
//   512 bytes EEPROM           1    and two commands of its own for the upper half
//   8 to 64 KB EEPROM, FRAM    2
//   128 KB EEPROM, all flash   3    flash also has commands to erase
//
// A SAVE THAT IS THERE is believed: its size says the kind. Nothing but commands that make no sense for
// that kind (Impossible() in nds_save.cpp) speaks against it, and a chip of the right kind never gets
// one of those, so a right save can't be talked out of its kind, however odd the game's records are.
//   - One such command: the file isn't written any more.
//   - Two of different sorts, when the save could belong to another kind (below): the kind changes, and
//     the game, which has read nonsense until then, has to start over (WantsRestart()).
//   - Some tools fill a small save up to a large one. If a save looks like that, one command that makes
//     no sense for the smaller kind has to come first; until then the file isn't written.
//
// A NEW GAME has nothing to believe. Until its kind is beyond doubt there are three memories, one for each
// number of address bytes, and every write goes into all of them the way that kind would take it. So
// nothing has to be right at once, and a wrong reading costs nothing. What tells the kinds apart, the
// strongest first (Out() and Weigh()):
//   - Behind the address of a READ a game sends zeros, as only the answer counts. A byte there that isn't
//     zero belongs to the address. It comes before the first byte of the answer that hangs on it, so the
//     game never gets a wrong one.
//   - Blocks that would destroy each other, one byte apart, because the last byte of the address was
//     taken for the first one of the data.
//   - What a game reads is what it wrote: a kind under which a read finds only written bytes, against one
//     under which it finds gaps or nothing.
//   - Points for sizes that are round and blocks that follow each other. Records of 15 bytes on 128 KB are,
//     byte for byte, records of 16 bytes on 8 KB: this alone can be wrong.
//
// EVERY WRITE IS KEPT as the game sent it, in Notes(), a file beside the save, also when the save file is
// written. The next start makes all three memories again from them. If a later start shows that the
// kind was wrong and the game has already been given something else than it saved, what it wrote upon that
// is put aside (Dropped()), the contents go back to how that start found them, and the game starts over.
// The player can also choose the kind himself; that ends all of this.
//
// Facts about the chips: GBATEK, "DS Cartridge Backup". No code from elsewhere.
#include <cstddef>
#include <cstdint>
#include <map>
#include <unordered_set>
#include <vector>

class NdsSaveChip
{
public:
    // file: the save, empty for a new cartridge; notes: what Notes() gave with it, or nothing;
    // chosen: the size of the chip the player says it is (KnownSize), or 0
    explicit NdsSaveChip(std::vector<uint8_t> file, const std::vector<uint8_t>& notes = {}, size_t chosen = 0);
    static bool KnownSize(size_t bytes);               // is there a chip of this size?

    // The cartridge's serial bus
    void Select();
    uint8_t Transfer(uint8_t value);
    bool Release();                    // true: the contents may have changed

    bool Sure() const { return m_chosen || (m_new ? m_sure : m_settled); }   // File() may be written over the save
    bool New() const { return m_new; }           // no save was there (or an empty one), and the kind isn't beyond doubt
    bool Written() const { return m_written; }   // the game has changed something
    // The save. Never smaller than what was given to the constructor. For a save that is there and not
    // Sure(): that save as it was; for a new one: the best guess
    std::vector<uint8_t> File() const;
    // Everything the next start needs besides the save file, which then holds `disk`. Empty: too much to keep
    // own: it was RecompArch that wrote `disk`, not somebody else
    std::vector<uint8_t> Notes(const std::vector<uint8_t>& disk, bool own = false) const;
    // The same notes, for a start without a save file: somebody who removes the save and gives these their usual
    // name goes on from there. (Those of a save that was there first need that save, and stay as they are)
    static std::vector<uint8_t> Alone(std::vector<uint8_t> notes);
    bool NotesUsed() const { return m_notesUsed; }
    bool NotesOwn() const { return m_notesOwn; }     // that `own`, from the notes taken over
    bool Certain() const;              // Sure(), and no other kind is possible any more
    // The game has been given contents that hang on the kind, which isn't certain, and has written since: what
    // it finds at the next start may be a new save on top of the old one, so the notes of before should be kept
    bool Doubtful() const;
    std::vector<uint8_t> TakeDropped() { return std::move(m_dropped); }   // notes with what was put aside, or nothing
    int Changes() const { return m_changes; }    // how often the kind has changed
    bool WantsRestart() const { return m_restart; }
    void Restarted();

private:
    enum Kind { kTiny, kSmall, kWide, kKinds };   // 1, 2 and 3 bytes of address
    struct Write { uint8_t command; std::vector<uint8_t> sent; };

    static Kind KindOf(size_t size);
    static uint32_t AddressBytes(Kind kind, uint8_t command);
    static uint32_t Address(Kind kind, uint8_t command, const std::vector<uint8_t>& sent);
    uint8_t& At(Kind kind, uint32_t address);
    bool Open() const { return m_new && !m_chosen && !m_full && !m_restart; }   // the kind is still looked for
    bool Lives(int kind) const { return kind == m_kind || (m_new && !m_chosen); }   // has a memory
    bool Covered(Kind kind, uint32_t address) const;
    void Cover(Kind kind, uint32_t address, uint32_t end);
    void Out(bool (&out)[3]) const;    // the kinds that are ruled out
    uint8_t Answer(uint32_t n);        // to byte n behind the command, while the kind is looked for
    void Apply(const Write& w);
    void ApplyTo(Kind kind, const Write& w);
    void Remember(Write w);
    void Rebuild();
    void Settle();
    void LookAtFile();
    bool ReadNotes(const std::vector<uint8_t>& notes);
    bool Impossible(Kind kind, uint8_t command, uint32_t n) const;
    void Judge(uint32_t n);            // what the transfer that has just ended, n bytes behind the command, says about each kind
    void Weigh(uint32_t n);            // the points, for a new game
    void Decide();

    std::vector<uint8_t> m_file;       // what m_writes come on top of
    std::vector<uint8_t> m_memory[kKinds];   // what the game sees, in the size of the kind's largest chip; only of those that Lives()
    std::vector<bool> m_covered[kKinds];     // which bytes a game has written, for a new one
    std::map<uint32_t, uint32_t> m_blocks[kKinds];   // and its blocks: first address -> one behind the last
    int m_torn[kKinds] = {};           // blocks that destroy a part of another one
    bool m_third[kKinds] = {};         // the first byte of data was something else than 0 at least once
    bool m_behind[kKinds] = {};        // so was a byte that a read sent behind the address
    bool m_differed[kKinds] = {};      // the game was given something else than this kind would have, in this start
    bool m_hidden[kKinds] = {};        // and that was something the game had written
    std::map<uint64_t, Write> m_begun; // m_writes as this start found them
    std::vector<uint8_t> m_dropped;
    std::map<uint64_t, Write> m_writes;      // since then, in their order, until the kind is beyond doubt
    std::map<uint64_t, uint64_t> m_places;   // command, first bytes and length -> its place in m_writes
    uint64_t m_next = 0;
    size_t m_writeBytes = 0;
    Kind m_kind = kSmall;
    size_t m_chosen = 0;
    // The chip's size where it is known for sure (the player's choice): addresses behind it wrap to 0, as on the chip.
    // 0: not known, the memory grows as it is used
    uint32_t m_wrap = 0;
    uint8_t m_against[kKinds] = {};    // the sorts of commands seen that make no sense for the kind (Sort)
    bool m_couldBe[kKinds] = {};       // for a save that is there: smaller kinds it could have been filled up from
    int m_points[kKinds] = {}, m_judged = 0, m_changes = 0;
    std::unordered_set<uint64_t> m_seen;     // (the same transfer again proves nothing new)
    uint8_t m_lastCommand[kKinds] = {};
    uint32_t m_lastEnd[kKinds] = {};
    bool m_new = false, m_flash = false, m_sure = false, m_settled = false, m_restart = false, m_written = false, m_full = false;
    bool m_notesUsed = false, m_notesOwn = false, m_continued = false, m_wroteNow = false;
    int m_rollbacks = 0;
    Kind m_pick = kSmall;              // which kind answers the read that is going on
    uint32_t m_used[kKinds] = {};      // one behind the highest address used

    uint8_t m_command = 0, m_protect = 0;
    bool m_writeEnabled = false;
    uint32_t m_count = 0;              // bytes since the chip was selected, the command included
    std::vector<uint8_t> m_sent;       // without the command
};
