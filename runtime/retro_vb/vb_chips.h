/* Mednafen - Multi-system Emulator
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program; if not, write to the Free Software
 * Foundation, Inc., 59 Temple Place, Suite 330, Boston, MA  02111-1307  USA
 */
/* Modified for RecompArch (Dec 2026, by Claude Opus 5.6 for Flankrat). The Virtual Boy's chips from Beetle VB
 * (Mednafen's Virtual Boy), https://github.com/libretro/beetle-vb-libretro, commit 3d8052c: the variables of
 * mednafen/vb/vip.c, vsu.c, timer.c and input.c, gathered in one struct per chip, and the few macros of
 * mednafen's headers they use. One Console holds everything, so two can run in one process.
 *
 * Private to runtime/retro_vb; the outside uses vb_console.h. Times are the processor's clocks (20 MHz) since
 * the start of the picture; the sound chip counts every fourth. */
#ifndef RECOMPARCH_VB_CHIPS_H
#define RECOMPARCH_VB_CHIPS_H

#include <stdint.h>

#include "blip/Blip_Buffer.h"
#include "vb_bus.h"
#include "vb_console.h"

#if defined(_MSC_VER)
#define MDFN_ALIGN(n) __declspec(align(n))
#define MDFN_UNLIKELY(n) (n)
#else
#define MDFN_ALIGN(n) __attribute__((aligned(n)))
#define MDFN_UNLIKELY(n) __builtin_expect((n) != 0, 0)
#endif

#define sign_9_to_s16(_value) (((int16)((unsigned int)(_value) << 7)) >> 7)
#define sign_10_to_s16(_value) (((int16)((uint32)(_value) << 6)) >> 6)
#define sign_11_to_s16(_value) (((int16)((uint32)(_value) << 5)) >> 5)
#define sign_x_to_s32(_bits, _value) (((int32)((uint32)(_value) << (32 - _bits))) >> (32 - _bits))

namespace vb
{

typedef uint8_t uint8;
typedef uint16_t uint16;
typedef uint32_t uint32;
typedef int8_t int8;
typedef int16_t int16;
typedef int32_t int32;
typedef int32 v810_timestamp_t;

static inline uint16 LoadU16_LE(const uint8 *p) { return (uint16)(p[0] | p[1] << 8); }
static inline void StoreU16_LE(uint8 *p, uint16 v) { p[0] = (uint8)v; p[1] = (uint8)(v >> 8); }

enum { EVENT_VIP, EVENT_TIMER, EVENT_PAD, EVENTS };
enum { IRQ_PAD, IRQ_TIMER, IRQ_CARTRIDGE, IRQ_LINK, IRQ_VIP }; /* the interrupts' levels */
#define EVENT_NEVER 0x7fffffff

struct Vip
{
   uint8 FB[2][2][0x6000];
   alignas(2) uint16 CHR_RAM[0x8000 / sizeof(uint16)];
   uint16 DRAM[0x20000 / sizeof(uint16)];

   uint16 InterruptPending, InterruptEnable;
   uint8 BRTA, BRTB, BRTC, REST, Repeat;
   int32 BrightnessCache[4];

   uint16 FRMCYC, DPCTRL;
   bool DisplayActive;
   uint16 XPCTRL, SBCMP; /* SBCMP: derived from XPCTRL */
   uint16 SPT[4];        /* SPT0~SPT3, 5f848~5f84e */
   uint16 GPLT[4], JPLT[4];
   uint16 BKCOL;

   uint8 PLT_RowMask[2][256][4]; /* tables made from the palettes, vb_vip.cpp Build_PLT_Row */
   uint8 GPLT_Cache[4][4];
   uint8 GPLT_Row[4][2][256][4], JPLT_Row[4][2][256][4];

   int32 last_ts;
   int32 Column, ColumnCounter;
   int32 DisplayRegion;
   bool DisplayFB;
   int32 GameFrameCounter;
   int32 DrawingCounter;
   bool DrawingActive, DrawingFB;
   uint32 DrawingBlock;
   int32 SB_Latch, SBOUT_InactiveTime;
   int obj_search_which;

   uint8 Eye[2][kLines][kColumns]; /* RecompArch: what each eye was shown last, brightness 0 to 255 */
};

struct Vsu
{
   uint8 IntlControl[6], LeftLevel[6], RightLevel[6];
   uint16 Frequency[6], EnvControl[6]; /* Channel 5/6 extra functionality tacked on too. */
   uint8 RAMAddress[6], SweepControl;
   uint8 WaveData[5][0x20], ModData[0x20];
   int32 EffFreq[6], Envelope[6], WavePos[6], ModWavePos;
   int32 LatcherClockDivider[6], FreqCounter[6], IntervalCounter[6], EnvelopeCounter[6], SweepModCounter;
   int32 EffectsClockDivider[6], IntervalClockDivider[6], EnvelopeClockDivider[6], SweepModClockDivider;
   int32 NoiseLatcherClockDivider;
   uint32 NoiseLatcher, lfsr;
   int32 last_output[6][2], last_ts;
   Blip_Buffer Out[2]; /* left, right */
   Blip_Synth Synth;
};

struct Timer
{
   uint8 TimerControl;
   uint16 TimerReloadValue, TimerCounter;
   int32 TimerDivider;
   v810_timestamp_t TimerLastTS;
   bool TimerStatus, TimerStatusShadow, ReloadPending;
};

struct Pad
{
   bool IntPending;
   uint16 PadData, PadLatched, SDR;
   uint8 SCR;
   uint32 ReadBitPos;
   int32 ReadCounter;
   v810_timestamp_t last_ts;
};

struct VbConsoleBus
{
   VbBus b; /* first: V810::user is read as a VbBus */
   Console *console;
};

struct Console
{
   V810 cpu;
   VbConsoleBus bus;
   Vip vip;
   Vsu vsu;
   Timer timer;
   Pad pad;
   uint8 WCR;
   int32 next[EVENTS];   /* when each chip wants to be looked at again */
   uint32 IRQ_Asserted;  /* one bit per level */
   uint32 VSU_CycleFix;  /* the clocks left over when time was divided by four */
   uint64_t start;       /* cpu.cycles when this picture began */
   bool picture_done;

   uint8 work[0x10000], save[0x10000];
   uint8 *rom;
   const V810Block *blocks; /* recompiled code, by address */
   uint32 block_count;
   Counts counts;
   void (*missed)(void *user, uint32 addr); /* who wants to know about code that isn't compiled */
   void *missed_user;
   uint32 missed_next; /* where the missed code last noted goes on by itself: no news; 1: nowhere */
};

/* vb_console.cpp */
void SetEvent(Console *vb, int which, v810_timestamp_t when);
void IRQ_Assert(Console *vb, int level, bool on);

/* vb_vip.cpp */
void VIP_Init(Console *vb);
void VIP_Power(Console *vb);
v810_timestamp_t VIP_Update(Console *vb, v810_timestamp_t timestamp);
void VIP_ResetTS(Console *vb);
uint8 VIP_Read8(Console *vb, int32 timestamp, uint32 A);
uint16 VIP_Read16(Console *vb, int32 timestamp, uint32 A);
void VIP_Write8(Console *vb, int32 timestamp, uint32 A, uint8 V);
void VIP_Write16(Console *vb, int32 timestamp, uint32 A, uint16 V);
void VIP_DrawBlock(Console *vb, uint8 block_no, uint8 *fb_l, uint8 *fb_r);

/* vb_vsu.cpp */
void VSU_Init(Console *vb);
void VSU_Power(Console *vb);
void VSU_Write(Console *vb, int32 timestamp, uint32 A, uint8 V);
void VSU_EndFrame(Console *vb, int32 timestamp);

/* vb_timer.cpp */
v810_timestamp_t TIMER_Update(Console *vb, v810_timestamp_t timestamp);
void TIMER_ResetTS(Console *vb);
uint8 TIMER_Read(Console *vb, v810_timestamp_t timestamp, uint32 A);
void TIMER_Write(Console *vb, v810_timestamp_t timestamp, uint32 A, uint8 V);
void TIMER_Power(Console *vb);

/* vb_pad.cpp */
uint8 VBINPUT_Read(Console *vb, v810_timestamp_t timestamp, uint32 A);
void VBINPUT_Write(Console *vb, v810_timestamp_t timestamp, uint32 A, uint8 V);
void VBINPUT_Frame(Console *vb, uint16 buttons);
v810_timestamp_t VBINPUT_Update(Console *vb, v810_timestamp_t timestamp);
void VBINPUT_ResetTS(Console *vb);
void VBINPUT_Power(Console *vb);

} /* namespace vb */

#endif
