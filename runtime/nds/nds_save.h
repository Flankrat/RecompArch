// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// nds_save.h: the save memory of a Nintendo DS cartridge, whichever kind it is.
//
// Cartridges have very different chips for their saves: 512 bytes to 8 MB, EEPROM, FRAM or flash. The
// game knows which one it has, its file doesn't say. (melonDS keeps a table of games for that; where
// its entries come from isn't recorded, so RecompArch doesn't use it.) So this chip watches how the
// game talks to it. What matters is how many bytes of address a command carries:
//
//   512 bytes EEPROM           1    and two commands of its own for the upper half
//   8 to 64 KB EEPROM, FRAM    2
//   128 KB EEPROM, all flash   3    flash also has commands to erase
//
// One transfer alone can often be read in more than one way: "02 00 40 11 22 33 44" writes 4 bytes
// with 2 bytes of address or 3 bytes with 3. Several together can't: sizes that are round, blocks that
// follow each other and pages that aren't crossed all fit one reading only. Points are counted for each,
// and until one is clearly ahead Sure() is false and nobody must write the save to a file. Every write is
// remembered until then and applied again when the reading changes, so nothing gets lost by a wrong start.
//
// A save that is already there gives a hint by its size, no more: some tools fill a small save up to a
// large one. When the game's commands say otherwise, the game has read nonsense until then, and
// WantsRestart() asks to switch the console off and on; the save itself hasn't been touched.
//
// Facts about the chips: GBATEK, "DS Cartridge Backup". No code from elsewhere.
#include <cstddef>
#include <cstdint>
#include <unordered_set>
#include <vector>

class NdsSaveChip
{
public:
    explicit NdsSaveChip(std::vector<uint8_t> file);   // empty: a new cartridge
    static bool KnownSize(size_t bytes);               // is there a chip of this size?

    // The cartridge's serial bus
    void Select();
    uint8_t Transfer(uint8_t value);
    bool Release();                    // true: the contents may have changed

    bool Sure() const { return m_sure; }
    bool Written() const { return m_written; }
    std::vector<uint8_t> File() const; // never smaller than what was given to the constructor
    bool WantsRestart() const { return m_restart; }
    void Restarted() { m_restart = false; }

private:
    enum Kind { kTiny, kSmall, kWide, kKinds };   // 1, 2 and 3 bytes of address
    struct Write { uint8_t command; std::vector<uint8_t> sent; };

    static uint32_t AddressBytes(Kind kind, uint8_t command);
    uint32_t Address(Kind kind, uint8_t command, const std::vector<uint8_t>& sent) const;
    uint8_t& At(uint32_t address);
    void Apply(const Write& w);
    void Rebuild();
    void Judge(uint32_t n);            // what the transfer that has just ended, n bytes behind the command, says about each kind
    void Decide();

    std::vector<uint8_t> m_file;       // as it was given
    std::vector<uint8_t> m_memory;     // what the game sees, in the size of the kind's largest chip
    std::vector<Write> m_writes;       // since then, until the kind is beyond doubt
    size_t m_writeBytes = 0;
    Kind m_kind = kSmall;
    int m_points[kKinds] = {}, m_judged = 0;
    std::unordered_set<uint64_t> m_seen;     // (the same transfer again proves nothing new)
    uint8_t m_lastCommand[kKinds] = {};
    uint32_t m_lastEnd[kKinds] = {};
    bool m_flash = false, m_sure = false, m_settled = false, m_restart = false, m_written = false, m_overflow = false;
    uint32_t m_used = 0;               // one behind the highest address used

    uint8_t m_command = 0, m_protect = 0;
    bool m_writeEnabled = false;
    uint32_t m_count = 0;              // bytes since the chip was selected, the command included
    std::vector<uint8_t> m_sent;       // without the command
};
