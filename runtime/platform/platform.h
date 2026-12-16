// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

// Everything the portable runtime needs from the host OS. Implemented in platform/win32,
// platform/linux and platform/android.

// ---- Process ----
// First call in main(); keeps the command line for restarts (Windows also opts out of power throttling).
void Platform_Init(int argc, char** argv);
// Runs the game entry point. Windows: on the calling thread. Linux: on a new big-stack thread
// while the main thread runs the window event loop.
[[noreturn]] void Platform_RunGame(void (*game)());
// Writes host details useful in a bug report to the log.
void Platform_LogHost();
// Ends the process at once, without cleanup.
[[noreturn]] void Platform_Terminate(int code);
// --console: makes program output visible in a console (Windows attaches to the parent's console
// or opens one, since the exe is a GUI program). No-op elsewhere.
void Platform_OpenConsole();
// Normal process exit.
[[noreturn]] void Platform_ExitProcess(int code);
// Starts this program again with the same arguments (plus --skip-launcher if asked), then ends
// the current process via Terminate or ExitProcess depending on `terminate`.
[[noreturn]] void Platform_Restart(bool skipLauncher, bool terminate);
// Replaces this program with another (used to launch a game of another core, runtime/external.cpp).
// Linux: exec in place (an AppImage stays mounted); Windows: new process, then this one exits.
// Returns only on failure, with the reason in error.
bool Platform_ExecProgram(const std::filesystem::path& exe, const std::vector<std::string>& args,
                          const std::filesystem::path& workDir, std::string& error);
// Looks a program up on PATH (Windows adds .exe); empty path if not found.
std::filesystem::path Platform_FindProgram(const std::string& name);

// ---- Child processes ----
// Opaque handle to a started child.
struct PlatformChild;
// Starts a hidden child whose stdout and stderr are appended to log; the child and everything it
// spawns can be stopped together (Windows job object, Linux process group). nullptr plus error on failure.
PlatformChild* Platform_StartChild(const std::filesystem::path& exe, const std::vector<std::string>& args,
                                   const std::filesystem::path& workDir, const std::filesystem::path& log,
                                   std::string& error);
// True once the child has ended (exit code stored); the handle is freed at that point.
bool Platform_ChildDone(PlatformChild* child, int& exitCode);
// Stops the child and its descendants; the handle stays valid until ChildDone reports the end.
void Platform_ChildStop(PlatformChild* child);

// Like StartChild, but the child's window is visible and it communicates through pipes (hub games,
// ui/hub_game.h): lines go to its input, its output lines (including log lines) come back.
PlatformChild* Platform_StartChildPiped(const std::filesystem::path& exe, const std::vector<std::string>& args,
                                        const std::filesystem::path& workDir, std::string& error);
// Writes one line to the child's input; false if it is gone.
bool Platform_ChildSend(PlatformChild* child, const std::string& line);
// Output lines received since the last call (a reader thread drains the pipe so it never fills up).
std::vector<std::string> Platform_ChildLines(PlatformChild* child);

// Runs a visible program next to this one with one environment variable set (an Xbox game's
// program, runtime/external.cpp). inheritOutput: it writes to our output, else it gets none of our
// handles. It is not placed in its own job, so stopping this program's job stops it too.
// Windows only; elsewhere returns nullptr with error. Watch it with ChildDone / ChildStop.
PlatformChild* Platform_StartProgram(const std::filesystem::path& exe, const std::vector<std::string>& args,
                                     const std::filesystem::path& workDir, const std::string& envName,
                                     const std::string& envValue, bool inheritOutput, std::string& error);
// True if one of the child's windows is the foreground window.
bool Platform_ChildInFront(PlatformChild* child);
// Asks the child to close, like its close button (Windows: WM_CLOSE to each window).
void Platform_ChildClose(PlatformChild* child);
// Creates a zeroed block of named shared memory another program can open; kept until exit.
// nullptr plus error on failure. Windows only for now.
void* Platform_SharedMemoryCreate(size_t size, std::string& name, std::string& error);

// ---- Child side of the hub link ----
// Lines the hub sent (read by a thread that starts on first call).
std::vector<std::string> Platform_ParentLines();
// Writes one line back to the hub on this program's output, the way log lines go.
void Platform_ParentSend(const std::string& line);

// ---- Paths and files ----
// Directory holding the executable.
std::filesystem::path Platform_ExeDir();
// The executable file itself (the hub starts it again to run a game, ui/hub_game.h).
std::filesystem::path Platform_ExePath();
// Where the program writes its data: the executable's folder normally, or the XDG data
// directory when running from an AppImage or a read-only location.
std::filesystem::path Platform_UserDir();
// Dolphin's per-user folder (GC/, Wii/, Load/ ...), at its default place or where Dolphin was
// told to use; empty if it cannot be determined.
std::filesystem::path Platform_DolphinUserDir();
// Dolphin's custom texture folder.
std::filesystem::path Platform_DolphinTextureDir();
// Replaces `to` with `from` atomically.
bool Platform_ReplaceFile(const std::string& from, const std::string& to);
// Font file for the UI, and extra fonts for glyphs it lacks.
std::string Platform_UiFont();
std::vector<std::string> Platform_UiFallbackFonts();
// Converts a wide string to UTF-8.
std::string Platform_Utf8(const wchar_t* s);

// ---- Time ----
// Milliseconds since an arbitrary start.
uint64_t Platform_TickMs();
// High-resolution counter and its ticks per second.
uint64_t Platform_PerfCounter();
uint64_t Platform_PerfFrequency();
// CPU time used so far by the calling thread, in ns (kernel/threads.cpp). It does not advance
// while the thread waits. Windows estimates it from cycle counts assuming 3 GHz.
uint64_t Platform_ThreadCpuNs();
// Sleeps the calling thread.
void Platform_SleepMs(uint32_t ms);

// ---- Threads ----
enum class ThreadPriority { BelowNormal, TimeCritical };
// Names the calling thread for debuggers/profilers.
void Thread_SetName(const char* name);
void Thread_SetPriority(ThreadPriority p);

// Auto-reset event: Set wakes exactly one waiter, or the next thread to wait if nobody is waiting.
class PlatformEvent
{
public:
    PlatformEvent();
    ~PlatformEvent();
    PlatformEvent(const PlatformEvent&) = delete;
    PlatformEvent& operator=(const PlatformEvent&) = delete;
    // Signals the event.
    void Set();
    // Returns when signalled or after ms milliseconds.
    void Wait(uint32_t ms);
    // Platform state; the platform sources access it directly.
    void* impl;
};

// Prepares the scheduler's timer thread: high priority, and sub-millisecond waits even while
// the window is minimised.
void Platform_TimerThreadSetup();
// Waits until wake is set or hns 100-ns units have elapsed.
void Platform_TimerWait(PlatformEvent& wake, uint64_t hns);

// ---- Memory ----
// Zero-filled, page-aligned memory that is never freed.
void* Platform_AllocPages(size_t bytes);

// ---- Dialogs ----
enum class MsgButtons { Ok, OkCancel, YesNoCancel };
enum class MsgIcon { Info, Question, Error };
enum class MsgResult { Ok, Cancel, Yes, No };
MsgResult Platform_MessageBox(const std::string& title, const std::string& text, MsgButtons buttons, MsgIcon icon);
// The box shown for fatal errors and crashes.
void Platform_ErrorBox(const std::string& title, const std::string& text);
