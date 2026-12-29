/* SPDX-License-Identifier: GPL-3.0-or-later */
/* With n64_processor.cpp the only file that knows both ares (ISC, https://github.com/ares-emulator/ares) and the rest of RecompArch. */
#include "n64_console.h"
#include "n64_play.h"
#include "n64_processor.h"

#include <n64/n64.hpp>

#include <chrono>
#include <condition_variable>
#include <cstring>
#include <memory>
#include <mutex>

namespace N = ares::Nintendo64;

namespace
{
/* ares asks its surroundings for files, controllers and somewhere to put sound and picture: this is what answers. */
struct Host final : ares::Platform
{
    std::shared_ptr<nall::vfs::directory> game = std::make_shared<nall::vfs::directory>();
    std::shared_ptr<nall::vfs::directory> console = std::make_shared<nall::vfs::directory>();
    ares::Node::System root;
    n64core::Pad pads[4];
    bool motor[4] = {}, motor_ran[4] = {};
    std::mutex picture_lock;   /* (ares hands the picture over from a thread of its own) */
    std::condition_variable picture_came;
    uint64_t pictures = 0;     /* handed over so far */
    bool settled_pictures = false;
    n64core::Picture picture;
    std::vector<int16_t> sound;
    std::string text;
    std::string save_name;
    bool renderer_ready = false;
    std::function<void(const std::string&)> messages;

    std::shared_ptr<nall::vfs::directory> pak(ares::Node::Object node) override
    {
        return node->name() == "Nintendo 64" ? console : game;
    }
    void attach(ares::Node::Object node) override
    {
        if (auto stream = node->cast<ares::Node::Audio::Stream>()) stream->setResamplerFrequency(48000);
    }
    void audio(ares::Node::Audio::Stream stream) override
    {
        while (stream->pending())
        {
            double samples[2] = {};
            stream->read(samples);
            for (double s : samples) sound.push_back((int16_t)(std::min(1.0, std::max(-1.0, s)) * 32767.0));
        }
    }
    void video(ares::Node::Video::Screen, const u32* data, u32 pitch, u32 width, u32 height) override
    {
        std::lock_guard lock(picture_lock);
        picture.width = width;
        picture.height = height;
        picture.pixels.resize((size_t)width * height);
        for (u32 y = 0; y < height; y++)
            std::memcpy(&picture.pixels[(size_t)y * width], (const uint8_t*)data + (size_t)y * pitch, width * 4u);
        pictures++;
        picture_came.notify_all();
    }
    void log(ares::Node::Debugger::Tracer::Tracer, nall::string_view said) override
    {
        text.append(said.data(), said.size());
        if (text.size() > n64core::kLogMost) text.erase(0, text.size() - n64core::kLogMost / 2);   // (nobody may ever ask for it)
        if (messages) messages(std::string(said.data(), said.size()));
    }
    void input(ares::Node::Input::Input node) override
    {
        unsigned which = 0;
        for (auto up = node->parent().lock(); up; up = up->parent().lock())
            if (up->name().beginsWith("Controller Port ")) which = up->name().trimLeft("Controller Port ", 1L).natural() - 1;
        if (which >= 4) return;
        const n64core::Pad& pad = pads[which];
        const nall::string name = node->name();
        if (auto axis = node->cast<ares::Node::Input::Axis>())
        {
            if (name == "X-Axis") axis->setValue(pad.x * 32767 / 127);
            if (name == "Y-Axis") axis->setValue(-pad.y * 32767 / 127);
        }
        else if (auto rumble = node->cast<ares::Node::Input::Rumble>())
        {
            motor[which] = rumble->enable();
            motor_ran[which] |= motor[which];
        }
        else if (auto button = node->cast<ares::Node::Input::Button>())
        {
            const std::pair<const char*, bool> buttons[] = {
                { "A", pad.a }, { "B", pad.b }, { "Z", pad.z }, { "Start", pad.start }, { "L", pad.l }, { "R", pad.r },
                { "Up", pad.up }, { "Down", pad.down }, { "Left", pad.left }, { "Right", pad.right },
                { "C-Up", pad.c_up }, { "C-Down", pad.c_down }, { "C-Left", pad.c_left }, { "C-Right", pad.c_right } };
            for (const auto& [known, down] : buttons) if (name == known) button->setValue(down);
        }
    }
};
std::unique_ptr<Host> g_host;
std::unique_ptr<n64core::Processor> g_processor;   /* ours; none: ares's own runs the program */
/* The ninth bits of the memory, which only the drawing chip and the picture chip see. The renderer has them, if there is one */
uint8_t g_ninth_bits[8 * 1024 * 1024 / 2];

uint32_t Word(std::span<const uint8_t> d, size_t at)
{
    return (uint32_t)d[at] << 24 | (uint32_t)d[at + 1] << 16 | (uint32_t)d[at + 2] << 8 | d[at + 3];
}

/* The memory chips and the cartridge bus as the cartridge's loader leaves them (n64brew.dev: "Initial Program Load"). */
void MemoryReady(uint32_t bus_timing)
{
    N::ri.io.mode = 0xE;
    N::ri.io.config = 0x40;
    N::ri.io.currentLoaded = 1;
    N::ri.io.select = 0x14;
    N::ri.io.refresh = 0x63634;
    for (u32 n = 0; n < 4; n++)
    {
        auto& chip = N::rdram.chips[n];
        if (!chip.present) continue;
        chip.enable = 1;
        chip.deviceID = n * 2;
        chip.cci = 0x3F;       /* full current: reads are reliable */
        chip.writeDelay = 1;
    }
    N::rdram.updateMapping();
    N::pi.bsd1.latency = bus_timing & 0xFF;
    N::pi.bsd1.pulseWidth = bus_timing >> 8 & 0xFF;
    N::pi.bsd1.pageSize = bus_timing >> 16 & 0xF;
    N::pi.bsd1.releaseDuration = bus_timing >> 20 & 3;
}
void Reg(int n, uint32_t v) { N::cpu.ipu.r[n].u64 = (uint64_t)(int64_t)(int32_t)v; }

/* The console's start-up program has ended: its memory is locked and it watches the reset button. */
void StartUpDone()
{
    N::pif.state = N::PIF::Run;
    N::pif.io.romLockout = 1;
    N::pif.io.resetEnabled = 1;
    N::pif.joyInit();
    N::cpu.setControlRegister(12, 0x34000000);   /* kernel mode, both coprocessors on, no interrupt let in */
    Reg(29, 0xA4001FF0u);
    using IRQ = N::MI::IRQ;
    for (auto line : { IRQ::SP, IRQ::SI, IRQ::AI, IRQ::VI, IRQ::PI, IRQ::DP }) N::mi.lower(line);
}
}

namespace n64core
{
bool Start(std::span<const uint8_t> rom, const Options& options, std::string& error)
{
    if (g_host) Stop();
    if (rom.size() < 0x1008 || Word(rom, 0) >> 24 != 0x80) { error = "This is not a Nintendo 64 game file."; return false; }
    g_host = std::make_unique<Host>();
    Host& host = *g_host;
    ares::platform = &host;
    host.settled_pictures = options.settled_pictures;

    host.game->setAttribute("title", "game");
    host.game->setAttribute("region", options.pal ? "PAL" : "NTSC");
    host.game->append("program.rom", { rom.data(), rom.size() });
    const struct { SaveType type; const char* name; size_t size; } saves[] = {
        { SaveType::Eeprom4k, "save.eeprom", 512 }, { SaveType::Eeprom16k, "save.eeprom", 2048 },
        { SaveType::Sram, "save.ram", 32768 }, { SaveType::Sram3, "save.ram", 3 * 32768 }, { SaveType::Sram4, "save.ram", 4 * 32768 },
        { SaveType::Flash, "save.flash", 131072 } };
    for (const auto& s : saves)
    {
        if (s.type != options.save) continue;
        std::vector<uint8_t> data(s.size, 0xFF);
        std::copy_n(options.save_data.begin(), std::min(s.size, options.save_data.size()), data.begin());
        host.save_name = s.name;
        host.game->append(s.name, { data.data(), data.size() });
        if (s.type == SaveType::Flash) host.game->setAttribute("flash/model", "MX29L1100");
    }
    N::option("Enable GPU acceleration", options.renderer ? "true" : "false");
    N::option("Quality", options.scale >= 4 ? "UHD" : options.scale >= 2 ? "HD" : "SD");
    N::option("Supersampling", "false");
    N::option("Expansion Pak", options.expansion_pak ? "true" : "false");
    N::option("Recompiler", options.live_recompiler ? "true" : "false");
    N::rsp.recompiler.enabled = N::rsp.recompiler.enabled || options.live_signal_processor;
    N::option("Deterministic Entropy", "true");
    if (!N::load(host.root, options.pal ? "[Nintendo] Nintendo 64 (PAL)" : "[Nintendo] Nintendo 64 (NTSC)"))
    {
        error = "The Nintendo 64 part could not be set up.";
        Stop();
        return false;
    }
    if (auto port = host.root->find<ares::Node::Port>("Cartridge Slot")) { port->allocate(); port->connect(); }
    for (unsigned n = 0; n < std::min(options.pads, 4u); n++)
        if (auto port = host.root->find<ares::Node::Port>({ "Controller Port ", 1 + n })) 
        {
            port->allocate("Gamepad");
            port->connect();
            auto pak = options.rumble_paks ? port->scan<ares::Node::Port>("Pak") : nullptr;
            if (pak && pak->allocate("Rumble Pak")) pak->connect();
        }
    for (auto& tracer : host.root->find<ares::Node::Debugger::Tracer::Notification>())
        if (tracer->name() == "ISViewer") tracer->setTerminal(true);
    host.root->power(false);
    N::vi.inactiveCounter = 0;   /* (ares keeps this one; the first picture would come at another time) */

    if (options.own_processor) g_processor = std::make_unique<Processor>(options.code);
    static const char kLibdragon[] = "Libdragon IPL3";
    StartAt at = options.start;
    if (at == StartAt::Auto)
        at = std::search(rom.begin() + 0x40, rom.begin() + 0x1000, kLibdragon, kLibdragon + sizeof kLibdragon - 1) != rom.begin() + 0x1000
            ? StartAt::Loader : StartAt::Game;
    StartUpDone();
    if (at == StartAt::Loader)
    {
        for (uint32_t i = 0; i < 0x1000; i += 4) N::rsp.dmem.write<N::Word>(i, Word(rom, i));
        Reg(11, 0xA4000040u);
        Reg(20, options.pal ? 0 : 1);
        Reg(31, 0xA4001550u);
        N::cpu.pipeline.setPc(0xFFFFFFFFA4000040ull);
        return true;
    }
    MemoryReady(Word(rom, 0));
    const uint32_t entry = options.entry ? options.entry : Word(rom, 8), to = entry & 0x1FFFFFFF;
    /* (straight into the chips: the renderer, which keeps their ninth bits, starts with the first picture) */
    N::Memory::Writable& memory_chips = N::rdram.ram;
    const uint32_t memory = options.expansion_pak ? 0x800000 : 0x400000;
    for (uint32_t i = 0; i < 0x100000 && 0x1000 + i + 4 <= rom.size() && to + i + 4 <= memory; i += 4)
        memory_chips.write<N::Word>(to + i, Word(rom, 0x1000 + i));
    const std::pair<uint32_t, uint32_t> facts[] = { { 0x300, options.pal ? 0u : 1u }, { 0x304, 0 }, { 0x308, 0xB0000000u },
                                                    { 0x30C, 0 }, { 0x310, 0 }, { 0x314, 0 }, { 0x318, memory } };
    for (const auto& [address, value] : facts) memory_chips.write<N::Word>(address, value);
    N::cpu.pipeline.setPc((uint64_t)(int64_t)(int32_t)entry);
    return true;
}
void Stop()
{
    if (!g_host) return;
    g_processor.reset();
    if (g_host->root) { g_host->root->unload(); g_host->root.reset(); }
    ares::platform = nullptr;
    g_host.reset();
}
void RunFrame()
{
    if (!g_host || !g_host->root) return;
    if (!g_host->renderer_ready)         /* ares starts its renderer before the first picture; this lets it, without running anything */
    {
        N::vi.refreshed = true;
        g_host->root->run();
        if (!N::rdram.hidden.data) N::rdram.hidden.data = g_ninth_bits;
        g_host->renderer_ready = true;
    }
    std::unique_lock lock(g_host->picture_lock);
    const uint64_t before = g_host->pictures;
    lock.unlock();
    bool came = true;
    if (g_processor) came = g_processor->RunFrame();
    else g_host->root->run();
    if (!g_host->settled_pictures || !came || !N::vi.active()) return;   /* (the picture chip is off: nothing is handed over) */
    lock.lock();
    g_host->picture_came.wait_for(lock, std::chrono::seconds(5), [&] { return g_host->pictures != before; });
}
bool Renders() { return g_host && N::vulkan.implementation; }
uint64_t Instructions() { return g_processor ? g_processor->Instructions() : 0; }
uint64_t Interpreted() { return g_processor ? g_processor->Interpreted() : 0; }
std::vector<Load> Missed() { return g_processor ? g_processor->Missed() : std::vector<Load>{}; }
void SetPad(unsigned port, const Pad& pad) { if (g_host && port < 4) g_host->pads[port] = pad; }
bool Rumbles(unsigned port)
{
    if (!g_host || port >= 4) return false;
    return std::exchange(g_host->motor_ran[port], g_host->motor[port]);
}
Picture TakePicture()
{
    if (!g_host) return {};
    std::lock_guard lock(g_host->picture_lock);
    return g_host->picture;
}
std::vector<int16_t> TakeSound(unsigned& rate)
{
    rate = 48000;
    return g_host ? std::exchange(g_host->sound, {}) : std::vector<int16_t>{};
}
std::vector<uint8_t> Save()
{
    if (!g_host || g_host->save_name.empty()) return {};
    g_host->root->save();
    auto file = g_host->game->read(g_host->save_name.c_str());
    std::vector<uint8_t> out(file ? file->size() : 0);
    if (file) { file->seek(0); file->read({ out.data(), out.size() }); }
    return out;
}
uint64_t SaveMark()
{
    if (!g_host || g_host->save_name.empty()) return 0;
    uint64_t h = 14695981039346656037ull;
    auto add = [&](const auto& memory) {
        for (uint32_t i = 0; memory.data && i + 8 <= memory.size; i += 8)
        {
            uint64_t w = 0;
            std::memcpy(&w, memory.data + i, 8);
            h = (h ^ w) * 1099511628211ull;
            h ^= h >> 29;
        }
    };
    add(N::cartridge.ram);
    add(N::cartridge.eeprom);
    add(N::cartridge.flash);
    return h;
}
std::string TakeLog() { return g_host ? std::exchange(g_host->text, {}) : std::string{}; }
void SetMessages(std::function<void(const std::string&)> to) { if (g_host) g_host->messages = std::move(to); }

CpuState Cpu()
{
    CpuState s{};
    if (g_processor && g_processor->Cpu())
    {
        N64Registers r;
        n64_play_registers(g_processor->Cpu(), &r);
        s.pc = r.pc;
        s.hi = r.hi;
        s.lo = r.lo;
        for (int i = 0; i < 32; i++) { s.r[i] = r.r[i]; s.f[i] = r.f[i]; }
        s.status = (uint32_t)r.cop0[12];
        s.cause = (uint32_t)r.cop0[13];
        s.epc = r.cop0[14];
        s.fcr31 = r.fcr31;
        return s;
    }
    auto& c = N::cpu;
    s.pc = c.ipu.pc;
    s.hi = c.ipu.hi.u64;
    s.lo = c.ipu.lo.u64;
    for (int i = 0; i < 32; i++) { s.r[i] = c.ipu.r[i].u64; s.f[i] = c.fpu.r[i].u64; }
    s.status = (uint32_t)c.getControlRegister(12);
    s.cause = (uint32_t)c.getControlRegister(13);
    s.epc = c.getControlRegister(14);
    s.fcr31 = c.getControlRegisterFPU(31);
    return s;
}
bool ReadMemory(uint32_t address, uint8_t* out, size_t size)
{
    if (!g_host) return false;
    for (size_t i = 0; i < size; i++) out[i] = (uint8_t)N::cpu.readDebug<N::Byte>((uint64_t)(int64_t)(int32_t)(address + (uint32_t)i));
    return true;
}
}
