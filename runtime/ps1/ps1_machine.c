/* SPDX-License-Identifier: GPL-2.0-or-later */
/* ps1_machine.c: puts Beetle PSX's modules (processor, picture, sound, disc drive, controllers) together to a
 * PlayStation: the memory map, the clock of coming events, power-on and one frame. Beetle PSX does this in
 * its libretro.c, which RecompArch doesn't use.
 *
 * The memory map, the bus timing, the event list, the random numbers and the power-on order are taken from
 * Mednafen 1.32.1, src/psx/psx.cpp, and changed for RecompArch in December 2026: C instead of C++, Beetle's
 * module interfaces, no BIOS image, no debugger, PSF or cheats. Its notice:
 *
 *   Mednafen Sony PS1 Emulation Module
 *   psx.cpp:
 *    Copyright (C) 2011-2023 Mednafen Team
 *
 *   This program is free software; you can redistribute it and/or
 *   modify it under the terms of the GNU General Public License
 *   as published by the Free Software Foundation; either version 2
 *   of the License, or (at your option) any later version.
 *
 *   This program is distributed in the hope that it will be useful,
 *   but WITHOUT ANY WARRANTY; without even the implied warranty of
 *   MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 *   GNU General Public License for more details.
 *
 *   You should have received a copy of the GNU General Public License
 *   along with this program; if not, write to the Free Software Foundation, Inc.,
 *   51 Franklin Street, Fifth Floor, Boston, MA  02110-1301, USA.
 */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "mednafen/mednafen.h"
#include "mednafen/git.h"
#include "mednafen/masmem.h"
#include "mednafen/psx/psx.h"
#include "mednafen/psx/cdc.h"
#include "mednafen/psx/dma.h"
#include "mednafen/psx/frontio.h"
#include "mednafen/psx/gpu.h"
#include "mednafen/psx/irq.h"
#include "mednafen/psx/mdec.h"
#include "mednafen/psx/sio.h"
#include "mednafen/psx/spu.h"
#include "mednafen/psx/timer.h"
#include "mednafen/cdrom/cdromif.h"
#include "pgxp/pgxp_mem.h"

#include "ps1_join_api.h"
#include "ps1_machine.h"
#include "ps1_reader.h"

MultiAccessSizeMem *MainRAM, *BIOSROM, *ScratchRAM, *PatchMem;
uint32_t psx_main_ram_mask;
PS_CDC* PSX_CDC;
FrontIO* PSX_FIO;

/* ---- random numbers (the disc drive's small irregularities; the same after every power-on) ---- */
static struct { uint32_t x, y, z, c; uint64_t lcgo; } prng;

static uint32_t random32(void)
{
    uint64_t t;
    prng.x = 314527869 * prng.x + 1234567;
    prng.y ^= prng.y << 5; prng.y ^= prng.y >> 7; prng.y ^= prng.y << 22;
    t = 4294584393ull * prng.z + prng.c;
    prng.c = (uint32_t)(t >> 32);
    prng.z = (uint32_t)t;
    prng.lcgo = 19073486328125ull * prng.lcgo + 1;
    return (prng.x + prng.y + prng.z) ^ (uint32_t)(prng.lcgo >> 16);
}
uint32_t PSX_GetRandU32(uint32_t mina, uint32_t maxa)
{
    const uint32_t range = maxa - mina;
    uint32_t mask = range, v;
    mask |= mask >> 1; mask |= mask >> 2; mask |= mask >> 4; mask |= mask >> 8; mask |= mask >> 16;
    do v = random32() & mask; while (v > range);
    return mina + v;
}

/* ---- the clock: a list of what happens next, in order ---- */
typedef struct Event
{
    uint32_t which;
    int32_t time;
    struct Event *prev, *next;
} Event;
static Event events[PSX_EVENT__COUNT];
static int32_t running; /* -1; 0 when the frame is over */
static unsigned dma_steals;
int32_t EventCycles = 128;
bool psx_events_rephase;

static void events_reset(void)
{
    unsigned i;
    for (i = 0; i < PSX_EVENT__COUNT; i++)
    {
        events[i].which = i;
        events[i].time = i == PSX_EVENT__SYNFIRST ? INT32_MIN : i == PSX_EVENT__SYNLAST ? INT32_MAX : PSX_EVENT_MAXTS;
        events[i].prev = i > 0 ? &events[i - 1] : NULL;
        events[i].next = i < PSX_EVENT__COUNT - 1 ? &events[i + 1] : NULL;
    }
}
#define NEXT_EVENT_TIME (events[PSX_EVENT__SYNFIRST].next->time)

/* a frame's end: time starts again at 0 */
static void events_rebase(int32_t timestamp)
{
    unsigned i;
    for (i = PSX_EVENT__SYNFIRST + 1; i < PSX_EVENT__SYNLAST; i++) events[i].time -= timestamp;
    CPU_SetEventNT(NEXT_EVENT_TIME);
}

void PSX_SetEventNT(const int type, const int32_t time)
{
    Event *e = &events[type], *at = e;
    if (time != e->time)
    {
        const bool earlier = time < e->time;
        if (earlier) do at = at->prev; while (time < at->time);
        else do at = at->next; while (time > at->time);
        e->prev->next = e->next;
        e->next->prev = e->prev;
        if (earlier) { e->prev = at; e->next = at->next; }
        else { e->prev = at->prev; e->next = at; }
        e->prev->next = e;
        e->next->prev = e;
        e->time = time;
    }
    CPU_SetEventNT(NEXT_EVENT_TIME & running);
}

static int32_t update_device(unsigned which, int32_t timestamp)
{
    switch (which)
    {
    case PSX_EVENT_GPU: return GPU_Update(timestamp);
    case PSX_EVENT_CDC: return PS_CDC_Update(PSX_CDC, timestamp);
    case PSX_EVENT_TIMER: return TIMER_Update(timestamp);
    case PSX_EVENT_DMA: return DMA_Update(timestamp);
    case PSX_EVENT_FIO: return FrontIO_Update(PSX_FIO, timestamp);
    case PSX_EVENT_SIO: return SIO_Update(timestamp);
    }
    return PSX_EVENT_MAXTS;
}

static void update_all(int32_t timestamp)
{
    static const uint8_t order[] = { PSX_EVENT_GPU, PSX_EVENT_CDC, PSX_EVENT_TIMER, PSX_EVENT_DMA, PSX_EVENT_FIO, PSX_EVENT_SIO };
    unsigned i;
    for (i = 0; i < sizeof order; i++) PSX_SetEventNT(order[i], update_device(order[i], timestamp));
    CPU_SetEventNT(NEXT_EVENT_TIME);
}

bool MDFN_FASTCALL PSX_EventHandler(const int32_t timestamp)
{
    Event* e = events[PSX_EVENT__SYNFIRST].next;
    /* (while, not do: when the frame is over this is called without an event being due) */
    while (timestamp >= e->time)
    {
        Event* prev = e->prev;
        PSX_SetEventNT((int)e->which, update_device(e->which, e->time));
        e = prev->next; /* (setting an event can change the order) */
    }
    return running != 0;
}

void PSX_RequestMLExit(void)
{
    running = 0;
    CPU_SetEventNT(0);
}
void PSX_StopNow(void) { PSX_RequestMLExit(); }

/* Beetle can mark events the processor needn't stop for. Here it always stops: the same, only less quick. */
void PSX_EventVirtual(const int type, bool virt) { (void)type; (void)virt; }
void PSX_EventLazy(const int type, bool lazy) { (void)type; (void)lazy; }
bool PSX_AnyEventVirtual(void) { return false; }
void PSX_WakeVirtual(bool from_cpu) { (void)from_cpu; }
void PSX_StockFrameEnd(const int32_t timestamp) { (void)timestamp; }

void PSX_SetDMACycleSteal(unsigned stealage) { dma_steals = stealage > 200 ? 200 : stealage; }
unsigned PSX_GetDMACycleSteal(void) { return dma_steals; }

/* ---- the memory map ---- */
static struct { uint32_t regs[9]; } sys_control;
static const uint32_t SYS_CONTROL_MASK[9] = { 0x00ffffff, 0x00ffffff, 0xffffffff, 0x2f1fffff, 0xffffffff, 0x2f1fffff, 0x2f1fffff, 0xffffffff, 0x0003ffff };
static const uint32_t SYS_CONTROL_OR[9] = { 0x1f000000, 0x1f000000 };

static inline uint32_t ram_read(MultiAccessSizeMem* m, uint32_t a, unsigned size)
{
    return size == 1 ? MASMEM_ReadU8(m, a) : size == 2 ? MASMEM_ReadU16(m, a) : size == 3 ? MASMEM_ReadU24(m, a) : MASMEM_ReadU32(m, a);
}
static inline void ram_write(MultiAccessSizeMem* m, uint32_t a, uint32_t v, unsigned size)
{
    if (size == 1) MASMEM_WriteU8(m, a, (uint8_t)v);
    else if (size == 2) MASMEM_WriteU16(m, a, (uint16_t)v);
    else if (size == 3) MASMEM_WriteU24(m, a, v);
    else MASMEM_WriteU32(m, a, v);
}
static inline void catch_up(int32_t timestamp)
{
    if (timestamp >= NEXT_EVENT_TIME) PSX_EventHandler(timestamp);
}

/* size: bytes of the access, 3 for the partial words LWL and its like read */
static uint32_t bus_read(int32_t* ts, uint32_t A, unsigned size)
{
    const unsigned width = size == 3 ? 4 : size;
    uint32_t v = 0;
    *ts += (int32_t)dma_steals;
    if (A < 0x00800000)
    {
        *ts += 3;
        return ram_read(MainRAM, A & psx_main_ram_mask, size);
    }
    if (A >= 0x1FC00000 && A <= 0x1FC7FFFF) return ram_read(BIOSROM, A & 0x7FFFF, size); /* (empty without a player's BIOS) */
    catch_up(*ts);
    if (A >= 0x1F801C00 && A <= 0x1F801FFF)
    {
        *ts += size == 4 ? 36 : 16;
        catch_up(*ts);
        if (size != 4) return SPU_Read(*ts, A & ~1u);
        v = SPU_Read(*ts, A);
        return v | (uint32_t)SPU_Read(*ts, A | 2) << 16;
    }
    if (A >= 0x1F801800 && A <= 0x1F80180F) { *ts += 6 * (int32_t)width; return PS_CDC_Read(PSX_CDC, *ts, A & 3); }
    if (A >= 0x1F801000 && A <= 0x1F802FFF) *ts += 1;
    if (A >= 0x1F801810 && A <= 0x1F801817) return GPU_Read(*ts, A);
    if (A >= 0x1F801820 && A <= 0x1F801827) return MDEC_Read(*ts, A);
    if (A >= 0x1F801000 && A <= 0x1F801023)
    {
        const unsigned n = (A & 0x3F) >> 2;
        return (sys_control.regs[n] | SYS_CONTROL_OR[n]) >> (A & 3) * 8;
    }
    if (A >= 0x1F801040 && A <= 0x1F80104F) return FrontIO_Read(PSX_FIO, *ts, A);
    if (A >= 0x1F801050 && A <= 0x1F80105F) return SIO_Read(*ts, A);
    if (A >= 0x1F801070 && A <= 0x1F801077) return IRQ_Read(A);
    if (A >= 0x1F801080 && A <= 0x1F8010FF) return DMA_Read(*ts, A);
    if (A >= 0x1F801100 && A <= 0x1F80113F) return TIMER_Read(*ts, A);
    if (A >= 0x1F000000 && A <= 0x1F7FFFFF) return ~0u; /* nothing in the expansion port */
    if (A == 0xFFFE0130) return CPU_GetBIU(PSX_CPU);
    return 0;
}
static void bus_write(int32_t ts, uint32_t A, uint32_t v, unsigned size)
{
    if (A < 0x00800000) { ram_write(MainRAM, A & psx_main_ram_mask, v, size); return; }
    if (A >= 0x1FC00000 && A <= 0x1FC7FFFF) return;
    catch_up(ts);
    if (A >= 0x1F801C00 && A <= 0x1F801FFF)
    {
        if (size != 4) { SPU_Write(ts, A & ~1u, (uint16_t)v); return; }
        SPU_Write(ts, A, (uint16_t)v);
        SPU_Write(ts, A | 2, (uint16_t)(v >> 16));
        return;
    }
    if (A >= 0x1F801800 && A <= 0x1F80180F) PS_CDC_Write(PSX_CDC, ts, A & 3, (uint8_t)v);
    else if (A >= 0x1F801810 && A <= 0x1F801817) GPU_Write(ts, A, v);
    else if (A >= 0x1F801820 && A <= 0x1F801827) MDEC_Write(ts, A, v);
    else if (A >= 0x1F801000 && A <= 0x1F801023) sys_control.regs[(A & 0x3F) >> 2] = v << (A & 3) * 8 & SYS_CONTROL_MASK[(A & 0x3F) >> 2];
    else if (A >= 0x1F801040 && A <= 0x1F80104F) FrontIO_Write(PSX_FIO, ts, A, v);
    else if (A >= 0x1F801050 && A <= 0x1F80105F) SIO_Write(ts, A, v);
    else if (A >= 0x1F801070 && A <= 0x1F801077) IRQ_Write(A, v);
    else if (A >= 0x1F801080 && A <= 0x1F8010FF) DMA_Write(ts, A, v);
    else if (A >= 0x1F801100 && A <= 0x1F80113F) TIMER_Write(ts, A, (uint16_t)v);
    else if (A == 0xFFFE0130) CPU_SetBIU(PSX_CPU, v);
}

uint8_t MDFN_FASTCALL PSX_MemRead8(int32_t* ts, uint32_t A) { return (uint8_t)bus_read(ts, A, 1); }
uint16_t MDFN_FASTCALL PSX_MemRead16(int32_t* ts, uint32_t A) { return (uint16_t)bus_read(ts, A, 2); }
uint32_t MDFN_FASTCALL PSX_MemRead24(int32_t* ts, uint32_t A) { return bus_read(ts, A, 3); }
uint32_t MDFN_FASTCALL PSX_MemRead32(int32_t* ts, uint32_t A) { return bus_read(ts, A, 4); }
void MDFN_FASTCALL PSX_MemWrite8(int32_t ts, uint32_t A, uint32_t V) { bus_write(ts, A, V, 1); }
void MDFN_FASTCALL PSX_MemWrite16(int32_t ts, uint32_t A, uint32_t V) { bus_write(ts, A, V, 2); }
void MDFN_FASTCALL PSX_MemWrite24(int32_t ts, uint32_t A, uint32_t V) { bus_write(ts, A, V, 3); }
void MDFN_FASTCALL PSX_MemWrite32(int32_t ts, uint32_t A, uint32_t V) { bus_write(ts, A, V, 4); }

/* looking without the console noticing: memory only */
uint8_t PSX_MemPeek8(uint32_t A) { return A < 0x00800000 ? MASMEM_ReadU8(MainRAM, A & psx_main_ram_mask) : 0; }
uint32_t PSX_MemPeek32(uint32_t A) { return A < 0x00800000 ? MASMEM_ReadU32(MainRAM, A & psx_main_ram_mask) : 0; }
int32_t PSX_ReadCost(uint32_t A, unsigned bytes) { (void)A; (void)bytes; return 0; } /* (only for code Beetle runs at no cost) */

/* ---- power, disc, frame ---- */
static MDFN_Surface* picture;
static int32_t line_widths[576];
static CDIF* disc;
static struct CDAccess* own_disc; /* on its way to CDIF_Open */
static uint8_t disc_region[4];
static uint8_t pads[2][64];
static bool card_in[2] = { true, true }, card_new[2];
static int64_t earlier; /* cycles of the frames that are over */

static void power(void)
{
    prng.x = 123456789; prng.y = 987654321; prng.z = 43219876; prng.c = 6543217;
    prng.lcgo = 0xDEADBEEFCAFEBABEull;
    memset(MainRAM->data8, 0, MainRAM->size);
    memset(&sys_control, 0, sizeof sys_control);
    running = -1;
    earlier = 0;
    card_new[0] = card_new[1] = true;
    CPU_Power(PSX_CPU);
    events_reset();
    TIMER_Power();
    memset(psx_overclock_rem, 0, sizeof psx_overclock_rem);
    DMA_Power();
    FrontIO_Power(PSX_FIO);
    SIO_Power();
    MDEC_Power();
    PS_CDC_Power(PSX_CDC); /* (the sound chip too) */
    GPU_Power();
    IRQ_Power();
    update_all(0);
}

int ps1_machine_open(bool pal)
{
    static const uint32_t SEEN_AT[] = { 0x00000000, 0x80000000, 0xA0000000 };
    bool cards[8] = { card_in[0], card_in[1] }, multitaps[2] = { false, false };
    unsigned i;
    uint32_t a;
    MainRAM = MultiAccessSizeMem_New(0x200000);
    ScratchRAM = MultiAccessSizeMem_New(1024);
    BIOSROM = MultiAccessSizeMem_New(0x80000);
    picture = MDFN_Surface_New(700, 576, 700);
    if (!MainRAM || !ScratchRAM || !BIOSROM || !picture) return 0;
    psx_main_ram_mask = MainRAM->size - 1;
    PSX_CPU = CPU_New();
    SPU_Init();
    if (!GPU_Init(pal, 0, pal ? 287 : 239, 1)) return 0;
    PSX_CDC = (PS_CDC*)calloc(1, sizeof(PS_CDC));
    if (!PSX_CDC || !PGXP_MemorySetRAMSize(MainRAM->size)) return 0;
    PS_CDC_Init(PSX_CDC);
    PSX_FIO = FrontIO_New(cards, multitaps);
    for (i = 0; i < 2; i++) FrontIO_SetInput(PSX_FIO, i, "gamepad", pads[i]);
    PS_CDC_SetDisc(PSX_CDC, true, NULL, NULL);
    for (i = 0; i < 3; i++)
        for (a = 0; a < 0x800000; a += MainRAM->size) CPU_SetFastMap(PSX_CPU, MainRAM->data8, SEEN_AT[i] + a, MainRAM->size);
    CPU_SetFastMap(PSX_CPU, BIOSROM->data8, 0xBFC00000, 0x80000);
    power();
    return 1;
}
void ps1_machine_bios(const uint8_t* bios) { memcpy(BIOSROM->data8, bios, 0x80000); }
uint32_t ps1_machine_interrupts(void) { return IRQ_Read(0x1F801070) << 16 | (IRQ_Read(0x1F801074) & 0xFFFF); }
struct CDAccess* ps1_machine_own_disc(void)
{
    struct CDAccess* d = own_disc;
    own_disc = NULL;
    return d;
}
int ps1_machine_disc_put(const Ps1DiscReader* reader, const char* region)
{
    PS_CDC_SetDisc(PSX_CDC, true, NULL, NULL); /* (the lid opens) */
    if (disc) CDIF_Close(disc);                /* (its reading thread has ended then) */
    disc = NULL;
    if (!reader) return 1;
    own_disc = ps1_reader_new(reader);
    return own_disc && ps1_machine_disc("", region);
}
int ps1_machine_disc(const char* path, const char* region)
{
    bool ok = true;
    disc = CDIF_Open(&ok, path, false, false);
    if (!disc || !ok) return 0;
    if (region) memcpy(disc_region, region, 4);
    PS_CDC_SetDisc(PSX_CDC, false, disc, region ? (const char*)disc_region : NULL);
    return 1;
}
void ps1_machine_disc_was_in(bool ready)
{
    PSX_CDC->DiscChanged = false;
    if (ready) PSX_CDC->DiscStartupDelay = 0;
}
int ps1_machine_disc_ready(void) { return !disc || PSX_CDC->DiscStartupDelay <= 0; }
int ps1_machine_disc_sector(uint32_t sector, uint8_t* data) { return disc && CDIF_ReadSector(disc, data, sector, 1) != 0; }
void ps1_machine_close(void)
{
    if (PSX_CDC) { PS_CDC_Destroy(PSX_CDC); free(PSX_CDC); }
    if (PSX_FIO) FrontIO_Free(PSX_FIO);
    if (disc) CDIF_Close(disc);
    SPU_Kill();
    GPU_Destroy();
    if (PSX_CPU) CPU_Destroy(PSX_CPU);
    MultiAccessSizeMem_Free(MainRAM); MultiAccessSizeMem_Free(ScratchRAM); MultiAccessSizeMem_Free(BIOSROM);
    MDFN_Surface_Delete(picture);   /* (1.6 MB; open makes a new one, also at every reset) */
    MainRAM = ScratchRAM = BIOSROM = NULL; PSX_CPU = NULL; PSX_CDC = NULL; PSX_FIO = NULL; disc = NULL; picture = NULL;
}
uint8_t* ps1_machine_ram(void) { return MainRAM->data8; }
int64_t ps1_machine_time(void) { return earlier + ps1_join_state()->cycles; }

void ps1_machine_card_slot(unsigned slot, bool card) { card_in[slot & 1] = card; }
int ps1_machine_card_here(unsigned slot) { return card_in[slot & 1]; }
int ps1_machine_card_new(unsigned slot)
{
    if (card_in[slot & 1] && FrontIO_GetMemcardDirtyCount(PSX_FIO, slot & 1)) card_new[slot & 1] = false; /* (written by its wires) */
    return card_new[slot & 1];
}
int ps1_machine_card_put(unsigned slot, const uint8_t* data)
{
    InputDevice* card;
    if (!card_in[slot & 1]) return 0;
    card = FrontIO_GetMemcardDevice(PSX_FIO, slot & 1);
    card->vt->WriteNV(card, data, 0, PS1_CARD_SIZE);
    card->vt->Power(card); /* (it says that it is new, as one that has just been put in) */
    card->vt->ResetNVDirtyCount(card);
    card_new[slot & 1] = true;
    return 1;
}
const uint8_t* ps1_machine_card_changed(unsigned slot)
{
    InputDevice* card;
    if (!card_in[slot & 1]) return NULL;
    card = FrontIO_GetMemcardDevice(PSX_FIO, slot & 1);
    if (!card->vt->GetNVDirtyCount(card)) return NULL;
    card_new[slot & 1] = false;
    card->vt->ResetNVDirtyCount(card);
    return card->vt->GetNVData(card);
}
int ps1_machine_card_sector(unsigned slot, uint32_t sector, uint8_t* data, bool write)
{
    InputDevice* card;
    uint8_t now[128];
    if (!card_in[slot & 1] || sector >= PS1_CARD_SIZE / 128) return 0;
    card = FrontIO_GetMemcardDevice(PSX_FIO, slot & 1);
    if (!write) { card->vt->ReadNV(card, data, sector * 128, 128); return 1; }
    card_new[slot & 1] = false;
    card->vt->ReadNV(card, now, sector * 128, 128);
    if (memcmp(now, data, 128)) card->vt->WriteNV(card, data, sector * 128, 128); /* (the same again changes nothing) */
    return 1;
}
void ps1_machine_pad(unsigned port, uint16_t buttons) { pads[port][0] = (uint8_t)buttons; pads[port][1] = (uint8_t)(buttons >> 8); }

uint16_t ps1_machine_pad_lines(unsigned port) { return (uint16_t)~(pads[port][0] | pads[port][1] << 8); }

void ps1_machine_frame(Ps1Frame* out)
{
    static EmulateSpecStruct spec;
    int32_t timestamp, y;
    memset(&spec, 0, sizeof spec);
    spec.surface = picture;
    spec.LineWidths = line_widths;
    FrontIO_UpdateInput(PSX_FIO);
    GPU_RefreshTiming();
    GPU_ThreadSelect(0);
    GPU_StartFrame(&spec);
    running = -1;
    CPU_SetEventNT(NEXT_EVENT_TIME);
    timestamp = CPU_Run(PSX_CPU, 0);
    psx_events_rephase = true;
    update_all(timestamp);
    psx_events_rephase = false;
    GPU_ThreadFrameEnd();
    earlier += timestamp;
    ps1_join_state()->cycles -= timestamp;
    out->cycles = timestamp;
    out->sound = &IntermediateBuffer[0][0];
    out->sound_frames = IntermediateBufferPos;
    IntermediateBufferPos = 0;
    PS_CDC_ResetTS(PSX_CDC);
    TIMER_ResetTS();
    DMA_ResetTS();
    GPU_ResetTS();
    FrontIO_ResetTS(PSX_FIO);
    events_rebase(timestamp);
    out->pixels = picture->pixels;
    out->pitch = picture->pitchinpix;
    out->x = spec.DisplayRect.x; out->y = spec.DisplayRect.y;
     out->height = spec.DisplayRect.h;
    out->line_widths = line_widths;
    /* (each line says how wide it is; the picture is as wide as its widest) */
    out->width = 0;
    for (y = out->y; y < out->y + out->height && y < 576; y++)
        if (line_widths[y] > out->width) out->width = line_widths[y];
}
