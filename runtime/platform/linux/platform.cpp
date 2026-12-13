// SPDX-License-Identifier: GPL-2.0-only
// Process, paths, time, threads and dialogs on Linux (POSIX; SDL3 for message boxes), and on
// Android (the same POSIX code; the app's folder, its dialogs and its threads come from the
// Kotlin app instead of SDL: platform/android/android.h).
#include "../platform.h"
#include "app_info.h"
#include "../../log.h"
#include "../../crash_report.h"

#ifdef __ANDROID__
#include "../android/android.h"
#include <sys/system_properties.h>
#else
#include <SDL3/SDL.h>
#endif

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <fcntl.h>
#include <mutex>
#include <pthread.h>
#include <signal.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <thread>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <time.h>
#include <unistd.h>
#include <vector>

namespace fs = std::filesystem;

void Gamepad_StopRumble();
void Window_RunEventLoop();   // platform/linux/window.cpp

static std::vector<std::string> s_args;
static std::string s_sdlError;   // SDL_Init failed (logged once the log is open)

// ---------------------------------------------------------------- process
void Platform_Init(int argc, char** argv)
{
    s_args.assign(argv, argv + argc);
#ifndef __ANDROID__   // (Android: no SDL; the Kotlin app has the window and the input)
    // dxvk-native presents through SDL3 windows
    setenv("DXVK_WSI_DRIVER", "SDL3", 0);
    // SDL on the main thread: windows and their events stay here (Platform_RunGame)
    SDL_SetAppMetadata(AppInfo::kTitle, nullptr, AppInfo::kName);
    SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, "1");   // controllers read while unfocused, as XInput
    if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_GAMEPAD)) s_sdlError = SDL_GetError();
#endif
}

static void (*s_game)() = nullptr;

static void* GameThread(void*)
{
    s_game();
    Platform_ExitProcess(0);
}

void Platform_RunGame(void (*game)())
{
#ifdef __ANDROID__
    // the game's own thread with a big stack; this one (NativeLibrary.runGame's) waits for it.
    // The Android window's events are the app's (Kotlin), not ours.
    s_game = game;
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, 256u << 20);
    pthread_t t;
    if (pthread_create(&t, &attr, GameThread, nullptr) != 0) FATAL("cannot start the game thread");
    pthread_attr_destroy(&attr);
    pthread_join(t, nullptr);
    Platform_Terminate(0);
#else
    // Guest code runs on a thread with a 256 MiB stack, as the main thread has on Windows
    // (the main guest thread uses the host stack). This thread pumps the window events.
    s_game = game;
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, 256u << 20);
    pthread_t t;
    if (pthread_create(&t, &attr, GameThread, nullptr) != 0) FATAL("cannot start the game thread");
    pthread_attr_destroy(&attr);
    Window_RunEventLoop();
    Platform_Terminate(0);
#endif
}

void Platform_LogHost()
{
#ifdef __ANDROID__
    char model[PROP_VALUE_MAX] = {}, maker[PROP_VALUE_MAX] = {}, release[PROP_VALUE_MAX] = {}, sdk[PROP_VALUE_MAX] = {},
         soc[PROP_VALUE_MAX] = {};
    __system_property_get("ro.product.model", model);
    __system_property_get("ro.product.manufacturer", maker);
    __system_property_get("ro.build.version.release", release);
    __system_property_get("ro.build.version.sdk", sdk);
    __system_property_get("ro.soc.model", soc);
    LOG_INFO("running on Android {} (API {}), {} {} ({})", release, sdk, maker, model, soc);
    return;
#else
    if (FILE* f = fopen("/etc/os-release", "r"))
    {
        char line[256];
        while (fgets(line, sizeof(line), f))
            if (!strncmp(line, "PRETTY_NAME=", 12))
            {
                std::string v = line + 12;
                v.erase(std::remove_if(v.begin(), v.end(), [](char c) { return c == '"' || c == '\n'; }), v.end());
                LOG_INFO("running on {}", v);
            }
        fclose(f);
    }
    if (const char* appimage = getenv("APPIMAGE")) LOG_INFO("AppImage: {}", appimage);
    if (!s_sdlError.empty()) LOG_ERROR("SDL_Init failed: {}", s_sdlError);
    LOG_INFO("SDL {}.{}.{}, video driver {}", SDL_VERSIONNUM_MAJOR(SDL_GetVersion()), SDL_VERSIONNUM_MINOR(SDL_GetVersion()),
             SDL_VERSIONNUM_MICRO(SDL_GetVersion()), SDL_GetCurrentVideoDriver() ? SDL_GetCurrentVideoDriver() : "(none)");
#endif
}

// the program ending on purpose: no crash report for this session (crash_report.h)
void Platform_Terminate(int code)
{
    void NativeReport_Write();
    NativeReport_Write();   // (the session's last native_report.txt, native_report.h)
    CrashReport_SessionEnd();
    fflush(stdout);
    _exit(code);
}

void Platform_ExitProcess(int code) { Platform_Terminate(code); }

void Platform_OpenConsole() {}   // (output goes to the terminal it was started from already)

void Platform_Restart(bool skipLauncher, bool)
{
#ifdef __ANDROID__
    (void)skipLauncher;
    Platform_Terminate(0);   // (the app starts the game again: it runs in a process of its own)
#else
    // Replace the process image (same PID): a child would outlive us, and an AppImage is
    // unmounted when its first process exits.
    std::vector<std::string> args = s_args;
    if (skipLauncher && std::find(args.begin(), args.end(), "--skip-launcher") == args.end()) args.push_back("--skip-launcher");
    std::vector<char*> argv;
    for (auto& a : args) argv.push_back(a.data());
    argv.push_back(nullptr);
    Gamepad_StopRumble();
    fflush(stdout);
    execv("/proc/self/exe", argv.data());
    LOG_WARN("restart failed ({})", strerror(errno));
    Platform_Terminate(0);
#endif
}

bool Platform_ExecProgram(const fs::path& exe, const std::vector<std::string>& args, const fs::path& workDir,
                          std::string& error)
{
    std::string path = exe.string();
    std::vector<std::string> all = { path };
    all.insert(all.end(), args.begin(), args.end());
    std::vector<char*> argv;
    for (auto& a : all) argv.push_back(a.data());
    argv.push_back(nullptr);
    if (chdir(workDir.c_str()) != 0)
    {
        error = "cannot enter " + workDir.string() + ": " + strerror(errno);
        return false;
    }
    Gamepad_StopRumble();
    fflush(stdout);
    execv(path.c_str(), argv.data());
    error = "cannot start " + path + ": " + strerror(errno);
    return false;
}

// Not on Linux yet: the Xbox games' programs are Windows programs (runtime/external.cpp starts
// them with Platform_ExecProgram there)
PlatformChild* Platform_StartProgram(const fs::path& exe, const std::vector<std::string>&, const fs::path&,
                                     const std::string&, const std::string&, bool, std::string& error)
{
    error = "cannot start " + exe.string() + " next to this program on this system";
    return nullptr;
}
void* Platform_SharedMemoryCreate(size_t, std::string&, std::string& error)
{
    error = "no shared memory on this system";
    return nullptr;
}

struct PlatformChild
{
    pid_t pid;   // also its process group (setsid): stopping the group stops what it started
    // a piped child (Platform_StartChildPiped): its input, its output read by a thread
    int in = -1, out = -1;
    std::thread reader;
    std::mutex m;
    std::vector<std::string> lines;
};

// Reads a pipe into lines until it closes (the other end exited)
static void ReadLines(int fd, std::mutex& m, std::vector<std::string>& lines)
{
    std::string part;
    char buf[4096];
    ssize_t n;
    while ((n = read(fd, buf, sizeof(buf))) > 0 || (n < 0 && errno == EINTR))
    {
        if (n <= 0) continue;
        part.append(buf, (size_t)n);
        size_t nl;
        std::lock_guard g(m);
        while ((nl = part.find('\n')) != std::string::npos)
        {
            lines.push_back(part.substr(0, nl));
            part.erase(0, nl + 1);
        }
    }
}

PlatformChild* Platform_StartChild(const fs::path& exe, const std::vector<std::string>& args, const fs::path& workDir,
                                   const fs::path& log, std::string& error)
{
    // everything the child needs, made before fork (only async-signal-safe calls after it)
    std::string path = exe.string(), dir = workDir.string(), logPath = log.string();
    std::vector<std::string> all = { path };
    all.insert(all.end(), args.begin(), args.end());
    std::vector<char*> argv;
    for (auto& a : all) argv.push_back(a.data());
    argv.push_back(nullptr);
    pid_t pid = fork();
    if (pid < 0)
    {
        error = std::string("cannot start ") + path + ": " + strerror(errno);
        return nullptr;
    }
    if (pid == 0)
    {
        setsid();   // its own process group, so Platform_ChildStop reaches its children too
        int fd = open(logPath.c_str(), O_WRONLY | O_CREAT | O_APPEND, 0644);
        int null = open("/dev/null", O_RDONLY);
        if (null >= 0) dup2(null, 0);
        if (fd >= 0)
        {
            dup2(fd, 1);
            dup2(fd, 2);
        }
        if (chdir(dir.c_str()) != 0) _exit(127);
        execv(path.c_str(), argv.data());
        _exit(127);
    }
    auto* c = new PlatformChild;
    c->pid = pid;
    return c;
}

PlatformChild* Platform_StartChildPiped(const fs::path& exe, const std::vector<std::string>& args, const fs::path& workDir,
                                        std::string& error)
{
    std::string path = exe.string(), dir = workDir.string();
    std::vector<std::string> all = { path };
    all.insert(all.end(), args.begin(), args.end());
    std::vector<char*> argv;
    for (auto& a : all) argv.push_back(a.data());
    argv.push_back(nullptr);
    int toChild[2], fromChild[2];
    if (pipe2(toChild, O_CLOEXEC) != 0 || pipe2(fromChild, O_CLOEXEC) != 0)
    {
        error = std::string("cannot make pipes: ") + strerror(errno);
        return nullptr;
    }
    pid_t pid = fork();
    if (pid < 0)
    {
        error = std::string("cannot start ") + path + ": " + strerror(errno);
        return nullptr;
    }
    if (pid == 0)
    {
        setsid();   // its own process group (Platform_ChildStop)
        dup2(toChild[0], 0);
        dup2(fromChild[1], 1);
        dup2(fromChild[1], 2);
        if (chdir(dir.c_str()) != 0) _exit(127);
        execv(path.c_str(), argv.data());
        _exit(127);
    }
    close(toChild[0]);
    close(fromChild[1]);
    signal(SIGPIPE, SIG_IGN);   // (a write to a game that has ended fails instead of ending us)
    auto* c = new PlatformChild;
    c->pid = pid;
    c->in = toChild[1];
    c->out = fromChild[0];
    c->reader = std::thread(ReadLines, c->out, std::ref(c->m), std::ref(c->lines));
    return c;
}

bool Platform_ChildSend(PlatformChild* child, const std::string& line)
{
    if (child->in < 0) return false;
    std::string l = line + "\n";
    return write(child->in, l.data(), l.size()) == (ssize_t)l.size();
}

std::vector<std::string> Platform_ChildLines(PlatformChild* child)
{
    std::lock_guard g(child->m);
    std::vector<std::string> out;
    out.swap(child->lines);
    return out;
}

namespace
{
std::mutex s_parentMutex;
std::vector<std::string> s_parentLines;
}

std::vector<std::string> Platform_ParentLines()
{
    static std::once_flag once;
    std::call_once(once, [] { std::thread(ReadLines, 0, std::ref(s_parentMutex), std::ref(s_parentLines)).detach(); });
    std::lock_guard g(s_parentMutex);
    std::vector<std::string> out;
    out.swap(s_parentLines);
    return out;
}

void Platform_ParentSend(const std::string& line)
{
    // through stdio's stdout, as the log's lines go (log.cpp): each fprintf is one locked
    // write there, so a status line never lands in the middle of a log line
    fprintf(stdout, "%s\n", line.c_str());
    fflush(stdout);
}

bool Platform_ChildDone(PlatformChild* child, int& exitCode)
{
    int st = 0;
    pid_t r = waitpid(child->pid, &st, WNOHANG);
    if (r == 0) return false;   // still running
    exitCode = r < 0 ? 1 : WIFEXITED(st) ? WEXITSTATUS(st) : 128 + (WIFSIGNALED(st) ? WTERMSIG(st) : 0);
    if (child->in >= 0) close(child->in);
    if (child->reader.joinable()) child->reader.join();   // (its output closed with it)
    if (child->out >= 0) close(child->out);
    delete child;
    return true;
}

void Platform_ChildStop(PlatformChild* child) { kill(-child->pid, SIGTERM); }

fs::path Platform_FindProgram(const std::string& name)
{
    const char* env = getenv("PATH");
    std::string paths = env ? env : "/usr/bin:/bin";
    for (size_t at = 0; at <= paths.size();)
    {
        size_t end = paths.find(':', at);
        if (end == std::string::npos) end = paths.size();
        fs::path p = fs::path(paths.substr(at, end - at)) / name;
        if (end > at && access(p.c_str(), X_OK) == 0) return p;
        at = end + 1;
    }
    return {};
}

// ---------------------------------------------------------------- paths and files
fs::path Platform_ExeDir()
{
#ifdef __ANDROID__
    return Android_AppDir();   // (the process is the app's app_process: its folder means nothing)
#endif
    static fs::path dir = [] {
        std::error_code ec;
        fs::path exe = fs::read_symlink("/proc/self/exe", ec);
        return ec ? fs::current_path() : exe.parent_path();
    }();
    return dir;
}

fs::path Platform_ExePath()
{
#ifdef __ANDROID__
    return {};
#endif
    std::error_code ec;
    fs::path exe = fs::read_symlink("/proc/self/exe", ec);
    return ec ? fs::path() : exe;
}

static fs::path XdgDir(const char* var, const char* fallback)
{
    const char* v = getenv(var);
    if (v && *v == '/') return v;
    const char* home = getenv("HOME");
    return fs::path(home ? home : "/tmp") / fallback;
}

fs::path Platform_UserDir()
{
#ifdef __ANDROID__
    return Android_AppDir();
#endif
    static fs::path dir = [] {
        fs::path exe = Platform_ExeDir();
        if (!getenv("APPIMAGE") && access(exe.c_str(), W_OK) == 0) return exe;
        fs::path d = XdgDir("XDG_DATA_HOME", ".local/share") / AppInfo::kName;
        std::error_code ec;
        fs::create_directories(d, ec);
        return d;
    }();
    return dir;
}

// The first that exists of Dolphin's data folder ($XDG_DATA_HOME/dolphin-emu), its old one
// (~/.dolphin-emu) and the Flatpak's; else the first (Android: Dolphin's folder is its app's own,
// which no other app can read)
fs::path Platform_DolphinUserDir()
{
    const char* home = getenv("HOME");
    fs::path candidates[] = {
        XdgDir("XDG_DATA_HOME", ".local/share") / "dolphin-emu",
        fs::path(home ? home : "") / ".dolphin-emu",
        fs::path(home ? home : "") / ".var" / "app" / "org.DolphinEmu.dolphin-emu" / "data" / "dolphin-emu",
    };
    std::error_code ec;
    for (auto& c : candidates)
        if (fs::is_directory(c, ec)) return c;
    return candidates[0];
}

fs::path Platform_DolphinTextureDir() { return Platform_DolphinUserDir() / "Load" / "Textures"; }

bool Platform_ReplaceFile(const std::string& from, const std::string& to) { return rename(from.c_str(), to.c_str()) == 0; }

std::string Platform_UiFont()
{
#ifdef __ANDROID__
    return {};   // (no ImGui window on Android: the app's own UI)
#endif
    static const char* const kFonts[] = {
        "/usr/share/fonts/truetype/noto/NotoSans-Regular.ttf",   // Debian, Ubuntu
        "/usr/share/fonts/noto/NotoSans-Regular.ttf",            // Arch, SteamOS
        "/usr/share/fonts/google-noto/NotoSans-Regular.ttf",     // Fedora
        "/usr/share/fonts/google-noto-vf/NotoSans[wght].ttf",
        "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf",
        "/usr/share/fonts/TTF/DejaVuSans.ttf",
        "/usr/share/fonts/dejavu-sans-fonts/DejaVuSans.ttf",
        "/usr/share/fonts/dejavu/DejaVuSans.ttf",
        "/usr/share/fonts/truetype/liberation/LiberationSans-Regular.ttf",
        "/usr/share/fonts/liberation-sans/LiberationSans-Regular.ttf",
    };
    for (const char* f : kFonts)
        if (access(f, R_OK) == 0) return f;
    return {};
}

std::vector<std::string> Platform_UiFallbackFonts()
{
    // the first Noto CJK collection found (all four scripts), then symbols
    static const char* const kCjk[] = {
        "/usr/share/fonts/opentype/noto/NotoSansCJK-Regular.ttc",                 // Debian, Ubuntu
        "/usr/share/fonts/noto-cjk/NotoSansCJK-Regular.ttc",                      // Arch, SteamOS
        "/usr/share/fonts/google-noto-sans-cjk-vf-fonts/NotoSansCJK-VF.ttc",      // Fedora
        "/usr/share/fonts/google-noto-cjk/NotoSansCJK-Regular.ttc",
        "/usr/share/fonts/truetype/droid/DroidSansFallbackFull.ttf",
    };
    static const char* const kSymbols[] = {
        "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf",
        "/usr/share/fonts/TTF/DejaVuSans.ttf",
        "/usr/share/fonts/dejavu-sans-fonts/DejaVuSans.ttf",
        "/usr/share/fonts/dejavu/DejaVuSans.ttf",
    };
    std::vector<std::string> fonts;
    auto first = [&](const auto& list) {
        for (const char* f : list)
            if (access(f, R_OK) == 0)
            {
                fonts.push_back(f);
                return;
            }
    };
    first(kCjk);
    first(kSymbols);
    return fonts;
}

std::string Platform_Utf8(const wchar_t* s)
{
    std::string out;
    for (; *s; s++)
    {
        uint32_t c = (uint32_t)*s;
        if (c < 0x80) out += (char)c;
        else if (c < 0x800) { out += (char)(0xC0 | c >> 6); out += (char)(0x80 | (c & 0x3F)); }
        else if (c < 0x10000) { out += (char)(0xE0 | c >> 12); out += (char)(0x80 | (c >> 6 & 0x3F)); out += (char)(0x80 | (c & 0x3F)); }
        else { out += (char)(0xF0 | c >> 18); out += (char)(0x80 | (c >> 12 & 0x3F)); out += (char)(0x80 | (c >> 6 & 0x3F)); out += (char)(0x80 | (c & 0x3F)); }
    }
    return out;
}

// ---------------------------------------------------------------- time
static uint64_t NowNs()
{
    timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

uint64_t Platform_TickMs() { return NowNs() / 1000000; }
uint64_t Platform_PerfCounter() { return NowNs(); }
uint64_t Platform_ThreadCpuNs()
{
    timespec ts{};
    clock_gettime(CLOCK_THREAD_CPUTIME_ID, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}
uint64_t Platform_PerfFrequency() { return 1000000000ull; }

void Platform_SleepMs(uint32_t ms)
{
    timespec ts{ (time_t)(ms / 1000), (long)(ms % 1000) * 1000000 };
    while (nanosleep(&ts, &ts) != 0 && errno == EINTR) {}
}

// ---------------------------------------------------------------- threads
void Thread_SetName(const char* name)
{
    char n[16];
    snprintf(n, sizeof(n), "%s", name);
    pthread_setname_np(pthread_self(), n);
}

void Thread_SetPriority(ThreadPriority p)
{
    // raising priority needs privileges (fails quietly without them)
    setpriority(PRIO_PROCESS, (id_t)gettid(), p == ThreadPriority::TimeCritical ? -10 : 5);
}

namespace
{
struct Event
{
    std::mutex m;
    std::condition_variable cv;
    bool set = false;
};
}   // namespace

PlatformEvent::PlatformEvent() : impl(new Event()) {}
PlatformEvent::~PlatformEvent() { delete (Event*)impl; }

void PlatformEvent::Set()
{
    Event* e = (Event*)impl;
    {
        std::lock_guard lk(e->m);
        e->set = true;
    }
    e->cv.notify_one();
}

static void WaitNs(Event* e, uint64_t ns, bool infinite)
{
    std::unique_lock lk(e->m);
    if (infinite) e->cv.wait(lk, [&] { return e->set; });
    else e->cv.wait_for(lk, std::chrono::nanoseconds(ns), [&] { return e->set; });
    e->set = false;
}

void PlatformEvent::Wait(uint32_t ms) { WaitNs((Event*)impl, (uint64_t)ms * 1000000, ms == 0xFFFFFFFFu); }

void Platform_TimerThreadSetup()
{
    Thread_SetPriority(ThreadPriority::TimeCritical);
    prctl(PR_SET_TIMERSLACK, 1, 0, 0, 0);   // wake up on time (the default slack is 50 us)
}

void Platform_TimerWait(PlatformEvent& wake, uint64_t hns)
{
    // at most a second at a time (no deadline at all shows up as a huge value)
    WaitNs((Event*)wake.impl, std::clamp<uint64_t>(hns, 10, 10000000) * 100, false);
}

// ---------------------------------------------------------------- memory
void* Platform_AllocPages(size_t bytes)
{
    void* p = mmap(nullptr, bytes, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    return p == MAP_FAILED ? nullptr : p;
}

// ---------------------------------------------------------------- dialogs
MsgResult Platform_MessageBox(const std::string& title, const std::string& text, MsgButtons buttons, MsgIcon icon)
{
#ifdef __ANDROID__
    return Android_MessageBox(title, text, buttons, icon);
#else
    std::vector<SDL_MessageBoxButtonData> b;
    auto add = [&](MsgResult r, const char* label, SDL_MessageBoxButtonFlags flags) { b.push_back({ flags, (int)r, label }); };
    switch (buttons)
    {
    case MsgButtons::Ok: add(MsgResult::Ok, "OK", SDL_MESSAGEBOX_BUTTON_RETURNKEY_DEFAULT | SDL_MESSAGEBOX_BUTTON_ESCAPEKEY_DEFAULT); break;
    case MsgButtons::OkCancel:
        add(MsgResult::Ok, "OK", SDL_MESSAGEBOX_BUTTON_RETURNKEY_DEFAULT);
        add(MsgResult::Cancel, "Cancel", SDL_MESSAGEBOX_BUTTON_ESCAPEKEY_DEFAULT);
        break;
    case MsgButtons::YesNoCancel:
        add(MsgResult::Yes, "Yes", SDL_MESSAGEBOX_BUTTON_RETURNKEY_DEFAULT);
        add(MsgResult::No, "No", 0);
        add(MsgResult::Cancel, "Cancel", SDL_MESSAGEBOX_BUTTON_ESCAPEKEY_DEFAULT);
        break;
    }
    SDL_MessageBoxData d{};
    d.flags = icon == MsgIcon::Error ? SDL_MESSAGEBOX_ERROR : icon == MsgIcon::Question ? SDL_MESSAGEBOX_WARNING : SDL_MESSAGEBOX_INFORMATION;
    d.title = title.c_str();
    d.message = text.c_str();
    d.numbuttons = (int)b.size();
    d.buttons = b.data();
    int pressed = (int)MsgResult::Cancel;
    if (!SDL_ShowMessageBox(&d, &pressed))
    {
        LOG_WARN("cannot show a message box ({}): {}", SDL_GetError(), text);
        return buttons == MsgButtons::Ok ? MsgResult::Ok : MsgResult::Cancel;
    }
    return pressed < 0 ? MsgResult::Cancel : (MsgResult)pressed;
#endif
}

void Platform_ErrorBox(const std::string& title, const std::string& text)
{
#ifdef __ANDROID__
    Android_MessageBox(title, text, MsgButtons::Ok, MsgIcon::Error);
#else
    if (!SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, title.c_str(), text.c_str(), nullptr))
        fprintf(stderr, "%s: %s\n", title.c_str(), text.c_str());
#endif
}

bool Platform_ChildInFront(PlatformChild*) { return false; }
void Platform_ChildClose(PlatformChild* child) { kill(-child->pid, SIGTERM); }

// WinUSB devices (platform/usb.h): a Windows driver; on Linux the GameCube adapter is read
// through hidraw (platform/hid.h), so there is nothing to find here
#include "../usb.h"
std::vector<UsbDeviceInfo> Usb_Enumerate(uint16_t, uint16_t) { return {}; }
UsbDevice* Usb_Open(const std::string&) { return nullptr; }
void Usb_Close(UsbDevice*) {}
bool Usb_Write(UsbDevice*, const uint8_t*, size_t) { return false; }
int Usb_Read(UsbDevice*, uint8_t*, size_t, int) { return -1; }
