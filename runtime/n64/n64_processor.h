// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// RecompArch's VR4300 (vr4300_run.h: the game's compiled code, and the interpreter for the rest) in the place of ares's
// processor. ares's hardware stays as it is: its own processor object keeps the console's clock, the timer and the lines that
// ask for interrupts, and no longer runs instructions.
//
// The start of homebrew made with libdragon is still run by ares's processor: its loader works before the memory chips are set up,
// with the processor's caches as its only memory, and those exist only there.
#include <cstdint>
#include <vector>

struct N64Game;
struct N64Cpu;

namespace n64core
{
// Which part of the cartridge was copied to which place in memory; the next build starts looking there (tools/n64/recompile.py)
struct Load { uint32_t file, address, size; };

class Processor
{
public:
    explicit Processor(const N64Game* game) : m_game(game) {}
    ~Processor();
    void RunFrame();                    // until the next picture
    const N64Cpu* Cpu() const { return m_cpu; }   // nullptr: ares's processor still runs
    uint64_t Instructions() const;
    uint64_t Interpreted() const;
    // the program uses 64-bit addresses, which RecompArch's processor doesn't have yet: nothing runs any more
    bool TooWide() const { return m_tooWide; }
    std::vector<Load> Missed() const { return m_missed; }

private:
    void TakeOver();
    static bool Ready();
    void Catch_up(bool devices);        // the console's clock follows the processor
    void Lines();
    void Note();

    static int Read(uint32_t address, int size, uint64_t* value);
    static int Write(uint32_t address, int size, uint64_t value);
    static uint64_t TimerRead(unsigned cop0);
    static void Cop0Written(unsigned cop0, uint64_t value);

    const N64Game* m_game;
    N64Cpu* m_cpu = nullptr;
    bool m_tooWide = false;
    int64_t m_counted = 0;              // instructions the console's clock knows of
    uint32_t m_lines = 0;
    uint32_t m_loadFrom = 0, m_loadTo = 0;   // memory a transfer from the cartridge is filling
    std::vector<Load> m_loads, m_missed;
};
}
