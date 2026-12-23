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
/* Modified for RecompArch (Dec 2026, by Claude Opus 5.6 for Flankrat). The Virtual Boy's sound chip from
 * Beetle VB (Mednafen's Virtual Boy), https://github.com/libretro/beetle-vb-libretro, commit 3d8052c,
 * mednafen/vb/vsu.c. What it does is Beetle's. Changed: C++; all state in a struct (vb_chips.h), reached through
 * the console's pointer instead of globals; save states and debugger access left out. */

#include <string.h>

#include "vb_chips.h"

namespace vb
{

static void VSU_Update(Console *vb, int32 timestamp);

static const unsigned int Tap_LUT[8] = { 15 - 1, 11 - 1, 14 - 1, 5 - 1, 9 - 1, 7 - 1, 10 - 1, 12 - 1 };

void VSU_Init(Console *vb)
{
   Vsu *s = &vb->vsu;
   unsigned ch, lr;

   Blip_Synth_set_volume(&s->Synth, 1.0 / 6 / 2, 0x400);

   for(ch = 0; ch < 6; ch++)
      for(lr = 0; lr < 2; lr++)
         s->last_output[ch][lr] = 0;
}

void VSU_Power(Console *vb)
{
   Vsu *s = &vb->vsu;
   unsigned ch;

   s->SweepControl = 0;
   s->SweepModCounter = 0;
   s->SweepModClockDivider = 1;

   for(ch = 0; ch < 6; ch++)
   {
      s->IntlControl[ch] = 0;
      s->LeftLevel[ch] = 0;
      s->RightLevel[ch] = 0;
      s->Frequency[ch] = 0;
      s->EnvControl[ch] = 0;
      s->RAMAddress[ch] = 0;

      s->EffFreq[ch] = 0;
      s->Envelope[ch] = 0;
      s->WavePos[ch] = 0;
      s->FreqCounter[ch] = 1;
      s->IntervalCounter[ch] = 0;
      s->EnvelopeCounter[ch] = 1;

      s->EffectsClockDivider[ch] = 4800;
      s->IntervalClockDivider[ch] = 4;
      s->EnvelopeClockDivider[ch] = 4;

      s->LatcherClockDivider[ch] = 120;
   }

   s->ModWavePos = 0;

   s->NoiseLatcherClockDivider = 120;
   s->NoiseLatcher = 0;

   s->lfsr = 0;

   memset(s->WaveData, 0, sizeof(s->WaveData));
   memset(s->ModData, 0, sizeof(s->ModData));

   /* RecompArch: Reset empties the sound buffers, so the next change of level counts from silence again */
   memset(s->last_output, 0, sizeof(s->last_output));
   s->last_ts = 0;
}

void VSU_Write(Console *vb, int32 timestamp, uint32 A, uint8 V)
{
   Vsu *s = &vb->vsu;
   if(MDFN_UNLIKELY(A & 0x3))
      return;

   A &= 0x7FF;

   VSU_Update(vb, timestamp);

   if(A < 0x280)
      s->WaveData[A >> 7][(A >> 2) & 0x1F] = V & 0x3F;
   else if(A < 0x400) /* Modulation mirror write? */
      s->ModData[(A >> 2) & 0x1F] = V;
   else if(A < 0x600)
   {
      int ch = (A >> 6) & 0xF;

      if(ch > 5)
      {
         if(A == 0x580 && (V & 1))
         {
            int i;
            for(i = 0; i < 6; i++)
               s->IntlControl[i] &= ~0x80;
         }
      }
      else
         switch((A >> 2) & 0xF)
         {
            case 0x0:
               s->IntlControl[ch] = V & ~0x40;

               if(V & 0x80)
               {
                  s->EffFreq[ch] = s->Frequency[ch];
                  if(ch == 5)
                     s->FreqCounter[ch] = 10 * (2048 - s->EffFreq[ch]);
                  else
                     s->FreqCounter[ch] = 2048 - s->EffFreq[ch];
                  s->IntervalCounter[ch] = (V & 0x1F) + 1;
                  s->EnvelopeCounter[ch] = (s->EnvControl[ch] & 0x7) + 1;

                  if(ch == 4)
                  {
                     s->SweepModCounter = (s->SweepControl >> 4) & 7;
                     s->SweepModClockDivider = (s->SweepControl & 0x80) ? 8 : 1;
                     s->ModWavePos = 0;
                  }

                  s->WavePos[ch] = 0;

                  if(ch == 5)	/* Not sure if this is correct. */
                     s->lfsr = 1;

                  s->EffectsClockDivider[ch] = 4800;
                  s->IntervalClockDivider[ch] = 4;
                  s->EnvelopeClockDivider[ch] = 4;
               }
               break;

            case 0x1:
               s->LeftLevel[ch] = (V >> 4) & 0xF;
               s->RightLevel[ch] = (V >> 0) & 0xF;
               break;

            case 0x2:
               s->Frequency[ch] &= 0xFF00;
               s->Frequency[ch] |= V << 0;
               s->EffFreq[ch] &= 0xFF00;
               s->EffFreq[ch] |= V << 0;
               break;

            case 0x3:
               s->Frequency[ch] &= 0x00FF;
               s->Frequency[ch] |= (V & 0x7) << 8;
               s->EffFreq[ch] &= 0x00FF;
               s->EffFreq[ch] |= (V & 0x7) << 8;
               break;

            case 0x4:
               s->EnvControl[ch] &= 0xFF00;
               s->EnvControl[ch] |= V << 0;

               s->Envelope[ch] = (V >> 4) & 0xF;
               break;

            case 0x5:
               s->EnvControl[ch] &= 0x00FF;
               if(ch == 4)
                  s->EnvControl[ch] |= (V & 0x73) << 8;
               else if(ch == 5)
               {
                  s->EnvControl[ch] |= (V & 0x73) << 8;
                  s->lfsr = 1;
               }
               else
                  s->EnvControl[ch] |= (V & 0x03) << 8;
               break;

            case 0x6:
               s->RAMAddress[ch] = V & 0xF;
               break;

            case 0x7:
               if(ch == 4)
                  s->SweepControl = V;
               break;
         }
   }
}

static INLINE void VSU_CalcCurrentOutput(Console *vb, int ch, int *left, int *right)
{
   Vsu *s = &vb->vsu;
   int WD;
   int l_ol, r_ol;

   if(!(s->IntlControl[ch] & 0x80))
   {
      *left = *right = 0;
      return;
   }

   if(ch == 5)
      WD = s->NoiseLatcher;	/*(NoiseLatcher << 6) - NoiseLatcher; */
   else
   {
      if(s->RAMAddress[ch] > 4)
         WD = 0;
      else
         WD = s->WaveData[s->RAMAddress[ch]][s->WavePos[ch]];	/* - 0x20; */
   }
   l_ol = s->Envelope[ch] * s->LeftLevel[ch];
   if(l_ol)
   {
      l_ol >>= 3;
      l_ol += 1;
   }

   r_ol = s->Envelope[ch] * s->RightLevel[ch];
   if(r_ol)
   {
      r_ol >>= 3;
      r_ol += 1;
   }

   *left = WD * l_ol;
   *right = WD * r_ol;
}

static void VSU_Update(Console *vb, int32 timestamp)
{
   Vsu *s = &vb->vsu;
   int left, right;
   unsigned ch;

   for(ch = 0; ch < 6; ch++)
   {
      int32 clocks = timestamp - s->last_ts;
      int32 running_timestamp = s->last_ts;

      /* Output sound here */
      VSU_CalcCurrentOutput(vb, ch, &left, &right);
      Blip_Synth_offset(&s->Synth, running_timestamp, left - s->last_output[ch][0], &s->Out[0]);
      Blip_Synth_offset(&s->Synth, running_timestamp, right - s->last_output[ch][1], &s->Out[1]);
      s->last_output[ch][0] = left;
      s->last_output[ch][1] = right;

      if(!(s->IntlControl[ch] & 0x80))
         continue;

      while(clocks > 0)
      {
         int32 chunk_clocks = clocks;

         if(chunk_clocks > s->EffectsClockDivider[ch])
            chunk_clocks = s->EffectsClockDivider[ch];

         if(ch == 5)
         {
            if(chunk_clocks > s->NoiseLatcherClockDivider)
               chunk_clocks = s->NoiseLatcherClockDivider;
         }
         else
         {
            if(s->EffFreq[ch] >= 2040)
            {
               if(chunk_clocks > s->LatcherClockDivider[ch])
                  chunk_clocks = s->LatcherClockDivider[ch];
            }
            else
            {
               if(chunk_clocks > s->FreqCounter[ch])
                  chunk_clocks = s->FreqCounter[ch];
            }
         }

         s->FreqCounter[ch] -= chunk_clocks;
         while(s->FreqCounter[ch] <= 0)
         {
            if(ch == 5)
            {
               int feedback = ((s->lfsr >> 7) & 1) ^ ((s->lfsr >> Tap_LUT[(s->EnvControl[5] >> 12) & 0x7]) & 1) ^ 1;
               s->lfsr = ((s->lfsr << 1) & 0x7FFF) | feedback;

               s->FreqCounter[ch] += 10 * (2048 - s->EffFreq[ch]);
            }
            else
            {
               s->FreqCounter[ch] += 2048 - s->EffFreq[ch];
               s->WavePos[ch] = (s->WavePos[ch] + 1) & 0x1F;
            }
         }

         s->LatcherClockDivider[ch] -= chunk_clocks;
         while(s->LatcherClockDivider[ch] <= 0)
            s->LatcherClockDivider[ch] += 120;

         if(ch == 5)
         {
            s->NoiseLatcherClockDivider -= chunk_clocks;
            if(!s->NoiseLatcherClockDivider)
            {
               s->NoiseLatcherClockDivider = 120;
               s->NoiseLatcher = ((s->lfsr & 1) << 6) - (s->lfsr & 1);
            }
         }

         s->EffectsClockDivider[ch] -= chunk_clocks;
         while(s->EffectsClockDivider[ch] <= 0)
         {
            s->EffectsClockDivider[ch] += 4800;

            s->IntervalClockDivider[ch]--;
            while(s->IntervalClockDivider[ch] <= 0)
            {
               s->IntervalClockDivider[ch] += 4;

               if(s->IntlControl[ch] & 0x20)
               {
                  s->IntervalCounter[ch]--;
                  if(!s->IntervalCounter[ch])
                  {
                     s->IntlControl[ch] &= ~0x80;
                  }
               }

               s->EnvelopeClockDivider[ch]--;
               while(s->EnvelopeClockDivider[ch] <= 0)
               {
                  s->EnvelopeClockDivider[ch] += 4;

                  if(s->EnvControl[ch] & 0x0100)	/* Enveloping enabled? */
                  {
                     s->EnvelopeCounter[ch]--;
                     if(!s->EnvelopeCounter[ch])
                     {
                        s->EnvelopeCounter[ch] = (s->EnvControl[ch] & 0x7) + 1;

                        if(s->EnvControl[ch] & 0x0008)	/* Grow */
                        {
                           if(s->Envelope[ch] < 0xF || (s->EnvControl[ch] & 0x200))
                              s->Envelope[ch] = (s->Envelope[ch] + 1) & 0xF;
                        }
                        else				/* Decay */
                        {
                           if(s->Envelope[ch] > 0 || (s->EnvControl[ch] & 0x200))
                              s->Envelope[ch] = (s->Envelope[ch] - 1) & 0xF;
                        }
                     }
                  }

               } /* end while(EnvelopeClockDivider[ch] <= 0) */
            } /* end while(IntervalClockDivider[ch] <= 0) */

            if(ch == 4)
            {
               s->SweepModClockDivider--;
               while(s->SweepModClockDivider <= 0)
               {
                  s->SweepModClockDivider += (s->SweepControl & 0x80) ? 8 : 1;

                  if(((s->SweepControl >> 4) & 0x7) && (s->EnvControl[ch] & 0x4000))
                  {
                     if(s->SweepModCounter)
                        s->SweepModCounter--;

                     if(!s->SweepModCounter)
                     {
                        s->SweepModCounter = (s->SweepControl >> 4) & 0x7;

                        if(s->EnvControl[ch] & 0x1000)	/* Modulation */
                        {
                           if(s->ModWavePos < 32 || (s->EnvControl[ch] & 0x2000))
                           {
                              s->ModWavePos &= 0x1F;
			      s->EffFreq[ch] = (s->Frequency[ch] + (int8)s->ModData[s->ModWavePos]) & 0x7FF;

                              s->ModWavePos++;
                           }
                        }
                        else				/* Sweep */
                        {
                           int32 delta = s->EffFreq[ch] >> (s->SweepControl & 0x7);
                           int32 NewFreq = s->EffFreq[ch] + ((s->SweepControl & 0x8) ? delta : -delta);

                           if(NewFreq < 0) /* underflow */
                              s->EffFreq[ch] = 0;
                           else if(NewFreq > 0x7FF) /* overflow */
                              s->IntlControl[ch] &= ~0x80;
                           else
                              s->EffFreq[ch] = NewFreq;
                        }
                     }
                  }
               } /* end while(SweepModClockDivider <= 0) */
            } /* end if(ch == 4) */
         } /* end while(EffectsClockDivider[ch] <= 0) */
         clocks -= chunk_clocks;
         running_timestamp += chunk_clocks;

         /* Output sound here too. */
         VSU_CalcCurrentOutput(vb, ch, &left, &right);
         Blip_Synth_offset(&s->Synth, running_timestamp, left - s->last_output[ch][0], &s->Out[0]);
         Blip_Synth_offset(&s->Synth, running_timestamp, right - s->last_output[ch][1], &s->Out[1]);
         s->last_output[ch][0] = left;
         s->last_output[ch][1] = right;
      }
   }

   s->last_ts = timestamp;
}

void VSU_EndFrame(Console *vb, int32 timestamp)
{
   Vsu *s = &vb->vsu;
   VSU_Update(vb, timestamp);
   s->last_ts = 0;
}

} /* namespace vb */
