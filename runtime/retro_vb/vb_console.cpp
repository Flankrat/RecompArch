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
/* Modified for RecompArch (Dec 2026, by Claude Opus 5.6 for Flankrat). The console around the chips. The memory
 * map, the order in which chips are served and how a picture's clock is rolled over follow Beetle VB
 * (Mednafen's Virtual Boy), https://github.com/libretro/beetle-vb-libretro, commit 3d8052c, libretro.cpp
 * (HWCTRL_Read/Write, MemRead/MemWrite, EventHandler, VB_Power, Emulate). Changed: no globals; RecompArch's
 * V810, interpreted or recompiled, instead of Beetle's; no waiting-loop shortcut. */

#include "vb_chips.h"

#include <cstdlib>
#include <cstring>
#include <new>

#include "v810/v810_blocks.h"
#include "v810_interp.inc"

namespace vb
{

static int32 Now(const Console *vb) { return (int32)(vb->cpu.cycles - vb->start); }

static int32 NextEvent(const Console *vb)
{
   int32 next = vb->next[0];
   int i;
   for(i = 1; i < EVENTS; i++)
      if(vb->next[i] < next)
         next = vb->next[i];
   return next;
}

void SetEvent(Console *vb, int which, v810_timestamp_t when)
{
   vb->next[which] = when;
   if(vb->start + (uint32)when < vb->cpu.limit)
      vb->cpu.limit = vb->start + (uint32)when;
}

void IRQ_Assert(Console *vb, int level, bool on)
{
   int i;
   vb->IRQ_Asserted = (vb->IRQ_Asserted & ~(1u << level)) | (uint32)on << level;
   vb->cpu.irq = 0;
   for(i = IRQ_VIP; i >= 0; i--)
      if(vb->IRQ_Asserted >> i & 1)
      {
         vb->cpu.irq = (uint8)(i + 1);
         break;
      }
}

/* ---- the memory that isn't plain memory ---- */
static Console *Of(V810 *c)
{
   return ((VbConsoleBus *)c->user)->console;
}

static uint8 HWCTRL_Read(Console *vb, int32 timestamp, uint32 A)
{
   if(A & 0x3)
      return 0;
   switch(A & 0xFF)
   {
      case 0x18:
      case 0x1C:
      case 0x20:
         return TIMER_Read(vb, timestamp, A);
      case 0x24:
         return vb->WCR | 0xFC;
      case 0x10:
      case 0x14:
      case 0x28:
         return VBINPUT_Read(vb, timestamp, A);
   }
   return 0;
}

static void HWCTRL_Write(Console *vb, int32 timestamp, uint32 A, uint8 V)
{
   if(A & 0x3)
      return;
   switch(A & 0xFF)
   {
      case 0x18:
      case 0x1C:
      case 0x20:
         TIMER_Write(vb, timestamp, A, V);
         break;
      case 0x24:
         vb->WCR = V & 0x3;
         break;
      case 0x10:
      case 0x14:
      case 0x28:
         VBINPUT_Write(vb, timestamp, A, V);
         break;
   }
}

static uint32_t BusRead(V810 *c, uint32_t addr, uint32_t bytes)
{
   Console *vb = Of(c);
   const uint32 A = addr & ((1 << 27) - 1);
   switch(A >> 24)
   {
      case 0:
         return bytes == 1 ? VIP_Read8(vb, Now(vb), A) : VIP_Read16(vb, Now(vb), A);
      case 2:
         return HWCTRL_Read(vb, Now(vb), A);
   }
   return 0;
}

static void BusWrite(V810 *c, uint32_t addr, uint32_t value, uint32_t bytes)
{
   Console *vb = Of(c);
   const uint32 A = addr & ((1 << 27) - 1);
   switch(A >> 24)
   {
      case 0:
         if(bytes == 1)
            VIP_Write8(vb, Now(vb), A, (uint8)value);
         else
            VIP_Write16(vb, Now(vb), A, (uint16)value);
         break;
      case 1:
         VSU_Write(vb, (int32)(((uint32)Now(vb) + vb->VSU_CycleFix) >> 2), A, (uint8)value);
         break;
      case 2:
         HWCTRL_Write(vb, Now(vb), A, (uint8)value);
         break;
   }
}

/* ---- running ---- */
/* The last block that starts at pc or before it; NULL: none does. */
static const V810Block *BlockBefore(const Console *vb, uint32 pc)
{
   uint32 lo = 0, hi = vb->block_count;
   while(lo < hi)
   {
      const uint32 mid = lo + (hi - lo) / 2;
      if(vb->blocks[mid].addr <= pc)
         lo = mid + 1;
      else
         hi = mid;
   }
   return lo ? &vb->blocks[lo - 1] : NULL;
}

/* An instruction at `at` was interpreted for want of a block to enter: where did it lie? */
static void CountInterpreted(Console *vb, const V810Block *before, uint32 at, uint64_t clocks)
{
   const uint32 next = vb->cpu.pc;
   if((at >> 24 & 7) != 7)
      vb->counts.outside_clocks += clocks;
   else if(!before || at - before->first >= before->size)
   {
      vb->counts.missed_clocks += clocks;
      if(vb->missed && at != vb->missed_next)
         vb->missed(vb->missed_user, at);
      /* (a JMP to right behind itself is a jump all the same: no finder can follow it) */
      vb->missed_next = (next == at + 2 || next == at + 4) && vb->rom[(at + 1) & vb->bus.b.rom_mask] >> 2 != 6 ? next : 1;
      return;
   }
   vb->missed_next = 1;
}

/* Until the time is up (cpu.limit, which a chip may bring forward meanwhile). */
static void RunProcessor(Console *vb)
{
   V810 *c = &vb->cpu;
   while(c->cycles < c->limit)
   {
      const uint64_t from = c->cycles;
      if(c->halted && c->halt_wait && !v810_irq_ready(c))
      {
         v810_step(c);
         vb->counts.waiting_clocks += c->cycles - from;
         continue;
      }
      const uint32 at = c->pc;
      const V810Block *before = NULL;
      const bool event = v810_irq_ready(c) || c->fatal;
      if(!event)
      {
         before = BlockBefore(vb, at);
         if(before && before->addr == at && !(c->psw & V810_AE))
         {
            const V810Block *code = before;
            code->run(c);
            vb->counts.entered++;
            vb->counts.compiled_clocks += c->cycles - from;
            continue;
         }
      }
      v810_step(c);
      vb->counts.interpreted++;
      vb->counts.interpreted_clocks += c->cycles - from;
      if(!event)
         CountInterpreted(vb, before, at, c->cycles - from);
   }
   /* Beetle VB looks at its halt only here, between two runs up to the next event: a HALT within this run let the
    * instructions behind it go on until now, and from now on the processor waits. */
   c->halt_wait = c->halted;
}

static void ServeChips(Console *vb, int32 now, bool all)
{
   if(all || now >= vb->next[EVENT_VIP])
      vb->next[EVENT_VIP] = VIP_Update(vb, now);
   if(all || now >= vb->next[EVENT_TIMER])
      vb->next[EVENT_TIMER] = TIMER_Update(vb, now);
   if(all || now >= vb->next[EVENT_PAD])
      vb->next[EVENT_PAD] = VBINPUT_Update(vb, now);
   vb->cpu.limit = vb->start + (uint32)NextEvent(vb);
}

/* Room for the coming picture's sound (added for RecompArch: Beetle always fetches everything, a muted or
 * fast-forwarded console doesn't). The buffer is made for 50 ms, a picture takes 20: the newest 20 ms stay, what is
 * older is dropped. It is read, not just removed: the buffer holds steps, not levels, and a step left out would
 * shift all later sound. */
static void DropOldSound(Console *vb)
{
   blip_sample_t nowhere[2 * 256];
   int i;
   for(i = 0; i < 2; i++)
   {
      Blip_Buffer *out = &vb->vsu.Out[i];
      long old = Blip_Buffer_samples_avail(out) - out->sample_rate / 50;
      while(old > 0)
         old -= Blip_Buffer_read_samples(out, nowhere, old < 256 ? old : 256);
   }
}

void RunPicture(Console *vb, uint16_t buttons)
{
   int32 now;
   int i;

   DropOldSound(vb);
   VBINPUT_Frame(vb, buttons);
   vb->picture_done = false;
   while(!vb->picture_done)
   {
      RunProcessor(vb);
      ServeChips(vb, Now(vb), false);
   }

   /* The next picture's clock starts at 0 again. */
   now = Now(vb);
   ServeChips(vb, now, true);
   VSU_EndFrame(vb, (int32)(((uint32)now + vb->VSU_CycleFix) >> 2));
   for(i = 0; i < 2; i++)
      Blip_Buffer_end_frame(&vb->vsu.Out[i], (blip_time_t)(((uint32)now + vb->VSU_CycleFix) >> 2));
   vb->VSU_CycleFix = ((uint32)now + vb->VSU_CycleFix) & 3;
   TIMER_ResetTS(vb);
   VBINPUT_ResetTS(vb);
   VIP_ResetTS(vb);
   for(i = 0; i < EVENTS; i++)
      if(vb->next[i] != EVENT_NEVER)
         vb->next[i] -= now;
   vb->start += (uint32)now;
   vb->cpu.limit = vb->start + (uint32)NextEvent(vb);
}

size_t Sound(Console *vb, int16_t *samples, size_t pairs)
{
   const size_t waiting = (size_t)Blip_Buffer_samples_avail(&vb->vsu.Out[0]);
   int i;
   if(pairs > waiting) /* "everything" may be any big number: it wouldn't fit into the long below */
      pairs = waiting;
   if(pairs)
      for(i = 0; i < 2; i++)
         Blip_Buffer_read_samples(&vb->vsu.Out[i], samples + i, (long)pairs);
   return pairs;
}

/* ---- on and off ---- */
void Reset(Console *vb)
{
   int i;
   memset(vb->work, 0, sizeof(vb->work));
   vb->cpu.cycles = vb->start = 0;
   vb->IRQ_Asserted = 0;
   for(i = 0; i < EVENTS; i++)
      vb->next[i] = EVENT_NEVER;
   VIP_Power(vb);
   VSU_Power(vb);
   TIMER_Power(vb);
   VBINPUT_Power(vb);
   for(i = 0; i < 2; i++)
      Blip_Buffer_clear(&vb->vsu.Out[i], 1);
   v810_reset(&vb->cpu);
   vb->cpu.irq = 0;
   vb->VSU_CycleFix = 0;
   vb->WCR = 0;
   vb->counts = Counts();
   vb->missed_next = 1;
   ServeChips(vb, 0, true);
}

Console *Open(const uint8_t *rom, size_t size, uint32_t sample_rate)
{
   size_t i, held = size < 0x10000 ? 0x10000 : size;
   Console *vb;

   if(!rom || size < 256 || size > (1 << 24) || (size & (size - 1)) || sample_rate < 8000 || sample_rate > 192000)
      return NULL;
   vb = new (std::nothrow) Console(); /* all zero */
   if(!vb)
      return NULL;
   vb->rom = (uint8 *)malloc(held);
   VSU_Init(vb);
   for(i = 0; i < 2; i++)
      Blip_Buffer_init(&vb->vsu.Out[i]);
   if(!vb->rom || Blip_Buffer_set_sample_rate(&vb->vsu.Out[0], (long)sample_rate, 50) ||
      Blip_Buffer_set_sample_rate(&vb->vsu.Out[1], (long)sample_rate, 50))
   {
      Close(vb);
      return NULL;
   }
   for(i = 0; i < held; i += size) /* a small cartridge repeats */
      memcpy(vb->rom + i, rom, size);
   for(i = 0; i < 2; i++)
   {
      Blip_Buffer_set_clock_rate(&vb->vsu.Out[i], 20000000 / 4);
      Blip_Buffer_bass_freq(&vb->vsu.Out[i], 20);
   }
   vb->bus.b.work = vb->work;
   vb->bus.b.save = vb->save;
   vb->bus.b.rom = vb->rom;
   vb->bus.b.rom_mask = (uint32)held - 1;
   vb->bus.b.read = BusRead;
   vb->bus.b.write = BusWrite;
   vb->bus.console = vb;
   vb->cpu.user = &vb->bus;
   VIP_Init(vb);
   Reset(vb);
   return vb;
}

void Close(Console *vb)
{
   int i;
   if(!vb)
      return;
   for(i = 0; i < 2; i++)
      Blip_Buffer_deinit(&vb->vsu.Out[i]);
   free(vb->rom);
   delete vb;
}

static uint32 Crc32(const Console *vb, uint32 addr, uint32 size)
{
   uint32 crc = 0xFFFFFFFFu;
   while(size--)
   {
      int k;
      crc ^= vb->rom[addr++ & vb->bus.b.rom_mask];
      for(k = 0; k < 8; k++)
         crc = crc >> 1 ^ (crc & 1 ? 0xEDB88320u : 0);
   }
   return ~crc;
}

uint32_t SetCode(Console *vb, const V810Block *blocks, uint32_t count)
{
   uint32 i, first = 0, last = 0;
   bool good = false;
   vb->blocks = NULL;
   vb->block_count = 0;
   for(i = 0; i < count; i++)
   {
      if((i && blocks[i].addr <= blocks[i - 1].addr) || (blocks[i].first >> 24 & 7) != 7)
         return 0;
      if(!i || blocks[i].first != first || blocks[i].size != last) /* entries of one function lie together */
         good = blocks[i].crc == Crc32(vb, blocks[i].first, blocks[i].size);
      if(!good || blocks[i].addr - blocks[i].first >= blocks[i].size) /* or it starts outside its own bytes */
         return 0;
      first = blocks[i].first, last = blocks[i].size;
   }
   vb->blocks = blocks;
   vb->block_count = count;
   return count;
}

const uint8_t *Eye(const Console *vb, int eye) { return vb->vip.Eye[eye & 1][0]; }
uint8_t *Save(Console *vb) { return vb->save; }
void OnMissed(Console *vb, void (*missed)(void *user, uint32_t addr), void *user) { vb->missed = missed, vb->missed_user = user; }
const Counts &Counted(const Console *vb) { return vb->counts; }

} /* namespace vb */
