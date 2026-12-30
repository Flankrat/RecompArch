// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

// Everything the portable runtime needs from the host OS. Implemented in platform/win32,
// platform/linux and platform/android.

// ---- Other programs, and this one again ----
// Searches the PATH directories for programName (Windows appends .exe); an empty path when absent.
std::filesystem::path Platform_FindProgram(const std::string& programName);
// Swaps this program for target, started in startFolder with argumentList. Linux replaces the
// process image; Windows starts a new process and then quits this one. Coming back means it failed.
// Used to launch a game of another core (runtime/external.cpp).
bool Platform_ExecProgram(const std::filesystem::path& target, const std::vector<std::string>& argumentList,
                          const std::filesystem::path& startFolder, std::string& reason);
// Launches a new copy with the original command line (with the skip-launcher option added when
// bypassLauncher), then leaves: abruptly when hardStop, otherwise through a normal exit.
[[noreturn]] void Platform_Restart(bool bypassLauncher, bool hardStop);

// ---- This process from start to end ----
// For --console: lets the output show in a console window (Windows uses the parent's console or makes
// one); has no effect on other systems.
void Platform_OpenConsole();
// Run before anything else in main. Stores argc/argv so Platform_Restart can launch the same command
// again; on Windows it additionally disables the system's power-saving slowdown for this process.
void Platform_Init(int count, char** values);
// Puts details about the machine and system into the log, for bug reports.
void Platform_LogHost();
// Hands control to the game's entry. Windows runs it right on this thread; Linux gives it a new thread
// with a large stack and keeps the main thread for window events.
[[noreturn]] void Platform_RunGame(void (*startRoutine)());

// ---- Leaving ----
// Ends the program the ordinary way.
[[noreturn]] void Platform_ExitProcess(int status);
// Ends the program on the spot, skipping every cleanup step.
[[noreturn]] void Platform_Terminate(int status);
// Linux: called once just before either of them ends the program, for what the system doesn't put right by itself
// (ios/usb/libusb_device.cpp gives real USB devices back). It must not take long.
inline std::atomic<void (*)()> g_platformAtEnd{ nullptr };

// ---- Child processes ----
// Opaque handle to a started child.
struct PlatformChild;
// How a child and everything it starts share the processor with other programs. Low: they get what
// others leave (a build, which keeps every processor thread busy for minutes: the PC stays usable
// meanwhile, and on an idle one it is as fast). Android: always Normal, the system decides there.
enum class ChildPriority { Normal, Low };
// Starts a hidden child whose stdout and stderr are appended to log; the child and everything it
// spawns can be stopped together (Windows job object, Linux process group). nullptr plus error on failure.
PlatformChild* Platform_StartChild(const std::filesystem::path& exe, const std::vector<std::string>& args,
                                   const std::filesystem::path& workDir, const std::filesystem::path& log,
                                   std::string& error, ChildPriority priority = ChildPriority::Normal);
// True once the child has ended (exit code stored); the handle is freed at that point. rest: a piped
// child's lines nobody has read yet (what it said last, just before it ended).
bool Platform_ChildDone(PlatformChild* child, int& exitCode, std::vector<std::string>* rest = nullptr);
// Stops the child and its descendants; the handle stays valid until ChildDone reports the end.
// atOnce: without asking them (Linux: SIGKILL instead of SIGTERM; Windows always does).
void Platform_ChildStop(PlatformChild* child, bool atOnce = false);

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
// Asks the child to close, like its close button (Windows: WM_CLOSE to each window; a program
// with no visible window, one that draws inside the hub's window, gets it at its hidden
// captioned windows instead).
void Platform_ChildClose(PlatformChild* child);
// Creates a zeroed block of named shared memory another program can open; kept until exit.
// nullptr plus error on failure. Windows only for now.
void* Platform_SharedMemoryCreate(size_t size, std::string& name, std::string& error);

// ---- Child side of the hub link ----
// Lines the hub sent (read by a thread that starts on first call).
std::vector<std::string> Platform_ParentLines();
// Starts that thread and leaves the lines to whoever asks for them (hub_gone.cpp).
void Platform_ParentListen();
// Whether the hub's pipe has ended: the hub is gone (it crashed, or was ended from outside). Only
// after the first Platform_ParentLines or Platform_ParentListen; never true when the input is no pipe (a run by hand).
bool Platform_ParentGone();
// Writes one line back to the hub on this program's output, the way log lines go.
void Platform_ParentSend(const std::string& line);

// ---- Dialog boxes ----
// The numbers are fixed: the Linux side turns them into ints and back.
enum class MsgIcon { Question = 1, Error = 2, Info = 0 };
enum class MsgButtons { YesNoCancel = 2, OkCancel = 1, Ok = 0 };
enum class MsgResult { No = 3, Yes = 2, Cancel = 1, Ok = 0 };
// The box shown for fatal errors and crashes.
void Platform_ErrorBox(const std::string& heading, const std::string& message);
// Asks the user with the chosen set of buttons and symbol; gives back the button picked.
MsgResult Platform_MessageBox(const std::string& heading, const std::string& message, MsgButtons choices,
                              MsgIcon symbol);

// ---- Memory ----
// Page-aligned, zero-filled memory that is never given back.
void* Platform_AllocPages(size_t size);

// ---- Clocks ----
// Ticks per second of Platform_PerfCounter.
uint64_t Platform_PerfFrequency();
// High-resolution counter for measuring short spans.
uint64_t Platform_PerfCounter();
// Nanoseconds of processor time the calling thread has used (kernel/threads.cpp); standing still
// while it waits. (Windows derives it from cycle counts, taking 3 GHz.)
uint64_t Platform_ThreadCpuNs();
// Milliseconds on a steady clock.
uint64_t Platform_TickMs();
// Blocks the calling thread for duration milliseconds.
void Platform_SleepMs(uint32_t duration);

// ---- Thread settings ----
enum class ThreadPriority { BelowNormal, TimeCritical };
// Labels the calling thread for debuggers and profilers.
void Thread_SetName(const char* label);
void Thread_SetPriority(ThreadPriority level);

// Signal that clears itself again: one Set releases a single blocked Wait, and if no thread is
// blocked at that moment the signal stays pending for whichever thread calls Wait next.
class PlatformEvent
{
public:
    ~PlatformEvent();
    void* impl;   // the platform's own event object
    PlatformEvent& operator=(const PlatformEvent&) = delete;
    void Set();
    PlatformEvent();
    // Returns once Set has been called or after timeout milliseconds, whichever is first.
    void Wait(uint32_t timeout);
    PlatformEvent(const PlatformEvent&) = delete;
};

// ---- Scheduler timer thread ----
// Waits until alarm is set or delay (in 100 ns units) has gone by.
void Platform_TimerWait(PlatformEvent& alarm, uint64_t delay);
// Gives the calling thread (the scheduler's timer) high priority and waits finer than a millisecond,
// also while the window is minimised.
void Platform_TimerThreadSetup();

// ---- Folders, fonts and file helpers ----
// Where the program keeps its data: next to the executable, or the XDG data folder when running as an
// AppImage or from a place it cannot write to.
std::filesystem::path Platform_UserDir();
// The interface font, then the extra font files tried for characters it lacks.
std::string Platform_UiFont();
std::vector<std::string> Platform_UiFallbackFonts();
// The folder holding the executable, then the executable file itself (the hub starts it again to run
// a game, ui/hub_game.h).
std::filesystem::path Platform_ExeDir();
std::filesystem::path Platform_ExePath();
// Dolphin's per-user folder (GC/, Wii/, Load/ ...), at its default place or where Dolphin was
// told to use; empty if it cannot be determined.
std::filesystem::path Platform_DolphinUserDir();
// Dolphin's folder for custom textures.
std::filesystem::path Platform_DolphinTextureDir();
// Puts newFile in place of oldFile in one atomic step.
bool Platform_ReplaceFile(const std::string& newFile, const std::string& oldFile);
// A wide string as UTF-8.
std::string Platform_Utf8(const wchar_t* source);
