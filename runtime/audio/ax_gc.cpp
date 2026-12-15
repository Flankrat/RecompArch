// Copyright 2008 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-only
//
// Contains about 60 lines of yunophilia's port of Dolphin's AX code (the rest is Flankrat's),
// used here under GPL-2.0-only; to be re-ported from Dolphin (relicense unit C6). Dolphin's
// original is GPL-2.0-or-later.
//
// Modified for RecompArch (used here under GPL-2.0-only; see CREDITS.md): ported from
// Dolphin's Source/Core/Core/HW/DSPHLE/UCodes/AX.cpp and AXVoice.h, adapted to
// RecompArch's DSP and audio output.
//
// AX (GameCube) DSP microcode HLE. Ported from Dolphin's AXUCode (AX.cpp) and AXVoice
// (GPL-2.0-or-later). The GameCube version mixes 5 ms (160 samples at 32 kHz) per command
// list in 1 ms steps, has fewer mix buses than the Wii's (no AUX C, no Wii Remote speakers),
// its own parameter block (PB) layout and command numbers, and reads samples from ARAM.
// What both versions share is in ax_voice.h.
#include "ax.h"
#include "ax_voice.h"
#include "../log.h"

#include <cstdlib>
#include <cstring>

namespace
{
using namespace axv;

// ---------------------------------------------------------------- GameCube structures (host order)
struct PBMixer
{
    VolumeData main_left, main_right, auxA_left, auxA_right, auxB_left, auxB_right;
    // this order lets the ucode mix (auxB_s, main_s) and (main_s, auxA_s) as pairs
    VolumeData auxB_surround, main_surround, auxA_surround;
};
struct PBUpdates { uint16_t num_updates[5]; uint16_t data_hi, data_lo; };   // one count per ms
struct PBDpop { int16_t main_left, auxA_left, auxB_left, main_right, auxA_right, auxB_right, main_surround, auxA_surround, auxB_surround; };
struct PBUnknown2 { uint16_t unknown_reserved[3]; };

struct AXPB
{
    uint16_t next_pb_hi, next_pb_lo, this_pb_hi, this_pb_lo;
    uint16_t src_type, coef_select, mixer_control;
    uint16_t running, is_stream;
    PBMixer mixer;
    PBInitialTimeDelay itd;
    PBUpdates updates;
    PBDpop dpop;
    PBVolumeEnvelope vol_env;
    PBUnknown2 unknown3;
    PBAudioAddr audio_addr;
    PBADPCMInfo adpcm;
    PBSampleRateConverter src;
    PBADPCMLoopInfo adpcm_loop_info;
    PBLowPassFilter lpf;   // not in the PBs of the oldest ucode (0x4E8A8B21)
    uint16_t loop_counter;
    uint16_t padding[24];
};
static_assert(sizeof(AXPB) == 122 * 2, "a GameCube PB is 122 words (with the lpf field)");

constexpr uint32_t kOldUCode = 0x4E8A8B21;   // the first AX: other mixer bits, no low-pass filter
constexpr int kMillis = 5;                   // per command list
constexpr int kSpms = 32;                    // samples per ms (AX always runs at 32 kHz)
constexpr int kFrame = kMillis * kSpms;

// ---------------------------------------------------------------- state
int s_mainL[kFrame], s_mainR[kFrame], s_mainS[kFrame];
int s_auxAL[kFrame], s_auxAR[kFrame], s_auxAS[kFrame];
int s_auxBL[kFrame], s_auxBR[kFrame], s_auxBS[kFrame];
uint16_t s_compressorPos = 0;
uint32_t s_crc = 0;
Accelerator<AXPB> s_acc;
uint16_t s_cmdlist[512];

bool HasLpf() { return s_crc != kOldUCode; }

// ---------------------------------------------------------------- PB load/store
void ReadPB(uint32_t addr, AXPB& pb)
{
    char* dst = (char*)&pb;
    if (HasLpf())
    {
        CopyFromEmuSwapped16((uint16_t*)dst, addr, sizeof(pb));
        return;
    }
    // the oldest ucode's PBs have no lpf field: everything after it moves up
    constexpr size_t lpfOff = offsetof(AXPB, lpf), lcOff = offsetof(AXPB, loop_counter);
    CopyFromEmuSwapped16((uint16_t*)dst, addr, lpfOff);
    memset(dst + lpfOff, 0, lcOff - lpfOff);
    CopyFromEmuSwapped16((uint16_t*)(dst + lcOff), addr + (uint32_t)lpfOff, sizeof(pb) - lcOff);
}

void WritePB(uint32_t addr, const AXPB& pb)
{
    const char* src = (const char*)&pb;
    if (HasLpf())
    {
        CopyToEmuSwapped16(addr, (const uint16_t*)src, sizeof(pb));
        return;
    }
    constexpr size_t lpfOff = offsetof(AXPB, lpf), lcOff = offsetof(AXPB, loop_counter);
    CopyToEmuSwapped16(addr, (const uint16_t*)src, lpfOff);
    CopyToEmuSwapped16(addr + (uint32_t)lpfOff, (const uint16_t*)(src + lcOff), sizeof(pb) - lcOff);
}

// ---------------------------------------------------------------- voice processing
uint32_t ConvertMixerControl(uint32_t mc)
{
    uint32_t r = 0;
    if (s_crc == kOldUCode)
    {
        r |= MIX_MAIN_L | MIX_MAIN_R;
        if (mc & 0x0010)
        {
            // Dolby Pro Logic II mixing
            if ((mc & 0x0006) == 0) r |= MIX_AUXB_L | MIX_AUXB_R;
            if ((mc & 0x0007) == 1) r |= MIX_AUXA_L | MIX_AUXA_R | MIX_AUXA_S;
        }
        else
        {
            if (mc & 0x0001) r |= MIX_AUXA_L | MIX_AUXA_R;
            if (mc & 0x0002) r |= MIX_AUXB_L | MIX_AUXB_R;
            if (mc & 0x0004)
            {
                r |= MIX_MAIN_S;
                if (r & MIX_AUXA_L) r |= MIX_AUXA_S;
                if (r & MIX_AUXB_L) r |= MIX_AUXB_S;
            }
        }
        if (mc & 0x0008) r |= 0xAAAAAA;   // all ramps
        return r;
    }
    if (mc & 0x0001) r |= MIX_MAIN_L;
    if (mc & 0x0002) r |= MIX_MAIN_R;
    if (mc & 0x0004) r |= MIX_MAIN_S;
    if (mc & 0x0008) r |= MIX_MAIN_L_RAMP | MIX_MAIN_R_RAMP | MIX_MAIN_S_RAMP;
    if (mc & 0x0010) r |= MIX_AUXA_L;
    if (mc & 0x0020) r |= MIX_AUXA_R;
    if (mc & 0x0040) r |= MIX_AUXA_L_RAMP | MIX_AUXA_R_RAMP;
    if (mc & 0x0080) r |= MIX_AUXA_S;
    if (mc & 0x0100) r |= MIX_AUXA_S_RAMP;
    if (mc & 0x0200) r |= MIX_AUXB_L;
    if (mc & 0x0400) r |= MIX_AUXB_R;
    if (mc & 0x0800) r |= MIX_AUXB_L_RAMP | MIX_AUXB_R_RAMP;
    if (mc & 0x1000) r |= MIX_AUXB_S;
    if (mc & 0x2000) r |= MIX_AUXB_S_RAMP;
    return r;
}

// the 9 mix buses, 1 ms (32 samples) further on for each step
struct Buffers { int* p[9]; };

// plays 1 ms of one voice and mixes it into the buses
void ProcessVoice(AXPB& pb, const Buffers& b, uint32_t mctrl, const int16_t* coeffs)
{
    if (pb.running != 1) return;
    int16_t samples[kSpms];

    Accelerator<AXPB>& acc = s_acc;
    acc.pb = &pb;
    acc.SetStart(HILO(pb.audio_addr.loop_addr_hi, pb.audio_addr.loop_addr_lo));
    acc.SetEnd(HILO(pb.audio_addr.end_addr_hi, pb.audio_addr.end_addr_lo));
    acc.SetCur(HILO(pb.audio_addr.cur_addr_hi, pb.audio_addr.cur_addr_lo));
    acc.format = pb.audio_addr.sample_format;
    acc.yn1 = pb.adpcm.yn1;
    acc.SetYn2(pb.adpcm.yn2);
    acc.gain = (int16_t)pb.adpcm.gain;
    acc.SetPred(pb.adpcm.pred_scale);
    // (the game's value picks one of the 4 coefficient tables: masked, so a bad one can't
    // read past them)
    const int16_t* c = coeffs ? coeffs + (pb.coef_select & 3) * 0x200 : nullptr;
    uint32_t pos = Resample([&](uint32_t) { return (int16_t)acc.ReadSample(pb.adpcm.coefs); }, samples, kSpms,
                            pb.src.last_samples, pb.src.cur_addr_frac, HILO(pb.src.ratio_hi, pb.src.ratio_lo), pb.src_type, c);
    pb.src.cur_addr_frac = (uint16_t)(pos & 0xFFFF);
    pb.audio_addr.cur_addr_hi = (uint16_t)(acc.cur >> 16);
    pb.audio_addr.cur_addr_lo = (uint16_t)acc.cur;
    pb.adpcm.yn1 = acc.yn1;
    pb.adpcm.yn2 = acc.yn2;
    pb.adpcm.pred_scale = acc.predScale;

    // volume envelope (signed on GameCube, unsigned on Wii)
    for (int i = 0; i < kSpms; ++i)
    {
        int32_t vol = (int16_t)pb.vol_env.cur_volume;
        samples[i] = ClampS16(((int32_t)samples[i] * vol) >> 15);
        pb.vol_env.cur_volume += pb.vol_env.cur_volume_delta;
    }
    if (pb.lpf.on) LowPass(samples, kSpms, pb.lpf);

#define MIXON(f, i, vol, ramp) if (mctrl & (f)) MixAdd(b.p[i], samples, kSpms, &pb.mixer.vol, &pb.dpop.vol, (mctrl & (ramp)) != 0)
    MIXON(MIX_MAIN_L, 0, main_left, MIX_MAIN_L_RAMP);
    MIXON(MIX_MAIN_R, 1, main_right, MIX_MAIN_R_RAMP);
    MIXON(MIX_MAIN_S, 2, main_surround, MIX_MAIN_S_RAMP);
    MIXON(MIX_AUXA_L, 3, auxA_left, MIX_AUXA_L_RAMP);
    MIXON(MIX_AUXA_R, 4, auxA_right, MIX_AUXA_R_RAMP);
    MIXON(MIX_AUXA_S, 5, auxA_surround, MIX_AUXA_S_RAMP);
    MIXON(MIX_AUXB_L, 6, auxB_left, MIX_AUXB_L_RAMP);
    MIXON(MIX_AUXB_R, 7, auxB_right, MIX_AUXB_R_RAMP);
    MIXON(MIX_AUXB_S, 8, auxB_surround, MIX_AUXB_S_RAMP);
#undef MIXON
    // pb.itd (initial time delay, a 3D phase shift) is not emulated, as in Dolphin
}

void ProcessPBList(uint32_t pbAddr)
{
    AXPB pb;
    const int16_t* coeffs = AX_Coeffs();
    for (int guard = 0; pbAddr && guard < 1024; guard++)
    {
        Buffers b{ { s_mainL, s_mainR, s_mainS, s_auxAL, s_auxAR, s_auxAS, s_auxBL, s_auxBR, s_auxBS } };
        ReadPB(pbAddr, pb);
        // parameter updates the game queued for each of the 5 ms: (PB word offset, value)
        uint16_t upd[64] = {};   // at most 32 updates
        uint32_t updAddr = HILO(pb.updates.data_hi, pb.updates.data_lo);
        if (updAddr) CopyFromEmuSwapped16(upd, updAddr, sizeof(upd));
        uint32_t startIdx = 0;
        for (int ms = 0; ms < kMillis; ++ms)
        {
            uint16_t count = pb.updates.num_updates[ms];
            for (uint32_t i = startIdx; i < startIdx + count && i < 32; i++)
            {
                uint16_t off = upd[2 * i], val = upd[2 * i + 1];
                if (off < sizeof(pb) / 2) ((uint16_t*)&pb)[off] = val;
            }
            startIdx += count;
            ProcessVoice(pb, b, ConvertMixerControl(pb.mixer_control), coeffs);
            for (auto& p : b.p) p += kSpms;
        }
        WritePB(pbAddr, pb);
        pbAddr = HILO(pb.next_pb_hi, pb.next_pb_lo);
    }
}

// ---------------------------------------------------------------- mixing commands
// fills the buses from the game's initial values: (32-bit start, 16-bit step) per bus
void SetupProcessing(uint32_t initAddr)
{
    int* bufs[9] = { s_mainL, s_mainR, s_mainS, s_auxAL, s_auxAR, s_auxAS, s_auxBL, s_auxBR, s_auxBS };
    uint16_t init[27];
    CopyFromEmuSwapped16(init, initAddr, sizeof(init));
    for (int i = 0; i < 9; i++)
    {
        int32_t value = (int32_t)(((uint32_t)init[3 * i] << 16) | init[3 * i + 1]);
        int16_t delta = (int16_t)init[3 * i + 2];
        if (value == 0) memset(bufs[i], 0, kFrame * sizeof(int));
        else for (int j = 0; j < kFrame; ++j) bufs[i][j] = value + j * delta;
    }
}

// adds three LRS sets from memory to main, AUX A and AUX B with a volume each
void DownloadAndMixWithVolume(uint32_t addr, uint16_t volMain, uint16_t volAuxA, uint16_t volAuxB)
{
    int* bufs[3][3] = { { s_mainL, s_mainR, s_mainS }, { s_auxAL, s_auxAR, s_auxAS }, { s_auxBL, s_auxBR, s_auxBS } };
    uint16_t vols[3] = { volMain, volAuxA, volAuxB };
    static int in[3 * kFrame];
    for (int i = 0; i < 3; ++i)
    {
        // as in Dolphin, every bus set reads the same block
        CopyFromEmuSwapped32(in, addr, sizeof(in));
        for (int j = 0; j < 3; ++j)
            for (int k = 0; k < kFrame; ++k)
                bufs[i][j][k] += (int32_t)(((int64_t)in[j * kFrame + k] * vols[i]) >> 15);
    }
}

// AUX effects: hands an AUX bus set to the game (writeAddr, 0 = don't) and adds what the
// game's effect made of it (readAddr) to main
void MixAUXSamples(int auxId, uint32_t writeAddr, uint32_t readAddr)
{
    int* aux[3] = { auxId ? s_auxBL : s_auxAL, auxId ? s_auxBR : s_auxAR, auxId ? s_auxBS : s_auxAS };
    if (writeAddr)
        for (auto* b : aux)
        {
            CopyToEmuSwapped32(writeAddr, b, kFrame * sizeof(int));
            writeAddr += kFrame * sizeof(int);
        }
    static int in[3 * kFrame];
    CopyFromEmuSwapped32(in, readAddr, sizeof(in));
    int* mains[3] = { s_mainL, s_mainR, s_mainS };
    for (int m = 0; m < 3; m++)
        for (int j = 0; j < kFrame; ++j) mains[m][j] += in[m * kFrame + j];
}

void UploadLRS(uint32_t dst)
{
    for (int* b : { s_mainL, s_mainR, s_mainS })
    {
        CopyToEmuSwapped32(dst, b, kFrame * sizeof(int));
        dst += kFrame * sizeof(int);
    }
}

void SetMainLR(uint32_t src, bool opposite)
{
    static int in[kFrame];
    CopyFromEmuSwapped32(in, src, sizeof(in));
    for (int i = 0; i < kFrame; ++i)
    {
        s_mainL[i] = opposite ? -in[i] : in[i];
        s_mainR[i] = in[i];
        s_mainS[i] = 0;
    }
}

void RunCompressor(uint16_t threshold, uint16_t releaseFrames, uint32_t table, uint32_t millis)
{
    bool triggered = false;
    for (uint32_t i = 0; i < kSpms * millis; ++i)
        if (std::abs(s_mainL[i]) > (int)threshold || std::abs(s_mainR[i]) > (int)threshold) { triggered = true; break; }
    uint32_t frameBytes = kSpms * millis * 2, off;
    if (triggered)
    {
        off = s_compressorPos * frameBytes;   // one attack frame
        s_compressorPos = releaseFrames;
    }
    else if (s_compressorPos)
        off = (11 + --s_compressorPos) * frameBytes;   // release ramps follow the 11 attack ramps
    else
        return;
    uint16_t ramp[kFrame];
    CopyFromEmuSwapped16(ramp, table + off, kSpms * millis * 2);
    for (uint32_t i = 0; i < kSpms * millis; ++i)
    {
        s_mainL[i] = (int)(((int64_t)s_mainL[i] * ramp[i]) >> 15);
        s_mainR[i] = (int)(((int64_t)s_mainR[i] * ramp[i]) >> 15);
    }
}

// the result: surround to surroundAddr, L/R as 16-bit stereo (right first) to lrAddr,
// which the game then plays through the audio interface
void OutputSamples(uint32_t lrAddr, uint32_t surroundAddr)
{
    CopyToEmuSwapped32(surroundAddr, s_mainS, kFrame * sizeof(int));
    uint16_t buf[kFrame * 2];
    for (int i = 0; i < kFrame; ++i)
    {
        buf[2 * i] = (uint16_t)ClampS16(s_mainR[i]);
        buf[2 * i + 1] = (uint16_t)ClampS16(s_mainL[i]);
    }
    CopyToEmuSwapped16(lrAddr, buf, sizeof(buf));
}

void MixAUXBLR(uint32_t ulAddr, uint32_t dlAddr)
{
    CopyToEmuSwapped32(ulAddr, s_auxBL, sizeof(s_auxBL));
    CopyToEmuSwapped32(ulAddr + sizeof(s_auxBL), s_auxBR, sizeof(s_auxBR));
    static int in[2 * kFrame];
    CopyFromEmuSwapped32(in, dlAddr, sizeof(in));
    for (int i = 0; i < kFrame; ++i)
    {
        s_auxBL[i] = in[i];
        s_mainL[i] += in[i];
        s_auxBR[i] = in[kFrame + i];
        s_mainR[i] -= in[kFrame + i];
    }
}

void SendAUXAndMix(uint32_t auxaUp, uint32_t auxbSUp, const uint32_t dl[4])
{
    CopyToEmuSwapped32(auxaUp, s_auxAL, kFrame * sizeof(int));
    CopyToEmuSwapped32(auxaUp + kFrame * sizeof(int), s_auxAR, kFrame * sizeof(int));
    CopyToEmuSwapped32(auxaUp + 2 * kFrame * sizeof(int), s_auxAS, kFrame * sizeof(int));
    CopyToEmuSwapped32(auxbSUp, s_auxBS, sizeof(s_auxBS));
    int* dst[4] = { s_mainL, s_mainR, s_auxBL, s_auxBR };
    static int in[kFrame];
    for (int i = 0; i < 4; ++i)
    {
        CopyFromEmuSwapped32(in, dl[i], sizeof(in));
        for (int j = 0; j < kFrame; ++j) dst[i][j] += in[j];
    }
}
}   // namespace

void AXGC_Reset() { s_compressorPos = 0; }

void AXGC_SetUCodeCRC(uint32_t crc)
{
    s_crc = crc;
    LOG_INFO("AX (GameCube): ucode crc {:08x}{}", crc, crc == kOldUCode ? " (first version: no low-pass filter)" : "");
}

void AXGC_ProcessCommandList(uint32_t addr, uint16_t size)
{
    if (size >= 512) { LOG_ERROR("AX: command list too large ({})", size); return; }
    CopyFromEmuSwapped16(s_cmdlist, addr, size * 2);
    uint32_t i = 0;
    auto nxt = [&]() -> uint16_t { return i < 512 ? s_cmdlist[i++] : 0; };
    auto nxt32 = [&]() -> uint32_t { uint32_t hi = nxt(); return (hi << 16) | nxt(); };
    uint32_t pbAddr = 0;
    for (int guard = 0; guard < 1024; guard++)
    {
        uint16_t cmd = nxt();
        switch (cmd)
        {
        case 0x00: SetupProcessing(nxt32()); break;
        case 0x01: { uint32_t a = nxt32(); uint16_t m = nxt(), va = nxt(), vb = nxt(); DownloadAndMixWithVolume(a, m, va, vb); break; }
        case 0x02: pbAddr = nxt32(); break;
        case 0x03: ProcessPBList(pbAddr); break;
        case 0x04: case 0x05: { uint32_t w = nxt32(); uint32_t r = nxt32(); MixAUXSamples(cmd - 0x04, w, r); break; }
        case 0x06: UploadLRS(nxt32()); break;
        case 0x07: SetMainLR(nxt32(), false); break;
        case 0x08: i += 10; break;   // unknown, unused by known games
        case 0x09: MixAUXSamples(1, 0, nxt32()); break;
        case 0x0A: case 0x0B: case 0x0C: break;   // no-ops
        case 0x0D:
        {
            // more commands: continue with another list
            uint32_t a = nxt32();
            uint16_t n = nxt();
            if (n >= 512) { LOG_ERROR("AX: command list too large ({})", n); return; }
            CopyFromEmuSwapped16(s_cmdlist, a, n * 2);
            i = 0;
            break;
        }
        case 0x0E: { uint32_t s = nxt32(); uint32_t lr = nxt32(); OutputSamples(lr, s); break; }
        case 0x0F: return;
        case 0x10: { uint32_t u = nxt32(); uint32_t d = nxt32(); MixAUXBLR(u, d); break; }
        case 0x11: SetMainLR(nxt32(), true); break;
        case 0x12: { uint16_t th = nxt(), fr = nxt(); RunCompressor(th, fr, nxt32(), kMillis); break; }
        case 0x13:
        {
            uint32_t auxaUp = nxt32(), auxbSUp = nxt32();
            uint32_t dl[4];
            for (auto& d : dl) d = nxt32();
            SendAUXAndMix(auxaUp, auxbSUp, dl);
            break;
        }
        default: LOG_WARN("AX (GameCube): unknown command {:x}", cmd); return;
        }
    }
}
