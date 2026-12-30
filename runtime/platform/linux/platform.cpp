// SPDX-License-Identifier: GPL-3.0-or-later
// Linux implementation of the platform layer (platform.h): the process, file paths, time,
// threads and dialogs, built on POSIX calls, with SDL3 showing the message boxes. Android
// builds use this file too; there the app's folder, the dialogs and the threads are provided
// by the Kotlin side of the app instead (platform/android/android.h). So do macOS builds: the
// same POSIX calls and SDL3, with what Linux alone has (/proc, nice values per thread, timer
// slack, the XDG folders) done macOS's way in the __APPLE__ parts.
#include "../platform.h"
#include "../self_path.h"
#include "child_watch.h"
#include "app_info.h"
#include "../../log.h"
#include "../../crash_report.h"
#include "../../app_rename.h"
#include "../../input/pad_ports.h"

#ifdef __ANDROID__
#include "../android/android.h"
#include <sys/system_properties.h>
#else
#include <SDL3/SDL.h>
#endif

#include <algorithm>
#include <atomic>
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
#include <cerrno>
#include <climits>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <fstream>
#ifdef __APPLE__
#include "../macos/app_bundle.h"
#include <pthread/qos.h>
#include <sys/sysctl.h>
#else
#include <sys/prctl.h>
#endif
#include <sys/resource.h>
#include <sys/stat.h>
#include <unistd.h>

namespace fs = std::filesystem;

void Gamepad_StopRumble();   // input/gamepad.h: all motors off
void Window_RunEventLoop();  // window.cpp: the main thread's SDL event loop (never returns)

// The command line as the program got it (Platform_Restart starts it again with it).
static std::vector<std::string> s_argv;
#ifndef __ANDROID__
// Why SDL_Init failed, kept until the log is open (Platform_LogHost); empty when it worked.
static std::string s_sdlInitError;
#endif

void Platform_Init(int count, char** values)
{
    s_argv.assign(values, values + count);
#ifndef __ANDROID__
    // A write to a pipe whose other end has gone fails instead of ending the program. In a game the
    // hub plays that is every line of the log, once the hub is gone: it has to live on to save.
    signal(SIGPIPE, SIG_IGN);
#ifdef __APPLE__
    // The Vulkan driver shipped beside the program (MoltenVK: Vulkan on Apple's Metal); without
    // one SDL looks for an installed Vulkan by itself. SDL_VULKAN_LIBRARY in the environment wins.
    {
        std::error_code ec;
        const fs::path programDir = Platform_SelfPath().parent_path();
        const bool inBundle = !AppBundle_Resources(programDir).empty();
        const fs::path vulkan = (inBundle ? AppBundle_Frameworks(programDir) : programDir) / "libMoltenVK.dylib";
        if (fs::exists(vulkan, ec)) SDL_SetHintWithPriority(SDL_HINT_VULKAN_LIBRARY, vulkan.c_str(), SDL_HINT_DEFAULT);
        // Nothing may be written into an app bundle, its signature covers every file: the build
        // kit's Python (a child of this program) leaves its compiled scripts out
        if (inBundle) setenv("PYTHONDONTWRITEBYTECODE", "1", 1);
    }
#else
    // dxvk-native finds its window through SDL3 (unless the user chose otherwise).
    setenv("DXVK_WSI_DRIVER", "SDL3", 0);
#endif
    SDL_SetAppMetadata(AppInfo::kTitle, nullptr, AppInfo::kName);
    // Keep controllers readable while another window is in front, the way XInput behaves on
    // Windows.
    SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, "1");
    // SDL's events, video and gamepads start on this, the main thread, one at a time, so a part
    // that can't start doesn't take the others down with it; the log is not open yet (the first
    // error is kept for Platform_LogHost).
    // Why one at a time: SDL_Init(VIDEO | GAMEPAD) undoes everything when video fails, the event
    // system included. Then every later SDL start on the game thread (the window's second try at
    // video, dxvk's own try, the audio output, the GameCube adapter's USB search) created SDL's
    // event queue, its locks and its device watcher on the game thread, and a failed video start
    // freed them again, while this thread's event loop (Window_RunEventLoop) was using them. That
    // race corrupted the heap now and then (W1: "malloc_consolidate(): unaligned fastbin chunk
    // detected" at the exit after "The video output could not be started"). With the event
    // system kept up here, those later starts only count SDL's references up and down: nothing
    // the event loop uses is created or freed under it any more.
    for (const SDL_InitFlags part : { SDL_INIT_EVENTS, SDL_INIT_VIDEO, SDL_INIT_GAMEPAD })
        if (!SDL_Init(part) && s_sdlInitError.empty()) s_sdlInitError = SDL_GetError();
#endif
}

// The game runs on a thread of its own with a big stack (256 MiB); the main thread keeps
// the window's events (desktop) or waits (Android).
static void (*s_gameFn)() = nullptr;

static void* RunGameBody(void*)
{
#ifdef __APPLE__
    // (a thread without a class may be put on the slow "efficiency" cores: this is the game)
    pthread_set_qos_class_self_np(QOS_CLASS_USER_INTERACTIVE, 0);
#endif
    s_gameFn();
    Platform_ExitProcess(0);
}

// Starts the game thread; returns its handle.
static pthread_t StartGameThread(void (*game)())
{
    s_gameFn = game;
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, (size_t)256 << 20);
    pthread_t t;
    int rc = pthread_create(&t, &attr, RunGameBody, nullptr);
    pthread_attr_destroy(&attr);
    if (rc != 0) FATAL("The game thread could not be started: {}", strerror(rc));
    return t;
}

void Platform_RunGame(void (*game)())
{
    pthread_t t = StartGameThread(game);
#ifdef __ANDROID__
    // The app's window and its events belong to the Kotlin side: just wait for the game.
    pthread_join(t, nullptr);
#else
    (void)t;
    Window_RunEventLoop();   // (does not return in practice)
#endif
    Platform_Terminate(0);
}

void Platform_LogHost()
{
#ifdef __ANDROID__
    // Reads one Android system property ("" when it is not set).
    auto prop = [](const char* name) {
        char value[PROP_VALUE_MAX] = {};
        __system_property_get(name, value);
        return std::string(value);
    };
    LOG_INFO("system: Android {} (API {}), {} {}, SoC {}", prop("ro.build.version.release"), prop("ro.build.version.sdk"),
             prop("ro.product.manufacturer"), prop("ro.product.model"), prop("ro.soc.model"));
#else
#ifdef __APPLE__
    {
        char version[64] = {}, model[64] = {};
        size_t n = sizeof(version) - 1, m = sizeof(model) - 1;
        sysctlbyname("kern.osproductversion", version, &n, nullptr, 0);
        sysctlbyname("hw.model", model, &m, nullptr, 0);
        LOG_INFO("system: macOS {} on {}, memory pages of {} bytes", version, model, sysconf(_SC_PAGESIZE));
    }
#endif
    // How the program was started: from an AppImage or not.
    if (const char* appImagePath = getenv("APPIMAGE")) LOG_INFO("started from the AppImage {}", appImagePath);

    // The distribution's own name for itself: the first PRETTY_NAME line decides.
    static const std::string kPrettyNamePrefix = "PRETTY_NAME=";
    std::ifstream osReleaseFile("/etc/os-release");
    std::string osReleaseLine;
    while (std::getline(osReleaseFile, osReleaseLine))
    {
        if (osReleaseLine.rfind(kPrettyNamePrefix, 0) != 0) continue;
        std::string distributionName = osReleaseLine.substr(kPrettyNamePrefix.size());
        std::erase_if(distributionName, [](char letter) { return letter == '"' || letter == '\n' || letter == '\r'; });
        LOG_INFO("system: {}", distributionName);
        break;
    }

    // Which SDL is running and what it draws with.
    const int versionNumber = SDL_GetVersion();
    const char* videoDriverName = SDL_GetCurrentVideoDriver();
    LOG_INFO("using SDL version {}.{}.{} with the {} video backend", SDL_VERSIONNUM_MAJOR(versionNumber),
             SDL_VERSIONNUM_MINOR(versionNumber), SDL_VERSIONNUM_MICRO(versionNumber),
             videoDriverName ? videoDriverName : "(none in use)");

    if (!s_sdlInitError.empty()) LOG_ERROR("SDL could not start: {}", s_sdlInitError);
#endif
}

// the program ending on purpose: no crash report for this session (crash_report.h)
void Platform_Terminate(int code)
{
    void NativeReport_Write();
    NativeReport_Write();   // (the session's last native_report.txt, native_report.h)
    CrashReport_SessionEnd();
    if (auto* last = g_platformAtEnd.exchange(nullptr)) last();
    fflush(stdout);
    _exit(code);
}

void Platform_ExitProcess(int code) { Platform_Terminate(code); }

void Platform_OpenConsole() {}   // (output goes to the terminal it was started from already)

void Platform_Restart(bool skipLauncher, bool)
{
#ifdef __ANDROID__
    (void)skipLauncher;
    Platform_Terminate(0);   // the app starts the game again
#else
    // Same command line as this run (program name first), in the same order.
    std::vector<std::string> args = s_argv;
    if (skipLauncher && std::find(args.begin(), args.end(), "--skip-launcher") == args.end())
        args.push_back("--skip-launcher");   // go straight to the game next time
    PadPorts_IntoArgs(args);   // (every controller stays the player it is)
    std::vector<char*> argv;
    for (auto& a : args) argv.push_back(a.data());
    argv.push_back(nullptr);   // execv wants a null-terminated list

    // Swap this process's image for a fresh one rather than spawning a child: a child would
    // keep running after we exit, and when started from an AppImage its mounted files vanish
    // as soon as the AppImage's first process (this one) is gone.
    Gamepad_StopRumble();
    fflush(stdout);
#ifdef __APPLE__
    execv(Platform_SelfPath().c_str(), argv.data());
#else
    // (not by its name: this still works when the file was replaced or deleted while it ran)
    execv("/proc/self/exe", argv.data());
#endif
    // execv only comes back on failure
    LOG_WARN("could not restart the program: {}", strerror(errno));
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
    ChildWatch watch;   // (Platform_StartChild: child_watch.h)
    std::thread reader;
    std::mutex m;
    std::vector<std::string> lines;
};

#ifdef __APPLE__
// Held while a program is started. macOS makes a pipe and marks it "not for other programs" in two
// steps (no pipe2): a program another thread started in between would keep the pipe open, and the
// end of the first one, seen by its pipe closing, would be noticed only when the other ends too.
static std::mutex s_startingChild;
#endif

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

// Platform_StartChild's Low, in the child between fork and exec (system calls only); what it starts
// inherits both
static void LowerOwnPriority()
{
#ifndef __ANDROID__
    setpriority(PRIO_PROCESS, 0, std::min(getpriority(PRIO_PROCESS, 0) + 10, 19));   // (below this program's own)
    // Most desktop kernels first share the processor between sessions (autogroup, sched(7)), and
    // setsid just gave this child one of its own: there nice only counts within that session, so the
    // session's own value is set too. (No such file: a kernel without autogroup, where nice is enough.)
    if (int fd = open("/proc/self/autogroup", O_WRONLY); fd >= 0)
    {
        [[maybe_unused]] ssize_t n = write(fd, "10", 2);
        close(fd);
    }
#endif
}

PlatformChild* Platform_StartChild(const fs::path& exe, const std::vector<std::string>& args, const fs::path& workDir,
                                   const fs::path& log, std::string& error, ChildPriority priority)
{
    // everything the child needs, made before fork (only async-signal-safe calls after it)
    std::string path = exe.string(), dir = workDir.string(), logPath = log.string();
    std::vector<std::string> all = { path };
    all.insert(all.end(), args.begin(), args.end());
    std::vector<char*> argv;
    for (auto& a : all) argv.push_back(a.data());
    argv.push_back(nullptr);
#ifdef __APPLE__
    std::unique_lock starting(s_startingChild);
#endif
    ChildWatch watch = ChildWatch_Make();   // (it ends with this program, also when this one crashes)
    pid_t pid = fork();
#ifdef __APPLE__
    if (pid != 0) starting.unlock();
#endif
    if (pid < 0)
    {
        ChildWatch_Close(watch);
        error = std::string("cannot start ") + path + ": " + strerror(errno);
        return nullptr;
    }
    if (pid == 0)
    {
        setsid();   // its own process group, so Platform_ChildStop reaches its children too
        if (priority == ChildPriority::Low) LowerOwnPriority();
        int fd = open(logPath.c_str(), O_WRONLY | O_CREAT | O_APPEND, 0644);
        int null = open("/dev/null", O_RDONLY);
        if (null >= 0) dup2(null, 0);
        if (fd >= 0)
        {
            dup2(fd, 1);
            dup2(fd, 2);
        }
        if (chdir(dir.c_str()) != 0) _exit(127);
        ChildWatch_StartShell(watch);
        execv(path.c_str(), argv.data());
        _exit(127);
    }
    auto* c = new PlatformChild;
    c->pid = pid;
    ChildWatch_Started(watch);
    c->watch = watch;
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
#ifdef __APPLE__
    std::unique_lock starting(s_startingChild);
    auto makePipe = [](int (&ends)[2]) {
        if (pipe(ends) != 0) return false;
        for (int fd : ends) fcntl(fd, F_SETFD, FD_CLOEXEC);
        return true;
    };
    if (!makePipe(toChild) || !makePipe(fromChild))
#else
    if (pipe2(toChild, O_CLOEXEC) != 0 || pipe2(fromChild, O_CLOEXEC) != 0)
#endif
    {
        error = std::string("cannot make pipes: ") + strerror(errno);
        return nullptr;
    }
    pid_t pid = fork();
#ifdef __APPLE__
    if (pid != 0) starting.unlock();
#endif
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
std::atomic<bool> s_parentGone{ false };
}

bool Platform_ParentGone() { return s_parentGone; }

void Platform_ParentListen()
{
    static std::once_flag once;
    std::call_once(once, [] {
        std::thread([] {
            struct stat st{};
            const bool pipe = fstat(0, &st) == 0 && S_ISFIFO(st.st_mode);
            ReadLines(0, s_parentMutex, s_parentLines);
            if (pipe) s_parentGone = true;
        }).detach();
    });
}

std::vector<std::string> Platform_ParentLines()
{
    Platform_ParentListen();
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

bool Platform_ChildDone(PlatformChild* child, int& exitCode, std::vector<std::string>* rest)
{
    int st = 0;
    pid_t r = waitpid(child->pid, &st, WNOHANG);
    if (r == 0) return false;   // still running
    exitCode = r < 0 ? 1 : WIFEXITED(st) ? WEXITSTATUS(st) : 128 + (WIFSIGNALED(st) ? WTERMSIG(st) : 0);
    ChildWatch_Close(child->watch);
    if (child->in >= 0) close(child->in);
    if (child->reader.joinable()) child->reader.join();   // (its output closed with it)
    if (child->out >= 0) close(child->out);
    if (rest) *rest = std::move(child->lines);   // (the reader has ended: nobody else has them)
    delete child;
    return true;
}

// (SDL turns SIGTERM into a request to quit: a program that hangs doesn't hear it)
void Platform_ChildStop(PlatformChild* child, bool atOnce) { kill(-child->pid, atOnce ? SIGKILL : SIGTERM); }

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

fs::path Platform_ExeDir()
{
#ifdef __ANDROID__
    return Android_AppDir();
#else
    // The folder of the running program (the current folder if that can't be found). In a macOS app
    // bundle: Contents/Resources, where the files lie that are beside the program elsewhere.
    static const fs::path dir = [] {
        std::error_code ec;
        const fs::path exe = Platform_SelfPath();
#ifdef __APPLE__
        if (const fs::path resources = AppBundle_Resources(exe.parent_path()); !resources.empty()) return resources;
#endif
        return exe.empty() ? fs::current_path(ec) : exe.parent_path();
    }();
    return dir;
#endif
}

fs::path Platform_ExePath()
{
#ifdef __ANDROID__
    return {};
#endif
    return Platform_SelfPath();
}

// An XDG base directory: the variable when it holds an absolute path, else $HOME/<fallback>.
static fs::path XdgDir(const char* var, const char* fallback)
{
    const char* v = getenv(var);
    if (v && v[0] == '/') return v;
    const char* home = getenv("HOME");
    return fs::path(home ? home : "/tmp") / fallback;
}

fs::path Platform_UserDir()
{
#ifdef __ANDROID__
    return Android_AppDir();
#else
    // Next to the program when that is writable and it is no AppImage (which is read-only);
    // else the user's data folder. Never inside a macOS app bundle, even where it can be written
    // to: that would break its signature, and an update, which replaces the app, would take the
    // player's games and saves with it.
    static const fs::path dir = [] {
        fs::path exeDir = Platform_ExeDir();
        bool portable = !getenv("APPIMAGE");
#ifdef __APPLE__
        if (!AppBundle_Resources(Platform_SelfPath().parent_path()).empty()) portable = false;
#endif
        if (portable && access(exeDir.c_str(), W_OK) == 0) return exeDir;
#ifdef __APPLE__
        const fs::path base = XdgDir("XDG_DATA_HOME", "Library/Application Support");
#else
        const fs::path base = XdgDir("XDG_DATA_HOME", ".local/share");
#endif
        // a renamed program (BlackKnightRecomp -> RecompArch_BlackKnight, Dec 2026): the folder
        // its old name used becomes its own, once (app_rename.h; logged once the log is open)
        AppRename_Note(AppRename_MoveFolder(base, AppRename_Names(AppInfo::kOldNames), AppInfo::kName));
        fs::path d = base / AppInfo::kName;
        std::error_code ec;
        fs::create_directories(d, ec);
        return d;
    }();
    return dir;
#endif
}

fs::path Platform_DolphinUserDir()
{
    // Where Dolphin keeps its user folder: native install, the old location, Flatpak. The
    // first one sits in the user's XDG data folder, found the same way as ours (XdgDir: an
    // absolute XDG_DATA_HOME, else .local/share under HOME, or under /tmp without HOME).
    // The other two hang off HOME; without HOME they get no prefix, so they are looked up
    // from the current folder. The first that exists wins, else the first one.
    const char* homeEnv = getenv("HOME");
    const fs::path home = homeEnv ? fs::path(homeEnv) : fs::path();
    const fs::path candidates[] = {
#ifdef __APPLE__
        home / "Library/Application Support/Dolphin",
#endif
        XdgDir("XDG_DATA_HOME", ".local/share") / "dolphin-emu",
        home / ".dolphin-emu",
        home / ".var/app/org.DolphinEmu.dolphin-emu/data/dolphin-emu",
    };
    for (const fs::path& c : candidates)
    {
        std::error_code ec;
        if (fs::is_directory(c, ec)) return c;
    }
    return candidates[0];
}

fs::path Platform_DolphinTextureDir() { return Platform_DolphinUserDir() / "Load" / "Textures"; }

bool Platform_ReplaceFile(const std::string& from, const std::string& to) { return rename(from.c_str(), to.c_str()) == 0; }

// The first file of the list that can be read ("" if none).
static std::string FirstReadable(std::initializer_list<const char*> paths)
{
    for (const char* p : paths)
        if (access(p, R_OK) == 0) return p;
    return {};
}

std::string Platform_UiFont()
{
#ifdef __ANDROID__
    return {};
#else
    // Noto Sans, else DejaVu Sans, else Liberation Sans, in the folders distributions use.
    // (macOS: the system's own fonts, where they have been for many versions)
    return FirstReadable({
#ifdef __APPLE__
        "/System/Library/Fonts/SFNS.ttf",
        "/System/Library/Fonts/Supplemental/Arial.ttf",
        "/System/Library/Fonts/Helvetica.ttc",
#endif
        "/usr/share/fonts/truetype/noto/NotoSans-Regular.ttf",
        "/usr/share/fonts/noto/NotoSans-Regular.ttf",
        "/usr/share/fonts/google-noto/NotoSans-Regular.ttf",
        "/usr/share/fonts/google-noto-vf/NotoSans[wght].ttf",
        "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf",
        "/usr/share/fonts/TTF/DejaVuSans.ttf",
        "/usr/share/fonts/dejavu-sans-fonts/DejaVuSans.ttf",
        "/usr/share/fonts/dejavu/DejaVuSans.ttf",
        "/usr/share/fonts/truetype/liberation/LiberationSans-Regular.ttf",
        "/usr/share/fonts/liberation-sans/LiberationSans-Regular.ttf",
    });
#endif
}

std::vector<std::string> Platform_UiFallbackFonts()
{
    std::vector<std::string> fonts;
    // A font with the CJK characters first.
    std::string cjk = FirstReadable({
#ifdef __APPLE__
        "/System/Library/Fonts/Hiragino Sans GB.ttc",
        "/System/Library/Fonts/PingFang.ttc",
        "/System/Library/Fonts/Supplemental/Arial Unicode.ttf",
#endif
        "/usr/share/fonts/opentype/noto/NotoSansCJK-Regular.ttc",
        "/usr/share/fonts/noto-cjk/NotoSansCJK-Regular.ttc",
        "/usr/share/fonts/google-noto-sans-cjk-vf-fonts/NotoSansCJK-VF.ttc",
        "/usr/share/fonts/google-noto-cjk/NotoSansCJK-Regular.ttc",
        "/usr/share/fonts/truetype/droid/DroidSansFallbackFull.ttf",
    });
    if (!cjk.empty()) fonts.push_back(cjk);
    // Then DejaVu Sans for symbols.
    std::string symbols = FirstReadable({
#ifdef __APPLE__
        "/System/Library/Fonts/Apple Symbols.ttf",
#endif
        "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf",
        "/usr/share/fonts/TTF/DejaVuSans.ttf",
        "/usr/share/fonts/dejavu-sans-fonts/DejaVuSans.ttf",
        "/usr/share/fonts/dejavu/DejaVuSans.ttf",
    });
    if (!symbols.empty()) fonts.push_back(symbols);
    return fonts;
}

std::string Platform_Utf8(const wchar_t* source)
{
    // wchar_t holds whole code points (UTF-32) here: encode each as 1 to 4 UTF-8 bytes.
    std::string out;
    for (const wchar_t* w = source; w && *w; w++)
    {
        uint32_t c = (uint32_t)*w;
        if (c < 0x80)
            out += (char)c;
        else if (c < 0x800)
        {
            out += (char)(0xC0 | (c >> 6));
            out += (char)(0x80 | (c & 0x3F));
        }
        else if (c < 0x10000)
        {
            out += (char)(0xE0 | (c >> 12));
            out += (char)(0x80 | ((c >> 6) & 0x3F));
            out += (char)(0x80 | (c & 0x3F));
        }
        else
        {
            out += (char)(0xF0 | (c >> 18));
            out += (char)(0x80 | ((c >> 12) & 0x3F));
            out += (char)(0x80 | ((c >> 6) & 0x3F));
            out += (char)(0x80 | (c & 0x3F));
        }
    }
    return out;
}

// Nanoseconds on the monotonic clock (never jumps with the wall clock).
static uint64_t MonotonicNs()
{
    timespec ts{};
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

uint64_t Platform_TickMs() { return MonotonicNs() / 1000000; }
uint64_t Platform_PerfCounter() { return MonotonicNs(); }

// CPU time this thread has used.
uint64_t Platform_ThreadCpuNs()
{
    timespec ts{};
    clock_gettime(CLOCK_THREAD_CPUTIME_ID, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

uint64_t Platform_PerfFrequency() { return 1000000000ull; }   // the counter is in nanoseconds

void Platform_SleepMs(uint32_t ms)
{
    timespec left{(time_t)(ms / 1000), (long)(ms % 1000) * 1000000L};
    // A signal cuts the sleep short: go on sleeping for what is left.
    while (nanosleep(&left, &left) != 0 && errno == EINTR) {}
}

void Thread_SetName(const char* label)
{
    // Linux allows 15 characters plus the terminator.
    char name[16];
    strncpy(name, label ? label : "", sizeof(name) - 1);
    name[sizeof(name) - 1] = 0;
#ifdef __APPLE__
    pthread_setname_np(name);   // (macOS: always the calling thread's)
#else
    pthread_setname_np(pthread_self(), name);
#endif
}

void Thread_SetPriority(ThreadPriority p)
{
#ifdef __APPLE__
    // macOS has no nice value per thread. A thread's quality-of-service class decides both how
    // soon it runs and on which kind of core: "user interactive" keeps it on the fast ones and
    // its timed waits exact, "utility" may use the slow ones. Needs no privileges.
    pthread_set_qos_class_self_np(p == ThreadPriority::TimeCritical ? QOS_CLASS_USER_INTERACTIVE : QOS_CLASS_UTILITY, 0);
    return;
#else
    // A nice value for this thread only; raising it needs privileges and otherwise just fails.
    setpriority(PRIO_PROCESS, (id_t)gettid(), p == ThreadPriority::TimeCritical ? -10 : 5);
#endif
}

// What PlatformEvent::impl points at: an auto-reset event.
struct EventState
{
    std::mutex m;
    std::condition_variable cv;
    bool set = false;
};

PlatformEvent::PlatformEvent() : impl(new EventState) {}
PlatformEvent::~PlatformEvent() { delete (EventState*)impl; }

void PlatformEvent::Set()
{
    EventState* e = (EventState*)impl;
    {
        std::lock_guard<std::mutex> lock(e->m);
        e->set = true;
    }
    e->cv.notify_one();   // (outside the lock, so the waiter can take it at once)
}

// Waits until the event is set or `ns` have passed (forever when `infinite`), then resets it.
static void WaitEvent(EventState* e, uint64_t ns, bool infinite)
{
    std::unique_lock<std::mutex> lock(e->m);
    if (infinite)
        e->cv.wait(lock, [e] { return e->set; });
    else
        e->cv.wait_for(lock, std::chrono::nanoseconds(ns), [e] { return e->set; });
    e->set = false;   // auto-reset, also after a timeout
}

void PlatformEvent::Wait(uint32_t ms)
{
    // 0xFFFFFFFF is INFINITE, as on Windows.
    if (ms == 0xFFFFFFFFu)
        WaitEvent((EventState*)impl, 0, true);
    else
        WaitEvent((EventState*)impl, (uint64_t)ms * 1000000ull, false);
}

void Platform_TimerThreadSetup()
{
    Thread_SetPriority(ThreadPriority::TimeCritical);
#ifndef __APPLE__   // (macOS: the thread's class above already asks for exact timers)
    // 1 ns of timer slack instead of the default 50 us, so timed waits wake on time.
    prctl(PR_SET_TIMERSLACK, 1UL, 0UL, 0UL, 0UL);
#endif
}

void Platform_TimerWait(PlatformEvent& wake, uint64_t hns)
{
    // hns is in 100 ns units; at most one second per call ("no deadline" comes as a huge value).
    uint64_t units = std::clamp<uint64_t>(hns, 10, 10000000);
    WaitEvent((EventState*)wake.impl, units * 100, false);
}

void* Platform_AllocPages(size_t bytes)
{
    // Fresh anonymous pages come zeroed.
    void* p = mmap(nullptr, bytes, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    return p == MAP_FAILED ? nullptr : p;
}

MsgResult Platform_MessageBox(const std::string& heading, const std::string& message, MsgButtons choices, MsgIcon symbol)
{
#ifdef __ANDROID__
    return Android_MessageBox(heading, message, choices, symbol);
#else
    // The buttons; each one's id is the MsgResult it stands for.
    std::vector<SDL_MessageBoxButtonData> buttons;
    switch (choices)
    {
    case MsgButtons::Ok:
        buttons.push_back({SDL_MESSAGEBOX_BUTTON_RETURNKEY_DEFAULT | SDL_MESSAGEBOX_BUTTON_ESCAPEKEY_DEFAULT, (int)MsgResult::Ok, "OK"});
        break;
    case MsgButtons::OkCancel:
        buttons.push_back({SDL_MESSAGEBOX_BUTTON_RETURNKEY_DEFAULT, (int)MsgResult::Ok, "OK"});
        buttons.push_back({SDL_MESSAGEBOX_BUTTON_ESCAPEKEY_DEFAULT, (int)MsgResult::Cancel, "Cancel"});
        break;
    case MsgButtons::YesNoCancel:
        buttons.push_back({SDL_MESSAGEBOX_BUTTON_RETURNKEY_DEFAULT, (int)MsgResult::Yes, "Yes"});
        buttons.push_back({0, (int)MsgResult::No, "No"});
        buttons.push_back({SDL_MESSAGEBOX_BUTTON_ESCAPEKEY_DEFAULT, (int)MsgResult::Cancel, "Cancel"});
        break;
    }
    SDL_MessageBoxFlags flags = symbol == MsgIcon::Error      ? SDL_MESSAGEBOX_ERROR
                                : symbol == MsgIcon::Question ? SDL_MESSAGEBOX_WARNING
                                                          : SDL_MESSAGEBOX_INFORMATION;
    SDL_MessageBoxData data{};
    data.flags = flags;
    data.title = heading.c_str();
    data.message = message.c_str();
    data.numbuttons = (int)buttons.size();
    data.buttons = buttons.data();
    int pressed = -1;
    if (!SDL_ShowMessageBox(&data, &pressed))
    {
        LOG_WARN("a message box could not be shown ({}); its text was: {}", SDL_GetError(), message);
        return choices == MsgButtons::Ok ? MsgResult::Ok : MsgResult::Cancel;
    }
    if (pressed < 0) return MsgResult::Cancel;   // closed without a button
    return (MsgResult)pressed;
#endif
}

void Platform_ErrorBox(const std::string& title, const std::string& text)
{
#ifdef __ANDROID__
    Android_MessageBox(title, text, MsgButtons::Ok, MsgIcon::Error);
#else
    // If even SDL can't show it, the terminal gets the text.
    if (!SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, title.c_str(), text.c_str(), nullptr))
        fprintf(stderr, "%s: %s\n", title.c_str(), text.c_str());
#endif
}

bool Platform_ChildInFront(PlatformChild*) { return false; }
void Platform_ChildClose(PlatformChild* child) { kill(-child->pid, SIGTERM); }

// Direct USB access is done with WinUSB, which only exists on Windows. On Linux and macOS the GameCube
// controller adapter is reached through hidraw instead (platform/hid.h), so these stubs find
// no devices.
#include "../usb.h"
std::vector<UsbDeviceInfo> Usb_Enumerate(uint16_t, uint16_t) { return {}; }
bool Usb_HasUsbDk() { return false; }
UsbDevice* Usb_Open(const std::string&) { return nullptr; }
void Usb_Close(UsbDevice*) {}
bool Usb_Write(UsbDevice*, const uint8_t*, size_t) { return false; }
int Usb_Read(UsbDevice*, uint8_t*, size_t, int) { return -1; }
