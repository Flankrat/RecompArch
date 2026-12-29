// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// A Wii U game as tools/cafe_recomp.py prepared it: cafe_image.bin holds what goes into memory (the
// game was linked there, every module at an address of its own), and the game's code is a set of
// compiled functions (cafe_tables.cpp). This puts both together with the console's functions.
#include <string>
#include <vector>

#include "cafe_base.h"

// The console's memory as a game sees it (Cemu's MMU.cpp)
#define MEMORY_CODE_AREA_ADDR 0x02000000u
#define MEMORY_MEM2_AREA_ADDR 0x10000000u     // data, and what the game's allocators hand out
#define MEMORY_MEM2_AREA_END 0x50000000u
#define MEMORY_FGBUCKET_AREA_ADDR 0xE0000000u // for the program in the foreground
#define MEMORY_FGBUCKET_AREA_SIZE 0x04000000u
#define MEMORY_MEM1_AREA_ADDR 0xF4000000u     // small and fast, for pictures being drawn
#define MEMORY_MEM1_AREA_SIZE 0x02000000u

namespace cafe
{
// 4 GB of addresses, with the console's areas usable; null when the PC refuses. One per process.
uint8* MapConsoleMemory();

struct GameCode                      // cafe_tables.cpp's tables
{
    const PPCFuncMapping* functions;
    uint32 functionCount;
    const CafeImport* importNames;
    PPCFunc* imports;
    uint32 importCount;
    void (**missing)(PPCContext&, uint8_t*, uint32);
};
struct GameEnd
{
    enum { Left, Waits, Failed } how; // it ended itself; every thread waits for good; it can't go on
    sint32 code = 0;
    std::string text;
    bool forced = false;             // Left, but not by itself: StopGame
};
struct GameSetup
{
    std::string image;               // path of cafe_image.bin, or empty:
    const uint8* imageBytes = nullptr;    // ... it lies in the game's code library
    uint64 imageSize = 0;
    GameCode code;
    std::vector<std::string> arguments;   // after the program's name
    std::string content, save;       // the game's folders on the PC (UTF-8): read-only, and its own saves
    std::string card;                // the SD card (empty: none)
    std::string cache;               // for what can be made again: the game's shaders
    std::string console;             // the folder with files of the console's own storage (data/wiiu/mlc), or empty
    std::string memory;              // the player's part of that storage: what titles share, and files of their own console
    std::string font;                // the file with the console's own font (cafe_shared_fonts.cpp), or empty
    uint64 title = 0;                // the program's number on the console (its app.xml)
    uint64 leaveAfter = 0;           // milliseconds of guest time after which it is told to leave (0: never)
    SchedulerSettings threads;
    std::function<void(const std::string& title, const std::string& text)> tell;   // something the player should know; from any thread
    std::function<void()> saved;     // the game is over and its saves are as they stay: the program may end now. Before RunGame returns
};
// Loads the game, runs it to its end on the PC's threads and gives everything back.
GameEnd RunGame(const GameSetup& setup);
void StopGame();                     // from another thread of the PC: ends it where it is
// Ends the game with a message for the player; the calling guest thread doesn't go on.
[[noreturn]] void GameFailed(const std::string& text);
void GameLeft(sint32 code);
void TellPlayer(const std::string& title, const std::string& text);   // GameSetup::tell, and the log

// Where a data item of the console's libraries lies: where the game's import of it was linked to, or
// somewhere in the system area if the game doesn't use it.
uint32 DataItemAddress(const char* library, const char* name, uint32 size);
template <class T>
T* DataItem(const char* library, const char* name, uint32 count = 1)
{
    return (T*)(memory_base + DataItemAddress(library, name, (uint32)sizeof(T) * count));
}

MPTR CodeEnd();                     // where the last module's code ends
MPTR ProgramEntry();
MPTR ProgramExport(const char* name);  // a function the program itself offers (0: it has none)
const std::vector<std::string>& ProgramArguments();   // its file name first
bool LoadImageFile(const std::string& path, std::string& error);
bool LoadImageBytes(std::vector<uint8> bytes, std::string& error);
void BindImports(const GameCode& code);
}

// -- modules, as Cemu's coreinit_DynLoad.cpp asks for them --
constexpr uint32 RPL_INVALID_HANDLE = 0xFFFFFFFF;
struct RPLModule
{
    MEMPTR<char> ppcName;
    MEMPTR<void> regionMappingBase_text;
    uint32 regionOrigAddr_text, regionSize_text;
    uint32 regionMappingBase_data, regionOrigAddr_data, regionSize_data;
};
uint32 RPLLoader_GetHandleByModuleName(const char* name);
RPLModule* RPLLoader_GetModuleByName(const char* name);
std::string RPLLoader_GetModuleNameByHandle(uint32 handle);
uint32 RPLLoader_GetMainModuleHandle();
std::vector<RPLModule*> RPLLoader_GetModuleList();
MPTR RPLLoader_FindModuleOrHLEExport(uint32 handle, uint32 isData, const char* name);
void RPLLoader_Load(const char* name);         // one the game brings but doesn't load at its start
void RPLLoader_CallEntrypoints();              // of the libraries loaded since the last time
uint32 RPLLoader_GetDataAllocatorAddr();       // the first address after the game's own data
sint16 RPLLoader_GetMaxTLSModuleIndex();
bool RPLLoader_GetTLSDataByTLSIndex(sint16 index, uint8** data, sint32* size);
