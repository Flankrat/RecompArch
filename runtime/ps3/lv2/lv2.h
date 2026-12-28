// SPDX-License-Identifier: GPL-3.0-or-later
// lv2.h: the PlayStation 3's system as a program sees it: memory, threads, waiting for each other, files,
// time. (LV2 is what the console's system is called.) Written for RecompArch; nothing of the console's own
// system is used or needed.
//
// THREADS AND TIME
// The rules are those every console family here follows: who runs next depends on the program alone, never
// on the PC. The console's main processor runs two threads at once. Here they take turns in short slices
// of guest time on ONE thread of the PC (runtime/kernel/core_pace.h decides whose turn it is), each program
// thread on a fiber of its own. The same program with the same input runs exactly the same every time;
// Outcome::hash proves it. A full or slow PC makes a program slower, never different.
// Guest time is counted in instructions (ppu_run.h). kUnitsPerSecond is an average, not measured on a console.
//
// WHERE THE FACTS COME FROM
// Numbers of system calls, their arguments and structures, function ids and error codes: the headers of the
// free development kit PSL1GHT (MIT, commit 44970be). What they don't say and had to be chosen here is
// marked "unsettled".
#pragma once

#include "../ppu/ppu_run.h"
#include "../loader/ps3_file.h"

#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>
#include <vector>

namespace ps3::lv2
{
// ---------------------------------------------------------------- running a program
struct Pad // one controller, now
{
    uint16_t buttons = 0;  // the console's two bytes: left, down, right, up, start, R3, L3, select; square, cross, circle, triangle, R1, L1, R2, L2
    uint8_t left_x = 128, left_y = 128, right_x = 128, right_y = 128; // 0 is left and up
    uint8_t pressure[12] = {}; // right, left, up, down, triangle, circle, cross, square, L1, R1, L2, R2
};
struct Options
{
    std::vector<std::string> arguments;                            // argv, the program's own path first
    std::vector<std::pair<std::string, std::filesystem::path>> folders; // console folder ("/dev_hdd0") and the PC's in its place
    // Folders on the PC that lie behind some of these: what isn't in the one in front is looked for here. Nothing in here is ever changed: a
    // file the program writes to is copied to the front first. (A game's own files, as they were installed, and the player's.)
    std::vector<std::pair<std::string, std::filesystem::path>> behind;
    std::vector<std::string> discs; // console folders in which nothing can be changed at all
    std::function<void(int channel, const char* text, size_t size)> print; // what the program writes to its console
    std::function<void(const std::string&)> log;                   // for us: what isn't there yet, what went wrong
    std::function<void(const std::string& title, const std::string& text)> notice; // for the player, over the game
    std::function<void(const std::filesystem::path& file, const std::string& why)> unsaved; // at the end: the new contents couldn't be put in their place
    // What stands for the console's devices. All are called on the thread RunProgram runs on.
    std::function<bool(int port, Pad& pad)> pad;                   // false: nothing connected there
    std::function<void(int port, bool small, uint8_t large)> rumble;
    std::function<void(const float* left_right, int frames)> sound; // 48,000 frames a second of guest time
    std::function<void(const uint8_t* pixels, int width, int height, int pitch)> picture; // four bytes a pixel: unused, red, green, blue
    uint64_t seed = 0;       // other than 0: slices of varying length, to hunt for faults in the order of threads
    bool real_time = false;  // guest time doesn't run ahead of the PC's clock. A PC that is too slow makes the program slower; it doesn't hurry afterwards
    double until = 0;        // other than 0: the program is stopped at this guest time, in seconds: always at the same place
    // The game the program belongs to (cellGame, libs/game.cpp): 0 a bare program; 1 a disc, whose PS3_GAME
    // folder must be in folders as /dev_bdvd/PS3_GAME; 2 a game on the console's disk, /dev_hdd0/game/<game_folder>
    int game_type = 0;
    std::string game_folder;
};
enum class End
{
    Exited,      // the program ended itself
    NotReadable, // see message
    Stuck,       // every thread waits for something that will never come
    Fault,       // a trap, something that isn't an instruction, or memory that isn't there
};
struct Outcome
{
    End end = End::Exited;
    int code = 0;
    bool stopped = false; // by StopProgram or Options::until, not by itself
    std::string message;
    uint64_t hash = 0;        // of all decisions about whose turn it is
    double guest_seconds = 0; // how long it took on the console's clock
    std::vector<std::string> missing; // system functions it asked for that aren't there yet
};
// One program at a time, and once per process of the PC
Outcome RunProgram(const std::vector<uint8_t>& file, const Options& options);
// Before RunProgram: the program's compiled code (../ppu/ppu_library.h), made from this very file. false: why not. Without
// it everything is interpreted, with the same results.
bool LoadCode(const std::filesystem::path& library, const std::vector<uint8_t>& program, std::string& why);
// Asks the program to end, as the console's menu does. From any thread; the program decides when it listens.
void RequestExit();
bool ExitWaits(); // asked for, and the program has not listened since
// From any thread, before RunProgram too. Hold: the program stands still, its clock with it, until it is let go.
// StopProgram: it ends at its next change of turns, whether it listens or not (Outcome::stopped). Only a file it is writing it may
// finish first, for two seconds of the PC's time at most.
void HoldProgram(bool hold);
void StopProgram();

// ---------------------------------------------------------------- error numbers
enum Error : uint32_t
{
    kOk = 0,
    kTryAgain = 0x80010001,
    kInvalid = 0x80010002,
    kNotThere = 0x80010003, // "function not implemented"
    kNoMemory = 0x80010004,
    kNoSuchId = 0x80010005,
    kNoSuchFile = 0x80010006,
    kNotAProgram = 0x80010007,
    kDeadlock = 0x80010008,
    kNotAllowed = 0x80010009,
    kBusy = 0x8001000A,
    kTimedOut = 0x8001000B,
    kBadAddress = 0x8001000D,
    kIsFolder = 0x80010012,
    kCancelled = 0x80010013,
    kExists = 0x80010014,
    kIsConnected = 0x80010015,
    kTooManyOpen = 0x8001002C,
    kNoAccess = 0x80010029,
    kBadFile = 0x8001002A,
    kIoError = 0x8001002B,
    kReadOnly = 0x80010026,
    kNotAFolder = 0x8001002E,
    kNotEmpty = 0x80010036,
};

// ---------------------------------------------------------------- inside: for the files of this folder and the libraries
constexpr uint64_t kUnitsPerSecond = 1'600'000'000; // the processor's 3.2 GHz at half an instruction per cycle
constexpr uint64_t kTimebasePerSecond = 79'800'000;
constexpr uint64_t kNever = ~0ull;

extern uint8_t* g_memory; // where the console's address 0 lies
constexpr uint32_t kProgramEnd = 0x30000000; // a program file's own parts lie below; what is above is handed out (lv2_memory.cpp)
bool Memory_Usable(uint32_t address, uint64_t size);
extern uint8_t g_usable[65536]; // 1 for each 64 KiB that is there
template <typename T> inline bool Usable(uint32_t address) { return g_usable[address >> 16] && g_usable[uint32_t(address + sizeof(T) - 1) >> 16]; }
// What Read and Write throw when a program names a place that isn't there. The system function then ends with
// kBadAddress (lv2_process.cpp), so no function can bring the PC's program down by forgetting to ask.
struct BadAddress
{
};
extern Options g_options;
void Log(const std::string& text);
void TellPlayer(const std::string& title, const std::string& text); // Options::notice, and in the log

template <typename T> inline T Read(uint32_t address)
{
    if (!Usable<T>(address)) throw BadAddress();
    T v;
    std::memcpy(&v, g_memory + address, sizeof v);
    return Swap(v);
}
template <typename T> inline void Write(uint32_t address, T v)
{
    if (!Usable<T>(address)) throw BadAddress();
    v = Swap(v);
    std::memcpy(g_memory + address, &v, sizeof v);
}
std::string ReadText(uint32_t address, size_t most = 1024);

// -- memory (lv2_memory.cpp) --
bool Memory_Start();
// Makes a part of the console's memory usable (whole 64 KiB pages; zeroed when new). Usable parts stay so until Give is called.
bool Memory_Take(uint32_t address, uint32_t size);
void Memory_Give(uint32_t address, uint32_t size);
extern void (*g_memory_given)(uint32_t address, uint32_t size); // if set: told before that, while it is still there

// -- files (lv2_files.cpp) --
bool Files_BeingSaved(uint64_t now);           // the program has written to a file it still has open, not long ago
void Files_Tick(uint64_t now);                 // between two turns: files that stay open are put in their place
void Files_End(bool by_itself, uint64_t now);  // the program is over: closes what it left open
uint32_t Memory_NewStack(uint32_t size); // its lowest address; 0: none left
void Memory_FreeStack(uint32_t address);

// -- threads (lv2_threads.cpp) --
bool Threads_Stopping(); // StopProgram has come
struct Thread
{
    uint32_t id = 0;
    std::string name;
    int priority = 0; // 0 comes first
    Ppu c{};
    uint32_t stack = 0, stack_size = 0, tls = 0;

    enum class State { Ready, Running, Waiting, Ended } state = State::Ready;
    uint64_t ready_at = 0;        // since when it could run
    uint64_t deadline = kNever;   // when waiting ends by itself
    std::vector<Thread*>* list = nullptr; // where it waits, if it waits for others
    uint32_t result = 0;          // what its waiting ended with
    uint64_t note[4] = {};        // for what it waits on (a count, an event's contents)
    uint64_t exit_value = 0;
    bool joinable = false;
    bool ours = false; // not one of the program's: it may end without it
    bool spu = false;  // runs on one of the six helper processors (lv2_spu.cpp); it has none of what is about memory here
    int turns = 0;     // (spu) how many it had in a row
    std::vector<Thread*> joiners;
    bool taken = false; // a thread has begun to join it: from then on it belongs to that one, until it has run and fetched the value
    int core = -1;
    void* fiber = nullptr;
};
using WaitList = std::vector<Thread*>; // in order of arrival
enum class Order { Arrival, Priority };

Thread& Self();
uint64_t Now(); // guest time in units
inline uint64_t After(uint64_t microseconds) // 0: never ends by itself
{
    return microseconds == 0 || microseconds > (1ull << 40) ? kNever : Now() + microseconds * (kUnitsPerSecond / 1'000'000);
}
// Lets others run until somebody wakes this thread (kOk or what they say) or the deadline comes (kTimedOut).
// A woken thread is on nobody's list any more but runs only later, and others may destroy things in between. So
// after Wait, Sleep and CallProgram nothing looked up before may be used, unless something keeps it alive.
uint32_t Wait(WaitList& list, uint64_t deadline);
void Sleep(uint64_t deadline);
void Yield();
Thread* First(const WaitList& list, Order order); // who is next; nullptr: nobody waits
void Wake(Thread& thread, uint32_t result = kOk); // takes it off its list
void At(uint64_t time, std::function<void()> what); // does something at a guest time, between the threads' turns: it may wake, not wait
Thread* NewThread(uint32_t code, uint32_t toc, uint64_t argument, int priority, uint32_t stack_size, bool joinable, const std::string& name);
Thread* NewSpuThread(void (*main)(void*), void* argument, int priority, const std::string& name);
void SliceOver();              // the running thread has used up its budget: others have their turn, then it goes on
void KillThread(Thread& thread); // ends another one, wherever it is
[[noreturn]] void EndThread(uint64_t value);
[[noreturn]] void EndProgram(End end, int code, const std::string& message);
// Runs a function of the program from inside a system function, on the same thread
uint64_t CallProgram(Ppu& c, uint32_t descriptor, std::initializer_list<uint64_t> arguments);

// -- the tables --
using Function = void (*)(Ppu& c); // arguments in c.r[3] and up, the answer goes to c.r[3]
struct Call
{
    uint32_t number;
    Function function;
};
struct LibraryFunction
{
    const char* library;
    uint32_t id;
    Function function;
};
void AddCalls(std::initializer_list<Call> calls);
void AddLibrary(std::initializer_list<LibraryFunction> functions);
uint32_t SendEvent(uint32_t queue, uint64_t source, uint64_t a, uint64_t b, uint64_t d);
uint32_t ReceiveEvent(uint32_t queue, uint64_t deadline, uint64_t (&event)[4]); // deadline 0: only looks (kBusy: nothing there)
uint32_t NewQueue(uint64_t key, int size); // for libraries that make one for the program
uint32_t QueueWithKey(uint64_t key);       // 0: none
void Threads_Start();
void Sync_Start();
void Files_Start();
std::vector<uint8_t> Files_Whole(const std::string& console_path, size_t most); // empty: it isn't there, or longer
void Spu_Start();
std::filesystem::path Files_OnThePc(const std::string& console_path); // empty: it leads nowhere
std::filesystem::path Files_Behind(const std::string& console_path);  // Options::behind's of the same path; empty: there is none
void Game_Start(); // ../libs
void Memory_AddCalls();
void Pads_Start(); // ../libs
void Audio_Start();
void Net_Start();
void Keyboard_Start();
void Graphics_Start();
void Modules_Start();
void Pictures_Start();
void Saves_Start();
void Basics_Start();
void NothingThere_Start();
void Modules_Tell(uint32_t what); // the program hears it when it asks the system for news
void Dialogs_Start();
void Dialogs_Check(Ppu& c); // the program asks for news: an answered dialog calls its function
inline void Answer(Ppu& c, uint64_t v) { c.r[3] = v; }
// The address of a descriptor through which the program can call one of our functions
uint32_t NativeDescriptor(Function f);
// An error number as the program sees it: a negative 32-bit number, widened
inline void AnswerError(Ppu& c, uint32_t e) { c.r[3] = uint64_t(int64_t(int32_t(e))); }
// Turns a plain C++ function into one for the tables: it gets the arguments, its result is the error number
template <auto F> struct Bound;
template <typename... A, uint32_t (*F)(A...)> struct Bound<F>
{
    template <size_t... K> static void Do(Ppu& c, std::index_sequence<K...>) { AnswerError(c, F(A(c.r[3 + K])...)); }
    static void Run(Ppu& c) { Do(c, std::make_index_sequence<sizeof...(A)>()); }
};
#define LV2_CALL(f) &ps3::lv2::Bound<&f>::Run
} // namespace ps3::lv2
