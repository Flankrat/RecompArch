// Copyright 2008 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-only
//
// yunophilia's port of Dolphin's AX code, used here under GPL-2.0-only; to be re-ported
// from Dolphin (relicense unit C6). Dolphin's original is GPL-2.0-or-later.
//
// Modified for RecompArch (used here under GPL-2.0-only; see CREDITS.md): ported from
// Dolphin's Source/Core/Core/HW/DSPHLE/UCodes/AXVoice.h and AXStructs.h and
// Source/Core/Core/DSP/DSPAccelerator.cpp, adapted to RecompArch's DSP.
#pragma once
// Parts of the AX DSP microcode HLE shared by the Wii (ax.cpp) and GameCube (ax_gc.cpp)
// versions: the voice structures both parameter blocks (PBs) contain, the sample
// accelerator, sample rate conversion, mixing and the low-pass filter. Ported from
// Dolphin's AXStructs/AXVoice/DSPAccelerator (GPL-2.0-or-later).
#include "../hw/dsp.h"
#include "../hw/hw.h"
#include "../kernel/memory.h"

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <functional>

namespace axv
{
// ---------------------------------------------------------------- structures (host order)
struct VolumeData { uint16_t volume, volume_delta; };
struct PBInitialTimeDelay { uint16_t on, addrMemHigh, addrMemLow, offsetLeft, offsetRight, targetLeft, targetRight; };
struct PBVolumeEnvelope { int16_t cur_volume, cur_volume_delta; };
struct PBAudioAddr { uint16_t looping, sample_format, loop_addr_hi, loop_addr_lo, end_addr_hi, end_addr_lo, cur_addr_hi, cur_addr_lo; };
struct PBADPCMInfo { int16_t coefs[16]; uint16_t gain, pred_scale; int16_t yn1, yn2; };
struct PBSampleRateConverter { uint16_t ratio_hi, ratio_lo, cur_addr_frac; int16_t last_samples[4]; };
struct PBADPCMLoopInfo { uint16_t pred_scale, yn1, yn2; };
struct PBLowPassFilter { uint16_t on; int16_t yn1; uint16_t a0; int16_t b0; };

enum { SRCTYPE_POLYPHASE = 0, SRCTYPE_LINEAR = 1, SRCTYPE_NEAREST = 2 };

// what a voice mixes into (both ucodes' mixer_control bits are converted to this)
enum AXMixControl : uint32_t
{
    MIX_MAIN_L = 0x000001, MIX_MAIN_L_RAMP = 0x000002, MIX_MAIN_R = 0x000004, MIX_MAIN_R_RAMP = 0x000008,
    MIX_MAIN_S = 0x000010, MIX_MAIN_S_RAMP = 0x000020, MIX_AUXA_L = 0x000040, MIX_AUXA_L_RAMP = 0x000080,
    MIX_AUXA_R = 0x000100, MIX_AUXA_R_RAMP = 0x000200, MIX_AUXA_S = 0x000400, MIX_AUXA_S_RAMP = 0x000800,
    MIX_AUXB_L = 0x001000, MIX_AUXB_L_RAMP = 0x002000, MIX_AUXB_R = 0x004000, MIX_AUXB_R_RAMP = 0x008000,
    MIX_AUXB_S = 0x010000, MIX_AUXB_S_RAMP = 0x020000, MIX_AUXC_L = 0x040000, MIX_AUXC_L_RAMP = 0x080000,
    MIX_AUXC_R = 0x100000, MIX_AUXC_R_RAMP = 0x200000, MIX_AUXC_S = 0x400000, MIX_AUXC_S_RAMP = 0x800000,
};

inline uint32_t HILO(uint16_t hi, uint16_t lo) { return ((uint32_t)hi << 16) | lo; }
inline int16_t ClampS16(int64_t s) { return (int16_t)std::clamp<int64_t>(s, -0x8000, 0x7FFF); }

// Sample data. On a GameCube it is in ARAM (the DSP's own 16 MiB, filled by ARAM DMA,
// hw/dsp.cpp); a Wii has no ARAM and the addresses are physical main memory.
inline uint8_t ReadARAM(uint32_t a)
{
    if (g_isGameCube) return DSP_ARAM()[a & (kAramSize - 1)];
    return *PhysPtr(a);
}

// guest memory helpers (DSP addresses are physical)
inline void CopyFromEmuSwapped16(uint16_t* dst, uint32_t addr, size_t bytes)
{
    const uint8_t* p = PhysPtr(addr);
    for (size_t i = 0; i < bytes / 2; i++) dst[i] = (uint16_t)((p[2 * i] << 8) | p[2 * i + 1]);
}
inline void CopyToEmuSwapped16(uint32_t addr, const uint16_t* src, size_t bytes)
{
    uint8_t* p = PhysPtr(addr);
    for (size_t i = 0; i < bytes / 2; i++) { p[2 * i] = (uint8_t)(src[i] >> 8); p[2 * i + 1] = (uint8_t)src[i]; }
}
inline void CopyToEmuSwapped32(uint32_t addr, const int* src, size_t bytes)
{
    uint8_t* p = PhysPtr(addr);
    for (size_t i = 0; i < bytes / 4; i++)
    {
        uint32_t v = (uint32_t)src[i];
        p[4 * i] = v >> 24; p[4 * i + 1] = v >> 16; p[4 * i + 2] = v >> 8; p[4 * i + 3] = v;
    }
}
inline void CopyFromEmuSwapped32(int* dst, uint32_t addr, size_t bytes)
{
    const uint8_t* p = PhysPtr(addr);
    for (size_t i = 0; i < bytes / 4; i++)
        dst[i] = (int)(((uint32_t)p[4 * i] << 24) | ((uint32_t)p[4 * i + 1] << 16) | ((uint32_t)p[4 * i + 2] << 8) | p[4 * i + 3]);
}

// ---------------------------------------------------------------- accelerator
// The DSP's sample reader: decodes ADPCM / PCM8 / PCM16 at the voice's current address and
// handles the loop or end of the sample.
template <class PB>
struct Accelerator
{
    uint32_t start = 0, end = 0, cur = 0;
    uint16_t format = 0;
    int16_t gain = 0, yn1 = 0, yn2 = 0;
    uint16_t predScale = 0;
    bool readsStopped = false;
    PB* pb = nullptr;   // the voice being played

    void SetStart(uint32_t a) { start = a & 0x3FFFFFFF; }
    void SetEnd(uint32_t a) { end = a & 0x3FFFFFFF; }
    void SetCur(uint32_t a) { cur = a & 0xBFFFFFFF; }
    void SetYn2(int16_t v) { yn2 = v; readsStopped = false; }
    void SetPred(uint16_t v) { predScale = v & 0x7F; }

    uint16_t GetCurrentSample()
    {
        uint16_t val = 0;
        switch (format & 3)
        {
        case 0: val = ReadARAM(cur >> 1); val = (cur & 1) ? (val & 0xF) : (val >> 4); break;
        case 1: val = ReadARAM(cur); break;
        case 2: val = (uint16_t)((ReadARAM(cur * 2) << 8) | ReadARAM(cur * 2 + 1)); break;
        default: break;
        }
        return val;
    }

    void OnSampleReadEnd()
    {
        if (pb->audio_addr.looping)
        {
            SetPred(pb->adpcm_loop_info.pred_scale);
            if (pb->is_stream != 1)
            {
                yn1 = (int16_t)pb->adpcm_loop_info.yn1;
                SetYn2((int16_t)pb->adpcm_loop_info.yn2);
            }
            else
            {
                SetYn2(yn2);
                // a GameCube voice counts how often a stream looped
                if constexpr (requires { pb->loop_counter; }) pb->loop_counter++;
            }
        }
        else
        {
            pb->running = 0;
        }
    }

    uint16_t ReadSample(const int16_t* coefs)
    {
        if (readsStopped) return 0;
        uint16_t val = 0;
        uint32_t stepSize = 0;
        uint32_t decode = (format >> 2) & 3;
        int16_t raw = (int16_t)GetCurrentSample();
        int coefIdx = (predScale >> 4) & 7;
        int32_t c1 = coefs[coefIdx * 2], c2 = coefs[coefIdx * 2 + 1];
        if (decode == 0)
        {
            raw &= 0xF;
            int scale = 1 << (predScale & 0xF);
            if (raw >= 8) raw -= 16;
            int32_t v32 = (scale * raw) + ((0x400 + c1 * yn1 + c2 * yn2) >> 11);
            val = (uint16_t)ClampS16(v32);
            stepSize = 2;
            yn2 = yn1;
            yn1 = (int16_t)val;
            cur += 1;
            if ((end & 0xF) == 0 && cur == end)
                cur = start + 1;
            else if ((end & 0xF) == 1 && cur == end - 1)
                cur = start;
            else if ((cur & 15) == 0)
            {
                predScale = ReadARAM((cur & ~15u) >> 1);
                cur += 2;
                stepSize += 2;
            }
        }
        else
        {
            int gs = 0;
            switch ((format >> 4) & 3) { case 0: gs = 11; break; case 1: gs = 0; break; case 2: gs = 16; break; }
            int32_t v32 = (((int32_t)gain * raw) >> gs) + ((c1 * yn1) >> gs) + ((c2 * yn2) >> gs);
            val = (uint16_t)(int16_t)v32;
            yn2 = yn1;
            yn1 = (int16_t)val;
            stepSize = 2;
            if (decode != 1) cur += 1;
        }
        if (cur == end + stepSize - 1)
        {
            cur = start;
            readsStopped = true;
            OnSampleReadEnd();
        }
        SetCur(cur);
        return val;
    }
};

// ---------------------------------------------------------------- voice processing
inline uint32_t Resample(const std::function<int16_t(uint32_t)>& input, int16_t* output, uint32_t count, int16_t* last, uint32_t pos, uint32_t ratio, int srctype, const int16_t* coeffs)
{
    int readCount = 0;
    if (coeffs && srctype == SRCTYPE_POLYPHASE)
    {
        int16_t temp[4];
        uint32_t idx = 0;
        temp[idx++ & 3] = last[0]; temp[idx++ & 3] = last[1]; temp[idx++ & 3] = last[2]; temp[idx++ & 3] = last[3];
        for (uint32_t i = 0; i < count; ++i)
        {
            pos += ratio;
            while (pos >= 0x10000)
            {
                temp[idx++ & 3] = input(readCount++);
                pos -= 0x10000;
            }
            uint16_t frac = ((pos & 0xFFFF) >> 9) << 2;
            const int16_t* c = &coeffs[frac];
            int64_t t0 = temp[idx++ & 3], t1 = temp[idx++ & 3], t2 = temp[idx++ & 3], t3 = temp[idx++ & 3];
            int64_t s = (t0 * c[0] + t1 * c[1] + t2 * c[2] + t3 * c[3]) >> 15;
            output[i] = ClampS16(s);
        }
        last[3] = temp[--idx & 3]; last[2] = temp[--idx & 3]; last[1] = temp[--idx & 3]; last[0] = temp[--idx & 3];
    }
    else if (srctype == SRCTYPE_LINEAR || srctype == SRCTYPE_POLYPHASE)
    {
        int16_t temp[4];
        uint32_t idx = 0;
        temp[idx++ & 3] = last[0]; temp[idx++ & 3] = last[1]; temp[idx++ & 3] = last[2]; temp[idx++ & 3] = last[3];
        for (uint32_t i = 0; i < count; ++i)
        {
            pos += ratio;
            while (pos >= 0x10000)
            {
                temp[idx++ & 3] = input(readCount++);
                pos -= 0x10000;
            }
            uint16_t frac = pos & 0xFFFF;
            uint16_t inv = (uint16_t)-(int)frac;
            int16_t s;
            if (frac)
            {
                int32_t s0 = temp[idx++ & 3], s1 = temp[idx++ & 3];
                s = (int16_t)(((s0 * inv) + (s1 * frac)) >> 16);
                idx += 2;
            }
            else
            {
                s = temp[idx++ & 3];
                idx += 3;
            }
            output[i] = s;
        }
        last[3] = temp[--idx & 3]; last[2] = temp[--idx & 3]; last[1] = temp[--idx & 3]; last[0] = temp[--idx & 3];
    }
    else
    {
        for (uint32_t i = 0; i < count; ++i) output[i] = input(i);
        memcpy(last, output + count - 4, 4 * sizeof(int16_t));
    }
    return pos;
}

inline void MixAdd(int* out, const int16_t* in, uint32_t count, VolumeData* vd, int16_t* dpop, bool ramp)
{
    uint16_t& volume = vd->volume;
    uint16_t delta = ramp ? vd->volume_delta : 0;
    for (uint32_t i = 0; i < count; ++i)
    {
        int64_t s = in[i];
        s *= volume;
        s >>= 15;
        int16_t s16 = ClampS16((int32_t)s);
        out[i] += s16;
        volume += delta;
        *dpop = s16;
    }
}

inline void LowPass(int16_t* s, uint32_t count, PBLowPassFilter& f)
{
    for (uint32_t i = 0; i < count; ++i)
        f.yn1 = s[i] = ClampS16((f.a0 * (int32_t)s[i] + f.b0 * (int32_t)f.yn1) >> 15);
}
}   // namespace axv
