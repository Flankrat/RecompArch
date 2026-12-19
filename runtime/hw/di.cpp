// SPDX-License-Identifier: GPL-3.0-or-later
// DVD Interface (DI) registers. A GameCube game's DVD library drives the disc drive through
// these directly: it writes a command into DICMDBUF0-2, the memory address and length of a
// DMA, then starts the transfer through DICR, and waits for the transfer-complete
// interrupt. The drive here is the installed game data (ios/disc.h), so every command
// completes right away, with the interrupt a little later as on a real drive.
// On Wii the registers belong to IOS (the game uses /dev/di, ios/di.cpp): there a
// Wii game only probes DICFG, and the drive never answers here.
#include "hw.h"
#include "../cpu/cpu.h"
#include "../audio/audio_out.h"
#include "../audio/stream_adpcm.h"
#include "../ios/disc.h"
#include "../kernel/memory.h"
#include "../kernel/scheduler.h"
#include "../kernel/threads.h"
#include "../platform/platform.h"
#include "../log.h"

#include <algorithm>
#include <cstring>
#include <vector>

namespace
{
// DISR (status): interrupt masks and flags (flags are write-1-to-clear)
enum : uint32_t
{
    SR_BRK = 1 << 0, SR_DEINTMASK = 1 << 1, SR_DEINT = 1 << 2, SR_TCINTMASK = 1 << 3, SR_TCINT = 1 << 4,
    SR_BRKINTMASK = 1 << 5, SR_BRKINT = 1 << 6,
};
// DICVR (cover): bit 0 set while the lid is open
enum : uint32_t { CVR_OPEN = 1 << 0, CVR_INTMASK = 1 << 1, CVR_INT = 1 << 2 };
// DICR (control)
enum : uint32_t { CR_TSTART = 1 << 0, CR_DMA = 1 << 1, CR_WRITE = 1 << 2 };

uint32_t s_sr = 0, s_cvr = 0, s_cmd[3] = {}, s_mar = 0, s_len = 0, s_cr = 0, s_imm = 0, s_cfg = 0;
int s_evtDone = -1;

// ---- streamed audio (DTK): music the drive plays straight off the disc through the AI,
// as Dolphin does it (Core/HW/DVD/DVDInterface.cpp: AudioStream, RequestAudioStatus,
// AdvanceDTK, DTKStreamingCallback). The game gives a track's place on the disc (E1 00) and
// queues the next one the same way while one plays (a loop queues itself again); E1 01
// stops; E1 00 with offset and length 0 stops at the end of the track playing. The drive
// reads the track's 32-byte ADPCM blocks while the AI's streaming counter runs (AICR PSTAT)
// and the AI mixes them, at the AI's volume, with the DSP's output.
bool s_stream = false, s_stopAtTrackEnd = false;
uint64_t s_audioPos = 0, s_curStart = 0, s_nextStart = 0;
uint32_t s_curLength = 0, s_nextLength = 0;
StreamADPCM::ADPCMDecoder s_adpcm;
int s_evtDtk = -1;
bool s_dtkScheduled = false;

// The next `maxBlocks` blocks to play: from the track playing, going on to the queued one
// at its end (or stopping there). Returns how many; the disc offset of the first is `from`
// (they may span two tracks: `split` blocks from the first, the rest from s_curStart).
uint32_t AdvanceDTK(uint32_t maxBlocks, uint64_t* from, uint32_t* split)
{
    uint32_t n = 0;
    *from = s_audioPos;
    *split = maxBlocks;
    while (n < maxBlocks)
    {
        if (s_audioPos >= s_curStart + s_curLength)
        {
            s_audioPos = s_curStart = s_nextStart;
            s_curLength = s_nextLength;
            if (s_stopAtTrackEnd)
            {
                s_stopAtTrackEnd = false;
                s_stream = false;
                break;
            }
            s_adpcm.ResetFilter();
            if (n == 0) *from = s_audioPos;
            else *split = n;
        }
        s_audioPos += StreamADPCM::ONE_BLOCK_SIZE;
        n++;
    }
    return n;
}

// Every few ms of the AI's streaming rate (6 blocks at 48 kHz, 4 at 32 kHz: Dolphin's 3.5 ms):
// the next blocks are read, decoded and sent to the audio output. Runs while a track plays.
void DtkEvent(uint64_t, int64_t)
{
    s_dtkScheduled = false;
    if (!s_stream) return;
    uint32_t rate = AI_StreamRate();
    uint32_t maxBlocks = rate == 48000 ? 6 : 4;
    if (AI_IsPlaying())
    {
        uint64_t from;
        uint32_t split;
        uint32_t n = AdvanceDTK(maxBlocks, &from, &split);
        uint8_t adpcm[6 * StreamADPCM::ONE_BLOCK_SIZE];
        int16_t pcm[6 * StreamADPCM::SAMPLES_PER_BLOCK * 2];
        // (a track change inside these blocks: the ones after it come from the new track)
        uint32_t first = std::min(n, split);
        if (first) Disc_ReadPartition(from, first * StreamADPCM::ONE_BLOCK_SIZE, adpcm);
        if (n > first)
            Disc_ReadPartition(s_curStart, (n - first) * StreamADPCM::ONE_BLOCK_SIZE,
                               adpcm + first * StreamADPCM::ONE_BLOCK_SIZE);
        // the AI's stream volume: left in the low byte, right in the next, 255 = unchanged
        // (AIVR: left volume in bits 0-7, right in 8-15, 0-255, as Dolphin's mixer scales them)
        const uint32_t streamVolume = AI_StreamVolume();
        const int leftVolume = static_cast<int>(streamVolume & 0xFFu);
        const int rightVolume = static_cast<int>((streamVolume >> 8) & 0xFFu);
        constexpr int samplesInBlock = StreamADPCM::SAMPLES_PER_BLOCK * 2;   // both channels, interleaved
        for (uint32_t blockIndex = 0; blockIndex < n; ++blockIndex)
        {
            int16_t* blockSamples = pcm + blockIndex * samplesInBlock;
            s_adpcm.DecodeBlock(blockSamples, adpcm + blockIndex * StreamADPCM::ONE_BLOCK_SIZE);
            for (int sampleIndex = 0; sampleIndex < samplesInBlock; ++sampleIndex)
            {
                const int channelVolume = (sampleIndex & 1) != 0 ? rightVolume : leftVolume;
                const int scaled = blockSamples[sampleIndex] * channelVolume / 255;
                blockSamples[sampleIndex] = static_cast<int16_t>(scaled);
            }
        }
        if (n) AudioOut_PushStream(pcm, n * StreamADPCM::SAMPLES_PER_BLOCK, rate);
        if (!s_stream) return;   // the track ended and nothing was queued
    }
    s_dtkScheduled = true;
    Sched_ScheduleIn(s_evtDtk, (uint64_t)maxBlocks * StreamADPCM::SAMPLES_PER_BLOCK * TB_FREQ / rate);
}

void StartDtk()
{
    if (s_dtkScheduled) return;
    s_dtkScheduled = true;
    Sched_ScheduleIn(s_evtDtk, 1);
}

// The DI's line to the processor interface: up while any raised flag also has its mask set
void UpdateInterrupt()
{
    auto pairRaised = [](uint32_t flags, uint32_t flag, uint32_t mask) {
        return (flags & flag) != 0 && (flags & mask) != 0;
    };
    const bool lineUp = pairRaised(s_sr, SR_DEINT, SR_DEINTMASK) || pairRaised(s_sr, SR_TCINT, SR_TCINTMASK) ||
                        pairRaised(s_sr, SR_BRKINT, SR_BRKINTMASK) || pairRaised(s_cvr, CVR_INT, CVR_INTMASK);
    PI_SetInterrupt(INT_CAUSE_DI, lineUp);
}

// The guest thread that started the command (its OSThread = its OSContext), the time it had
// run its own code then (Threads_RunNs)
static uint32_t s_cmdThread = 0;
static uint64_t s_cmdRunNs = 0;
static uint64_t s_cmdHostCpuNs = 0;   // the game thread's CPU time then (Platform_ThreadCpuNs)

// How much of its own code the starting thread runs before its read completes: 100 us. The
// host's own work on that thread between the command and the game's next instructions (the
// timer, the logging, a cache miss) is counted in it too, and with 20 us it used most of that:
// Call of Duty 2's movie player still lost a completion 2 boots in 24 (the hold measured 28 us
// at the start, the completion came 11 us later, before the game's store). A read on a console
// takes milliseconds; completions here came after 116 us or more of the game's code anyway.
constexpr uint64_t kRunOnNs = 100000;

// the transfer is over: the drive raises transfer complete
void DoneEvent(uint64_t, int64_t)
{
    // Not before the guest thread that started the command has run on a little (kRunOnNs of its
    // own code, interrupt handlers not counted) while it can run (ready or running), unless the
    // game is idle or its thread has spent 50 ms of CPU time since. The drive's time is the
    // PC's clock, which goes on while that thread doesn't run its code: handlers running (the
    // audio interrupt mixing a frame, the graphics ones waiting for the GPU; a handler's own
    // interrupt checks run events), the
    // PC busy with something else, another guest thread first. The completion of a read was
    // then raised and taken on the way back to the code that had just started it. Call of Duty
    // 2: Big Red One's movie player marks a disc read as under way only after DVDReadAsyncPrio
    // returns (state 1; the read's callback only moves state 1 on to 2), so that completion was
    // lost and the game waited for it forever at its intro movies (about 1 boot in 3). On a
    // console the drive takes milliseconds, a lot longer than those few instructions. A thread
    // that waits for its read (OSSleepThread: state 4) gets it at once.
    bool hold = false;
    if (s_cmdThread && !Sched_InIdleWait())
    {
        const uint16_t state = Read16(s_cmdThread + 0x2C8);   // (OSThread state: 1 ready, 2 running)
        const uint64_t ran = Threads_RunNs(s_cmdThread);
        hold = (state == 1 || state == 2) && ran != ~0ull && ran - s_cmdRunNs < kRunOnNs;
        // (the limit, so nothing can wait for it forever: 50 ms of the game thread's CPU time,
        // not of the PC's clock, which also goes on while that thread waits on the host)
        if (hold && Platform_ThreadCpuNs() - s_cmdHostCpuNs >= 50000000)
        {
            hold = false;
            static int logs = 0;
            if (logs++ < 8)
                LOG_INFO("DI: a completion goes ahead after 50 ms of CPU time (thread {:08x}, {} ns of its own code)", s_cmdThread, ran - s_cmdRunNs);
        }
    }
    static const bool logDi = getenv("RECOMP_DI_LOG") != nullptr;
    if (logDi) LOG_INFO("DI: completion{} (thread {:08x} state {} ran {} ns of its own code)", hold ? " held" : "", s_cmdThread, s_cmdThread ? Read16(s_cmdThread + 0x2C8) : 0, s_cmdThread ? (int64_t)(Threads_RunNs(s_cmdThread) - s_cmdRunNs) : 0);
    if (hold)
    {
        Sched_ScheduleIn(s_evtDone, TB_FREQ / 50000);   // (20 us later: checked again)
        return;
    }
    s_cr &= ~CR_TSTART;
    s_sr |= SR_TCINT;
    UpdateInterrupt();
}

// runs a drive command; returns the time it takes in timebase ticks
uint64_t RunCommand()
{
    uint8_t op = (uint8_t)(s_cmd[0] >> 24);
    uint64_t ticks = TB_FREQ / 10000;   // 0.1 ms per command
    switch (op)
    {
    case 0xA8:   // read: DICMDBUF1 = offset / 4, DICMDBUF2 = length (0x40 in byte 3: the disc ID)
    {
        uint64_t off = (s_cmd[0] & 0xC0) == 0x40 ? 0 : (uint64_t)s_cmd[1] << 2;
        uint32_t len = (s_cmd[0] & 0xC0) == 0x40 ? 0x20 : s_cmd[2];
        if (len > s_len) len = s_len;
        if ((s_cr & CR_DMA) && (uint64_t)(s_mar & 0x1FFFFFFF) + len > MEM1_SIZE)   // (64-bit: no wrapping sum)
        {
            // past the end of memory: the data goes nowhere on a console
            LOG_WARN("DI: read of {:x} bytes to {:08x}, past the end of memory (dropped)", len, s_mar);
            break;
        }
        // RECOMP_DI_LOG=1: every read (disc offset, length, where in memory), for a game whose
        // loaded data looks wrong (tools/gc_fst_find.py says which file an offset is in)
        static const bool logReads = getenv("RECOMP_DI_LOG") != nullptr;
        if (logReads) LOG_INFO("DI: read {:x} bytes at disc {:x} to {:08x}{}", len, off, s_mar, (s_cr & CR_DMA) ? "" : " (no DMA)");
        if (s_cr & CR_DMA)
        {
            std::vector<uint8_t> buf(len);
            Disc_ReadPartition(off, len, buf.data());
            memcpy(PhysPtr(s_mar), buf.data(), len);
            s_mar += len;
            s_len -= len;
        }
        // the data takes a moment: about 32 MiB/s, much faster than a real drive's 3 MiB/s.
        // RECOMP_DI_MIBS=<MiB/s>: another speed (3 for a console's), a test aid for a game that
        // may depend on its loads taking as long as on the console
        static const uint32_t mibs = [] {
            const char* e = getenv("RECOMP_DI_MIBS");
            int v = e ? atoi(e) : 0;
            return v > 0 ? (uint32_t)v : 32u;
        }();
        ticks += (uint64_t)len * TB_FREQ / ((uint64_t)mibs << 20);
        break;
    }
    case 0x12:   // inquiry: drive information (revision, device code, release date)
        if ((s_cr & CR_DMA) && PhysRangeOk(s_mar, std::min<uint32_t>(0x20, s_len)))
        {
            static const uint8_t info[0x20] = { 0x00, 0x00, 0x00, 0x02, 0x20, 0x06, 0x04, 0x02, 0x61 };
            memcpy(PhysPtr(s_mar), info, std::min<uint32_t>(0x20, s_len));
            s_mar += std::min<uint32_t>(0x20, s_len);
            s_len -= std::min<uint32_t>(0x20, s_len);
        }
        break;
    case 0xAB:   // seek
    case 0xE3:   // stop the motor
    case 0xE4:   // audio buffer configuration (streamed audio on or off): nothing to set up here
        s_imm = 0;
        break;
    case 0xE0:   // request error: no error
        s_imm = 0;
        break;
    case 0xE1:   // audio stream: 00 = play the track at DICMDBUF1 * 4 of DICMDBUF2 bytes, 01 = stop
    {
        static int logs = 0;
        if (logs < 8) { logs++; LOG_INFO("DI: audio stream {:08x} {:08x} {:08x}", s_cmd[0], s_cmd[1], s_cmd[2]); }
        uint32_t sub = (s_cmd[0] >> 16) & 0xFF;
        if (sub == 0x00)
        {
            uint64_t off = (uint64_t)s_cmd[1] << 2;
            uint32_t len = s_cmd[2];
            if (!off && !len) s_stopAtTrackEnd = true;   // stop when this track ends
            else if (!s_stopAtTrackEnd)
            {
                s_nextStart = off;   // queued: plays when the current track ends
                s_nextLength = len;
                if (!s_stream)
                {
                    s_curStart = s_audioPos = off;
                    s_curLength = len;
                    s_adpcm.ResetFilter();
                    s_stream = true;
                    StartDtk();
                }
            }
        }
        else if (sub == 0x01)
        {
            s_stopAtTrackEnd = false;
            s_stream = false;
        }
        s_imm = 0;
        break;
    }
    case 0xE2:   // audio status: 00 playing, 01 position, 02 track start, 03 track length
        switch ((s_cmd[0] >> 16) & 0xFF)
        {
        case 0x00: s_imm = s_stream ? 1 : 0; break;
        case 0x01: s_imm = (uint32_t)((s_audioPos & ~0x7FFFull) >> 2); break;   // (in 32 KB steps)
        case 0x02: s_imm = (uint32_t)(s_curStart >> 2); break;
        case 0x03: s_imm = s_curLength; break;
        default: s_imm = 0; break;
        }
        break;
    default:
        LOG_WARN("DI: unknown command {:08x} {:08x} {:08x}", s_cmd[0], s_cmd[1], s_cmd[2]);
        s_imm = 0;
        break;
    }
    return ticks;
}
}

uint32_t DI_Read32(uint32_t off)
{
    if (!g_isGameCube)
    {
        // IOS drives the disc on Wii: only the boot-time look at DICFG (0x24) is expected
        // (on Wii, IOS owns the drive, so these registers should stay untouched; the one
        // exception, that single look at the configuration register, is kept at debug level)
        if (off == 0x24)
            LOG_DEBUG("DI: IOS-owned register read {:02x}", off);
        else
            LOG_WARN("DI: IOS-owned register read {:02x}", off);
        return 0;
    }
    // GameCube: the ten registers, four bytes apart from offset 0
    const uint32_t* const registersByOffset[] = { &s_sr,  &s_cvr, &s_cmd[0], &s_cmd[1], &s_cmd[2],
                                                  &s_mar, &s_len, &s_cr,     &s_imm,    &s_cfg };
    const uint32_t registerSlot = off / 4;
    if ((off & 3u) != 0 || registerSlot >= std::size(registersByOffset)) return 0;
    return *registersByOffset[registerSlot];
}

void DI_Write32(uint32_t off, uint32_t v)
{
    if (!g_isGameCube)
    {
        LOG_WARN("DI write {:02x} = {:08x}", off, v);
        return;
    }
    switch (off)
    {
    case 0x00:
    {
        uint32_t ints = SR_DEINT | SR_TCINT | SR_BRKINT;
        s_sr = (s_sr & ints & ~(v & ints)) | (v & (SR_DEINTMASK | SR_TCINTMASK | SR_BRKINTMASK));
        // break: stops the running command (DVDCancel); every command here is already done
        // except for its interrupt, which the break interrupt replaces
        if ((v & SR_BRK) && (s_cr & CR_TSTART))
        {
            Sched_Cancel(s_evtDone);
            s_cr &= ~CR_TSTART;
            s_sr |= SR_BRKINT;
        }
        UpdateInterrupt();
        break;
    }
    case 0x04:
        s_cvr = (s_cvr & ~CVR_INTMASK & ~(v & CVR_INT)) | (v & CVR_INTMASK);
        UpdateInterrupt();
        break;
    case 0x08: s_cmd[0] = v; break;
    case 0x0C: s_cmd[1] = v; break;
    case 0x10: s_cmd[2] = v; break;
    case 0x14: s_mar = v & 0x03FFFFE0; break;
    case 0x18: s_len = v & 0x03FFFFE0; break;
    case 0x1C:
        s_cr = v;
        if (v & CR_TSTART)
        {
            // (the read itself first: it reads the disc image here, on the game's thread, and
            // that time is no more the game's code than a handler's; counted as the thread's own,
            // a cold read's file I/O alone made up the time, and the completion got in early)
            const uint64_t ticks = RunCommand();
            Sched_ScheduleIn(s_evtDone, ticks);
            // (and after the scheduling, which can wake the timer thread: tens of us the first time)
            s_cmdThread = Read32(0x800000E4);   // (OS current thread)
            s_cmdRunNs = s_cmdThread ? Threads_RunNs(s_cmdThread) : 0;
            s_cmdHostCpuNs = Platform_ThreadCpuNs();
        }
        break;
    case 0x20: s_imm = v; break;
    default: break;
    }
}

void DI_Init()
{
    s_evtDone = Sched_RegisterEvent("DI", DoneEvent);
    s_evtDtk = Sched_RegisterEvent("DTK", DtkEvent);
    s_cvr = 0;   // lid closed, disc in
}
