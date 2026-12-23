// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// A Vita program's 4 GB: one reserved piece of the host's address space. Only what the program was given has memory behind it.
#include <cstdint>
#include <cstring>
#include <map>
#include <string>
#include <vector>

namespace vita
{
class VitaMemory
{
public:
    static constexpr uint32_t kPage = 0x1000;

    VitaMemory();
    ~VitaMemory();
    VitaMemory(const VitaMemory&) = delete;
    VitaMemory& operator=(const VitaMemory&) = delete;

    uint8_t* Base() const { return m_base; }                    // the host's address of address 0
    bool Give(uint32_t address, uint32_t size);                 // zeroed memory for these pages. False: no memory, or not the program's to have
    bool Bar(uint32_t address);                                 // this page is nobody's: not found, not given, a fault for whoever touches it
    void Take(uint32_t address, uint32_t size);                 // and away again
    // The first free place in [low, high), or 0. align: a power of two, a page at least
    uint32_t Find(uint32_t low, uint32_t high, uint32_t size, uint32_t align) const;

    // For the system's functions, which get addresses from the program: null, false or "" where it has no memory
    bool Has(uint32_t address, uint32_t size) const;
    void* At(uint32_t address, uint32_t size) const { return Has(address, size) ? m_base + address : nullptr; }
    template <class T> T Read(uint32_t address, T other = T{}) const
    {
        if (Has(address, sizeof(T))) std::memcpy(&other, m_base + address, sizeof other);
        return other;
    }
    template <class T> bool Write(uint32_t address, T value) const
    {
        if (!Has(address, sizeof(T))) return false;
        std::memcpy(m_base + address, &value, sizeof value);
        return true;
    }
    std::string Text(uint32_t address, uint32_t most = 4096) const;     // up to its zero byte

private:
    uint8_t* m_base = nullptr;
    struct Piece { uint32_t size; bool barred; };
    std::map<uint32_t, Piece> m_pieces;         // by their start, whole pages, never touching each other's bytes
};
}   // namespace vita
