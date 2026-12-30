// SPDX-License-Identifier: GPL-3.0-or-later
// The Nintendo 3DS as a console family (../family/family.h): a library beside the program. The console's
// system, graphics and sound are Azahar's (our clean copy of it, recomparch-azahar: no keys, no files of the
// console), the processor is ours (system/compiled_cpu.h) with the game's own library (n3ds_library.h).
// Without a library that fits, a program runs in Azahar's interpreter.
//
// Both screens are one picture of 400x480: the top one above, the bottom one centred under it.
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <format>
#include <fstream>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#ifdef _WIN32
#include <windows.h>
#include <process.h>
#else
#include <dlfcn.h>
#include <pthread.h>
#endif

#include "common/file_util.h"
#include "common/logging/backend.h"
#include "common/logging/filter.h"
#include "common/param_package.h"
#include "common/settings.h"
#include "core/core.h"
#include "core/core_timing.h"
#include "core/dumping/backend.h"
#include "core/frontend/applets/default_applets.h"
#include "core/frontend/applets/swkbd.h"
#include "core/frontend/emu_window.h"
#include "core/frontend/input.h"
#include "core/hle/kernel/kernel.h"
#include "core/hle/kernel/process.h"
#include "core/hle/service/apt/applet_manager.h"
#include "core/hle/service/service.h"
#include "core/recomparch/missing_part.h"
#include "core/recomparch/processor.h"
#include "core/recomparch/saving.h"
#include "video_core/gpu.h"
#include "video_core/renderer_software/renderer_software.h"
#ifdef ENABLE_VULKAN
#include "video_core/renderer_vulkan/vk_instance.h"
#endif

#include "family/family.h"
#include "platform/save_gate.h"
#include "platform/utf8_path.h"
#include "n3ds/loader/n3ds_program.h"
#include "n3ds/loader/sha256.h"
#include "n3ds/n3ds_library.h"
#include "n3ds/n3ds_settings.h"
#include "n3ds/system/compiled_cpu.h"
#include "n3ds/system/console_end.h"
#include "n3ds/system/family_rules.h"
#include "n3ds/system/missing_services.h"
#include "n3ds/system/system_archives.h"
#include "n3ds/system/unfinished_folder.h"

namespace fs = std::filesystem;
using Clock = std::chrono::steady_clock;

namespace
{
using n3ds::kBottomLeft, n3ds::kBottomWidth, n3ds::kHeight, n3ds::kScreenHeight, n3ds::kTopWidth, n3ds::kWidth;
constexpr uint32_t kSoundRate = 32728;      // what the console's sound processor puts out
}   // namespace

struct RaGame
{
    const RaHost* host = nullptr;
    std::string file, user, logs, cache;
    ArmCode code;
    bool compiled = false;                  // `code` holds this program
    std::atomic<bool> paused{ false }, running{ false }, stopping{ false }, over{ false };
    std::atomic<bool> atOnce{ false };      // (with stopping:) not even a save is waited for
    bool saved = false;                     // under lock: the program is over and its saves are settled; the console is only switched off yet
    n3ds::StuckRule stuck;
    std::atomic<uint32_t> percent{ 0 };     // of the console's speed, over the last second
    std::mutex lock;
    std::condition_variable changed;
    std::thread::id thread;                 // the console's
    bool here() const { return std::this_thread::get_id() == thread; }
};

namespace
{
int Stop(RaGame* game);
RaGame* s_game = nullptr;                   // one per process

void Say(RaLogLevel level, const std::string& text) { s_game->host->log(s_game->host, level, "3ds", text.c_str()); }
void Tell(const char* title, const std::string& text)
{
    Say(RA_LOG_WARN, std::format("{}: {}", title, text));
    s_game->host->notice(s_game->host, RA_NOTICE_WARNING, title, text.c_str());
}

// The saves are settled (after RecompArch::EndSaves): Stop needn't wait for what is left
void SavesAreThrough()
{
    std::lock_guard lock(s_game->lock);
    s_game->saved = true;
    s_game->changed.notify_all();
}

// Every end of the saves goes through here: the console's own, and Stop's when the console doesn't come back. What is finished goes to
// its place, all files of a save, before the program may end (platform/save_gate.h)
std::mutex s_savesLock;
void EndSaves(bool stopped)
{
    std::lock_guard g(s_savesLock);
    const SaveWriting writing;
    RecompArch::EndSaves(stopped);          // (a second time it does nothing)
}

// ------------------------------------------------------------------ the player's controls
// Everything below runs on the console's thread: Azahar asks each button for itself, hundreds of times a second
struct Controls
{
    RaPad pad{};
    bool touched = false;
    float touchX = 0, touchY = 0;           // 0..1 on the bottom screen
};

const Controls& Now()
{
    static Controls now;
    static Clock::time_point read;
    const Clock::time_point time = Clock::now();
    if (time - read < std::chrono::milliseconds(2)) return now;
    read = time;
    if (s_game->stuck.Now(time)) throw std::runtime_error("the program keeps the console's own software busy, and it didn't come back");
    const RaHost* host = s_game->host;
    now.pad = {};
    now.pad.struct_size = sizeof now.pad;
    if (host->pad(host, 0, &now.pad) != RA_OK || !now.pad.connected) now.pad = {};
    RaPointer pointer{};
    pointer.struct_size = sizeof pointer;
    const bool pressedBefore = now.touched;
    now.touched = false;
    if (host->pointer(host, 0, &pointer) == RA_OK)
    {
        float x, y;
        const bool on = pointer.valid && n3ds::OnBottomScreen(pointer.x, pointer.y, x, y);
        // (a finger that slides off the screen stays at its edge until it is lifted)
        if ((pointer.buttons & 1) && (on || (pressedBefore && pointer.valid)))
        {
            now.touched = true;
            now.touchX = std::clamp(x, 0.0f, 0.999f);
            now.touchY = std::clamp(y, 0.0f, 0.999f);
        }
    }
    else if (now.pad.buttons & 0x0080)      // no pointer in this host: the right stick says where, pressing it touches
    {
        now.touched = true;
        now.touchX = std::clamp(0.5f + now.pad.rx / 65536.0f, 0.0f, 0.999f);
        now.touchY = std::clamp(0.5f - now.pad.ry / 65536.0f, 0.0f, 0.999f);
    }
    return now;
}

bool Held(int button)
{
    using namespace Settings::NativeButton;
    constexpr int kTriggerDown = 64;
    // (by where they lie: the 3DS's A is on the right, where the host's pad has B)
    static const struct { int button; uint16_t host; } kButtons[] = {
        { A, 0x2000 }, { B, 0x1000 }, { X, 0x8000 }, { Y, 0x4000 }, { Up, 0x0001 }, { Down, 0x0002 }, { Left, 0x0004 }, { Right, 0x0008 },
        { L, 0x0100 }, { R, 0x0200 }, { Start, 0x0010 }, { Select, 0x0020 } };
    const RaPad& pad = Now().pad;
    if (button == ZL) return pad.lt > kTriggerDown;
    if (button == ZR) return pad.rt > kTriggerDown;
    for (const auto& b : kButtons)
        if (b.button == button) return pad.buttons & b.host;
    return false;                           // (HOME and POWER: what they open isn't here)
}

class HostButton final : public Input::ButtonDevice
{
public:
    explicit HostButton(int button) : m_button(button) {}
    bool GetStatus() const override { return Held(m_button); }

private:
    int m_button;
};
class HostStick final : public Input::AnalogDevice
{
public:
    explicit HostStick(bool right) : m_right(right) {}
    std::tuple<float, float> GetStatus() const override
    {
        const Controls& now = Now();
        if (m_right && (now.pad.buttons & 0x0080)) return { 0.0f, 0.0f };   // (it is the finger: Now)
        const float x = (m_right ? now.pad.rx : now.pad.lx) / 32768.0f, y = (m_right ? now.pad.ry : now.pad.ly) / 32768.0f;
        const float length = std::sqrt(x * x + y * y);
        return length > 1 ? std::tuple(x / length, y / length) : std::tuple(x, y);
    }

private:
    bool m_right;
};
class HostTouch final : public Input::TouchDevice
{
public:
    std::tuple<float, float, bool> GetStatus() const override
    {
        const Controls& now = Now();
        return { now.touchX, now.touchY, now.touched };
    }
};
template <class Device, class Make> class Devices final : public Input::Factory<Device>
{
public:
    explicit Devices(Make make) : m_make(make) {}
    std::unique_ptr<Device> Create(const Common::ParamPackage& params) override { return m_make(params); }

private:
    Make m_make;
};
template <class Device, class Make> void Register(Make make) { Input::RegisterFactory<Device>("host", std::make_shared<Devices<Device, Make>>(make)); }

void ConnectControls()
{
    Register<Input::ButtonDevice>([](const Common::ParamPackage& p) { return std::make_unique<HostButton>(p.Get("button", -1)); });
    Register<Input::AnalogDevice>([](const Common::ParamPackage& p) { return std::make_unique<HostStick>(p.Get("stick", 0) != 0); });
    Register<Input::TouchDevice>([](const Common::ParamPackage&) { return std::make_unique<HostTouch>(); });
    auto& profile = Settings::values.current_input_profile;
    for (int i = 0; i < Settings::NativeButton::NumButtons; i++) profile.buttons[i] = std::format("engine:host,button:{}", i);
    for (int i = 0; i < Settings::NativeAnalog::NumAnalogs; i++) profile.analogs[i] = std::format("engine:host,stick:{}", i);
    profile.touch_device = "engine:host";
    profile.use_touch_from_button = false;
}

// ------------------------------------------------------------------ pictures
// One of the console's screens into the picture. Azahar's info names its sides the console's way: `height` is
// how wide the picture is (800 in the top screen's fine mode), `width` how high, with rows nobody sees first
void CopyScreen(const SwRenderer::ScreenInfo& from, std::vector<uint8_t>& to, uint32_t left, uint32_t top, uint32_t width)
{
    if (from.width < kScreenHeight || !from.height || from.pixels.size() < (size_t)from.width * from.height * 4) return;
    for (uint32_t y = 0; y < kScreenHeight; y++)
    {
        const uint8_t* row = from.pixels.data() + (size_t)(from.width - kScreenHeight + y) * from.height * 4;
        uint8_t* out = to.data() + ((size_t)(top + y) * kWidth + left) * 4;
        for (uint32_t x = 0; x < width; x++, out += 4)
        {
            const uint8_t* pixel = row + (size_t)(x * from.height / width) * 4;
            out[0] = pixel[2];
            out[1] = pixel[1];
            out[2] = pixel[0];
            out[3] = 0xFF;
        }
    }
}

// The graphics card's renderer lays both screens out by itself (Azahar's default layout is the one above) and hands
// each picture over in memory, from a thread of its own; the processor's leaves them in its ScreenInfo
class Window final : public Frontend::EmuWindow
{
public:
    explicit Window(uint32_t scale) : m_picture((size_t)kWidth * kHeight * 4)
    {
        UpdateCurrentFramebufferLayout(kWidth * scale, kHeight * scale);
        // For tests: RECOMP_N3DS_PICTURE=<seconds>:<file> writes the first picture from that time of the console's on (PPM)
        if (const char* text = std::getenv("RECOMP_N3DS_PICTURE"))
            if (const char* colon = std::strchr(text, ':')) m_writeAt = std::atof(text), m_writeTo = colon + 1;
    }
    void Ready()
    {
        m_start = Core::System::GetInstance().CoreTiming().GetGlobalTicks();
        m_ready = true;
    }

    // Azahar calls this once per picture, on the console's thread
    void PollEvents() override
    {
        if (!m_ready) return;
        if (const auto* renderer = dynamic_cast<SwRenderer::RendererSoftware*>(&Core::System::GetInstance().GPU().Renderer()))
        {
            for (size_t i = 0; i < m_picture.size(); i += 4) std::memcpy(&m_picture[i], "\0\0\0\xFF", 4);
            CopyScreen(renderer->Screen(VideoCore::ScreenId::TopLeft), m_picture, 0, 0, kTopWidth);
            CopyScreen(renderer->Screen(VideoCore::ScreenId::Bottom), m_picture, kBottomLeft, kScreenHeight, kBottomWidth);
            TakeFrame(m_picture.data(), kWidth, kHeight);
        }
        m_seconds = (double)(Core::System::GetInstance().CoreTiming().GetGlobalTicks() - m_start) / BASE_CLOCK_RATE_ARM11;
        if (s_game->paused)
        {
            std::unique_lock lock(s_game->lock);
            s_game->changed.wait(lock, [] { return !s_game->paused || s_game->stopping; });
            m_since = {};
        }
        Measure();
    }
    void TakeFrame(const u8* pixels, u32 width, u32 height) override
    {
        RaFrame frame{};
        frame.struct_size = sizeof frame;
        frame.kind = RA_FRAME_CPU_BGRA8;
        frame.width = width;
        frame.height = height;
        frame.aspect = (float)kWidth / kHeight;
        frame.pixels = pixels;
        frame.pitch = width * 4;
        frame.done_us = (uint64_t)std::chrono::duration_cast<std::chrono::microseconds>(Clock::now().time_since_epoch()).count();
        s_game->host->present(s_game->host, &frame);
        if (!m_writeTo.empty() && m_seconds >= m_writeAt) Write(pixels, width, height);
    }
    void MakeCurrent() override {}
    void DoneCurrent() override {}

private:
    void Write(const u8* pixels, u32 width, u32 height)
    {
        std::string rows;
        rows.reserve((size_t)width * height * 3);
        for (size_t i = 0; i < (size_t)width * height * 4; i += 4)
            for (int c = 2; c >= 0; c--) rows += (char)pixels[i + c];
        std::ofstream(PathFromUtf8(m_writeTo), std::ios::binary) << "P6\n" << width << ' ' << height << "\n255\n" << rows;
        m_writeTo.clear();
    }
    void Measure()
    {
        const Clock::time_point now = Clock::now();
        const s64 ticks = Core::System::GetInstance().CoreTiming().GetGlobalTicks();
        const double real = std::chrono::duration<double>(now - m_since).count();
        if (m_since != Clock::time_point{} && real < 1) return;
        if (m_since != Clock::time_point{} && ticks > m_ticks)
            s_game->percent = (uint32_t)std::lround((double)(ticks - m_ticks) / BASE_CLOCK_RATE_ARM11 / real * 100);
        m_since = now;
        m_ticks = ticks;
    }

    std::vector<uint8_t> m_picture;
    bool m_ready = false;
    std::string m_writeTo;
    double m_writeAt = 0;
    std::atomic<double> m_seconds{ 0 };     // of the console's time, at the last picture
    Clock::time_point m_since;
    s64 m_ticks = 0, m_start = 0;
};

// ------------------------------------------------------------------ sound
// Azahar hands every sample of its mix to whoever records a video: that is us, and the host plays it
class Sound final : public VideoDumper::Backend
{
public:
    void AddAudioSample(const std::array<s16, 2>& sample) override
    {
        m_samples.push_back(sample[0]);
        m_samples.push_back(sample[1]);
        if (m_samples.size() < 2 * 160) return;     // (the sound processor's own block, about 5 ms)
        RaAudioBlock block{};
        block.struct_size = sizeof block;
        block.format = RA_SAMPLES_S16;
        block.samples = m_samples.data();
        block.frames = (uint32_t)(m_samples.size() / 2);
        block.channels = 2;
        block.rate = kSoundRate;
        s_game->host->audio_push(s_game->host, &block);
        m_samples.clear();
    }
    void AddAudioFrame(AudioCore::StereoFrame16) override {}
    void AddVideoFrame(VideoDumper::VideoFrame) override {}
    bool StartDumping(const std::string&, const Layout::FramebufferLayout&) override { return true; }
    void StopDumping() override {}
    bool IsDumping() const override { return true; }
    Layout::FramebufferLayout GetLayout() const override { return {}; }

private:
    std::vector<s16> m_samples;
};

// ------------------------------------------------------------------ the game's library
const N3dsHost kHost = { n3ds::code::LoadSlow, n3ds::code::StoreSlow, n3ds::code::SystemCall, n3ds::code::VfpVector,
                         [](ArmCtx* c, uint32_t instruction, uint32_t address) { n3ds::code::Undefined(c, instruction, address); } };

// "" when the program's code is in game.code, else why not
std::string UseLibrary(const char* path, const n3ds::Program& program, ArmCode& code)
{
    if (!path || !*path) return "there is no library for it";
#ifdef _WIN32
    const HMODULE loaded = LoadLibraryW(fs::absolute(PathFromUtf8(path)).c_str());
    const auto get = (N3dsLibraryGetFn)(loaded ? (void*)GetProcAddress(loaded, N3DS_LIBRARY_GET_NAME) : nullptr);
#else
    void* const loaded = dlopen(fs::absolute(PathFromUtf8(path)).c_str(), RTLD_NOW | RTLD_LOCAL);
    const auto get = (N3dsLibraryGetFn)(loaded ? dlsym(loaded, N3DS_LIBRARY_GET_NAME) : nullptr);
#endif
    if (!get) return std::format("its library ({}) can't be opened", path);
    const N3dsLibrary* library = get(kN3dsLibraryAbi, &kHost);
    if (const std::string why = n3ds::WhyNot(library, program); !why.empty()) return why;
    n3ds::Arm11_Prepare(code);
    code.Add(*library->program);
    return "";
}

// ------------------------------------------------------------------ the console's small helpers
// The keyboard. The player can't type yet, so it answers by itself, with something the program accepts: a name, or
// digits. A program may refuse an answer with a message and ask again: then the next one. When none is left, it is
// told that the player cancelled, and if it has no such button, the program ends with a sentence.
class Keyboard final : public Frontend::SoftwareKeyboard
{
public:
    void Execute(const Frontend::KeyboardConfig& asked) override
    {
        SoftwareKeyboard::Execute(asked);
        if (!m_refused) m_next = 0;
        m_refused = false;
        const std::vector<std::string> answers = Answers();
        const uint8_t ok = asked.button_config == Frontend::ButtonConfig::None ? 0 : (uint8_t)asked.button_config;
        for (; m_next < answers.size(); m_next++)
        {
            // (the checks are Finalize's; without a button that means OK it doesn't make them)
            if (ValidateInput(answers[m_next]) != Frontend::ValidationError::None) continue;
            if (Finalize(answers[m_next], ok) != Frontend::ValidationError::None) continue;
            Tell("The program asked for text", std::format("RecompArch has no keyboard for it yet and answered \"{}\".", answers[m_next]));
            m_next++;
            return;
        }
        if (asked.button_config == Frontend::ButtonConfig::Dual || asked.button_config == Frontend::ButtonConfig::Triple)
        {
            Tell("The program asked for text", "RecompArch has no keyboard for it yet and cancelled.");
            Finalize("", 0);
            return;
        }
        Tell("The game stopped", "The program needs text that only a player can type, and RecompArch has no keyboard for it yet.");
        Finalize("", 0);
        Core::System::GetInstance().RequestShutdown();
    }
    void ShowError(const std::string& error) override
    {
        Say(RA_LOG_INFO, std::format("the program refused the text: {}", error));
        m_refused = true;
    }

private:
    std::vector<std::string> Answers() const
    {
        const size_t most = config.max_text_length;
        const bool number = config.type == Frontend::KeyboardType::NumPad;
        std::vector<std::string> out;
        for (const char* text : { "Player", "Player One" })
            if (!number) out.push_back(std::string(text).substr(0, most));
        // (the full length: a program may want just that many)
        std::string letters, digits;
        for (size_t i = 0; i < std::min<size_t>(most, 256); i++) letters += "Player"[i % 6], digits += (char)('1' + i % 9);
        if (number) out.push_back("1");
        out.push_back(number ? digits : letters);
        out.push_back(number ? std::string(std::min<size_t>(most, 256), '0') : digits);
        out.push_back("");
        return out;
    }

    size_t m_next = 0;          // which answer comes next
    bool m_refused = false;     // the program didn't take the last one
};

void PartIsMissing(const RecompArch::MissingPart& part)
{
    using Service::APT::AppletId;
    if (!part.applet_id)
        return Tell("The game stopped", std::format("The program started another one ({:016X}) that isn't there.", part.title_id));
    static const std::pair<AppletId, const char*> kNames[] = {
        { AppletId::Camera, "camera" }, { AppletId::FriendList, "friend list" }, { AppletId::GameNotes, "game notes" },
        { AppletId::InternetBrowser, "internet browser" }, { AppletId::InstructionManual, "manual" }, { AppletId::Notifications, "notifications" },
        { AppletId::Miiverse, "Miiverse" }, { AppletId::MiiversePost, "Miiverse" } };
    std::string name = std::format("program {:03X}", part.applet_id);
    for (const auto& [id, text] : kNames)
        if ((uint32_t)id == part.applet_id) name = text;
    if (part.applet_id == (uint32_t)AppletId::HomeMenu) return Say(RA_LOG_INFO, "the program went back to the HOME menu: it ends");
    Tell("The game stopped", std::format("The program opened the console's {}, which RecompArch does not have.", name));
}

// ------------------------------------------------------------------ the console's life
std::string Sentence(Core::System::ResultStatus status, const std::string& details)
{
    using enum Core::System::ResultStatus;
    switch (status)
    {
    case ErrorLoader_ErrorEncrypted: return "This file is encrypted. RecompArch only plays files that are readable as they are.";
    case ErrorLoader_ErrorGbaTitle: return "This is a Game Boy Advance game in a 3DS package. RecompArch plays the game's own .gba file.";
    case ErrorGetLoader:
    case ErrorLoader:
    case ErrorLoader_ErrorInvalidFormat: return "This file is not a program for the Nintendo 3DS, or it is damaged.";
    case ErrorN3DSApplication: return "This program needs a New Nintendo 3DS.";
    case ErrorSystemFiles: return std::format("The program needs a part of the console's own software that RecompArch does not have{}.",
                                              details.empty() ? "" : std::format(" ({})", details));
    default: return std::format("The console stopped with error {}{}.", (int)status, details.empty() ? "" : std::format(": {}", details));
    }
}

// Homebrew that plays sound (libctru's ndspInit) wants a file with the sound processor's program on the memory card and
// doesn't start without one. Azahar does that processor's work itself and only looks at the file's form. So the card
// gets a file of that form (the public layout of a "DSP1" container) with nothing in it but 256 zero bytes and their
// hash: no program of the console's. A file the player has put there stays. Games bring their own.
void PutSoundStandIn(const std::string& user)
{
    const fs::path file = PathFromUtf8(user) / "sdmc" / "3ds" / "dspfirm.cdc";
    std::error_code e;
    if (fs::exists(file, e)) return;
    constexpr uint32_t kHead = 0x300, kBody = 256;
    std::vector<uint8_t> bytes(kHead + kBody);
    const auto put = [&](size_t at, uint32_t value) { std::memcpy(&bytes[at], &value, 4); };
    std::memcpy(&bytes[0x100], "DSP1", 4);      // (before it: room for a signature, empty)
    put(0x104, kHead + kBody);
    put(0x108, 0xFFFF);                         // which memory it may use: all
    bytes[0x10E] = 1;                           // one piece:
    put(0x120, kHead);                          // where it is in the file, to where, how long, what kind (0: program)
    put(0x128, kBody);
    const auto hash = n3ds::Sha256::Of(&bytes[kHead], kBody);
    std::copy(hash.begin(), hash.end(), &bytes[0x130]);
    fs::create_directories(file.parent_path(), e);
    RecompArch::WriteWhole(PathToUtf8(file), bytes.data(), bytes.size());
}

// The player's choice; tests can make it with an environment variable
std::string Setting(const char* key, const char* variable, const char* otherwise)
{
    if (const char* value = std::getenv(variable)) return value;
    const char* value = s_game->host->setting(s_game->host, key);
    return value && *value ? value : otherwise;
}

#ifdef ENABLE_VULKAN
// Azahar's drawing asks a window what kind it is, and it wants none
class NoWindow final : public Frontend::EmuWindow
{
    void PollEvents() override {}
    void MakeCurrent() override {}
    void DoneCurrent() override {}
};

// Whether Azahar can really start on this card. Its renderer goes on without a device when it can't make one, and ends the
// program at the first use, so it is made once here, the same way, and given back
bool CardStarts(uint32_t index, const std::string& name)
{
    try
    {
        NoWindow window;
        const Vulkan::Instance test(window, index);
        if (test.GetDevice()) return true;
        Say(RA_LOG_WARN, std::format("{}: it lacks something that the 3DS's graphics need", name));
    }
    catch (const std::exception& e)
    {
        Say(RA_LOG_WARN, std::format("{}: {}", name, e.what()));
    }
    return false;
}
#endif

// Whether a graphics card can draw for Azahar, and which one: the hub's own, if it can, else the first that can
bool CardDraws()
{
#ifdef ENABLE_VULKAN
    if (Setting("n3ds.renderer", "RECOMP_N3DS_RENDERER", "auto") == "processor") return false;
    try
    {
        const Vulkan::Instance vulkan(false, false);
        const auto cards = vulkan.GetPhysicalDevices();
        std::vector<std::string> luids;
        for (const auto& card : cards)
        {
            const bool asks = card.getProperties().apiVersion >= VK_API_VERSION_1_1;
            const auto id = asks ? card.getProperties2<vk::PhysicalDeviceProperties2, vk::PhysicalDeviceIDProperties>().get<vk::PhysicalDeviceIDProperties>()
                                 : vk::PhysicalDeviceIDProperties{};
            uint8_t luid[8];
            std::memcpy(luid, id.deviceLUID.data(), sizeof luid);
            luids.push_back(id.deviceLUIDValid ? n3ds::LuidText(luid) : "");
        }
        for (const uint32_t i : n3ds::CardOrder(luids, s_game->host->setting(s_game->host, "adapter_luid")))
        {
            const auto card = cards[i].getProperties();
            const std::string name = std::format("{} (Vulkan {}.{})", card.deviceName.data(), VK_VERSION_MAJOR(card.apiVersion), VK_VERSION_MINOR(card.apiVersion));
            if (!CardStarts(i, name)) continue;
            Settings::values.physical_device = i;
            Say(RA_LOG_INFO, std::format("graphics card: {}", name));
            return true;
        }
        Say(RA_LOG_WARN, "no graphics card here can draw the 3DS's graphics");
    }
    catch (const std::exception& e)
    {
        Say(RA_LOG_WARN, std::format("no graphics card for the 3DS's graphics: {}", e.what()));
    }
#endif
    return false;
}

// Azahar's settings, as far as a player's differ from its defaults. -> the picture's size, in the console's own
uint32_t ChooseSettings()
{
    auto& v = Settings::values;
    v.instant_debug_log.SetValue(true);     // (its own log thread loses lines when the process ends)
    const bool card = CardDraws();
    const uint32_t scale = card ? std::clamp((uint32_t)std::atoi(Setting("n3ds.scale", "RECOMP_N3DS_SCALE", "2").c_str()), 1u, 8u) : 1;
    v.graphics_api = card ? Settings::GraphicsAPI::Vulkan : Settings::GraphicsAPI::Software;
    v.resolution_factor = scale;
    if (!card) Say(RA_LOG_WARN, "the processor draws: most games are far too slow that way");
    v.output_type = AudioCore::SinkType::Null;      // (Sound above has the samples)
    v.input_type = AudioCore::InputType::Null;
    // For measuring: RECOMP_N3DS_SPEED=0 runs as fast as it can, 200 at twice the console's speed
    if (const char* speed = std::getenv("RECOMP_N3DS_SPEED")) v.frame_limit = std::clamp(std::atof(speed), 0.0, 1000.0);
    for (const auto& module : Service::service_module_map) v.lle_modules.emplace(module.name, false);
    ConnectControls();
    return scale;
}

void StartLog()
{
    FileUtil::SetUserPath(s_game->user);
    if (!s_game->cache.empty()) FileUtil::UpdateUserPath(FileUtil::UserPath::ShaderDir, s_game->cache);
    if (!s_game->logs.empty()) FileUtil::UpdateUserPath(FileUtil::UserPath::LogDir, s_game->logs);
    Common::Log::Initialize("n3ds_console.txt");
    Common::Log::Start();
    Common::Log::SetColorConsoleBackendEnabled(false);
    Common::Log::Filter filter;
    filter.ParseFilterString("*:Warning Debug.Emulated:Debug");
    if (const char* more = std::getenv("RECOMP_N3DS_LOG")) filter.ParseFilterString(more);     // (for developers: "Service.LDR:Info")
    Common::Log::SetGlobalFilter(filter);
}

void RunConsole()
{
    RaGame& game = *s_game;
    game.thread = std::this_thread::get_id();
    StartLog();
    const uint32_t scale = ChooseSettings();
    // What the program saves is written beside the old file and takes its place when it is whole (Azahar's
    // core/recomparch/saving.h). However this function ends, a save that isn't whole is thrown away then
    const n3ds::UnfinishedFolder unfinished(PathFromUtf8(game.user));
    if (unfinished.Path().empty()) Say(RA_LOG_WARN, "no folder for unfinished saves: they are written where they are");
    else if (std::lock_guard g(s_savesLock); true)
        RecompArch::StartSaves(PathToUtf8(unfinished.Path()), [](const std::string& text) { Tell("Saving failed", text); });
    RecompArch::ConsoleTime(std::chrono::microseconds(0));
    const struct EndOfSaves { ~EndOfSaves() { EndSaves(true); } } end;
    PutSoundStandIn(game.user);
    Core::System& system = Core::System::GetInstance();
    // (whoever ends the process with exit(), as the X library does when its server is gone: the console stops before
    // its parts are destroyed. Registered after the console was made, so it runs first. At once: what was made after
    // this line is destroyed already. A save that is only begun is thrown away, and the old one stays)
    std::atexit([] {
        if (s_game->over || s_game->here()) return;
        s_game->atOnce = true;
        const auto end = Clock::now() + std::chrono::seconds(4);
        Stop(s_game);
        // (Stop answers when the saves are through. Here the parts are destroyed next, so the console has to be off as well)
        std::unique_lock lock(s_game->lock);
        s_game->changed.wait_until(lock, end, [] { return s_game->over.load(); });
    });
    std::vector<std::shared_ptr<n3ds::CompiledCpu>> cores;
    // The console can start again, with this program or with another one, which must not run this one's code
    if (game.compiled)
        RecompArch::SetProcessorFactory(
            [&](Core::System& console, Memory::MemorySystem& memory, u32 id, std::shared_ptr<Core::Timing::Timer> timer)
            {
                static const ArmCode none;
                if (id == 0) cores.clear();
                cores.push_back(std::make_shared<n3ds::CompiledCpu>(console, memory, id, timer, FileUtil::GetCurrentRomPath() == game.file ? game.code : none));
                return cores.back();
            });
    Frontend::RegisterDefaultApplets(system);      // (the chooser of Miis answers with a made-up one)
    system.RegisterSoftwareKeyboard(std::make_shared<Keyboard>());
    RecompArch::SetMissingPartHandler(PartIsMissing);
    system.RegisterVideoDumper(std::make_shared<Sound>());
    // (called with false when the console's own services are there and the program isn't yet, at every start of the console)
    system.RegisterOnInitCallback([&system](bool before) {
        if (before) return;
        n3ds::AddMissingServices(system, [] {
            Tell("The program asked for the video decoder", "RecompArch doesn't have the New 3DS's video decoder. Films that need it aren't shown.");
        });
    });
    Window window(scale);
    // (left with an exception: the console is switched off before its window goes, else its parts look for the window when the
    // process ends. The saves come first: switching off closes the program's files, and a half one would count as finished)
    const struct Off
    {
        Core::System& system;
        ~Off()
        {
            if (!system.IsPoweredOn()) return;
            EndSaves(true);
            SavesAreThrough();
            try { system.Shutdown(); }
            catch (const std::exception& e) { Say(RA_LOG_WARN, std::format("switching off: {}", e.what())); }
        }
    } off{ system };
    auto status = system.Load(window, game.file);
    if (status != Core::System::ResultStatus::Success)
    {
        Tell("The game can't start", Sentence(status, system.GetStatusDetails()));
        return;
    }
    window.Ready();
    game.running = true;
    const auto began = Clock::now();
    const s64 startTicks = system.CoreTiming().GetGlobalTicks();
    s64 ticks = startTicks;
    const auto ended = [&]
    {
        const auto process = system.Kernel().GetCurrentProcess();
        return process && process->status == Kernel::ProcessStatus::Exited;
    };
    // (told to stop in the middle of a save: the program finishes it first, for two seconds at most. What
    // counts as finished goes by the console's time: a pause between two halves of a save doesn't make it whole)
    n3ds::StopRule rule;
    const auto stop = [&] { return rule.Now(game.stopping, game.atOnce, Clock::now(), RecompArch::MayStop); };
    while (status == Core::System::ResultStatus::Success && !stop() && !ended())
    {
        status = system.RunLoop();
        if (!system.IsPoweredOn()) continue;
        ticks = system.CoreTiming().GetGlobalTicks();
        RecompArch::ConsoleTime(system.CoreTiming().GetGlobalTimeUs());
    }
    const double seconds = std::chrono::duration<double>(Clock::now() - began).count();
    Say(RA_LOG_INFO, std::format("{} after {:.2f} s of the console's time, {:.2f} s here", game.stopping ? "stopped" : "the program ended",
                                 (double)(ticks - startTicks) / BASE_CLOCK_RATE_ARM11, seconds));
    for (const auto& core : cores)
    {
        std::string missed;
        for (const uint32_t a : core->Missed()) missed += std::format(" {:x}", a);
        const auto& n = core->Counts();
        if (n.compiled || n.interpreted)
            Say(RA_LOG_INFO, std::format("core {}: compiled {}, interpreted {}, handed over {}, not compiled:{}", core->GetID(), n.compiled, n.interpreted, n.handedOver,
                                         missed.empty() ? " nothing" : missed));
    }
    if (status != Core::System::ResultStatus::Success && status != Core::System::ResultStatus::ShutdownRequested)
        Tell("The game stopped", Sentence(status, system.GetStatusDetails()));
    EndSaves(n3ds::OldSavesStay(game.stopping, status));
    SavesAreThrough();
    system.Shutdown();
}

void Play()
{
    try
    {
        RunConsole();
    }
    catch (const std::exception& e)     // (the graphics driver's errors, mostly)
    {
        if (s_game->stopping) Say(RA_LOG_WARN, std::format("stopped in the middle: {}", e.what()));
        else
        Tell("The game stopped", std::format("The console stopped with an error: {}", e.what()));
    }
    std::lock_guard lock(s_game->lock);
    s_game->over = true;
    s_game->changed.notify_all();
}

// The console's thread. Compiled functions call each other on the host's stack, as deep as the program
// does on its own, so it gets a large one.
class ConsoleThread
{
public:
    bool Begin()
    {
        constexpr size_t kStack = 64 << 20;
#ifdef _WIN32
        m_thread = (HANDLE)_beginthreadex(nullptr, (unsigned)kStack, [](void*) -> unsigned { Play(); return 0; }, nullptr, STACK_SIZE_PARAM_IS_A_RESERVATION, nullptr);
        return m_thread != nullptr;
#else
        pthread_attr_t attributes;
        pthread_attr_init(&attributes);
        pthread_attr_setstacksize(&attributes, kStack);
        const int error = pthread_create(&m_thread, &attributes, [](void*) -> void* { Play(); return nullptr; }, nullptr);
        pthread_attr_destroy(&attributes);
        return !error;
#endif
    }
    void Join()
    {
#ifdef _WIN32
        WaitForSingleObject(m_thread, INFINITE);
        CloseHandle(m_thread);
#else
        pthread_join(m_thread, nullptr);
#endif
    }

private:
#ifdef _WIN32
    HANDLE m_thread = nullptr;
#else
    pthread_t m_thread{};
#endif
};

// The free replacements for the console's shared archives (tools/n3ds/system_font.py): RECOMP_N3DS_SYSTEM, else the
// folder console_files/n3ds beside this library
fs::path SystemFolder()
{
    if (const char* folder = std::getenv("RECOMP_N3DS_SYSTEM")) return PathFromUtf8(folder);
#ifdef _WIN32
    HMODULE me = nullptr;
    wchar_t name[32768];
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (const wchar_t*)&SystemFolder, &me);
    if (!GetModuleFileNameW(me, name, (DWORD)std::size(name))) return {};
    return fs::path(name).parent_path() / "console_files" / "n3ds";
#else
    Dl_info me{};
    if (!dladdr((const void*)&SystemFolder, &me) || !me.dli_fname) return {};
    return fs::absolute(me.dli_fname).parent_path() / "console_files" / "n3ds";
#endif
}

// ------------------------------------------------------------------ the table's functions
// ("3ds" from a recipe; the --family option gives the family's own name)
int Probe(const RaHost*, const RaGameInfo* info) { return info->console && (!std::strcmp(info->console, "3ds") || !std::strcmp(info->console, "n3ds")); }

std::string WithSlash(const fs::path& folder) { return PathToUtf8(folder) + "/"; }

RaGame* Open(const RaHost* host, const RaGameInfo* info, char* error, size_t errorSize)
{
    const auto fail = [&](const std::string& why) -> RaGame* {
        if (error && errorSize) std::snprintf(error, errorSize, "%s", why.c_str());
        delete s_game;
        s_game = nullptr;
        return nullptr;
    };
    if (s_game)
    {
        if (error && errorSize) std::snprintf(error, errorSize, "a Nintendo 3DS game is open already");
        return nullptr;
    }
    if (!info->disc_image || !*info->disc_image) return fail("there is no 3DS program to play");
    const fs::path file = PathFromUtf8(info->disc_image);
    n3ds::FileSource source(file);
    if (!source.IsOpen()) return fail("The program's file can't be opened.");
    n3ds::Program program;
    if (const n3ds::LoadResult result = n3ds::Load(source, program); !result) return fail(result.message);
    char folder[4096];
    if (host->path(host, RA_PATH_SAVES, folder, sizeof folder) != RA_OK) return fail("there is no folder for its saves");
    s_game = new RaGame;
    s_game->host = host;
    s_game->file = PathToUtf8(fs::absolute(file));
    s_game->user = WithSlash(PathFromUtf8(folder) / "3ds");
    if (host->path(host, RA_PATH_LOGS, folder, sizeof folder) == RA_OK) s_game->logs = WithSlash(PathFromUtf8(folder));
    if (host->path(host, RA_PATH_CACHE, folder, sizeof folder) == RA_OK) s_game->cache = WithSlash(PathFromUtf8(folder) / "3ds");
    const std::string why = UseLibrary(info->game_code_lib, program, s_game->code);
    s_game->compiled = why.empty();
    if (s_game->compiled) Say(RA_LOG_INFO, "the program's code is compiled");
    else Say(RA_LOG_WARN, std::format("the program runs in the interpreter: {}", why));
    host->crash_note(host, "3ds_code", s_game->compiled ? "compiled" : "interpreted");
    const fs::path system = SystemFolder();
    std::error_code e;
    if (fs::is_directory(system, e)) n3ds::UseSystemArchives(PathToUtf8(system));
    else Say(RA_LOG_WARN, std::format("no replacements for the console's font and other shared files in {}", PathShown(system)));
    return s_game;
}

// Until the program's end. The console has a thread of its own; this one is the window's.
int Start(RaGame* game)
{
    ConsoleThread console;
    if (!console.Begin()) return RA_ERR_FAILED;
    while (!game->over)
    {
#ifdef _WIN32
        MsgWaitForMultipleObjects(0, nullptr, FALSE, 10, QS_ALLINPUT);
        for (MSG message; PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE);)
        {
            if (message.message == WM_QUIT)
            {
                std::lock_guard lock(game->lock);   // (else the console may just be going to sleep, and miss it)
                game->stopping = true;
                game->changed.notify_all();
            }
            TranslateMessage(&message);
            DispatchMessageW(&message);
        }
#else
        std::unique_lock lock(game->lock);
        game->changed.wait(lock, [&] { return game->over.load(); });
#endif
    }
    console.Join();
    return RA_OK;
}
int Pause(RaGame* game, int paused)
{
    std::lock_guard lock(game->lock);
    game->paused = paused != 0;
    game->changed.notify_all();
    return RA_OK;
}
RaRunState State(RaGame* game)
{
    if (game->over || game->stopping) return RA_STATE_STOPPING;
    if (!game->running) return RA_STATE_STARTING;
    return game->paused ? RA_STATE_PAUSED : RA_STATE_RUNNING;
}
// Nothing is asked of the program: the console is switched off between two of its steps, and not in the middle of a
// save, if that ends soon (RunConsole). (The host ends the process 5 seconds after its own request.) Once the saves are
// settled the answer is yes. Switching off gets a second more: it puts the graphics card away, which can take the driver
// far longer on a full computer, and keeps the driver's compiled shaders for the next time. A program that hasn't begun
// (the driver can take seconds to start, too) has nothing to save, and doesn't begin any more
int Stop(RaGame* game)
{
    std::unique_lock lock(game->lock);
    game->stuck.Asked(Clock::now());
    game->stopping = true;
    game->changed.notify_all();
    if (game->changed.wait_for(lock, std::chrono::seconds(4), [&] { return game->saved || game->over || !game->running; }))
    {
        game->changed.wait_for(lock, std::chrono::seconds(1), [&] { return game->over.load(); });
        return RA_OK;
    }
    lock.unlock();
    // (the console hangs, and the program ends without it: what it had finished before that still goes to its place)
    if (!game->here()) EndSaves(true);
    return RA_ERR_FAILED;
}
int Status(RaGame* game, char* out, size_t size)
{
    std::snprintf(out, size, "speed %u %%", game->percent.load());
    return RA_OK;
}
}   // namespace

extern "C" RA_FAMILY_EXPORT const RaFamily* ra_family_get(uint32_t abi)
{
    static const RaFamily family = [] {
        RaFamily f{};
        f.struct_size = sizeof f;
        f.abi = RA_FAMILY_ABI;
        f.id = "n3ds";
        f.name = "Nintendo 3DS";
        f.settings = kRaN3dsSettings;
        f.setting_count = RA_N3DS_SETTING_COUNT;
        f.probe = Probe;
        f.open = Open;
        f.start = Start;
        f.pause = Pause;
        f.state = State;
        f.stop = Stop;
        f.status = Status;
        return f;
    }();
    return abi == RA_FAMILY_ABI ? &family : nullptr;
}
