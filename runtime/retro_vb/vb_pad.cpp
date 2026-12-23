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
/* Modified for RecompArch (Dec 2026, by Claude Opus 5.6 for Flankrat). The Virtual Boy's pad port from
 * Beetle VB (Mednafen's Virtual Boy), https://github.com/libretro/beetle-vb-libretro, commit 3d8052c,
 * mednafen/vb/input.c. What it does is Beetle's. Changed: C++; all state in a struct (vb_chips.h), reached through
 * the console's pointer instead of globals; save states and debugger access left out.
 * Buttons are read as the console does, bit by bit in 10,240 clocks; Beetle's "instant read" is gone. */

#include "vb_chips.h"

namespace vb
{

#define SCR_S_ABT_DIS	0x01
#define SCR_SI_STAT     0x02
#define SCR_HW_SI       0x04
#define SCR_SOFT_CLK    0x10

#define SCR_PARA_SI     0x20
#define SCR_K_INT_INH   0x80

uint8 VBINPUT_Read(Console *vb, v810_timestamp_t timestamp, uint32 A)
{
   Pad *p = &vb->pad;
   uint8 ret = 0;

   VBINPUT_Update(vb, timestamp);

   switch(A & 0xFF)
   {
      case 0x10:
         ret = p->SDR & 0xFF;
         break;
      case 0x14:
         ret = p->SDR >> 8;
         break;
      case 0x28:
         ret = p->SCR | (0x40 | 0x08 | SCR_HW_SI);
         if(p->ReadCounter > 0)
            ret |= SCR_SI_STAT;
         break;
   }

   SetEvent(vb, EVENT_PAD, (p->ReadCounter > 0) ? (timestamp + p->ReadCounter) : EVENT_NEVER);

   return(ret);
}

void VBINPUT_Write(Console *vb, v810_timestamp_t timestamp, uint32 A, uint8 V)
{
   Pad *p = &vb->pad;
   VBINPUT_Update(vb, timestamp);

   switch(A & 0xFF)
   {
      case 0x28:
         if((V & SCR_HW_SI) && !(p->SCR & SCR_S_ABT_DIS) && p->ReadCounter <= 0)
         {
            p->PadLatched = p->PadData;
            p->ReadBitPos = 0;
            p->ReadCounter = 640;
         }

         if(V & SCR_S_ABT_DIS)
         {
            p->ReadCounter = 0;
            p->ReadBitPos = 0;
         }

         if(V & SCR_K_INT_INH)
         {
            p->IntPending = false;
            IRQ_Assert(vb, IRQ_PAD, p->IntPending);
         }

         p->SCR = V & (0x80 | 0x20 | 0x10 | 1);
         break;
   }

   SetEvent(vb, EVENT_PAD, (p->ReadCounter > 0) ? (timestamp + p->ReadCounter) : EVENT_NEVER);
}

/* RecompArch: the buttons come as the console's own 16 bits (vb_console.h, PAD_*). */
void VBINPUT_Frame(Console *vb, uint16 buttons)
{
   Pad *p = &vb->pad;
   p->PadData = buttons | 0x2;
}

v810_timestamp_t VBINPUT_Update(Console *vb, const v810_timestamp_t timestamp)
{
   Pad *p = &vb->pad;
   int32 clocks = timestamp - p->last_ts;

   if(p->ReadCounter > 0)
   {
      p->ReadCounter -= clocks;

      while(p->ReadCounter <= 0)
      {
         p->SDR &= ~(1 << p->ReadBitPos);
         p->SDR |= p->PadLatched & (1 << p->ReadBitPos);

         p->ReadBitPos++;
         if(p->ReadBitPos < 16)
            p->ReadCounter += 640;
         else
         {
            if(!(p->SCR & SCR_K_INT_INH))
            {
               p->IntPending = true;
               IRQ_Assert(vb, IRQ_PAD, p->IntPending);
            }
            break;
         }
      }

   }


   p->last_ts = timestamp;

   return((p->ReadCounter > 0) ? (timestamp + p->ReadCounter) : EVENT_NEVER);
}

void VBINPUT_ResetTS(Console *vb)
{
   Pad *p = &vb->pad;
   p->last_ts = 0;
}

void VBINPUT_Power(Console *vb)
{
   Pad *p = &vb->pad;
   p->last_ts = 0;
   p->PadData = 0;
   p->PadLatched = 0;
   p->SDR = 0;
   p->SCR = 0;
   p->ReadBitPos = 0;
   p->ReadCounter = 0;
   p->IntPending = false;

   IRQ_Assert(vb, IRQ_PAD, 0);
}

} /* namespace vb */
