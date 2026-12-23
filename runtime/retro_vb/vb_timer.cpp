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
/* Modified for RecompArch (Dec 2026, by Claude Opus 5.6 for Flankrat). The Virtual Boy's timer from
 * Beetle VB (Mednafen's Virtual Boy), https://github.com/libretro/beetle-vb-libretro, commit 3d8052c,
 * mednafen/vb/timer.c. What it does is Beetle's. Changed: C++; all state in a struct (vb_chips.h), reached through
 * the console's pointer instead of globals; save states and debugger access left out. */

#include "vb_chips.h"

namespace vb
{

#define TC_TENABLE	0x01
#define TC_ZSTAT	   0x02
#define TC_ZSTATCLR	0x04
#define TC_TIMZINT	0x08
#define TC_TCLKSEL	0x10

v810_timestamp_t TIMER_Update(Console *vb, v810_timestamp_t timestamp)
{
   Timer *t = &vb->timer;
   int32 run_time = timestamp - t->TimerLastTS;

   if(t->TimerControl & TC_TENABLE)
   {
      t->TimerDivider -= run_time;
      while(t->TimerDivider <= 0)
      {
         if(!t->TimerCounter || t->ReloadPending)
         {
            t->TimerCounter = t->TimerReloadValue;
            t->ReloadPending = false;
         }

         if(t->TimerCounter)
            t->TimerCounter--;

         if(!t->TimerCounter || t->TimerStatus)
         {
            t->TimerStatusShadow = t->TimerStatus = true;
         }

         IRQ_Assert(vb, IRQ_TIMER, t->TimerStatusShadow && (t->TimerControl & TC_TIMZINT));
         t->TimerDivider += (t->TimerControl & TC_TCLKSEL) ? 400 : 2000;
      }
   }

   t->TimerLastTS = timestamp;

   return((t->TimerControl & TC_TENABLE) ? (timestamp + t->TimerDivider) : EVENT_NEVER);
}

void TIMER_ResetTS(Console *vb)
{
   Timer *t = &vb->timer;
   t->TimerLastTS = 0;
}

uint8 TIMER_Read(Console *vb, const v810_timestamp_t timestamp, uint32 A)
{
   Timer *t = &vb->timer;
   TIMER_Update(vb, timestamp);

   switch(A & 0xFF)
   {
      case 0x18:
         return t->TimerCounter;
      case 0x1C:
         return t->TimerCounter >> 8;
      case 0x20:
         return t->TimerControl | (0xE0 | TC_ZSTATCLR) | (t->TimerStatus ? TC_ZSTAT : 0);
   }

   return 0;
}

void TIMER_Write(Console *vb, const v810_timestamp_t timestamp, uint32 A, uint8 V)
{
   Timer *t = &vb->timer;
   if(A & 0x3)
      return;

   TIMER_Update(vb, timestamp);

   switch(A & 0xFF)
   {
      case 0x18:
         t->TimerReloadValue &= 0xFF00;
         t->TimerReloadValue |= V;
         t->ReloadPending = true;
         break;

      case 0x1C:
         t->TimerReloadValue &= 0x00FF;
         t->TimerReloadValue |= V << 8;
         t->ReloadPending = true;
         break;

      case 0x20:
         if(V & TC_ZSTATCLR)
         {
            /* Faulty Z-Stat-Clr */
            if((t->TimerControl & TC_TENABLE) && t->TimerCounter == 0) { }
            else
               t->TimerStatus = false;
            t->TimerStatusShadow = false;
         }
         if((V & TC_TENABLE) && !(t->TimerControl & TC_TENABLE))
            t->TimerDivider = (V & TC_TCLKSEL) ? 400 : 2000;
         t->TimerControl = V & (0x10 | 0x08 | 0x01);

         if(!(t->TimerControl & TC_TIMZINT))
            t->TimerStatus = t->TimerStatusShadow = false;

         IRQ_Assert(vb, IRQ_TIMER, t->TimerStatusShadow && (t->TimerControl & TC_TIMZINT));

         if(t->TimerControl & TC_TENABLE)
            SetEvent(vb, EVENT_TIMER, timestamp + t->TimerDivider);
         break;
   }
}

void TIMER_Power(Console *vb)
{
   Timer *t = &vb->timer;
   t->TimerLastTS       = 0;

   t->TimerCounter      = 0xFFFF;
   t->TimerReloadValue  = 0xFFFF;
   t->TimerDivider      = 2000;

   t->TimerStatus       = false;
   t->TimerStatusShadow = false;
   t->TimerControl      = 0;

   t->ReloadPending     = false;

   IRQ_Assert(vb, IRQ_TIMER, false);
}

} /* namespace vb */
