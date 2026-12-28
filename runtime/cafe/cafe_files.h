// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// The Wii U's file service as coreinit's FS functions talk to it (coreinit/coreinit_FS.cpp, from Cemu):
// they fill in a request, this carries it out on a host thread, and a guest thread is told at a guest
// time that follows from the request alone, however fast or slow the PC's disk is.
//
// What a game sees: /vol/content, its own files, read-only; /vol/save, its saves, a folder on the PC;
// /vol/external01, the SD card, another one (homebrew).
// Names are found whatever their upper and lower case, as on the console's own file system.
#include <string>

#include "cafe_legacy.h"

using IOSDevHandle = sint32;
struct IPCIoctlVector               // where a read or a write has its data
{
    MEMPTR<void> basePhys;
    uint32be size;
    MEMPTR<void> baseVirt;
};
static_assert(sizeof(IPCIoctlVector) == 0xC);

namespace iosu::fsa { struct FSAShimBuffer; }

namespace cafe
{
// cardFolder: the PC's folder that is the SD card, empty: there is none
// consoleFolder: what is in the console's own storage, read only; empty: nothing
void InitializeFiles(const std::string& contentFolder, const std::string& saveFolder, const std::string& cardFolder, const std::string& consoleFolder = {},
                     const std::string& memoryFolder = {});
bool HasCard();
// Makes a folder in the folder of saves if it isn't there (nn_save's: one per player); on a guest thread. name: ours, not the game's
void MakeSaveFolder(const char* name);
// Closes everything. cutOff: the game did not end itself; the player is told what became of a save it was at
void ResetFiles(bool cutOff);
// One per FSClient: its own current folder. Returns its handle, 0 when there are too many.
sint32 OpenFileClient();
void CloseFileClient(sint32 handle);
// Carries out request->operationType. Then a guest thread calls callback(result, context).
void SubmitFileRequest(iosu::fsa::FSAShimBuffer* request, MPTR callback, void* context);
// The same for a guest thread that waits for the answer
sint32 DoFileRequest(iosu::fsa::FSAShimBuffer* request);
}
