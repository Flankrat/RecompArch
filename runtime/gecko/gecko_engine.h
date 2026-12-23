// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Gecko code engine: reads Gecko code files and runs the codes once per frame, the way the
// Gecko code handler on a real console does (it runs every enabled code again on every
// frame). Independent of the rest of the runtime: memory goes through GeckoMemory, so
// tools/gecko_test can run it on a made-up memory.
//
// The enabled codes run as one list, like the real handler's: ifs, goto/gosub and repeats
// may cross from one named code into another. State the real handler keeps between frames
// is kept too: the 16 Gecko registers (grN), the 16 branch registers (bP: a line and a
// repeat count), and what some codes store in their own lines (counters, the on/off
// switch, F6 search results). The base address (ba) and pointer (po) start every frame at
// 80000000. "po" variants of a code type are 0x10 higher and use po instead of ba; the low
// bit of the first byte is address bit 24.
//
// Code types (spec: the Gecko codetype documentation, e.g. wiigeckocodes.github.io):
//   00/02/04  8/16/32-bit write (00 and 02 with a repeat count)        10/12/14 po
//   06        string write                                              16 po
//   08        serial write (count, address and value steps)             18 po
//   20-26     if 32-bit ==, !=, >, < (unsigned)                          30-36 po
//   28-2E     if 16-bit masked ==, !=, >, <                              38-3E po
//   40TYZ00N  ba (T=1: +=) [X (+ba, Y=1) (+grN, Z=1)]                    50: +po for Y=1
//   42TYZ00N  ba (T=1: +=) X (+ba) (+grN)                                52: +po
//   440YZ00N  [X (+ba) (+grN)] = ba                                      54: +po
//   4600XXXX  ba = address of the next code line + XXXX (signed)
//   48/4A/4C/4E, 58/5A/5C: the same with po as the destination
//   6000NNNN 0000000P  bP = (next line, NNNN)      62000000 P: repeat while bP's count > 0
//   64Y00000 P / 66Y0XXXX / 68Y0XXXX P: return to bP / goto / gosub (bP = next line) by
//             XXXX lines; Y = 0 when execution is on, 1 when off, 2 always
//   80SY000N  grN (S=1: +=) X (+ba/po, Y=1)        82UY000N  grN = [X (+ba/po)], size U 0/1/2
//   84TBYYYN  [X (+ba/po when B=1)] = grN, size T 0/1/2, at YYY+1 consecutive addresses
//   86TY000N X / 88TY000N K: grN op= X / grK (Y: 0 reg, 1 [grN], 2 operand from memory,
//             3 both); ops add mul or and xor slw srw rol sraw fadds fmuls
//   8AYYYYNK  copy YYYY bytes [grN] -> [grK + X] (K = F: ba/po + X)
//   8CYYYYNK  copy YYYY bytes [grN + X] -> [grK] (N = F: ba/po + X)
//   A0-A6 ______ KN00MMMM  if 16-bit [grN] (and not M) ==, !=, >, < [grK] (F: ba/po + ______)
//   A8-AE 0ZZZZT MMMMXXXX  counter ifs: count frames the block is on, compare with X
//   CC        on/off switch (toggles each time the execution goes off and on again)
//   CE00000T XXXXYYYY  if XXXX0000 <= ba < YYYY0000            DE: po
//   E0000000 XXXXYYYY  full terminator: ends every if; ba = XXXX0000, po = YYYY0000 when not 0
//   E2T000VV XXXXYYYY  ends VV ifs (1 when 0); T=1: else (ends VV, then turns the last over)
//   F0        end of the code list
//   F60000NN XXXXYYYY  if: search memory once for the next NN lines, po = where found
// Ifs with address bit 0 set (A0-A6: the address, CE/DE, A8-AE: T) end the previous if first.
// Insert assembly at a static address (C2, F2 with a checksum) can't be done here: the
// recompiled code doesn't run instructions from memory. tools/gecko.py compiles C2/F2 codes
// into the game at build time; at the pointer (D2, F4), an address only known while playing,
// it is done in memory and the recompiled code there told (GeckoMemory::codeWritten); one inside an if-block is compiled with a switch, which this engine turns
// on (GeckoMemory::hookOn) the first time the code is reached with the execution on, like
// the real handler installing the branch then. Execute assembly (C0) runs its PowerPC from
// the list in guest memory (copied there when needed) in the interpreter (GeckoMemory::execute).
// Writes into the game's own code (.text) are skipped and reported for the same reason
// (bake them in at build time); writes outside MEM1/MEM2 are skipped.
// Codes that use 46/4E (the address of their own lines) get the code list copied into
// guest memory at kGeckoListBase (80002000-80003000, the code handler's area, like on a
// console); the engine then reads the lines from there, so codes can keep data in them.
#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

struct GeckoCode
{
    std::string name;
    std::vector<uint64_t> lines;   // hi << 32 | lo
    bool enabled = true;           // false once found unsupported
    std::string problem;           // why it was turned off / what was skipped (reported once)
    bool reported = false;         // a problem found while parsing has been reported
    std::vector<std::string> seen; // problems reported while running (each once)
};

// Parses Dolphin game INI files ([Gecko]; only the codes in [Gecko_Enabled] count), plain
// "$Name" + "XXXXXXXX YYYYYYYY" lists (every code counts) and binary .gct files.
std::vector<GeckoCode> Gecko_ParseText(const std::string& text);
std::vector<GeckoCode> Gecko_ParseGct(const std::vector<uint8_t>& data, const std::string& name);
// Where a code list built into a main.dol is loaded: the address of its first line, in the data
// section that starts with a .gct's header (00D0C0DE 00D0C0DE), or 0 when there is none
uint32_t Gecko_ListInDol(const std::vector<uint8_t>& dol);

constexpr uint32_t kGeckoListBase = 0x80002000;   // where the code list is copied for 46/4E and C0
constexpr uint32_t kGeckoListEnd = 0x80003000;

struct GeckoMemory
{
    std::function<uint8_t(uint32_t)> read8;
    std::function<uint16_t(uint32_t)> read16;
    std::function<uint32_t(uint32_t)> read32;
    std::function<void(uint32_t, uint8_t)> write8;
    std::function<void(uint32_t, uint16_t)> write16;
    std::function<void(uint32_t, uint32_t)> write32;
    std::function<bool(uint32_t)> isCode;     // address inside the game's recompiled code (.text)
    std::function<void(uint32_t)> hookOn;     // an insert-assembly code was reached (Gecko_HookKey)
    // writes into the code are compiled in already (game options): skip them without a report
    bool codeCompiledIn = false;
    // the list is in guest memory already, its first line at this address (a code list built
    // into a modded disc's main.dol, loaded with it): 46/4E codes use it there when the
    // engine's list is exactly that list (listLines lines); 0 = copy it (kGeckoListBase)
    uint32_t listInGuest = 0;
    size_t listLines = 0;
    // runs guest code at an address as a call (execute assembly, C0); empty = not supported
    std::function<void(uint32_t)> execute;
    // code of the game's (recompiled) changed at an address: the code handler's icbi after
    // inserting assembly in memory (gecko.cpp: cpu.cpp ppc_icbi). Empty: nothing to tell.
    std::function<void(uint32_t)> codeWritten;
    // where the code handler's area (kGeckoListBase..kGeckoListEnd) is free from: after the
    // inserted codes' words the program puts there (gecko.cpp; PPCRegionCode::caveWords)
    uint32_t freeFrom = kGeckoListBase;
};

// True for addresses the engine may touch: MEM1 and MEM2, cached or uncached.
bool Gecko_ValidAddress(uint32_t a, uint32_t size);

// The key of an insert-assembly code: FNV-1a over its address and its words, big-endian
// (tools/gecko.py hook_key computes the same; the generated code asks Gecko_HookOn(key)).
uint32_t Gecko_HookKey(uint32_t addr, const uint32_t* words, size_t count);


class GeckoEngine
{
public:
    explicit GeckoEngine(GeckoMemory mem) : m_mem(std::move(mem)) {}
    void SetCodes(std::vector<GeckoCode> codes);
    const std::vector<GeckoCode>& Codes() const { return m_codes; }
    uint32_t Register(int n) const { return m_gr[n & 15]; }

    // Runs every enabled code once (call at the start of each frame). Returns the problems
    // found for the first time in this run ("code name: what"), for the log.
    std::vector<std::string> RunFrame();

private:
    struct Branch { size_t line = 0; uint32_t count = 0; };

    void Flatten();
    uint64_t Line(size_t i);
    void SetLine(size_t i, uint64_t v);
    bool Active() const;
    void PushIf(bool cond);
    void PopIfs(int n);
    bool Read(GeckoCode& c, uint32_t addr, uint32_t size, uint32_t& v, std::vector<std::string>& out);
    void WriteValue(GeckoCode& c, uint32_t addr, uint32_t size, uint32_t v, std::vector<std::string>& out);
    void Write(GeckoCode& c, uint32_t addr, const uint8_t* data, uint32_t size, std::vector<std::string>& out);
    void Report(GeckoCode& c, const std::string& what, std::vector<std::string>& out);
    void InsertInMemory(uint32_t addr, size_t i, size_t n, GeckoCode& c, std::vector<std::string>& out);

    GeckoMemory m_mem;
    std::vector<GeckoCode> m_codes;
    // the enabled codes as one list: their lines, and which code each line belongs to
    std::vector<uint64_t> m_lines;
    std::vector<size_t> m_owner;
    size_t m_work = 0;        // what this frame's lines did so far (RunFrame's limit)
    bool m_flat = false;      // m_lines is up to date with which codes are enabled
    bool m_inGuest = false;   // the list is in guest memory (46/4E used): lines are read there
    uint32_t m_listBase = kGeckoListBase;   // where its first line is then
    uint32_t m_ba = 0x80000000, m_po = 0x80000000;
    uint32_t m_gr[16] = {};
    Branch m_b[16];
    std::vector<bool> m_ifs;  // one entry per open if: false = this block's codes are skipped
};
