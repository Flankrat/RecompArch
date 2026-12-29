// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Whether a save is being written at this moment, for whoever ends the program (hub_gone.h): he closes the gate, waits until those
// who are writing are through, and from then on no save begins. Only this header, no .cpp file.
//
//   { SaveWriting writing; ... }     around everything that belongs to one save. One inside another is fine: the inner one never
//                                    waits, so a save of several steps isn't held up between them. Two one after the other are
//                                    two saves, and the program may end between them: what belongs together needs one around it
//   SaveGate_Close(gate)             who isn't saving yet stands still from now on. True: nobody writes (any more)
//   SaveGate_Open(gate)              lets them go on
//
// Take a lock of your own before SaveWriting, not after it: a thread held up here may have that lock. (HubGone_FinishSaves opens the
// gate for a moment now and then, so that even that comes to an end.) A console's library (family/family_library.h) has a gate of its
// own; the program finds it as "ra_family_saves" (family/library_build.cpp).
#include <atomic>
#include <chrono>
#include <thread>

using SaveGate = std::atomic<int>;                 // how many threads are writing, and kSaveGateClosing
inline constexpr int kSaveGateClosing = 1 << 30;   // the program wants to end
inline SaveGate g_saveGate{ 0 };                   // this program's, or this library's
inline thread_local int t_saveDepth = 0;           // how many SaveWriting this thread has, one inside another

class SaveWriting
{
public:
    SaveWriting()
    {
        if (t_saveDepth++) return;
        for (int n = g_saveGate.load();;)
            if (n & kSaveGateClosing)
            {
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
                n = g_saveGate.load();
            }
            else if (g_saveGate.compare_exchange_weak(n, n + 1)) return;
    }
    ~SaveWriting() { if (!--t_saveDepth) g_saveGate--; }
    SaveWriting(const SaveWriting&) = delete;
    SaveWriting& operator=(const SaveWriting&) = delete;
};

// (closed with nobody inside it stays so: nobody can get in. mine: this many are the caller's own save)
inline bool SaveGate_Close(SaveGate& gate, int mine = 0)
{
    return (gate.fetch_or(kSaveGateClosing) & ~kSaveGateClosing) == mine;
}
inline void SaveGate_Open(SaveGate& gate) { gate.fetch_and(~kSaveGateClosing); }
