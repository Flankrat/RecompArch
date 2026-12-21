// SPDX-License-Identifier: GPL-3.0-or-later
// FIFO recordings (fifo_record.h).
#include "fifo_record.h"
#include "gx_state.h"
#include "gx_stats.h"
#include "../kernel/memory.h"
#include "../log.h"
#include "../region.h"
#include "../install/releases.h"
#include "../platform/platform.h"

#include <zlib.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <thread>
#include <vector>

std::unique_lock<std::mutex> GX_SyncGPU();
void GX_PendingCommands(std::vector<uint8_t>& out);
void GX_PlayCommands(const uint8_t* b, size_t n);
uint8_t* Render_TMEM(size_t& size);
extern int32_t g_tevKonst[4][4];

namespace
{
constexpr char kMagic[8] = { 'R', 'A', 'F', 'I', 'F', 'O', '1', 0 };
constexpr uint32_t kVersion = 1;
constexpr uint32_t kPage = 4096;
// The RAM the GP can read: MEM1 at physical 0, the Wii's MEM2 at 0x10000000 (a GameCube
// game's MEM2 stays zero: no page of it is ever recorded after the first)
struct Range { uint32_t phys, size; };
constexpr Range kRam[] = { { 0, MEM1_SIZE }, { 0x10000000, MEM2_SIZE } };

// What the GP's state record holds, in this order
struct StateRecord
{
    GXState gx;
    int32_t konst[4][4];
};

// ------------------------------------------------------------------ recording
std::mutex s_lock;
FILE* s_file = nullptr;
std::filesystem::path s_path;
std::vector<uint8_t> s_shadow;     // RAM as the last 'M' records left it (MEM1 then MEM2)
std::vector<uint8_t> s_commands;   // this frame's commands so far
int s_framesLeft = 0;              // frames still to record (0: until stopped)
int s_framesDone = 0;
uint64_t s_bytes = 0;              // written to the file
// asked for from other threads (the hotkey, the command line), done at a frame's start
std::atomic<int> s_request{ 0 };   // 1 start, 2 stop
std::filesystem::path s_requestPath;
int s_requestFrames = 0;
int s_startAt = -1;                // --fifo-record: the frame it starts at
uint32_t s_frameCount = 0;

// One record: its type, the payload's size, the compressed size and the compressed bytes
void WriteRecord(char type, const uint8_t* data, size_t n)
{
    uLongf comp = n ? compressBound((uLong)n) : 0;
    std::vector<uint8_t> out(comp);
    if (n && compress2(out.data(), &comp, data, (uLong)n, 1) != Z_OK) comp = 0;   // (level 1: quick)
    uint32_t hdr[2] = { (uint32_t)n, (uint32_t)comp };
    fwrite(&type, 1, 1, s_file);
    fwrite(hdr, 4, 2, s_file);
    if (comp) fwrite(out.data(), 1, comp, s_file);
    s_bytes += 9 + comp;
}

// The RAM pages that differ from the shadow copy (all of them for the first), as 'M'
// records of up to 1024 pages (4 MiB) each, and the shadow updated
void WriteChangedPages(bool all)
{
    std::vector<uint8_t> batch;
    size_t shadowOff = 0;
    for (const Range& r : kRam)
    {
        const uint8_t* ram = PhysPtr(r.phys);
        for (uint32_t off = 0; off < r.size; off += kPage, shadowOff += kPage)
        {
            uint8_t* shadow = s_shadow.data() + shadowOff;
            if (!all && memcmp(shadow, ram + off, kPage) == 0) continue;
            memcpy(shadow, ram + off, kPage);
            uint32_t phys = r.phys + off;
            batch.insert(batch.end(), (const uint8_t*)&phys, (const uint8_t*)&phys + 4);
            batch.insert(batch.end(), shadow, shadow + kPage);
            if (batch.size() >= 1024 * (kPage + 4))
            {
                WriteRecord('M', batch.data(), batch.size());
                batch.clear();
            }
        }
    }
    if (!batch.empty()) WriteRecord('M', batch.data(), batch.size());
}

void Close()
{
    if (!s_file) return;
    fclose(s_file);
    s_file = nullptr;
    g_fifoRecording = false;
    s_commands.clear();
    s_commands.shrink_to_fit();
    s_shadow.clear();
    s_shadow.shrink_to_fit();
    LOG_INFO("FIFO recording: {} frames, {:.1f} MB saved to {}", s_framesDone, s_bytes / 1048576.0, s_path.string());
}

void Open(const std::filesystem::path& path, int frames)
{
    std::error_code ec;
    if (path.has_parent_path()) std::filesystem::create_directories(path.parent_path(), ec);
#ifdef _WIN32
    s_file = _wfopen(path.c_str(), L"wb");
#else
    s_file = fopen(path.c_str(), "wb");
#endif
    if (!s_file)
    {
        LOG_WARN("FIFO recording: cannot write {}", path.string());
        return;
    }
    s_path = path;
    s_framesLeft = frames;
    s_framesDone = 0;
    s_bytes = 0;
    fwrite(kMagic, 1, 8, s_file);
    fwrite(&kVersion, 4, 1, s_file);
    char id[16] = {};
    std::string gameId = Region_Selected() ? Region_Current().gameId : "";
    memcpy(id, gameId.data(), std::min<size_t>(gameId.size(), 16));
    fwrite(id, 1, 16, s_file);
    s_bytes = 28;
    // the GP's state and what it hasn't run yet, with nothing new coming in meanwhile (this is
    // the CPU thread, the only one that sends it commands)
    {
        auto lk = GX_SyncGPU();
        std::vector<uint8_t> state(sizeof(StateRecord));
        StateRecord* st = (StateRecord*)state.data();
        st->gx = g_gx;
        memcpy(st->konst, g_tevKonst, sizeof(st->konst));
        size_t tmemSize = 0;
        uint8_t* tmem = Render_TMEM(tmemSize);
        state.insert(state.end(), tmem, tmem + tmemSize);
        WriteRecord('S', state.data(), state.size());
        GX_PendingCommands(s_commands);
    }
    size_t ramSize = 0;
    for (const Range& r : kRam) ramSize += r.size;
    s_shadow.assign(ramSize, 0);
    WriteChangedPages(true);
    fflush(s_file);
    g_fifoRecording = true;
    LOG_INFO("FIFO recording to {} ({})", path.string(), frames ? std::to_string(frames) + " frames" : std::string("until stopped"));
}
}   // namespace

bool g_fifoRecording = false;

void FifoRec_Start(const std::filesystem::path& file, int frames)
{
    std::lock_guard lk(s_lock);
    s_requestPath = file;
    s_requestFrames = frames;
    s_request = 1;
}

void FifoRec_Stop() { s_request = 2; }
bool FifoRec_Active() { return g_fifoRecording || s_request.load() == 1; }

void FifoRec_StartAt(const std::filesystem::path& file, int startFrame, int frames)
{
    std::lock_guard lk(s_lock);
    s_requestPath = file;
    s_requestFrames = frames;
    s_startAt = startFrame;
}

void FifoRec_OnCommands(const uint8_t* b, size_t n)
{
    std::lock_guard lk(s_lock);
    if (s_file) s_commands.insert(s_commands.end(), b, b + n);
}

// A frame starts: the frame before ends in the file (its RAM changes first: the commands sent
// during a frame read what the CPU wrote during it, display lists and vertices it made for
// them), then a recording asked for starts or stops
void FifoRec_OnFrame()
{
    s_frameCount++;
    if (!g_fifoRecording && !s_request.load() && s_startAt < 0) return;
    std::lock_guard lk(s_lock);
    if (s_file)
    {
        WriteChangedPages(false);
        WriteRecord('C', s_commands.data(), s_commands.size());
        WriteRecord('F', nullptr, 0);
        fflush(s_file);
        s_commands.clear();
        s_framesDone++;
        if ((s_framesLeft && s_framesDone >= s_framesLeft) || s_request.load() == 2)
        {
            s_request = 0;
            Close();
            return;
        }
    }
    else if (s_request.load() == 2)
        s_request = 0;
    if (s_startAt >= 0 && s_frameCount >= (uint32_t)s_startAt)
    {
        s_startAt = -1;
        s_request = 1;
    }
    if (s_request.load() == 1)
    {
        s_request = 0;
        Close();
        Open(s_requestPath, s_requestFrames);
    }
}

// ------------------------------------------------------------------ playback
namespace
{
struct Record
{
    char type;
    uint32_t size;
    std::vector<uint8_t> comp;   // (kept compressed: a long recording is big unpacked)
};

bool Unpack(const Record& r, std::vector<uint8_t>& out)
{
    out.resize(r.size);
    if (!r.size) return true;
    uLongf n = r.size;
    return uncompress(out.data(), &n, r.comp.data(), (uLong)r.comp.size()) == Z_OK && n == r.size;
}

// The recorded state as commands, run through the GP as the game's would be: every CP
// register, XF memory and registers, the BP registers but those that start something (draw
// done, tokens, EFB copies, bounding box resets, palette loads), the konst colours, the mask
void ApplyState(const std::vector<uint8_t>& data)
{
    if (data.size() < sizeof(StateRecord)) return;
    const StateRecord* st = (const StateRecord*)data.data();
    std::vector<uint8_t> c;
    auto be32 = [&](uint32_t v) { c.push_back(v >> 24); c.push_back(v >> 16); c.push_back(v >> 8); c.push_back(v); };
    auto cp = [&](uint8_t reg) { c.push_back(0x08); c.push_back(reg); be32(st->gx.cp[reg]); };
    auto bp = [&](uint32_t reg, uint32_t v) { c.push_back(0x61); be32((reg << 24) | (v & 0xFFFFFF)); };
    for (uint8_t reg : { 0x30, 0x40, 0x50, 0x60 }) cp(reg);
    for (int i = 0; i < 8; i++) { cp(0x70 + i); cp(0x80 + i); cp(0x90 + i); }
    for (int i = 0; i < 16; i++) { cp(0xA0 + i); cp(0xB0 + i); }
    for (uint32_t a = 0; a < 0x1100; a += 16)   // (16 words a command: its count has 4 bits)
    {
        c.push_back(0x10);
        be32((15u << 16) | a);
        for (uint32_t i = 0; i < 16; i++) be32(a + i < 0x1000 ? st->gx.xfmem[a + i] : st->gx.xfregs[a + i - 0x1000]);
    }
    for (uint32_t reg = 0; reg < 0x100; reg++)
    {
        if (reg == 0x45 || reg == 0x47 || reg == 0x48 || reg == 0x52 || reg == 0x55 || reg == 0x56 || reg == 0x65 || reg == 0xFE)
            continue;
        bp(reg, st->gx.bp[reg]);
    }
    for (int i = 0; i < 4; i++)
    {
        // (bit 23: a konst colour; red/alpha in the even register, blue/green in the odd)
        bp(0xE0 + 2 * i, (1u << 23) | ((uint32_t)(st->konst[i][3] & 0xFF) << 12) | (st->konst[i][0] & 0xFF));
        bp(0xE1 + 2 * i, (1u << 23) | ((uint32_t)(st->konst[i][1] & 0xFF) << 12) | (st->konst[i][2] & 0xFF));
    }
    if ((st->gx.bpMaskValue & 0xFFFFFF) != 0xFFFFFF) bp(0xFE, st->gx.bpMaskValue);
    GX_PlayCommands(c.data(), c.size());
    size_t tmemSize = 0;
    uint8_t* tmem = Render_TMEM(tmemSize);
    memcpy(tmem, data.data() + sizeof(StateRecord), std::min(tmemSize, data.size() - sizeof(StateRecord)));
}

void ApplyPages(const std::vector<uint8_t>& data)
{
    for (size_t p = 0; p + 4 + kPage <= data.size(); p += 4 + kPage)
    {
        uint32_t phys;
        memcpy(&phys, data.data() + p, 4);
        if (PhysRangeOk(phys, kPage)) memcpy(PhysPtr(phys), data.data() + p + 4, kPage);
    }
}
}   // namespace

void FifoPlay_Run(const std::filesystem::path& file, int loops, bool fast)
{
#ifdef _WIN32
    FILE* f = _wfopen(file.c_str(), L"rb");
#else
    FILE* f = fopen(file.c_str(), "rb");
#endif
    if (!f) FATAL("Cannot open the FIFO recording {}", file.string());
    char magic[8] = {};
    uint32_t version = 0;
    char id[17] = {};
    if (fread(magic, 1, 8, f) != 8 || memcmp(magic, kMagic, 8) || fread(&version, 4, 1, f) != 1 || version != kVersion ||
        fread(id, 1, 16, f) != 16)
        FATAL("{} is not a FIFO recording of this version", file.string());
    std::vector<Record> records;
    int frames = 0;
    for (;;)
    {
        Record r;
        uint32_t hdr[2];
        if (fread(&r.type, 1, 1, f) != 1 || fread(hdr, 4, 2, f) != 2) break;
        r.size = hdr[0];
        r.comp.resize(hdr[1]);
        if (hdr[1] && fread(r.comp.data(), 1, hdr[1], f) != hdr[1]) break;   // (cut off: the recording ended there)
        frames += r.type == 'F';
        records.push_back(std::move(r));
    }
    fclose(f);
    LOG_INFO("FIFO playback: {} ({}), {} frames", file.string(), id, frames);
    { void Video_ApplyGameSettings(const std::string&); Video_ApplyGameSettings(id); }   // (main.cpp: the game's graphics settings)
    if (!frames) FATAL("{} has no complete frame", file.string());
    // this thread does the graphics thread's work here: its steps are timed as that thread's
    // (RECOMP_GX_STATS / Show graphics statistics on a recording)
    gxstats::t_gx = true;
    std::vector<uint8_t> data;
    auto next = std::chrono::steady_clock::now();
    for (int loop = 0; !loops || loop < loops; loop++)
    {
        for (const Record& r : records)
        {
            if (!Unpack(r, data))
            {
                LOG_WARN("FIFO playback: a damaged record ('{}')", r.type);
                continue;
            }
            switch (r.type)
            {
            case 'S': ApplyState(data); break;
            case 'M': ApplyPages(data); break;
            case 'C': GX_PlayCommands(data.data(), data.size()); break;
            case 'F':
            {
                // A played frame stands in for a VI field: the VI doesn't run in playback, and
                // the frames counted as shown (gx/renderer.cpp CountShown: once per field at
                // most) go by the field count, so "Show frame rate" read FPS: 0 and the status
                // line 0 fps all through a playback
                extern uint32_t g_viFieldCount;
                g_viFieldCount++;
                // and the field shows its XFB, for the games whose copies the VI shows
                // (gx/renderer.cpp: Dolphin's fake VI update in its FIFO player)
                void Render_FifoPlayField();
                Render_FifoPlayField();
                gxstats::Tick();
                // the next frame at 60 Hz (behind by more than a frame: from now)
                if (!fast)
                {
                    next += std::chrono::microseconds(16667);
                    auto now = std::chrono::steady_clock::now();
                    // (Show graphics statistics: the pacing wait is sleep, not graphics work)
                    if (next > now) { GxTimer t(GxStep::Sleep); std::this_thread::sleep_until(next); }
                    else if (now - next > std::chrono::milliseconds(17)) next = now;
                }
                break;
            }
            default: break;
            }
        }
    }
    LOG_INFO("FIFO playback: done ({} loops)", loops);
    Platform_ExitProcess(0);
}
