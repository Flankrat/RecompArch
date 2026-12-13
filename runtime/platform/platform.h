// SPDX-License-Identifier: GPL-2.0-only
#pragma once
// Operating system services used by the runtime. Each platform implements them once:
// platform/win32 (Win32 API) and platform/linux (POSIX and SDL3).
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

// ---------------------------------------------------------------- process
// Called first thing in main(): keeps the command line for restarts, and on Windows
// opts out of power throttling.
void Platform_Init(int argc, char** argv);
// Runs the game (guest code never returns). Windows: on this thread. Linux: on a thread
// with a large stack, while this (the main) thread handles the window's events.
[[noreturn]] void Platform_RunGame(void (*game)());
// Logs what a bug report needs to know about the host (Wine, HLSL compiler, ...).
void Platform_LogHost();
// Ends the process at once, without running any cleanup (other threads may be in the
// middle of something).
[[noreturn]] void Platform_Terminate(int code);
// --console: shows the program's output in a console (Windows: the program is a windowed one
// with none, so players never see a command prompt; the terminal it was started from, else a
// new one). Elsewhere it does nothing (the output goes where it always did).
void Platform_OpenConsole();
// Ends the process the normal way (Windows: ExitProcess).
[[noreturn]] void Platform_ExitProcess(int code);
// Starts the game again with the same command line (plus --skip-launcher when asked),
// then ends this process (terminate: as Platform_Terminate, else Platform_ExitProcess).
[[noreturn]] void Platform_Restart(bool skipLauncher, bool terminate);
// Starts another program in place of this one (a game of another core, runtime/external.cpp)
// with these arguments and working directory, then ends this process; returns only if the
// program cannot be started (error says why). Linux: replaces the process image (an
// AppImage stays mounted); Windows: a new process, then this one exits.
bool Platform_ExecProgram(const std::filesystem::path& exe, const std::vector<std::string>& args,
                          const std::filesystem::path& workDir, std::string& error);
// The full path of a program on the PATH (Windows: with .exe), or empty.
std::filesystem::path Platform_FindProgram(const std::string& name);
// A program this one runs and watches (the game's code build, runtime/cpu/game_build.cpp):
// no window, its output (and error output) appended to log, and everything it starts in turn
// stopped together with it (Windows: a job object; Linux: its process group). nullptr with
// error when it can't be started.
struct PlatformChild;
PlatformChild* Platform_StartChild(const std::filesystem::path& exe, const std::vector<std::string>& args,
                                   const std::filesystem::path& workDir, const std::filesystem::path& log,
                                   std::string& error);
// True once it has ended, with its exit code; the handle is then freed and must not be used.
bool Platform_ChildDone(PlatformChild* child, int& exitCode);
// Stops it and everything it started; the handle stays valid until Platform_ChildDone says
// it has ended.
void Platform_ChildStop(PlatformChild* child);

// A game the hub plays (ui/hub_game.h): like Platform_StartChild (stopped with everything it
// started, and when this program ends), but its window shows and it is talked to through
// pipes: lines sent to its input, the lines of its output read back (its log lines among them).
PlatformChild* Platform_StartChildPiped(const std::filesystem::path& exe, const std::vector<std::string>& args,
                                        const std::filesystem::path& workDir, std::string& error);
// Sends one line to its input (false: it is gone)
bool Platform_ChildSend(PlatformChild* child, const std::string& line);
// The lines it wrote since the last call (read by a thread meanwhile, so it never waits on a
// full pipe)
std::vector<std::string> Platform_ChildLines(PlatformChild* child);

// A program run next to this one with its window shown (an Xbox game's program while this one
// reads its controllers: runtime/external.cpp), with one environment variable set for it.
// inheritOutput: it writes to this program's output (tests); else it gets none of our handles.
// It is not put in a job of its own: whatever stops this program's job (the hub's Stop) stops
// it too. Windows only for now (nullptr with error elsewhere). Watched with
// Platform_ChildDone / Platform_ChildStop.
PlatformChild* Platform_StartProgram(const std::filesystem::path& exe, const std::vector<std::string>& args,
                                     const std::filesystem::path& workDir, const std::string& envName,
                                     const std::string& envValue, bool inheritOutput, std::string& error);
// Whether one of its windows is the one in front (it has the keyboard)
bool Platform_ChildInFront(PlatformChild* child);
// Asks it to close, as its windows' close button does (Windows: WM_CLOSE to each of them)
void Platform_ChildClose(PlatformChild* child);
// A block of memory another program can open by name (zeroed); nullptr with error when it
// can't be made. Kept until this program ends. Windows only for now.
void* Platform_SharedMemoryCreate(size_t size, std::string& name, std::string& error);

// The other end, in the game: the lines the hub sent (a thread reads them; first call starts
// it), and a line written back (on its output, as the log is)
std::vector<std::string> Platform_ParentLines();
void Platform_ParentSend(const std::string& line);

// ---------------------------------------------------------------- paths and files
// The directory of the executable (read-only files shipped with it).
std::filesystem::path Platform_ExeDir();
// The executable itself (the hub starts it again for a game: ui/hub_game.h)
std::filesystem::path Platform_ExePath();
// Where the game writes: log, config.ini, saves (nand), shader cache, screenshots and,
// by default, the installed game data. The exe directory on Windows; on Linux too for a
// plain build, but $XDG_DATA_HOME/<RECOMP_APP_NAME> when it runs from an AppImage or its
// directory is read-only.
std::filesystem::path Platform_UserDir();
// Dolphin's user folder for this user (its GC/, Wii/, Load/ ...), where Dolphin keeps it by
// default or was told to; empty when there's no telling
std::filesystem::path Platform_DolphinUserDir();
// Dolphin's custom texture folder (Load/Textures) for this user.
std::filesystem::path Platform_DolphinTextureDir();
// Replaces `to` with `from` in one step (config.ini is written to a temporary file first).
bool Platform_ReplaceFile(const std::string& from, const std::string& to);
// A UI font of the system (empty: use ImGui's own).
std::string Platform_UiFont();
// fonts merged after it for Chinese, Japanese and Korean text and symbols (existing files only)
std::vector<std::string> Platform_UiFallbackFonts();
// UTF-8 of a wide string (UTF-16 on Windows, UTF-32 elsewhere).
std::string Platform_Utf8(const wchar_t* s);

// ---------------------------------------------------------------- time
uint64_t Platform_TickMs();          // milliseconds since some point (GetTickCount64)
uint64_t Platform_PerfCounter();     // high-resolution counter
uint64_t Platform_PerfFrequency();   // its ticks per second
// The calling thread's own CPU time so far, in ns (on Windows its cycles at 3 GHz, an estimate).
// It stands still while the thread waits or the system runs something else (kernel/threads.cpp)
uint64_t Platform_ThreadCpuNs();
void Platform_SleepMs(uint32_t ms);

// ---------------------------------------------------------------- threads
enum class ThreadPriority { BelowNormal, TimeCritical };
void Thread_SetName(const char* name);
void Thread_SetPriority(ThreadPriority p);

// Auto-reset event: Set wakes one waiter (or the next one to wait).
class PlatformEvent
{
public:
    PlatformEvent();
    ~PlatformEvent();
    PlatformEvent(const PlatformEvent&) = delete;
    PlatformEvent& operator=(const PlatformEvent&) = delete;
    void Set();
    void Wait(uint32_t ms);
    void* impl;
};

// The scheduler's timer thread: high priority and waits that are precise to well under a
// millisecond even when the window is minimized.
void Platform_TimerThreadSetup();
// Waits until `wake` is set or `hns` (100 ns units) have passed.
void Platform_TimerWait(PlatformEvent& wake, uint64_t hns);

// ---------------------------------------------------------------- memory
// Zeroed, page-aligned memory that is never freed.
void* Platform_AllocPages(size_t bytes);

// ---------------------------------------------------------------- dialogs
enum class MsgButtons { Ok, OkCancel, YesNoCancel };
enum class MsgIcon { Info, Question, Error };
enum class MsgResult { Ok, Cancel, Yes, No };
MsgResult Platform_MessageBox(const std::string& title, const std::string& text, MsgButtons buttons, MsgIcon icon);
// The fatal error / crash box (no buttons to choose from).
void Platform_ErrorBox(const std::string& title, const std::string& text);
