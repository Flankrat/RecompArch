// SPDX-License-Identifier: GPL-3.0-or-later
// The replacement for the console's BIOS (bios.cpp). This interface is RecompArch's own.
#pragma once
#include <cstddef>
#include <cstdint>

namespace saturn {

struct Config;
struct Program;

constexpr uint32_t kInternalBlock = 64, kCartridgeBlock = 512; // bytes per block of the two backup memories

// One backup memory as the BIOS sees it: plain bytes.
struct BackupDevice
{
    uint8_t* bytes = nullptr;
    size_t size = 0;
    uint32_t block = 0;    // bytes per block
    unsigned swap = 0;     // 1: the bytes are kept in swapped pairs
    void (*changed)() = nullptr;
};

struct BiosHost
{
    uint8_t (*read)(uint32_t address);               // work RAM, by console address
    void (*write)(uint32_t address, uint8_t value);
    BackupDevice device[3];                          // internal memory, cartridge, (floppy drive: never there)
    void (*log)(bool warning, const char* text);
    void (*disc_ready)();                            // the drive knows its disc; the program starts next
};

enum class SaveKind;
bool HasFormat(SaveKind kind, const void* data, size_t size); // is this a backup memory the BIOS knows?
// Writes the replacement into `rom` (256 K halfwords, host byte order) and what programs expect in low work RAM.
void BiosInstall(uint16_t* rom, const BiosHost& host, const Config& config, const Program& program);
// A service's stub asked for the host: `frame` is where it put the registers.
void BiosCall(uint32_t frame);

} // namespace saturn
