// Copyright 2008 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
//
// Modified for RecompArch (used here under GPL-2.0-or-later; see CREDITS.md): the mail
// protocol follows Dolphin's Source/Core/Core/HW/DSPHLE/UCodes/Zelda.cpp, adapted to
// RecompArch's DSP.
//
// The DSP microcode Nintendo's own games use (JAudio's "DAC" ucode; Dolphin calls it Zelda):
// Animal Crossing, Pikmin 1/2, Luigi's Mansion, Super Mario Sunshine, Wind Waker, Twilight
// Princess, Four Swords Adventures, Mario Kart: Double Dash, Super Mario Galaxy... The
// mail protocol follows Dolphin's DSPHLE/UCodes/Zelda.cpp (GPL-2.0-or-later; RecompArch is
// GPL-3.0-or-later): commands arrive as mails, each acknowledged; rendering is synchronised
// with the CPU frame by frame (and, in the standard protocol, 16 voices at a time).
//
// Before this every ucode was answered as AX, so these games waited forever for replies
// AX never sends. This answers the protocol and mixes the voices the way the ucode does
// (Dolphin's ZeldaAudioRenderer): ARAM PCM8/PCM16/AFC and main-RAM PCM sources, the
// built-in waves, resampling, low-pass/biquad filters, volume ramps, Dolby quadrants
// and the reverb send. Left unported, as in Dolphin: the variable FIR filter and the
// back-channel surround filter.
#include "dsp.h"
#include "../kernel/memory.h"
#include "../log.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstring>

namespace
{
// per-version behaviour (Dolphin's ZeldaUCodeFlag, only the bits the protocol uses)
enum : uint32_t
{
    NO_ARAM = 0x001, MAKE_DOLBY_LOUDER = 0x002, LIGHT_PROTOCOL = 0x004, FOUR_MIXING_DESTS = 0x008,
    TINY_VPB = 0x010, VOLUME_EXPLICIT_STEP = 0x020, SYNC_PER_FRAME = 0x040, NO_CMD_0D = 0x080,
    SUPPORTS_GBA_CRYPTO = 0x100, WEIRD_CMD_0C = 0x200, COMBINED_CMD_0D = 0x400,
};
struct Version { uint32_t crc, flags; const char* games; };
const Version kVersions[] = {
    { 0x24B22038, LIGHT_PROTOCOL | FOUR_MIXING_DESTS | TINY_VPB | VOLUME_EXPLICIT_STEP | NO_CMD_0D | WEIRD_CMD_0C,
      "GameCube IPL (NTSC)" },
    { 0x6BA3B3EA, LIGHT_PROTOCOL | FOUR_MIXING_DESTS | NO_CMD_0D, "GameCube IPL (PAL)" },
    { 0xDF059F68, LIGHT_PROTOCOL | NO_CMD_0D | SUPPORTS_GBA_CRYPTO, "Pikmin demo" },
    { 0x4BE6A5CB, LIGHT_PROTOCOL | NO_CMD_0D | SUPPORTS_GBA_CRYPTO, "Pikmin, Animal Crossing" },
    { 0x42F64AC4, LIGHT_PROTOCOL | NO_CMD_0D | WEIRD_CMD_0C, "Luigi's Mansion" },
    { 0x267FD05A, SYNC_PER_FRAME | NO_CMD_0D, "Pikmin (PAL)" },
    { 0x56D36052, SYNC_PER_FRAME | NO_CMD_0D, "Super Mario Sunshine" },
    { 0x86840740, 0, "Wind Waker" },
    { 0x2FCDF1EC, MAKE_DOLBY_LOUDER, "Zelda collections, Four Swords, Mario Kart DD, Pikmin 2" },
    { 0x6CA33A6D, MAKE_DOLBY_LOUDER | COMBINED_CMD_0D, "Twilight Princess (GC), DK Jungle Beat" },
    { 0x6C3F6F94, NO_ARAM | MAKE_DOLBY_LOUDER | COMBINED_CMD_0D, "Twilight Princess (Wii)" },
    { 0xD643001F, NO_ARAM | MAKE_DOLBY_LOUDER | COMBINED_CMD_0D, "Super Mario Galaxy 1/2" },
    { 0xB7EB9A9C, NO_ARAM | MAKE_DOLBY_LOUDER | COMBINED_CMD_0D, "Pikmin (New Play Control)" },
    { 0xEAEB38CC, NO_ARAM | MAKE_DOLBY_LOUDER | COMBINED_CMD_0D, "Pikmin 2 (New Play Control)" },
};

// task mails (Dolphin's UCodes.h)
constexpr uint32_t DSP_INIT = 0xDCD10000, DSP_SYNC = 0xDCD10004, DSP_FRAME_END = 0xDCD10005;
constexpr uint32_t TASK_MAIL_TO_DSP = 0xCDD10000, MAIL_RESUME = 0xCDD10000, MAIL_NEW_UCODE = 0xCDD10001,
                   MAIL_RESET = 0xCDD10002, MAIL_CONTINUE = 0xCDD10003;
constexpr uint32_t kFrameBytes = 0x50 * 2;   // one frame: 80 samples per channel, 16-bit

enum class State { Waiting, Rendering, WritingCmd, Halted };

struct Zelda
{
    uint32_t flags = 0;
    State state = State::Waiting;
    uint32_t expectedCmdMails = 0;
    uint32_t cmd[64] = {};
    uint32_t readOff = 0, writeOff = 0, pending = 0;
    bool canExecute = true;
    // rendering: frames asked for, the one being made, voices per frame and the
    // voices the CPU has allowed so far (standard protocol: 16 at a time)
    uint32_t requestedFrames = 0, currFrame = 0, voicesPerFrame = 0, currVoice = 0, syncMaxVoice = 0;
    bool syncSecondHalf = false;
    // one bit per voice (bit 15 = first of each group of 16): set = mix it this frame
    std::array<uint16_t, 256> skipFlags{};
} z;

bool Light() { return z.flags & LIGHT_PROTOCOL; }
bool RenderingInProgress() { return z.currFrame != z.requestedFrames; }

void Write32(uint32_t v) { z.cmd[z.writeOff] = v; z.writeOff = (z.writeOff + 1) % 64; }
uint32_t Read32()
{
    if (z.readOff == z.writeOff) { LOG_WARN("DSP (Zelda): reading too many command words"); return 0; }
    uint32_t v = z.cmd[z.readOff];
    z.readOff = (z.readOff + 1) % 64;
    return v;
}

void Ack(bool doneRendering, uint16_t sync)
{
    if (Light())
    {
        // the light protocol answers with the command handler's address in DSP code
        DSP_PushMail(0x80000000u | (2 * ((sync >> 8) & 0x7F) + 0x62), false, 0);
        return;
    }
    DSP_PushMail(doneRendering ? DSP_FRAME_END : DSP_SYNC, true, 0);
    if (!doneRendering) DSP_PushMail(0xF3550000u | sync, false, 0);
}

// ---------------------------------------------------------------------------------------
// The mixer: Dolphin's ZeldaAudioRenderer, ported. Each frame is 0x50 samples per channel.
// Every voice (VPB, a 0xC0-word block in RAM) makes 0x50 input samples (from ARAM PCM/AFC,
// main RAM PCM, or a built-in wave), runs its filters, and is added into mixing buffers
// at a volume that ramps from its current to its target value. Front left/right are then
// scaled by the output volume and written to the game's buffers.
// ---------------------------------------------------------------------------------------
using MixingBuffer = std::array<int16_t, 0x50>;

// two 16-bit halves (_h, _l) read and written as one 32-bit value
#define Z_ACCESSOR32(f, Name)                                                         \
    uint32_t Get##Name() const { return ((uint32_t)f##_h << 16) | f##_l; }          \
    void Set##Name(uint32_t v) { f##_h = (uint16_t)(v >> 16); f##_l = (uint16_t)v; }

#pragma pack(push, 1)
struct VPB
{
    uint16_t enabled, done, resampling_ratio, unk_03, reset_vpb, end_reached, use_constant_sample,
        samples_to_keep_count;
    struct Channel { uint16_t id; int16_t target_volume, current_volume; uint16_t unk; } channels[6];
    uint16_t unk_20_28[8];
    uint16_t dolby_voice_position;
    uint8_t DolbyX() const { return (dolby_voice_position >> 8) & 0x7F; }
    uint8_t DolbyY() const { return dolby_voice_position & 0x7F; }
    int16_t dolby_reverb_factor, dolby_volume_current, dolby_volume_target;
    uint16_t use_dolby_volume, unk_2D, unk_2E, unk_2F;
    uint16_t current_pos_frac, unk_31, afc_remaining_decoded_samples;
    int16_t constant_sample;
    uint16_t current_position_h, current_position_l;
    Z_ACCESSOR32(current_position, CurrentPosition)
    uint16_t samples_before_loop, unk_37;
    uint16_t current_aram_addr_h, current_aram_addr_l;
    Z_ACCESSOR32(current_aram_addr, CurrentARAMAddr)
    uint16_t remaining_length_h, remaining_length_l;
    Z_ACCESSOR32(remaining_length, RemainingLength)
    int16_t resample_buffer[4];
    int16_t variable_fir_history[20];
    int16_t biquad_xn1, biquad_xn2, biquad_yn1, biquad_yn2;
    int16_t afc_remaining_samples[0x10];
    int16_t* AFCYN2() { return &afc_remaining_samples[0xE]; }
    int16_t* AFCYN1() { return &afc_remaining_samples[0xF]; }
    int16_t low_pass_yn1, low_pass_xn1;
    uint16_t unk_6A_80[0x80 - 0x6A];
    // ---- 0x80: read-only part (never written back) ----
    uint16_t samples_source_type, is_looping;
    int16_t loop_yn1, loop_yn2;
    uint16_t filter_bits;   // bits 0-4: variable FIR size, bit 5: biquad on
    uint16_t end_requested, unk_86, unk_87;
    uint16_t loop_address_h, loop_address_l;
    Z_ACCESSOR32(loop_address, LoopAddress)
    uint16_t loop_start_position_h, loop_start_position_l;
    Z_ACCESSOR32(loop_start_position, LoopStartPosition)
    uint16_t base_address_h, base_address_l;
    Z_ACCESSOR32(base_address, BaseAddress)
    uint16_t unk_8E, unk_8F;
    uint16_t variable_fir_coeffs[20];
    int16_t biquad_bn1, biquad_bn2, biquad_an1, biquad_an2;
    uint16_t low_pass_coeff;
    uint16_t padding[0xC0];

    bool BiquadOn() const { return (filter_bits >> 5) & 1; }

    // a few ucodes (GC IPL) use 0x80-word VPBs; move the parts to where the full layout has them
    void Uncompress()
    {
        uint16_t* w = (uint16_t*)this;
        for (int i = 0; i < 0x40; ++i) { w[0x80 + i] = w[0x40 + i]; w[0x40 + i] = 0; }
        for (int i = 0; i < 0x10; ++i) { w[0x58 + i] = w[0x30 + i]; w[0x30 + i] = 0; }
        for (int i = 0; i < 0x18; ++i) { w[0x30 + i] = w[0x18 + i]; w[0x18 + i] = 0; }
    }
    void Compress()
    {
        uint16_t* w = (uint16_t*)this;
        for (int i = 0; i < 0x18; ++i) { w[0x18 + i] = w[0x30 + i]; w[0x30 + i] = 0; }
        for (int i = 0; i < 0x10; ++i) { w[0x30 + i] = w[0x58 + i]; w[0x58 + i] = 0; }
        for (int i = 0; i < 0x40; ++i) { w[0x40 + i] = w[0x80 + i]; w[0x80 + i] = 0; }
    }
};
struct ReverbPB
{
    uint16_t enabled, circular_buffer_size, circular_buffer_base_h, circular_buffer_base_l;
    Z_ACCESSOR32(circular_buffer_base, CircularBufferBase)
    struct Destination { uint16_t buffer_id, volume; } dest[2];
    int16_t filter_coeffs[8];
};
#pragma pack(pop)
#undef Z_ACCESSOR32
// the word offsets the ucode uses (checked so a layout slip can't go unnoticed)
static_assert(offsetof(VPB, current_pos_frac) == 0x30 * 2);
static_assert(offsetof(VPB, low_pass_yn1) == 0x68 * 2);
static_assert(offsetof(VPB, samples_source_type) == 0x80 * 2);
static_assert(offsetof(VPB, low_pass_coeff) == 0xA8 * 2);
static_assert(sizeof(ReverbPB) == 0x10 * 2);

enum SourceType : uint16_t
{
    SRC_SQUARE_WAVE = 0, SRC_SAW_WAVE = 1, SRC_SQUARE_WAVE_25PCT = 3, SRC_CONST_PATTERN_1 = 4,
    SRC_AFC_LQ_FROM_ARAM = 5, SRC_CONST_PATTERN_0 = 7, SRC_PCM8_FROM_ARAM = 8, SRC_AFC_HQ_FROM_ARAM = 9,
    SRC_CONST_PATTERN_0_VARIABLE_STEP = 10, SRC_CONST_PATTERN_2 = 11, SRC_CONST_PATTERN_3 = 12,
    SRC_PCM16_FROM_ARAM = 16, SRC_PCM16_FROM_MRAM = 33,
};

// big-endian 16-bit words between game RAM and host arrays
void ReadWords(uint32_t addr, void* dst, size_t bytes)
{
    const uint8_t* p = PhysPtr(addr);
    uint16_t* d = (uint16_t*)dst;
    for (size_t i = 0; i < bytes / 2; ++i) d[i] = (uint16_t)((p[2 * i] << 8) | p[2 * i + 1]);
}
void WriteWords(uint32_t addr, const void* src, size_t bytes)
{
    uint8_t* p = PhysPtr(addr);
    const uint16_t* s = (const uint16_t*)src;
    for (size_t i = 0; i < bytes / 2; ++i) { p[2 * i] = (uint8_t)(s[i] >> 8); p[2 * i + 1] = (uint8_t)s[i]; }
}

template <typename T> T Clamp16(T v) { return v < -0x8000 ? -0x8000 : v > 0x7FFF ? 0x7FFF : v; }

struct Renderer
{
    bool prepared = false;
    uint32_t outL = 0, outR = 0;
    uint16_t outVolume = 0;
    MixingBuffer frontL{}, frontR{}, backL{}, backR{}, frontLRev{}, frontRRev{}, backLRev{}, backRRev{},
        unk0Rev{}, unk1Rev{}, unk0{}, unk1{}, unk2{};
    uint32_t vpbBase = 0, reverbBase = 0, aramBase = 0;
    std::array<int16_t, 0x80> sine{};
    std::array<int16_t, 0x100> patterns{}, resampleCoeffs{};
    std::array<int16_t, 0x20> afcCoeffs{};
    std::array<uint16_t, 4> reverbFrames{};
    std::array<int16_t, 8> unk0RevLast8{}, unk1RevLast8{}, frontLRevLast8{}, frontRRevLast8{};
} r;

// 1.15 or 4.12 fixed-point volume applied in place
template <int B> void ApplyVolume(MixingBuffer& buf, uint16_t vol)
{
    for (int16_t& s : buf)
    {
        int32_t tmp = (int32_t)((uint32_t)s * (uint32_t)vol);
        tmp >>= 16 - B;
        s = (int16_t)Clamp16(tmp);
    }
}
// adds src*vol into dst, vol (16.16) ramping by step each sample; returns the final volume
int32_t AddWithRamp(MixingBuffer& dst, const MixingBuffer& src, int32_t vol, int32_t step)
{
    if (!vol && !step) return vol;
    for (size_t i = 0; i < dst.size(); ++i)
    {
        dst[i] += (int16_t)(((vol >> 16) * src[i]) >> 16);
        vol = (int32_t)((uint32_t)vol + (uint32_t)step);   // wraps like the DSP's accumulator
    }
    return vol;
}
void AddWithVolume(int16_t* dst, const int16_t* src, size_t count, uint16_t vol)
{
    while (count--)
    {
        int32_t v = ((int32_t)*src++ * (int32_t)vol) >> 15;
        *dst++ += (int16_t)Clamp16(v);
    }
}

// a buffer "ID" is its address in the DSP's own memory
MixingBuffer* BufferForID(uint16_t id)
{
    switch (id)
    {
    case 0x0D00: return &r.frontL;   case 0x0D60: return &r.frontR;
    case 0x0F40: return &r.backL;    case 0x0CA0: return &r.backR;
    case 0x0E80: return &r.frontLRev; case 0x0EE0: return &r.frontRRev;
    case 0x0C00: return &r.backLRev; case 0x0C50: return &r.backRRev;
    case 0x0DC0: return &r.unk0Rev;  case 0x0E20: return &r.unk1Rev;
    case 0x09A0: return &r.unk0;     case 0x0FA0: return &r.unk1;   case 0x0B00: return &r.unk2;
    default: return nullptr;
    }
}

// where an ARAM range is: the GameCube's ARAM, or (Wii, no ARAM) main memory; null if out of range
const uint8_t* AramPtr(uint32_t off, size_t size)
{
    if (z.flags & NO_ARAM) return PhysPtr(r.aramBase + off);
    if (off >= kAramSize || size > kAramSize - off) return nullptr;
    return DSP_ARAM() + off;
}

void ApplyReverb(bool post)
{
    if (!r.reverbBase) return;
    MixingBuffer* bufs[4] = { &r.unk0Rev, &r.unk1Rev, &r.frontLRev, &r.frontRRev };
    std::array<int16_t, 8>* last8[4] = { &r.unk0RevLast8, &r.unk1RevLast8, &r.frontLRevLast8, &r.frontRRevLast8 };
    for (uint16_t idx = 0; idx < 4; ++idx)
    {
        ReverbPB rpb{};
        ReadWords(r.reverbBase + idx * sizeof(ReverbPB), &rpb, sizeof(ReverbPB));
        if (!rpb.enabled) continue;
        uint16_t frame = r.reverbFrames[idx];
        uint32_t mram = rpb.GetCircularBufferBase() + frame * 0x50 * 2;
        if (!post)
        {
            // the history buffer in RAM, with the previous frame's last 8 samples in front (FIR order 8)
            std::array<int16_t, 0x58> buf;
            for (int i = 0; i < 8; ++i) buf[i] = (*last8[idx])[i];
            ReadWords(mram, &buf[8], 0x50 * 2);
            for (int i = 0; i < 8; ++i) (*last8[idx])[i] = buf[0x50 + i];
            auto filter = [&] {
                for (int i = 0; i < 0x50; ++i)
                {
                    uint32_t s = 0;   // 32-bit wrapping sum, as on the DSP
                    for (int j = 0; j < 8; ++j) s += (uint32_t)((int32_t)buf[i + j] * rpb.filter_coeffs[j]);
                    buf[i] = (int16_t)Clamp16((int32_t)s >> 15);
                }
            };
            if (rpb.enabled & 1) filter();   // pre-filter
            for (const auto& d : rpb.dest)
                if (d.buffer_id)
                    if (MixingBuffer* dst = BufferForID(d.buffer_id)) AddWithVolume(dst->data(), buf.data(), 0x50, d.volume);
            if (rpb.enabled & 2) filter();   // post-filter
            for (int i = 0; i < 0x50; ++i) (*bufs[idx])[i] = buf[i];
        }
        else
        {
            WriteWords(mram, bufs[idx]->data(), sizeof(MixingBuffer));
            r.reverbFrames[idx] = rpb.circular_buffer_size ? (uint16_t)((frame + 1) % rpb.circular_buffer_size) : 0;
        }
    }
}

void PrepareFrame()
{
    if (r.prepared) return;
    r.frontL.fill(0);
    r.frontR.fill(0);
    ApplyVolume<1>(r.backL, 0x6784);
    ApplyVolume<1>(r.backR, 0x6784);
    // last frame's reverb comes back into the reverb sends
    ApplyReverb(false);
    AddWithVolume(r.frontLRev.data(), r.backLRev.data(), 0x50, 0x7FFF);
    AddWithVolume(r.frontRRev.data(), r.backLRev.data(), 0x50, 0xB820);
    AddWithVolume(r.frontLRev.data(), r.backRRev.data() + 0x28, 0x28, 0xB820);
    AddWithVolume(r.frontRRev.data(), r.backRRev.data() + 0x28, 0x28, 0x7FFF);
    r.backLRev.fill(0);
    r.backRRev.fill(0);

    // patterns 2 and 3 change every frame (0 and 1 are constant). The DSP's 32-bit sums
    // wrap, so they're done in unsigned math (signed overflow is undefined in C++).
    auto wrap = [](uint32_t x) { return (int32_t)x; };
    int16_t* p2 = r.patterns.data() + 2 * 0x40;
    int32_t yn2 = p2[0x3E], yn1 = p2[0x3F], v;
    for (int i = 0; i < 0x40; i += 2)
    {
        v = wrap((uint32_t)(yn2 * yn1) - ((uint32_t)p2[i] << 16));
        yn2 = yn1; yn1 = p2[i]; p2[i] = (int16_t)(v >> 16);
        v = wrap(2u * ((uint32_t)(yn2 * yn1) + ((uint32_t)p2[i + 1] << 16)));
        yn2 = yn1; yn1 = p2[i + 1]; p2[i + 1] = (int16_t)(v >> 16);
    }
    int16_t* p3 = r.patterns.data() + 3 * 0x40;
    yn2 = p3[0x3E];
    yn1 = p3[0x3F];
    int16_t acc = (int16_t)yn1;
    int16_t step = (int16_t)(p3[0] + (wrap((uint32_t)(yn1 * yn2) + ((uint32_t)yn2 << 16) + (uint32_t)yn1) >> 16));
    step = (int16_t)((step & 0x1FF) | 0x2000);
    for (int32_t i = 0; i < 0x40; ++i) p3[i] = (int16_t)(acc + (i + 1) * step);
    r.prepared = true;
}

void FetchVPB(uint16_t id, VPB* vpb)
{
    uint32_t size = ((z.flags & TINY_VPB) ? 0x80 : 0xC0) * 2;
    ReadWords(r.vpbBase + id * size, vpb, size);
    if (z.flags & TINY_VPB) vpb->Uncompress();
}
void StoreVPB(uint16_t id, VPB* vpb)
{
    uint32_t size = ((z.flags & TINY_VPB) ? 0x80 : 0xC0) * 2;
    if (z.flags & TINY_VPB) vpb->Compress();
    WriteWords(r.vpbBase + id * size, vpb, size - 0x80);   // only the first part is written back
}

uint16_t NeededRawSamples(const VPB& vpb) { return (uint16_t)((vpb.current_pos_frac + 0x50 * vpb.resampling_ratio) >> 12); }

void Resample(VPB* vpb, const int16_t* src, MixingBuffer& dst)
{
    uint32_t ratio = vpb->resampling_ratio, pos = vpb->current_pos_frac;   // 20.12
    if ((ratio >> 12) >= 4)
        for (int16_t& d : dst) { pos += ratio; d = src[pos >> 12]; }   // >4:1, no interpolation
    else
        for (int16_t& d : dst)
        {
            // 4-tap filter; the coefficients picked by the top 6 bits of the fraction
            const int16_t* c = &r.resampleCoeffs[((pos & 0xFFF) >> 6) * 4];
            const int16_t* in = &src[pos >> 12];
            int64_t s = 0;
            for (int i = 0; i < 4; ++i) s += (int64_t)2 * c[i] * in[i];
            d = (int16_t)Clamp16<int64_t>(s >> 16);
            pos += ratio;
        }
    for (int i = 0; i < 4; ++i) vpb->resample_buffer[i] = src[(pos >> 12) + i];
    vpb->constant_sample = dst[dst.size() - 1];
    vpb->current_pos_frac = pos & 0xFFF;
}

template <typename T> void DownloadPCM(int16_t* dst, VPB* vpb, uint16_t count)
{
    if (vpb->done) { std::fill(dst, dst + count, 0); return; }
    if (vpb->reset_vpb)
    {
        vpb->SetRemainingLength(vpb->GetLoopStartPosition() - vpb->GetCurrentPosition());
        vpb->SetCurrentARAMAddr(vpb->GetBaseAddress() + vpb->GetCurrentPosition() * sizeof(T));
    }
    vpb->end_reached = false;
    int emptyReads = 0;
    while (count)
    {
        if (vpb->end_reached)
        {
            vpb->end_reached = false;
            if (!vpb->is_looping) { std::fill(dst, dst + count, 0); vpb->done = true; break; }
            vpb->SetCurrentPosition(vpb->GetLoopAddress());
            vpb->SetRemainingLength(vpb->GetLoopStartPosition() - vpb->GetCurrentPosition());
            vpb->SetCurrentARAMAddr(vpb->GetBaseAddress() + vpb->GetCurrentPosition() * sizeof(T));
        }
        uint16_t n = (uint16_t)std::min(vpb->GetRemainingLength(), (uint32_t)count);
        const uint8_t* p = AramPtr(vpb->GetCurrentARAMAddr(), n * sizeof(T));
        for (uint16_t i = 0; i < n; ++i)
        {
            if (!p) { *dst++ = 0; continue; }
            if constexpr (sizeof(T) == 1) *dst++ = (int16_t)((int8_t)p[i] << 8);
            else *dst++ = (int16_t)((p[2 * i] << 8) | p[2 * i + 1]);
        }
        vpb->SetRemainingLength(vpb->GetRemainingLength() - n);
        vpb->SetCurrentARAMAddr(vpb->GetCurrentARAMAddr() + n * sizeof(T));
        count -= n;
        if (!vpb->GetRemainingLength()) vpb->end_reached = true;
        // a loop of length 0 would spin forever (bad VPB data): pad with silence instead
        if (!n && ++emptyReads > 2) { std::fill(dst, dst + count, 0); break; }
    }
}

// AFC: Nintendo's 4-bit (9 bytes / 16 samples) or 2-bit (5 bytes) ADPCM
void DecodeAFC(VPB* vpb, int16_t* dst, size_t blocks)
{
    uint32_t addr = vpb->GetCurrentARAMAddr();
    const uint8_t* src = AramPtr(addr, blocks * vpb->samples_source_type);
    vpb->SetCurrentARAMAddr(addr + (uint32_t)blocks * vpb->samples_source_type);
    if (!src) { std::fill(dst, dst + blocks * 16, 0); return; }
    for (size_t b = 0; b < blocks; ++b)
    {
        int16_t nib[16];
        int16_t delta = (int16_t)(1 << ((*src >> 4) & 0xF));
        int16_t idx = *src & 0xF;
        src++;
        if (vpb->samples_source_type == SRC_AFC_HQ_FROM_ARAM)
        {
            for (int i = 0; i < 16; i += 2) { nib[i] = *src >> 4; nib[i + 1] = *src & 0xF; src++; }
            for (int16_t& n : nib) n = (int16_t)((int16_t)(n << 12) >> 1);
        }
        else
        {
            for (int i = 0; i < 16; i += 4)
            {
                nib[i] = (*src >> 6) & 3; nib[i + 1] = (*src >> 4) & 3;
                nib[i + 2] = (*src >> 2) & 3; nib[i + 3] = *src & 3;
                src++;
            }
            for (int16_t& n : nib) n = (int16_t)((int16_t)(n << 14) >> 1);
        }
        int32_t yn1 = *vpb->AFCYN1(), yn2 = *vpb->AFCYN2();
        for (int16_t n : nib)
        {
            int32_t s = delta * n + yn1 * r.afcCoeffs[idx * 2] + yn2 * r.afcCoeffs[idx * 2 + 1];
            s = Clamp16(s >> 11);
            *dst++ = (int16_t)s;
            yn2 = yn1;
            yn1 = s;
        }
        *vpb->AFCYN2() = (int16_t)yn2;
        *vpb->AFCYN1() = (int16_t)yn1;
    }
}

void DownloadAFC(int16_t* dst, VPB* vpb, uint16_t count)
{
    if (vpb->reset_vpb)
    {
        *vpb->AFCYN1() = 0;
        *vpb->AFCYN2() = 0;
        vpb->afc_remaining_decoded_samples = 0;
        vpb->SetRemainingLength(vpb->GetLoopStartPosition());
        vpb->SetCurrentARAMAddr(vpb->GetBaseAddress());
    }
    if (vpb->done) { std::fill(dst, dst + count, 0); return; }
    if (vpb->afc_remaining_decoded_samples > 0x10) vpb->afc_remaining_decoded_samples = 0x10;
    for (int guard = 0; guard < 64; ++guard)   // the ucode loops until it has enough; cap it for broken data
    {
        // already-decoded samples left from last time first
        uint16_t out = std::min(vpb->afc_remaining_decoded_samples, count);
        int16_t* base = &vpb->afc_remaining_samples[0x10 - vpb->afc_remaining_decoded_samples];
        for (uint16_t i = 0; i < out; ++i) *dst++ = base[i];
        vpb->afc_remaining_decoded_samples -= out;
        count -= out;
        if (count == 0) return;
        if (count <= vpb->GetRemainingLength())
        {
            uint16_t blocks = (count + 0xF) >> 4;
            uint16_t decoded = blocks << 4;
            if (decoded < vpb->GetRemainingLength())
            {
                vpb->afc_remaining_decoded_samples = decoded - count;
                vpb->SetRemainingLength(vpb->GetRemainingLength() - decoded);
            }
            else
            {
                vpb->afc_remaining_decoded_samples = (uint16_t)(vpb->GetRemainingLength() - count);
                vpb->SetRemainingLength(0);
            }
            DecodeAFC(vpb, dst, blocks);
            if (vpb->afc_remaining_decoded_samples)
            {
                for (int i = 0; i < 0x10; ++i) vpb->afc_remaining_samples[i] = dst[decoded - 0x10 + i];
                if (!vpb->GetRemainingLength() && vpb->GetLoopStartPosition())
                {
                    // shift what's left to line up with the next loop round
                    base = vpb->afc_remaining_samples + ((vpb->GetLoopStartPosition() + 0xF) & 0xF);
                    for (int i = 0; i < vpb->afc_remaining_decoded_samples; ++i) vpb->afc_remaining_samples[0x10 - i - 1] = *base--;
                }
            }
            return;
        }
        // more asked for than is left: finish the sound, or loop
        if (vpb->GetRemainingLength())
        {
            count -= (uint16_t)vpb->GetRemainingLength();
            uint16_t blocks = (uint16_t)((vpb->GetRemainingLength() + 0xF) >> 4);
            // decode into a scratch block so the rounding up to 16 can't run past dst
            int16_t tmp[0x520];
            DecodeAFC(vpb, tmp, std::min<uint16_t>(blocks, 0x52));
            std::copy(tmp, tmp + vpb->GetRemainingLength(), dst);
            dst += vpb->GetRemainingLength();
        }
        if (!vpb->is_looping) { vpb->done = true; std::fill(dst, dst + count, 0); return; }
        // the source type number is also the bytes per 16 samples
        uint32_t loopOff = (vpb->GetLoopAddress() >> 4) * vpb->samples_source_type;
        vpb->SetCurrentARAMAddr(vpb->GetBaseAddress() + loopOff);
        *vpb->AFCYN2() = vpb->loop_yn2;
        *vpb->AFCYN1() = vpb->loop_yn1;
        DecodeAFC(vpb, vpb->afc_remaining_samples, 1);
        vpb->afc_remaining_decoded_samples = 0x10 - (vpb->GetLoopAddress() & 0xF);
        uint32_t remaining = vpb->GetLoopStartPosition() - vpb->afc_remaining_decoded_samples - vpb->GetLoopAddress();
        vpb->SetRemainingLength(remaining);
    }
    std::fill(dst, dst + count, 0);
}

void DownloadMRAM(int16_t* dst, VPB* vpb, uint16_t count)
{
    uint32_t addr = vpb->GetBaseAddress() + vpb->current_position_h * 2;
    uint32_t remaining = vpb->GetRemainingLength();
    if (count > remaining)
    {
        int16_t last = 0;
        if (remaining) { ReadWords(addr, dst, remaining * 2); last = dst[remaining - 1]; dst += remaining; }
        for (uint32_t i = remaining; i < count; ++i) *dst++ = last;
        vpb->current_position_h += (uint16_t)remaining;
        vpb->SetRemainingLength(0);
        vpb->done = true;
    }
    else
    {
        vpb->SetRemainingLength(remaining - count);
        vpb->samples_before_loop = vpb->loop_start_position_h - vpb->current_position_h;
        if (count <= vpb->samples_before_loop)
        {
            ReadWords(addr, dst, count * 2);
            vpb->current_position_h += count;
        }
        else
        {
            ReadWords(addr, dst, vpb->samples_before_loop * 2);
            vpb->SetBaseAddress(vpb->GetLoopAddress());
            vpb->current_position_h = count - vpb->samples_before_loop;
            ReadWords(vpb->GetLoopAddress(), dst + vpb->samples_before_loop, vpb->current_position_h * 2);
        }
    }
}

void LoadInputSamples(MixingBuffer& buf, VPB* vpb)
{
    // 4 kept from last frame + at most 0x500 raw samples (ratio 0xFFFF) + 0x10 of AFC rounding
    std::array<int16_t, 4 + 0x500 + 0x10> raw{};
    for (int i = 0; i < 4; ++i) raw[i] = vpb->resample_buffer[i];
    if (vpb->use_constant_sample) { buf.fill(vpb->constant_sample); return; }
    uint16_t need = std::min<uint16_t>(NeededRawSamples(*vpb), 0x500);
    switch (vpb->samples_source_type)
    {
    case SRC_SQUARE_WAVE:
    case SRC_SQUARE_WAVE_25PCT:
    {
        uint32_t shift = vpb->samples_source_type == SRC_SQUARE_WAVE ? 1 : 2;
        uint32_t mask = (1u << shift) - 1, ratio = (uint32_t)vpb->resampling_ratio << (shift - 1);
        uint32_t pos = (uint32_t)vpb->current_pos_frac << shift;
        for (int16_t& s : buf) { s = ((pos >> 16) & mask) ? (int16_t)0xC000 : 0x4000; pos += ratio; }
        vpb->current_pos_frac = (pos >> shift) & 0xFFFF;
        break;
    }
    case SRC_SAW_WAVE:
    {
        uint32_t pos = vpb->current_pos_frac;
        for (int16_t& s : buf) { s = (int16_t)(pos & 0xFFFF); pos += vpb->resampling_ratio >> 1; }
        vpb->current_pos_frac = pos & 0xFFFF;
        break;
    }
    case SRC_CONST_PATTERN_0: case SRC_CONST_PATTERN_0_VARIABLE_STEP: case SRC_CONST_PATTERN_1:
    case SRC_CONST_PATTERN_2: case SRC_CONST_PATTERN_3:
    {
        uint16_t t = vpb->samples_source_type;
        int idx = (t == SRC_CONST_PATTERN_1) ? 1 : (t == SRC_CONST_PATTERN_2) ? 2 : (t == SRC_CONST_PATTERN_3) ? 3 : 0;
        bool variable = t == SRC_CONST_PATTERN_0_VARIABLE_STEP;
        const int16_t* pat = r.patterns.data() + idx * 0x40;
        uint32_t pos = (uint32_t)vpb->current_pos_frac << 6, step = (uint32_t)vpb->resampling_ratio << 5;
        for (size_t i = 0; i < buf.size(); ++i)
        {
            buf[i] = pat[(pos >> 16) & 0x3F];
            pos = (pos + step) % (0x40u << 16);
            if (variable) pos = ((pos << 10) + r.backR[i] * vpb->resampling_ratio) >> 10;
        }
        vpb->current_pos_frac = (uint16_t)(pos >> 6);
        break;
    }
    case SRC_PCM8_FROM_ARAM:   DownloadPCM<int8_t>(raw.data() + 4, vpb, need); Resample(vpb, raw.data(), buf); break;
    case SRC_PCM16_FROM_ARAM:  DownloadPCM<int16_t>(raw.data() + 4, vpb, need); Resample(vpb, raw.data(), buf); break;
    case SRC_AFC_HQ_FROM_ARAM:
    case SRC_AFC_LQ_FROM_ARAM: DownloadAFC(raw.data() + 4, vpb, need); Resample(vpb, raw.data(), buf); break;
    case SRC_PCM16_FROM_MRAM:  DownloadMRAM(raw.data() + 4, vpb, need); Resample(vpb, raw.data(), buf); break;
    default:
    {
        static int warned = 0;
        if (warned++ < 4) LOG_WARN("DSP (Zelda): unknown sample source {:04x}", vpb->samples_source_type);
        buf.fill(0);
        break;
    }
    }
}

void LowPass(MixingBuffer& buf, VPB* vpb)
{
    int32_t yn1 = vpb->reset_vpb ? 0 : vpb->low_pass_yn1, xn1 = vpb->reset_vpb ? 0 : vpb->low_pass_xn1;
    int32_t coeff = vpb->low_pass_coeff;
    for (int16_t& s : buf)
    {
        int32_t xn0 = s;
        int64_t t = ((int64_t)(xn0 - xn1) * coeff >> 7) + yn1;
        int16_t yn0 = (int16_t)Clamp16<int64_t>(t);
        s = yn0;
        yn1 = yn0;
        xn1 = xn0;
    }
    vpb->low_pass_yn1 = (int16_t)yn1;
    vpb->low_pass_xn1 = (int16_t)xn1;
}

void Biquad(MixingBuffer& buf, VPB* vpb)
{
    int32_t xn1 = vpb->biquad_xn1, xn2 = vpb->biquad_xn2, yn1 = vpb->biquad_yn1, yn2 = vpb->biquad_yn2;
    for (int16_t& s : buf)
    {
        int32_t xn0 = s;
        int64_t t = (int64_t)vpb->biquad_bn1 * xn1 + (int64_t)vpb->biquad_bn2 * xn2 +
                    (int64_t)vpb->biquad_an1 * yn1 + (int64_t)vpb->biquad_an2 * yn2;
        int16_t yn0 = (int16_t)Clamp16<int64_t>(t >> 15);
        s = yn0;
        xn2 = xn1; xn1 = xn0; yn2 = yn1; yn1 = yn0;
    }
    vpb->biquad_xn1 = (int16_t)xn1; vpb->biquad_xn2 = (int16_t)xn2;
    vpb->biquad_yn1 = (int16_t)yn1; vpb->biquad_yn2 = (int16_t)yn2;
}

void AddVoice(uint16_t id)
{
    VPB vpb{};
    FetchVPB(id, &vpb);
    if (!vpb.enabled || vpb.done) return;

    MixingBuffer in{};
    LoadInputSamples(in, &vpb);
    if (vpb.low_pass_coeff) LowPass(in, &vpb);
    if (vpb.BiquadOn() && (vpb.biquad_an2 || vpb.biquad_an1 || vpb.biquad_bn2 || vpb.biquad_bn1 != 0x7FFF))
        Biquad(in, &vpb);

    if (vpb.use_dolby_volume)
    {
        // surround: the voice's X/Y position picks a volume for each quadrant from the sine table
        if (vpb.end_requested)
        {
            vpb.dolby_volume_target = vpb.dolby_volume_current / 2;
            if (vpb.dolby_volume_target == 0) vpb.done = true;
        }
        int16_t right = r.sine[vpb.DolbyX()], back = r.sine[vpb.DolbyY()];
        int16_t left = r.sine[vpb.DolbyX() ^ 0x7F], front = r.sine[vpb.DolbyY() ^ 0x7F];
        uint16_t sh = (z.flags & MAKE_DOLBY_LOUDER) ? 15 : 16;
        int16_t quad[4] = { (int16_t)((left * front) >> sh), (int16_t)((left * back) >> sh),
                            (int16_t)((right * front) >> sh), (int16_t)((right * back) >> sh) };
        int16_t delta = (int16_t)(vpb.dolby_volume_target - vpb.dolby_volume_current);
        int16_t deltas[4];
        for (int i = 0; i < 4; ++i) deltas[i] = (int16_t)(((uint16_t)quad[i] * delta) >> sh);
        for (int16_t& q : quad) q = (int16_t)((q * vpb.dolby_volume_current) >> sh);
        int16_t rev[4], revDeltas[4];
        for (int i = 0; i < 4; ++i)
        {
            rev[i] = (int16_t)((quad[i] * vpb.dolby_reverb_factor) >> sh);
            revDeltas[i] = (int16_t)((deltas[i] * vpb.dolby_reverb_factor) >> sh);
        }
        struct { MixingBuffer* b; int16_t v, d; } outs[8] = {
            { &r.frontL, quad[0], deltas[0] }, { &r.backL, quad[1], deltas[1] },
            { &r.frontR, quad[2], deltas[2] }, { &r.backR, quad[3], deltas[3] },
            { &r.frontLRev, rev[0], revDeltas[0] }, { &r.backLRev, rev[1], revDeltas[1] },
            { &r.frontRRev, rev[2], revDeltas[2] }, { &r.backRRev, rev[3], revDeltas[3] },
        };
        for (const auto& o : outs) AddWithRamp(*o.b, in, o.v << 16, (o.d << 16) / (int32_t)o.b->size());
        vpb.dolby_volume_current = vpb.dolby_volume_target;
    }
    else
    {
        int channels = (z.flags & FOUR_MIXING_DESTS) ? 4 : 6;
        if (vpb.end_requested)
        {
            // fading out: halve every channel each frame until all are silent
            bool allMute = true;
            for (int i = 0; i < channels; ++i)
            {
                vpb.channels[i].target_volume = vpb.channels[i].current_volume / 2;
                allMute &= vpb.channels[i].target_volume == 0;
            }
            if (allMute) vpb.done = true;
        }
        for (int i = 0; i < channels; ++i)
        {
            if (!vpb.channels[i].id) continue;
            int16_t delta = (z.flags & VOLUME_EXPLICIT_STEP)
                                ? vpb.channels[i].target_volume
                                : (int16_t)(vpb.channels[i].target_volume - vpb.channels[i].current_volume);
            int32_t step = (delta << 16) / (int32_t)in.size();   // 1.31
            if (!vpb.channels[i].current_volume && !step) continue;
            MixingBuffer* dst = BufferForID(vpb.channels[i].id);
            if (!dst) continue;
            int32_t v = AddWithRamp(*dst, in, vpb.channels[i].current_volume << 16, step);
            vpb.channels[i].current_volume = (int16_t)(v >> 16);
        }
    }
    if (!vpb.use_constant_sample) vpb.reset_vpb = false;
    StoreVPB(id, &vpb);
}

// One frame of output: front left/right at the output volume, written where the game reads it.
void FinishFrame()
{
    ApplyVolume<4>(r.frontL, r.outVolume);
    ApplyVolume<4>(r.frontR, r.outVolume);
    if (r.outL) WriteWords(r.outL, r.frontL.data(), kFrameBytes);
    if (r.outR) WriteWords(r.outR, r.frontR.data(), kFrameBytes);
    r.outL += kFrameBytes;
    r.outR += kFrameBytes;
    ApplyReverb(true);
    r.prepared = false;
}

void RunPendingCommands();   // (below)

void RenderAudio()
{
    if (!RenderingInProgress()) return;
    while (z.currFrame < z.requestedFrames)
    {
        if (z.currVoice == 0) PrepareFrame();
        // the standard protocol renders 16 voices per sync mail; stop at the last allowed
        uint32_t voices = std::min<uint32_t>(z.voicesPerFrame, (uint32_t)z.skipFlags.size() << 4);
        while (z.currVoice < voices)
        {
            if (z.currVoice >= z.syncMaxVoice) return;
            if (z.skipFlags[z.currVoice >> 4] & (1u << (0xF - (z.currVoice & 0xF))))
                AddVoice((uint16_t)z.currVoice);
            z.currVoice++;
        }
        if (!Light()) Ack(false, (uint16_t)(0xFF00 | z.currFrame));
        FinishFrame();
        z.currVoice = 0;
        z.syncMaxVoice = 0;
        z.currFrame++;
    }
    if (!Light())
    {
        // (the native sound layer's step 3, hw/dsp.h: JAudio's own task the only one, its frame
        // ends here, the task manager's MAIL_CONTINUE taken as given; JAudio's __DSPHandler
        // does nothing else then)
        if (DSP_DirectFrameEnd())
            RunPendingCommands();
        else
        {
            Ack(true, 0);
            z.canExecute = false;   // until the CPU's MAIL_CONTINUE
        }
    }
    else
        z.state = State::Waiting;
}

void RunPendingCommands()
{
    if (RenderingInProgress() || !z.canExecute) return;
    while (z.pending)
    {
        // (no words left although commands are counted: the game sent fewer than it said.
        // A non-command word below doesn't count down, so this looped for ever)
        if (z.readOff == z.writeOff)
        {
            z.pending = 0;
            break;
        }
        uint32_t m = Read32();
        if (!(m & 0x80000000)) continue;
        uint32_t command = (m >> 24) & 0x7F;
        uint16_t sync = (uint16_t)(m >> 16);
        z.pending--;
        switch (command)
        {
        case 0x00: case 0x0A: case 0x0B: case 0x0F:   // no-ops
            Ack(false, sync);
            break;
        case 0x03:
            if (!Light()) Ack(false, sync);
            break;
        case 0x01:   // setup: voice blocks, resampling/pattern tables, AFC coefficients, reverb
        {
            z.voicesPerFrame = m & 0xFFFF;
            r.vpbBase = Read32();
            // one block of tables: resampling coefficients, wave patterns, then the sine table
            uint32_t tables = Read32();
            ReadWords(tables, r.resampleCoeffs.data(), sizeof(r.resampleCoeffs));
            ReadWords(tables + 0x200, r.patterns.data(), sizeof(r.patterns));
            if (!Light()) ReadWords(tables + 0x400, r.sine.data(), sizeof(r.sine));   // Dolby only
            ReadWords(Read32(), r.afcCoeffs.data(), sizeof(r.afcCoeffs));
            r.reverbBase = Read32();
            Ack(false, sync);
            break;
        }
        case 0x02:   // render frames into the two output buffers
            z.requestedFrames = (m >> 16) & 0xFF;
            r.outVolume = (uint16_t)m;
            r.outL = Read32();
            r.outR = Read32();
            if (z.flags & COMBINED_CMD_0D) { Read32(); Read32(); }
            z.currFrame = 0;
            z.currVoice = 0;
            if (Light())
            {
                Ack(false, (uint16_t)z.requestedFrames);
                z.state = State::Rendering;
            }
            else
                RenderAudio();
            return;   // nothing else runs until rendering is done
        case 0x0C:
            if (z.flags & SUPPORTS_GBA_CRYPTO) { Read32(); LOG_WARN("DSP (Zelda): GBA crypto command not done"); }
            else if (z.flags & WEIRD_CMD_0C) { Read32(); Read32(); }
            Ack(false, sync);
            break;
        case 0x0D:
            if (!(z.flags & NO_CMD_0D)) Read32();
            Ack(false, sync);
            break;
        case 0x0E:   // Wii: where its "ARAM" is in main memory
            r.aramBase = Read32();
            Ack(false, sync);
            break;
        default:   // 04-09 crash the real ucode; anything else doesn't exist
            LOG_WARN("DSP (Zelda): command {:02x} ({:08x}): halting", command, m);
            z.state = State::Halted;
            return;
        }
    }
}
}  // namespace

const char* DSPZelda_Version(uint32_t crc)
{
    for (const Version& v : kVersions)
        if (v.crc == crc) return v.games;
    return nullptr;
}

void DSPZelda_Start(uint32_t crc)
{
    z = Zelda{};
    r = Renderer{};
    for (const Version& v : kVersions)
        if (v.crc == crc) z.flags = v.flags;
    if (Light())
        DSP_PushMail(0x88881111, false, 0);
    else
    {
        DSP_PushMail(DSP_INIT, true, 0);
        DSP_PushMail(0xF3551111, false, 0);   // handshake
    }
}

DSPZeldaResult DSPZelda_HandleMail(uint32_t mail)
{
    switch (z.state)
    {
    case State::Waiting:
        if (Light())
        {
            // a command's first word; the light protocol has no length, so it's known per command
            Write32(mail);
            bool add = true;
            switch ((mail >> 24) & 0x7F)
            {
            case 0x00: z.expectedCmdMails = 0; break;
            case 0x01: z.expectedCmdMails = 4; break;
            case 0x02: z.expectedCmdMails = 2; break;
            case 0x03: add = false; break;   // straight back to the dispatcher
            case 0x0C:
                z.expectedCmdMails = (z.flags & SUPPORTS_GBA_CRYPTO) ? 1 : (z.flags & WEIRD_CMD_0C) ? 2 : 0;
                break;
            default:
                LOG_WARN("DSP (Zelda): unknown light-protocol command {:08x}", mail);
                z.expectedCmdMails = 0;
                break;
            }
            if (z.expectedCmdMails) z.state = State::WritingCmd;
            else if (add) { z.pending++; RunPendingCommands(); }
            break;
        }
        if (mail & 0x80000000)
        {
            // the CPU's answer at the end of rendering (CDD1 prefix, not checked by the ucode)
            mail = TASK_MAIL_TO_DSP | (mail & 0xFFFF);
            switch (mail)
            {
            case MAIL_NEW_UCODE:
                z.canExecute = true;
                RunPendingCommands();
                return DSPZeldaResult::NewUCode;
            case MAIL_RESET:
                z.state = State::Halted;
                return DSPZeldaResult::Reset;
            case MAIL_CONTINUE:
                z.canExecute = true;
                RunPendingCommands();
                break;
            default:   // MAIL_RESUME and anything else: halt
                z.state = State::Halted;
                break;
            }
        }
        else if (!(mail & 0xFFFF))
            z.state = RenderingInProgress() ? State::Rendering : State::Halted;   // a sync mail
        else
        {
            z.state = State::WritingCmd;
            z.expectedCmdMails = mail & 0xFFFF;
        }
        break;

    case State::Rendering:
        if (Light())
        {
            // one mail renders everything (every voice); then the DSP interrupts the CPU
            z.syncMaxVoice = 0xFFFFFFFF;
            z.skipFlags.fill(0xFFFF);
            RenderAudio();
            DSP_RaiseInterrupt();
        }
        else if (z.flags & SYNC_PER_FRAME)
        {
            // two mails of voice flags per frame: 2 groups of 16 voices each
            int base = z.syncSecondHalf ? 2 : 0;
            z.skipFlags[base] = (uint16_t)(mail >> 16);
            z.skipFlags[base + 1] = (uint16_t)mail;
            if (z.syncSecondHalf) z.syncMaxVoice = 0xFFFF;
            RenderAudio();
            if (z.syncSecondHalf) z.state = State::Waiting;
            z.syncSecondHalf = !z.syncSecondHalf;
        }
        else
        {
            // each sync mail allows the next 16 voices and says which of them to mix
            z.syncMaxVoice = (((mail >> 16) & 0xF) + 1) << 4;
            z.skipFlags[(mail >> 16) & 0xFF] = (uint16_t)mail;
            RenderAudio();
            z.state = State::Waiting;
        }
        break;

    case State::WritingCmd:
        Write32(mail);
        if (--z.expectedCmdMails == 0)
        {
            z.pending++;
            z.state = State::Waiting;
            RunPendingCommands();
        }
        break;

    case State::Halted:
        LOG_WARN("DSP (Zelda): mail {:08x} while halted", mail);
        break;
    }
    return DSPZeldaResult::None;
}
