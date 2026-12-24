// SPDX-License-Identifier: GPL-3.0-or-later
// One use of the player's PSP key values (runtime/install/psp_plain.cpp holds the shared parts). The adapted PPSSPP
// files read their tables from global buffers, so only one use at a time: while a PspKeySession lives it holds the
// lock, the buffers hold the player's values (a value of the wrong size is left out and so counts as missing), and
// every buffer that is used unfilled notes its name in `missing`. When it ends, every buffer is wiped and the stack
// below the caller is overwritten. Used by psp_save_crypt.cpp; PspPlain_Decrypt does the same steps itself.
#pragma once
#include "psp_plain.h"
#if RECOMP_PLAYER_KEYS
#include <mutex>
class PspKeySession {
public:
    PspKeySession(const NamedKeys& keys, std::vector<std::string>& missing);
    ~PspKeySession();
    PspKeySession(const PspKeySession&) = delete;
    PspKeySession& operator=(const PspKeySession&) = delete;
private:
    std::unique_lock<std::mutex> lock_;
};
#endif
