// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Whether a save is being written at this moment, for whoever ends the program (hub_gone.h): he waits until none is, and
// from then on none begins. Only this header, no .cpp file.
//
//   { SaveWriting writing; ... }     around everything that belongs to one save. One inside another is fine
//   SaveGate_Close(gate)             true: nobody writes, and whoever wants to begin stands still until the program is gone
//
// A console's library (family/family_library.h) has a gate of its own; the program finds it as "ra_family_saves"
// (family/library_build.cpp).
#include <atomic>
#include <chrono>
#include <thread>

using SaveGate = std::atomic<int>;        // how many are writing; kSaveGateClosed: the program ends
inline constexpr int kSaveGateClosed = -1;
inline SaveGate g_saveGate{ 0 };          // this program's, or this library's

class SaveWriting
{
public:
    SaveWriting()
    {
        for (int n = g_saveGate.load();;)
            if (n == kSaveGateClosed)
            {
                std::this_thread::sleep_for(std::chrono::milliseconds(20));   // (the end comes in a moment)
                n = g_saveGate.load();
            }
            else if (g_saveGate.compare_exchange_weak(n, n + 1)) return;
    }
    ~SaveWriting() { g_saveGate--; }
    SaveWriting(const SaveWriting&) = delete;
    SaveWriting& operator=(const SaveWriting&) = delete;
};

// (in one step: a save can't begin between the look and the closing)
inline bool SaveGate_Close(SaveGate& gate)
{
    int none = 0;
    return gate.compare_exchange_strong(none, kSaveGateClosed) || none == kSaveGateClosed;
}
