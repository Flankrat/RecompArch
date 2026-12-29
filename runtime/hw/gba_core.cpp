// Copyright 2021 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
//
// The integrated GBA (gba_core.h): a Game Boy Advance emulated with mGBA.
// Modified for RecompArch from Dolphin (commit 44f6a70), Source/Core/Core/HW/GBACore.cpp (HW::GBA::Core):
// - left out: save states, NetPlay, the Game Boy Player, e-Reader cards, ROMs inside archives, importing and exporting saves;
// - RecompArch's: the queue and thread the GBA's work is done on, the picture kept for the renderer, the sound into audio_out.h,
//   saves through gba_save.h, the paths, a ROM that can't be opened or a save that can't be used only logged, a jump of the
//   console's time base taken over instead of emulated, and the ports' GBAs (GbaCores).
#include "gba_core.h"
#include "gba_save.h"
#include "../audio/audio_out.h"
#include "../config.h"
#include "../cpu/cpu.h"
#include "../log.h"
#include "../platform/platform.h"

#include <algorithm>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <filesystem>
#include <mutex>
#include <thread>

#ifdef RECOMP_HAS_MGBA

#include <mgba-util/vfs.h>
#include <mgba/core/core.h>
#include <mgba/core/interface.h>
#include <mgba/core/log.h>
#include <mgba/core/timing.h>
#if !defined(_WIN32)
#define USE_PTHREADS   // (mCoreSync's Mutex / Condition, as Dolphin includes it)
#endif
#include <mgba/core/sync.h>
#undef USE_PTHREADS
#include <mgba/gb/interface.h>
#include <mgba/gba/interface.h>
#include <mgba/internal/gb/gb.h>
#include <mgba/internal/gba/gba.h>
#include <mgba/internal/gba/sio.h>

namespace fs = std::filesystem;

namespace
{
// a path as UTF-8 text (mGBA opens files by their UTF-8 names)
std::string U8(const fs::path& p)
{
    const std::u8string u = p.u8string();
    return std::string(u.begin(), u.end());
}

// mGBA's own log, off (as Dolphin's)
mLogger s_stubLogger = { [](mLogger*, int, mLogLevel, const char*, va_list) {}, nullptr };

constexpr size_t kAudioBufferSize = 512;

// libmGBA doesn't give the right frequency for some Game Boy models (Dolphin's GetCoreFrequency)
uint32_t CoreFrequency(mCore* core)
{
    return core->platform(core) == mPLATFORM_GBA ? GBA_ARM7TDMI_FREQUENCY : CGB_SM83_FREQUENCY;
}

// The ROM a port plays (config.ini [GBA] rom1..4), opened read-only; nullptr: none, or not one
// mGBA can run
VFile* OpenROM(const std::string& path)
{
    VFile* vf = VFileOpen(path.c_str(), O_RDONLY);
    if (!vf) return nullptr;
    if (mCoreIsCompatible(vf) == mPLATFORM_NONE)
    {
        vf->close(vf);
        return nullptr;
    }
    vf->seek(vf, 0, SEEK_SET);
    return vf;
}
}   // namespace

struct GbaCore::Impl
{
    // mGBA's link cable driver for this GBA: it says whether the GBA has switched its serial
    // port to the GameCube's "JOY bus" mode (Dolphin's SIODriver)
    struct SIODriver : GBASIODriver
    {
        Impl* impl;
    };
    // mGBA's sound and picture-size callbacks (Dolphin's AVStream)
    struct AVStream : mAVStream
    {
        Impl* impl;
    };

    const int port;
    bool started = false;
    std::string romPath, savePath, title;
    mCore* core = nullptr;
    mCoreSync sync{};
    mTimingEvent event{};
    bool waitingForEvent = false;
    SIODriver sio{};
    AVStream stream{};
    std::vector<uint32_t> video;
    uint32_t audioRate = 32768;

    uint64_t lastTicks = 0, ticksRemainder = 0;   // the console time the GBA has reached
    uint16_t keys = 0;
    bool linkEnabled = false;

    // the command being sent, and its answer (filled by the GBA's thread)
    uint64_t commandTransferTime = 0;
    GBASIOJOYCommand command{};
    uint8_t joyBuffer[5] = {};
    uint8_t responseSize = 0;
    bool commandPending = false;
    std::mutex responseLock;
    std::condition_variable responseReady;

    // The GBA's work, done in order on its own thread (Dolphin's WorkQueueThread)
    enum class EventType { TimeSync, RunCommand };
    struct SyncEvent { EventType type; uint16_t keys; uint64_t until; };
    std::thread thread;
    std::mutex qLock;
    std::condition_variable qCond, qIdle;
    std::deque<SyncEvent> queue;
    bool busy = false, quit = false;

    // the latest picture, for the renderer
    std::mutex frameLock;
    std::vector<uint8_t> frame;
    uint32_t frameW = 0, frameH = 0;
    uint64_t frameSerial = 0;

    explicit Impl(int p) : port(p)
    {
        mLogSetDefaultLogger(&s_stubLogger);
        MutexInit(&sync.videoFrameMutex);
        ConditionInit(&sync.videoFrameAvailableCond);
        ConditionInit(&sync.videoFrameRequiredCond);
        ConditionInit(&sync.audioRequiredCond);
        MutexInit(&sync.audioBufferMutex);
    }
    ~Impl()
    {
        Stop();
        MutexDeinit(&sync.videoFrameMutex);
        ConditionDeinit(&sync.videoFrameAvailableCond);
        ConditionDeinit(&sync.videoFrameRequiredCond);
        ConditionDeinit(&sync.audioRequiredCond);
        MutexDeinit(&sync.audioBufferMutex);
    }

    static fs::path BiosPath()
    {
        if (!g_config.gbaBios.empty()) return fs::u8path(g_config.gbaBios);
        return Platform_UserDir() / "gba" / "gba_bios.bin";   // (Dolphin's GBA/gba_bios.bin)
    }

    // <user>/gba/saves/<ROM's name>-<port>.sav (Dolphin's GetSavePath, saves kept apart)
    std::string SavePath() const
    {
        fs::path dir = Platform_UserDir() / "gba" / "saves";
        std::error_code ec;
        fs::create_directories(dir, ec);
        return U8(dir / (U8(fs::u8path(romPath).stem()) + "-" + std::to_string(port + 1) + ".sav"));
    }

    bool Start(uint64_t now)
    {
        if (started) return false;
        VFile* rom = nullptr;
        romPath = g_config.gbaRom[port];
        if (!romPath.empty())
        {
            rom = OpenROM(romPath);
            if (!rom)
            {
                LOG_WARN("GBA{}: can't open the ROM {}", port + 1, romPath);
                romPath.clear();
            }
        }
        core = rom ? mCoreFindVF(rom) : mCoreCreate(mPLATFORM_GBA);
        if (!core)
        {
            LOG_WARN("GBA{}: mGBA couldn't make a core", port + 1);
            if (rom) rom->close(rom);
            return false;
        }
        core->init(core);
        // (Dolphin's settings for the core)
        mCoreInitConfig(core, "recomparch");
        mCoreConfigSetValue(&core->config, "idleOptimization", "detect");
        mCoreConfigSetIntValue(&core->config, "useBios", 0);
        mCoreConfigSetIntValue(&core->config, "skipBios", 0);
        mCoreConfigSetValue(&core->config, "gb.model", "DMG");
        mCoreConfigSetValue(&core->config, "sgb.model", "DMG");
        mCoreConfigSetValue(&core->config, "cgb.model", "CGB");
        mCoreConfigSetValue(&core->config, "cgb.hybridModel", "CGB");
        mCoreConfigSetValue(&core->config, "cgb.sgbModel", "CGB");
        mCoreConfigSetIntValue(&core->config, "gb.colors", GB_COLORS_CGB);

        // the BIOS: a GBA with no cartridge needs it to take the program the GameCube sends
        if (core->platform(core) == mPLATFORM_GBA)
        {
            const fs::path bios = BiosPath();
            VFile* vf = VFileOpen(U8(bios).c_str(), O_RDONLY);
            if (!vf || !core->loadBIOS(core, vf, 0))
            {
                if (vf) vf->close(vf);
                LOG_WARN("GBA{}: no GBA BIOS at {} (a GBA without a cartridge needs it to boot)", port + 1, U8(bios));
            }
        }
        if (rom)
        {
            if (!core->loadROM(core, rom))
            {
                LOG_WARN("GBA{}: mGBA couldn't load the ROM {}", port + 1, romPath);
                rom->close(rom);
                Teardown();
                return false;
            }
            mGameInfo info;
            core->getGameInfo(core, &info);
            title = info.title;
            savePath = SavePath();
            // (not mGBA's own way to open it: on a full disk that ends the program, gba_save.h)
            VFile* sv = GbaSave_Open(fs::u8path(savePath), [who = port + 1, path = savePath](bool written) {
                if (written) LOG_INFO("GBA{}: the save {} is written again", who, path);
                else LOG_WARN("GBA{}: the save {} can't be written (is the disk full?); the game goes on, and it is tried again at the next save", who, path);
            }, [who = port + 1](const SaveFileFound& s) {
                if (s.state == SaveFileFound::NotUsed) LOG_WARN("GBA{}: a save couldn't be put in its place last time, and the save was changed since; it is kept as {}", who, U8(s.file));
                else LOG_WARN("GBA{}: another program had the save {} open last time; the newer one is used now", who, U8(s.save));
            });
            if (!sv || !core->loadSave(core, sv))
            {
                if (sv) sv->close(sv);
                LOG_WARN("GBA{}: can't use the save {}", port + 1, savePath);
            }
        }
        lastTicks = now;
        ticksRemainder = 0;
        keys = 0;
        SetSIODriver();
        SetAVStream();
        SetVideoBuffer();
        core->setAudioBufferSize(core, kAudioBufferSize);
        AddCallbacks();
        SetupEvent();
        core->setSync(core, &sync);
        core->reset(core);
        started = true;
        SetVideoBuffer();   // (the size after reset)
        quit = false;
        thread = std::thread([this] { Loop(); });
        LOG_INFO("GBA{}: started ({}{})", port + 1, romPath.empty() ? "no cartridge" : "cartridge " + title,
                 savePath.empty() ? "" : ", save " + savePath);
        return true;
    }

    void Teardown()
    {
        if (core)
        {
            mCoreConfigDeinit(&core->config);
            core->deinit(core);
            core = nullptr;
        }
    }

    void Stop()
    {
        {
            std::lock_guard g(qLock);
            quit = true;
        }
        qCond.notify_all();
        if (thread.joinable()) thread.join();
        Teardown();
        started = false;
        romPath.clear();
        savePath.clear();
        title.clear();
        std::lock_guard g(frameLock);
        frame.clear();
    }

    void SetSIODriver()
    {
        if (core->platform(core) != mPLATFORM_GBA) return;
        sio.impl = this;
        sio.init = [](GBASIODriver*) { return true; };
        sio.deinit = [](GBASIODriver* d) { static_cast<SIODriver*>(d)->impl->linkEnabled = false; };
        sio.reset = [](GBASIODriver* d) { static_cast<SIODriver*>(d)->impl->linkEnabled = false; };
        sio.setMode = [](GBASIODriver* d, GBASIOMode mode) { static_cast<SIODriver*>(d)->impl->linkEnabled = mode == GBA_SIO_JOYBUS; };
        sio.handlesMode = [](GBASIODriver*, GBASIOMode mode) { return mode == GBA_SIO_JOYBUS; };
        sio.connectedDevices = [](GBASIODriver*) { return 1; };
        GBASIOSetDriver(&static_cast<::GBA*>(core->board)->sio, &sio);
    }

    void SetVideoBuffer()
    {
        unsigned w = 0, h = 0;
        core->currentVideoSize(core, &w, &h);
        video.assign((size_t)w * h, 0);
        core->setVideoBuffer(core, video.data(), w);
    }

    // the GBA's sound, into the program's (audio_out.h), as Dolphin reads it into its mixer
    void ReadAudio(mAudioBuffer* buffer)
    {
        int16_t samples[kAudioBufferSize];
        const size_t frames = kAudioBufferSize / std::max<unsigned>(buffer->channels, 1);
        for (;;)
        {
            const size_t n = mAudioBufferRead(buffer, samples, frames);
            if (n == 0) break;
            AudioOut_PushGBA(port, samples, (uint32_t)n, audioRate);
        }
    }

    void SetAVStream()
    {
        std::memset(static_cast<mAVStream*>(&stream), 0, sizeof(mAVStream));
        stream.impl = this;
        stream.videoDimensionsChanged = [](mAVStream* s, unsigned, unsigned) { static_cast<AVStream*>(s)->impl->SetVideoBuffer(); };
        stream.audioRateChanged = [](mAVStream* s, unsigned rate) {
            Impl* i = static_cast<AVStream*>(s)->impl;
            i->ReadAudio(i->core->getAudioBuffer(i->core));
            i->audioRate = rate;
        };
        stream.postAudioBuffer = [](mAVStream* s, mAudioBuffer* b) { static_cast<AVStream*>(s)->impl->ReadAudio(b); };
        core->setAVStream(core, &stream);
        audioRate = core->audioSampleRate(core);
    }

    void AddCallbacks()
    {
        mCoreCallbacks cb{};
        cb.context = this;
        cb.keysRead = [](void* ctx) {
            Impl* i = static_cast<Impl*>(ctx);
            i->core->setKeys(i->core, i->keys);
        };
        // a picture done: kept for the renderer, as RGBA (mGBA's colours are R, G, B, unused)
        cb.videoFrameEnded = [](void* ctx) {
            Impl* i = static_cast<Impl*>(ctx);
            unsigned w = 0, h = 0;
            i->core->currentVideoSize(i->core, &w, &h);
            std::lock_guard g(i->frameLock);
            i->frame.resize((size_t)w * h * 4);
            const uint8_t* src = reinterpret_cast<const uint8_t*>(i->video.data());
            for (size_t p = 0; p < (size_t)w * h; p++)
            {
                i->frame[p * 4 + 0] = src[p * 4 + 0];
                i->frame[p * 4 + 1] = src[p * 4 + 1];
                i->frame[p * 4 + 2] = src[p * 4 + 2];
                i->frame[p * 4 + 3] = 0xFF;
            }
            i->frameW = w;
            i->frameH = h;
            i->frameSerial++;
        };
        core->addCoreCallbacks(core, &cb);
    }

    // the event that ends a run: the GBA has reached the console's time
    void SetupEvent()
    {
        event.context = this;
        event.name = "RecompArch Sync";
        event.callback = [](mTiming*, void* ctx, uint32_t) { static_cast<Impl*>(ctx)->waitingForEvent = false; };
        event.priority = 0x80;
    }

    // ---- the GBA's thread

    void Push(SyncEvent e)
    {
        {
            std::lock_guard g(qLock);
            queue.push_back(e);
        }
        qCond.notify_one();
    }

    void Loop()
    {
        for (;;)
        {
            SyncEvent e;
            {
                std::unique_lock g(qLock);
                busy = false;
                qIdle.notify_all();
                qCond.wait(g, [&] { return quit || !queue.empty(); });
                if (quit) return;
                e = queue.front();
                queue.pop_front();
                busy = true;
            }
            Handle(e);
        }
    }

    void Flush()
    {
        std::unique_lock g(qLock);
        qIdle.wait(g, [&] { return quit || (queue.empty() && !busy); });
    }

    // Dolphin's HandleEvent: run to the console's time; a command is answered there, and the GBA
    // runs on for the time the transfer takes
    void Handle(const SyncEvent& e)
    {
        keys = e.keys;
        RunUntil(e.until);
        if (e.type != EventType::RunCommand) return;
        uint8_t size = 0;
        if (linkEnabled) size = (uint8_t)GBASIOJOYSendCommand(&sio, command, joyBuffer);
        {
            std::lock_guard g(responseLock);
            responseSize = size;
            commandPending = false;
        }
        responseReady.notify_one();
        RunUntil(lastTicks + commandTransferTime);
    }

    // runs the GBA until it has reached the console's time (timebase ticks), carrying what's
    // left of a GBA cycle over to the next run (Dolphin's RunUntil)
    void RunUntil(uint64_t ticks)
    {
        // The game set the console's time base (OSSetTime: a jump of years, either way): the GBA
        // takes the new time as its own instead of emulating the gap (Dolphin's clock, which is
        // never set, has no such jumps)
        const int64_t gap = (int64_t)(ticks - lastTicks);
        if (gap > (int64_t)TB_FREQ || gap < -(int64_t)TB_FREQ)
        {
            lastTicks = ticks;
            ticksRemainder = 0;
            return;
        }
        if (gap <= 0) return;
        const uint64_t tbFreq = TB_FREQ;
        const uint32_t coreFreq = CoreFrequency(core);
        mTimingSchedule(core->timing, &event, (int32_t)((ticks - lastTicks) * coreFreq / tbFreq));
        waitingForEvent = true;
        const int32_t begin = mTimingCurrentTime(core->timing);
        while (waitingForEvent) core->runLoop(core);
        const int32_t end = mTimingCurrentTime(core->timing);
        const uint64_t d = (uint64_t)(end - begin) * tbFreq + ticksRemainder;
        lastTicks += d / coreFreq;
        ticksRemainder = d % coreFreq;
    }
};

GbaCore::GbaCore(int port) : m(std::make_unique<Impl>(port)) {}
GbaCore::~GbaCore() = default;
bool GbaCore::Start(uint64_t now) { return m->Start(now); }
void GbaCore::Stop() { m->Stop(); }
bool GbaCore::IsStarted() const { return m->started; }
void GbaCore::Flush() { m->Flush(); }

void GbaCore::Reset()
{
    m->Flush();
    if (m->started) m->core->reset(m->core);
}

void GbaCore::SyncJoybus(uint64_t now, uint16_t keys) { m->Push({ Impl::EventType::TimeSync, keys, now }); }

void GbaCore::SendJoybusCommand(uint64_t now, uint64_t transferTime, const uint8_t* buf, uint16_t keys)
{
    if (!m->started) return;
    m->commandTransferTime = transferTime;
    m->command = (GBASIOJOYCommand)buf[0];
    std::memcpy(m->joyBuffer, buf + 1, 5);   // (the bytes after the command, as Dolphin)
    {
        std::lock_guard g(m->responseLock);
        m->commandPending = true;
    }
    m->Push({ Impl::EventType::RunCommand, keys, now });
}

int GbaCore::GetJoybusResponse(uint8_t* out)
{
    if (!m->started) return 0;
    std::unique_lock g(m->responseLock);
    m->responseReady.wait(g, [&] { return !m->commandPending; });
    std::memcpy(out, m->joyBuffer, m->responseSize);
    return m->responseSize;
}

// ---- the ports' GBAs

namespace
{
std::mutex s_coresLock;
std::unique_ptr<GbaCore> s_cores[4];
}

GbaCore* GbaCores::Get(int port, uint64_t now)
{
    port &= 3;
    std::lock_guard g(s_coresLock);
    if (!s_cores[port])
    {
        auto c = std::make_unique<GbaCore>(port);
        if (!c->Start(now)) return nullptr;
        s_cores[port] = std::move(c);
    }
    return s_cores[port].get();
}

void GbaCores::Stop(int port)
{
    std::unique_ptr<GbaCore> c;
    {
        std::lock_guard g(s_coresLock);
        c = std::move(s_cores[port & 3]);
    }
    c.reset();   // (stops its thread; mGBA writes the save as the game saves)
}

bool GbaCores::Frames(std::vector<Frame>& frames)
{
    frames.clear();
    std::lock_guard g(s_coresLock);
    for (int p = 0; p < 4; p++)
    {
        if (!s_cores[p]) continue;
        GbaCore::Impl& i = *s_cores[p]->Internals();
        std::lock_guard fg(i.frameLock);
        if (i.frame.empty()) continue;
        frames.push_back({ p, i.frameW, i.frameH, i.frame, i.frameSerial });
    }
    return !frames.empty();
}

#else   // no mGBA in this build

struct GbaCore::Impl {};
GbaCore::GbaCore(int) {}
GbaCore::~GbaCore() = default;
bool GbaCore::Start(uint64_t) { return false; }
void GbaCore::Stop() {}
void GbaCore::Reset() {}
bool GbaCore::IsStarted() const { return false; }
void GbaCore::SyncJoybus(uint64_t, uint16_t) {}
void GbaCore::SendJoybusCommand(uint64_t, uint64_t, const uint8_t*, uint16_t) {}
int GbaCore::GetJoybusResponse(uint8_t*) { return 0; }
void GbaCore::Flush() {}

GbaCore* GbaCores::Get(int port, uint64_t)
{
    static bool told = false;
    if (!told) LOG_WARN("GBA{}: this build has no integrated GBA (mGBA)", port + 1);
    told = true;
    return nullptr;
}
void GbaCores::Stop(int) {}
bool GbaCores::Frames(std::vector<Frame>& frames)
{
    frames.clear();
    return false;
}

#endif
