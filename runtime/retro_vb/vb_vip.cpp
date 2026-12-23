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
/* Modified for RecompArch (Dec 2026, by Claude Opus 5.6 for Flankrat). The Virtual Boy's picture chip from
 * Beetle VB (Mednafen's Virtual Boy), https://github.com/libretro/beetle-vb-libretro, commit 3d8052c,
 * mednafen/vb/vip.c and vip_draw.inc. What it draws and when is Beetle's. Changed: C++; all state in the
 * struct Vip (vb_chips.h), reached through the console's pointer instead of globals; Beetle's screen modes
 * (3D, colours, instant display, frame skipping, no parallax) are gone: each eye's columns are written down as
 * brightness when the console shows them. Little-endian computers only. */

#include <string.h>

#include "vb_chips.h"

namespace vb
{

/* Helper functions for the V810 VIP RAM read/write handlers.
 *  "Memory Array 16 (Write/Read) (16/8)" */
#define VIP__GETP16(array, address) ( (uint16 *)&((uint8 *)(array))[(address)] )

#define VIP__GETP8(array, address) ( &((uint8 *)(array))[(address)] )

static INLINE void VIP_MA16W16(uint16 *array, const uint32 v810_address, const uint16 value)
{
   *(VIP__GETP16(array, v810_address)) = value;
}

static INLINE uint16 VIP_MA16R16(uint16 *array, const uint32 v810_address)
{
   return *(VIP__GETP16(array, v810_address));
}

static INLINE void VIP_MA16W8(uint16 *array, const uint32 v810_address, const uint8 value)
{
   *(VIP__GETP8(array, v810_address)) = value;
}

static INLINE uint8 VIP_MA16R8(uint16 *array, const uint32 v810_address)
{
   return *(VIP__GETP8(array, v810_address));
}


#define INT_SCAN_ERR	0x0001
#define INT_LFB_END	0x0002
#define INT_RFB_END	0x0004
#define INT_GAME_START	0x0008
#define INT_FRAME_START	0x0010

#define INT_SB_HIT	0x2000
#define INT_XP_END	0x4000
#define INT_TIME_ERR	0x8000

static void RecalcBrightnessCache(Console *vb)
{
   Vip *v = &vb->vip;
   unsigned i;
   int32 CumulativeTime = (v->BRTA + 1 + v->BRTB + 1 + v->BRTC + 1 + v->REST + 1) + 1;
   int32 MaxTime = 128;

   v->BrightnessCache[0] = 0;
   v->BrightnessCache[1] = 0;
   v->BrightnessCache[2] = 0;
   v->BrightnessCache[3] = 0;

   for(i = 0; i < v->Repeat + 1; i++)
   {
      int32 btemp[4];

      if((i * CumulativeTime) >= MaxTime)
         break;

      btemp[1] = (i * CumulativeTime) + v->BRTA;
      if(btemp[1] > MaxTime)
         btemp[1] = MaxTime;
      btemp[1] -= (i * CumulativeTime);
      if(btemp[1] < 0)
         btemp[1] = 0;


      btemp[2] = (i * CumulativeTime) + v->BRTA + 1 + v->BRTB;
      if(btemp[2] > MaxTime)
         btemp[2] = MaxTime;
      btemp[2] -= (i * CumulativeTime) + v->BRTA + 1;
      if(btemp[2] < 0)
         btemp[2] = 0;

      btemp[3] = (i * CumulativeTime) + v->BRTA + v->BRTB + v->BRTC + 1;
      if(btemp[3] > MaxTime)
         btemp[3] = MaxTime;
      btemp[3] -= (i * CumulativeTime) + 1;
      if(btemp[3] < 0)
         btemp[3] = 0;

      v->BrightnessCache[1] += btemp[1];
      v->BrightnessCache[2] += btemp[2];
      v->BrightnessCache[3] += btemp[3];
   }

   for(i = 0; i < 4; i++)
      v->BrightnessCache[i] = 255 * v->BrightnessCache[i] / MaxTime;
}

#define XPCTRL_XP_RST	0x0001
#define XPCTRL_XP_EN	0x0002

/* Half a character row (four 2-bit pixels, one byte of CHR data) drawn in one
 * go: PLT_RowMask is 0xFF per opaque pixel, *_Row the palette value there, both
 * in store order and indexed [hflip][byte]. Flipped, the high byte comes first
 * and its pixels run from bit 6 down. */
static void Build_PLT_Row(uint8 row[2][256][4], uint8 mask[2][256][4], const uint8 *cache)
{
   unsigned f, b, i;
   for(f = 0; f < 2; f++)
      for(b = 0; b < 256; b++)
         for(i = 0; i < 4; i++)
         {
            unsigned px = (b >> (f ? (6 - i * 2) : (i * 2))) & 3;
            row[f][b][i] = px ? cache[px] : 0;
            if(mask)
               mask[f][b][i] = px ? 0xFF : 0;
         }
}

static void Recalc_GPLT_Cache(Console *vb, int which)
{
   Vip *v = &vb->vip;
   unsigned i;
   for(i = 0; i < 4; i++)
      v->GPLT_Cache[which][i] = (v->GPLT[which] >> (i * 2)) & 3;
   Build_PLT_Row(v->GPLT_Row[which], NULL, v->GPLT_Cache[which]);
}

static void Recalc_JPLT_Cache(Console *vb, int which)
{
   Vip *v = &vb->vip;
   uint8 cache[4];
   unsigned i;
   for(i = 0; i < 4; i++)
      cache[i] = (v->JPLT[which] >> (i * 2)) & 3;
   Build_PLT_Row(v->JPLT_Row[which], NULL, cache);
}


static void CheckIRQ(Console *vb)
{
   Vip *v = &vb->vip;
   IRQ_Assert(vb, IRQ_VIP, (bool)(v->InterruptEnable & v->InterruptPending));
}


void VIP_Init(Console *vb)
{
   static const uint8 opaque[4] = { 0, 0xFF, 0xFF, 0xFF };
   uint8 scratch[2][256][4];
   Build_PLT_Row(scratch, vb->vip.PLT_RowMask, opaque);
}

void VIP_Power(Console *vb)
{
   Vip *v = &vb->vip;
   unsigned i;

   v->Repeat = 0;
   v->SB_Latch = 0;
   v->SBOUT_InactiveTime = -1;
   v->last_ts = 0;

   v->Column = 0;
   v->ColumnCounter = 259;

   v->DisplayRegion = 0;
   v->DisplayFB = 0;

   v->GameFrameCounter = 0;

   v->DrawingCounter = 0;
   v->DrawingActive = false;
   v->DrawingFB = 0;
   v->DrawingBlock = 0;

   v->DPCTRL = 2;
   v->DisplayActive = false;



   memset(v->FB, 0, 0x6000 * 2 * 2);
   memset(v->CHR_RAM, 0, 0x8000);
   memset(v->DRAM, 0, 0x20000);
   memset(v->BrightnessCache, 0, sizeof(v->BrightnessCache));
   memset(v->Eye, 0, sizeof(v->Eye));

   v->InterruptPending = 0;
   v->InterruptEnable = 0;

   v->BRTA = 0;
   v->BRTB = 0;
   v->BRTC = 0;
   v->REST = 0;

   v->FRMCYC = 0;

   v->XPCTRL = 0;
   v->SBCMP = 0;

   for(i = 0; i < 4; i++)
   {
      v->SPT[i] = 0;
      v->GPLT[i] = 0;
      v->JPLT[i] = 0;

      Recalc_GPLT_Cache(vb, i);
      Recalc_JPLT_Cache(vb, i);
   }

   v->BKCOL = 0;
}

static INLINE uint16 ReadRegister(Console *vb, int32 timestamp, uint32 A)
{
   Vip *v = &vb->vip;
   uint16 ret = 0;

   switch(A & 0xFE)
   {
      case 0x00:
         ret = v->InterruptPending;
         break;

      case 0x02:
         ret = v->InterruptEnable;
         break;

      case 0x20:
         ret = v->DPCTRL & 0x702;
         if((v->DisplayRegion & 1) && v->DisplayActive)
         {
            unsigned int DPBSY = 1 << ((v->DisplayRegion >> 1) & 1);

            if(v->DisplayFB)
               DPBSY <<= 2;

            ret |= DPBSY << 2;
         }
#if 0
         if(!(v->DisplayRegion & 1))	/* FIXME? (Had to do it this way for Galactic Pinball...) */
#endif
         ret |= 1 << 6;
         break;

         /* Note: Upper bits of BRTA, BRTB, BRTC, and REST(?) are 0 when read(on real hardware) */
      case 0x24:
         ret = v->BRTA;
         break;

      case 0x26:
         ret = v->BRTB;
         break;

      case 0x28:
         ret = v->BRTC;
         break;

      case 0x2A:
         ret = v->REST;
         break;

      case 0x30:
         ret = 0xFFFF;
         break;

      case 0x40:
         ret = v->XPCTRL & 0x2;
         if(v->DrawingActive)
         {
            ret |= (1 + v->DrawingFB) << 2;
         }
         if(timestamp < v->SBOUT_InactiveTime)
         {
            ret |= 0x8000;
            ret |= /*DrawingBlock*/v->SB_Latch << 8;
         }
         break;     /* XPSTTS, read-only */

      case 0x44:
         ret = 2;	/* VIP version.  2 is a known valid version, while the validity of other numbers is unknown, so we'll just go with 2. */
         break;

      case 0x48:
      case 0x4a:
      case 0x4c:
      case 0x4e:
         ret = v->SPT[(A >> 1) & 3];
         break;

      case 0x60:
      case 0x62:
      case 0x64:
      case 0x66:
         ret = v->GPLT[(A >> 1) & 3];
         break;

      case 0x68:
      case 0x6a:
      case 0x6c:
      case 0x6e:
         ret = v->JPLT[(A >> 1) & 3];
         break;

      case 0x70:
         ret = v->BKCOL;
         break;
   }

   return(ret);
}

static INLINE void WriteRegister(Console *vb, int32 timestamp, uint32 A, uint16 V)
{
   Vip *v = &vb->vip;
   switch(A & 0xFE)
   {
      case 0x00:
         break; /* Interrupt pending, read-only */
      case 0x02:
         v->InterruptEnable = V & 0xE01F;
         CheckIRQ(vb);
         break;
      case 0x04:
         v->InterruptPending &= ~V;
         CheckIRQ(vb);
         break;

      case 0x20:
         break; /* Display control, read-only. */

      case 0x22:
         v->DPCTRL = V & (0x703); /* Display-control, write-only */
         if(V & 1)
         {
            v->DisplayActive = false;
            v->InterruptPending &= ~(INT_TIME_ERR | INT_FRAME_START | INT_GAME_START | INT_RFB_END | INT_LFB_END | INT_SCAN_ERR);
            CheckIRQ(vb);
         }
         break;

      case 0x24:
         v->BRTA = V & 0xFF;	/* BRTA */
         RecalcBrightnessCache(vb);
         break;

      case 0x26:
         v->BRTB = V & 0xFF;	/* BRTB */
         RecalcBrightnessCache(vb);
         break;

      case 0x28:
         v->BRTC = V & 0xFF;	/* BRTC */
         RecalcBrightnessCache(vb);
         break;

      case 0x2A:
         v->REST = V & 0xFF;	/* REST */
         RecalcBrightnessCache(vb);
         break;

      case 0x2E:
         v->FRMCYC = V & 0xF;	/* FRMCYC, write-only? */
         break;

      case 0x30:
         break;	/* CTA, read-only( */

      case 0x40:
         break;	/* XPSTTS, read-only */

      case 0x42:
         v->XPCTRL = V & 0x0002;	/* XPCTRL, write-only */
         v->SBCMP = (V >> 8) & 0x1F;

         if(V & 1)
         {
            v->DrawingFB         = v->DisplayFB;
            v->DisplayFB        ^= 1;
            v->DrawingActive     = 0;
            v->DrawingCounter    = 0;
            v->InterruptPending &= ~(INT_SB_HIT | INT_XP_END | INT_TIME_ERR);
            CheckIRQ(vb);
         }
         break;

      case 0x44:
         break;	/* Version Control, read-only? */

      case 0x48:
      case 0x4a:
      case 0x4c:
      case 0x4e:
         v->SPT[(A >> 1) & 3] = V & 0x3FF;
         break;

      case 0x60:
      case 0x62: 
      case 0x64:
      case 0x66:
         v->GPLT[(A >> 1) & 3] = V & 0xFC;
         Recalc_GPLT_Cache(vb, (A >> 1) & 3);
         break;

      case 0x68:
      case 0x6a:
      case 0x6c:
      case 0x6e:
         v->JPLT[(A >> 1) & 3] = V & 0xFC;
         Recalc_JPLT_Cache(vb, (A >> 1) & 3);
         break;

      case 0x70:
         v->BKCOL = V & 0x3;
         break;
   }
}

/* Don't update the VIP state on reads/writes, 
 * the event system will update it with enough precision 
 * as far as VB software cares.
 */

uint8 VIP_Read8(Console *vb, int32 timestamp, uint32 A)
{
   Vip *v = &vb->vip;
   switch(A >> 16)
   {
      case 0x0:
      case 0x1:
         if((A & 0x7FFF) >= 0x6000)
            return VIP_MA16R8(v->CHR_RAM, (A & 0x1FFF) | ((A >> 2) & 0x6000));
         return v->FB[(A >> 15) & 1][(A >> 16) & 1][A & 0x7FFF];
      case 0x2:
      case 0x3:
         return VIP_MA16R8(v->DRAM, A & 0x1FFFF);
      case 0x4:
      case 0x5:
         if(A >= 0x5E000)
            return ReadRegister(vb, timestamp, A);
         break;
      case 0x6:
         break;

      case 0x7:
         if(A >= 0x8000)
            return VIP_MA16R8(v->CHR_RAM, A & 0x7FFF);
         break;
      default:
         break;
   }

   return 0;
}

uint16 VIP_Read16(Console *vb, int32 timestamp, uint32 A)
{
   Vip *v = &vb->vip;
   switch(A >> 16)
   {
      case 0x0:
      case 0x1:
         if((A & 0x7FFF) >= 0x6000)
            return VIP_MA16R16(v->CHR_RAM, (A & 0x1FFF) | ((A >> 2) & 0x6000));
         return LoadU16_LE(&v->FB[(A >> 15) & 1][(A >> 16) & 1][A & 0x7FFF]);
      case 0x2:
      case 0x3:
         return VIP_MA16R16(v->DRAM, A & 0x1FFFF);
      case 0x4:
      case 0x5: 
         if(A >= 0x5E000)
            return ReadRegister(vb, timestamp, A);
         break;
      case 0x6:
         break;
      case 0x7:
         if(A >= 0x8000)
            return VIP_MA16R16(v->CHR_RAM, A & 0x7FFF);
         break;
      default:
         break;
   }

   return 0;
}

void VIP_Write8(Console *vb, int32 timestamp, uint32 A, uint8 V)
{
   Vip *v = &vb->vip;
   switch(A >> 16)
   {
      case 0x0:
      case 0x1:
         if((A & 0x7FFF) >= 0x6000)
            VIP_MA16W8(v->CHR_RAM, (A & 0x1FFF) | ((A >> 2) & 0x6000), V);
         else
            v->FB[(A >> 15) & 1][(A >> 16) & 1][A & 0x7FFF] = V;
         break;

      case 0x2:
      case 0x3:
         VIP_MA16W8(v->DRAM, A & 0x1FFFF, V);
         break;

      case 0x4:
      case 0x5:
         if(A >= 0x5E000)
            WriteRegister(vb, timestamp, A, V);
         break;

      case 0x6:
         break;

      case 0x7:
         if(A >= 0x8000)
            VIP_MA16W8(v->CHR_RAM, A & 0x7FFF, V);
         break;
   }
}

void VIP_Write16(Console *vb, int32 timestamp, uint32 A, uint16 V)
{
   Vip *v = &vb->vip;
   switch(A >> 16)
   {
      case 0x0:
      case 0x1:
         if((A & 0x7FFF) >= 0x6000)
            VIP_MA16W16(v->CHR_RAM, (A & 0x1FFF) | ((A >> 2) & 0x6000), V);
         else
            StoreU16_LE(&v->FB[(A >> 15) & 1][(A >> 16) & 1][A & 0x7FFF], V);
         break;

      case 0x2:
      case 0x3:
         VIP_MA16W16(v->DRAM, A & 0x1FFFF, V);
         break;
      case 0x4:
      case 0x5:
         if(A >= 0x5E000)
            WriteRegister(vb, timestamp, A, V);
         break;
      case 0x6:
         break;
      case 0x7:
         if(A >= 0x8000)
            VIP_MA16W16(v->CHR_RAM, A & 0x7FFF, V);
         break;
   }
}

void VIP_ResetTS(Console *vb)
{
   Vip *v = &vb->vip;
   if(v->SBOUT_InactiveTime >= 0)
      v->SBOUT_InactiveTime -= v->last_ts;
   v->last_ts = 0;
}

#define BGM_AFFINE	0x2
#define BGM_OBJ		0x3

/* Draws one 8-pixel character row; transparent pixels keep what is there. */
static INLINE void DrawCharRow(Console *vb, uint8 *target, uint8 row[2][256][4], uint32 pixels, unsigned hflip)
{
   Vip *v = &vb->vip;
   uint32 a  = hflip ? (pixels >> 8) : (pixels & 0xFF);
   uint32 b  = hflip ? (pixels & 0xFF) : (pixels >> 8);
   uint32 t0, t1, v0, v1, m0, m1;

   memcpy(&t0, target, 4);
   memcpy(&t1, target + 4, 4);
   memcpy(&v0, row[hflip][a], 4);
   memcpy(&v1, row[hflip][b], 4);
   memcpy(&m0, v->PLT_RowMask[hflip][a], 4);
   memcpy(&m1, v->PLT_RowMask[hflip][b], 4);
   t0 = (t0 & ~m0) | v0;
   t1 = (t1 & ~m1) | v1;
   memcpy(target, &t0, 4);
   memcpy(target + 4, &t1, 4);
}


static void DrawBG(Console *vb, uint8 *target, uint16 RealY, bool lr, uint8 bgmap_base_raw, bool overplane, uint16 overplane_char, uint32 SourceX, uint32 SourceY, uint32 scx, uint32 scy, uint16 DestX, uint16 DestY, uint16 DestWidth, uint16 DestHeight)
{
 Vip *v = &vb->vip;
 int x;
 const uint16 *CHR16 = v->CHR_RAM;
 const uint16 *BGMap = v->DRAM;
 uint32 BGMap_Base = bgmap_base_raw << 12;
 int32 start_x, final_x;
 const uint32 bgsc_overplane = v->DRAM[overplane_char];
 const uint32 BGMap_XCount = 1 << scx;
 const uint32 BGMap_YCount = 1 << scy;
 const uint32 SourceX_Size = 512 * BGMap_XCount;
 const uint32 SourceY_Size = 512 * BGMap_YCount;
 const uint32 SourceX_Mask = overplane ? 0x1FFF : (SourceX_Size - 1);
 const uint32 SourceY_Mask = overplane ? 0x1FFF : (SourceY_Size - 1);

 if((uint16)(RealY - DestY) > DestHeight)
  return;

 DestX = sign_10_to_s16(DestX);

 if(DestX & 0x8000)
  SourceX -= DestX;

 start_x = (int16)DestX;
 final_x = (int16)DestX + DestWidth;

 if(start_x < 0)
  start_x = 0;

 if(final_x > 383)
  final_x = 383;

 if(start_x > final_x)
  return;

 /* Optimization: */
 SourceY &= SourceY_Mask;
 BGMap_Base |= (((SourceY >> 3) & 0x3F) * 0x40) | (((SourceY << 3) & ~0xFFF) << scx);

 for(x = start_x; x <= final_x; x++)
 {
  unsigned int char_sub_y;
  uint32 bgsc;
  uint32 char_no;
  uint32 palette_selector;
  uint32 hflip_xor;
  uint32 vflip_xor;

  SourceX &= SourceX_Mask;

  bgsc = bgsc_overplane;

  if(SourceX < SourceX_Size && SourceY < SourceY_Size)
   bgsc = BGMap[(BGMap_Base | ((SourceX << 3) & ~0xFFF) | ((SourceX >> 3) & 0x3F)) & 0xFFFF];

  char_no = bgsc & 0x7FF;
  palette_selector = bgsc >> 14;
  hflip_xor = (bgsc & 0x2000) ? 7 : 0;
  vflip_xor = (bgsc & 0x1000) ? 7 : 0;

  char_sub_y = vflip_xor ^ (SourceY & 0x7);

  if(!(SourceX & 7) && (x + 7) <= final_x)
  {
   uint32 pixels = CHR16[char_no * 8 + char_sub_y];

   if(pixels)
    DrawCharRow(vb, target + x, v->GPLT_Row[palette_selector], pixels, (bgsc >> 13) & 1);

   x += 7;
   SourceX += 8;
  }
  else
  {
   unsigned int char_sub_x = hflip_xor ^ (SourceX & 0x7);
   uint32 pixels = CHR16[char_no * 8 + char_sub_y];

   if(!pixels)
   {
    /* Fully transparent row: skip to the next character. Nothing is
     * written, so running past final_x only ends the loop. */
    int32 n = 8 - (SourceX & 0x7);

    x += n - 1;
    SourceX += n;
   }
   else
   {
    uint8 pixel = (pixels >> (char_sub_x * 2)) & 0x3;

    if(pixel)
     target[x] = v->GPLT_Cache[palette_selector][pixel];
    SourceX++;
   }
  }
 }
}

static void DrawAffine(Console *vb, uint8 *target, uint16 RealY, bool lr, uint32 ParamBase, uint32 BGMap_Base, bool OverplaneMode, uint16 OverplaneChar, uint32 scx, uint32 scy,
			uint16 DestX, uint16 DestY, uint16 DestWidth, uint16 DestHeight)
{
 Vip *v = &vb->vip;
 const uint16 *CHR16 = v->CHR_RAM;
 const uint16 *BGMap = v->DRAM;

 const uint32 BGMap_XCount = 1 << scx;
 const uint32 BGMap_YCount = 1 << scy;
 const uint32 SourceX_Size = 512 * BGMap_XCount;
 const uint32 SourceY_Size = 512 * BGMap_YCount;

 /* Each parameter halfword wraps within DRAM on its own. */
 const uint32 param_idx = ParamBase + 8 * (RealY - DestY);
 int16 mx = v->DRAM[param_idx & 0xFFFF], mp = (v->DRAM[(param_idx + 1) & 0xFFFF]), my = v->DRAM[(param_idx + 2) & 0xFFFF], dx = v->DRAM[(param_idx + 3) & 0xFFFF], dy = v->DRAM[(param_idx + 4) & 0xFFFF];

 uint32 SourceX, SourceY;
 uint32 SourceX_Mask, SourceY_Mask;

 int32 start_x, final_x;
 const uint32 bgsc_overplane = v->DRAM[OverplaneChar];


 DestX = sign_10_to_s16(DestX);

 if((uint16)(RealY - DestY) > DestHeight)
  return;

 SourceX = (uint32)(int32)mx << 6;
 SourceY = (uint32)(int32)my << 6;

 if(DestX & 0x8000)
 {
  SourceX += dx * (65536 - DestX);
  SourceY += dy * (65536 - DestX);
 }

 if(mp >= 0 && lr)
 {
  SourceX += dx * mp;
  SourceY += dy * mp;
 }
 else if(mp < 0 && !lr)
 {
  SourceX += dx * -mp;
  SourceY += dy * -mp;
 }

 if(OverplaneMode)
 {
  SourceX_Mask = 0x3FFFFFF;
  SourceY_Mask = 0x3FFFFFF;
 }
 else
 {
  SourceX_Mask = ((uint32)SourceX_Size << 9) - 1;
  SourceY_Mask = ((uint32)SourceY_Size << 9) - 1;
 }

 start_x = (int16)DestX;
 final_x = (int16)DestX + DestWidth;

 if(start_x < 0)
  start_x = 0;

 if(final_x > 383)
  final_x = 383;

if(dy == 0)	/* Optimization for no rotation. */
{
 int x;
 SourceY &= SourceY_Mask;

 if(SourceY >= (SourceY_Size << 9))
  return;

 BGMap_Base |= (((SourceY >> 6) & ~0xFFF) << scx) | (((SourceY >> 12) & 0x3F) * 0x40);
 for(x = start_x; x <= final_x; x++)
 {
  unsigned int char_sub_y;
  unsigned int char_sub_x;
  uint32 bgsc;
  uint32 hflip_xor;
  uint32 vflip_xor;
  uint32 pixel = 0;

  SourceX &= SourceX_Mask;

  bgsc = bgsc_overplane;

  if(SourceX < (SourceX_Size << 9))
   bgsc = BGMap[(BGMap_Base | ((SourceX >> 6) & ~0xFFF) | ((SourceX >> 12) & 0x3F)) & 0xFFFF];

  hflip_xor = ((int32)(bgsc << 18) >> 30) & 0xE;
  vflip_xor = ((int32)(bgsc << 19) >> 31) & 0x7;

  char_sub_y = vflip_xor ^ ((SourceY >> 9) & 0x7);
  char_sub_x = hflip_xor ^ ((SourceX >> 8) & 0xE);

  pixel = (CHR16[((bgsc & 0x7FF) * 8) | char_sub_y] >> char_sub_x) & 0x3;

  if(pixel)
   target[x] = v->GPLT_Cache[bgsc >> 14][pixel];

  SourceX += dx;
 }
}
else
{
 int x;
 for(x = start_x; x <= final_x; x++)
 {
  uint32 bgsc;
  uint32 char_no;
  uint32 palette_selector;
  uint32 hflip_xor;
  uint32 vflip_xor;
  uint8 pixel = 0;
  unsigned int char_sub_y;
  unsigned int char_sub_x;

  SourceX &= SourceX_Mask;
  SourceY &= SourceY_Mask;

  bgsc = bgsc_overplane;

  if(SourceX < (SourceX_Size << 9) && SourceY < (SourceY_Size << 9))
  {
   uint32 m_index = ((SourceX >> 6) & ~0xFFF) + (((SourceY >> 6) & ~0xFFF) << scx);
   uint32 sub_index = ((SourceX >> 12) & 0x3F) + (((SourceY >> 12) & 0x3F) * 0x40);

   bgsc = BGMap[(BGMap_Base | m_index | sub_index) & 0xFFFF];
  }
  char_no = bgsc & 0x7FF;
  palette_selector = bgsc >> 14;
  hflip_xor = bgsc & 0x2000 ? 7 : 0;
  vflip_xor = bgsc & 0x1000 ? 7 : 0;

  char_sub_y = vflip_xor ^ ((SourceY >> 9) & 0x7);
  char_sub_x = hflip_xor ^ ((SourceX >> 9) & 0x7);

  pixel = (CHR16[char_no * 8 + char_sub_y] >> (char_sub_x * 2)) & 0x3;

  if(pixel)
   target[x] = v->GPLT_Cache[palette_selector][pixel];

  SourceX += dx;
  SourceY += dy;
 }
}
}

static void DrawOBJ(Console *vb, uint8 *fb[2], uint16 Y, bool lron[2])
{
 Vip *v = &vb->vip;
 int32 oam;
 const uint16 *CHR16 = v->CHR_RAM;

 int32 start_oam;
 int32 end_oam;

 start_oam = v->SPT[v->obj_search_which];

 end_oam = 1023;
 if(v->obj_search_which)
  end_oam = v->SPT[v->obj_search_which - 1];

 oam = start_oam;
 do
 {
  int lr;
  uint32 pixels_save;
  uint32 char_no;
  uint32 jx, jp;
  uint32 palette_selector;
  uint32 vflip_xor;
  uint32 char_sub_y;
  bool jlron[2];
  const uint16 *oam_ptr = &v->DRAM[(0x1E000 + (oam * 8)) >> 1];
  const uint32 jy = oam_ptr[2];
  const uint32 tile_y = (Y - jy) & 0xFF;

  if(tile_y >= 8)
   continue;

  jx = oam_ptr[0];
  jp = (oam_ptr[1] & 0x3FFF);
  palette_selector = oam_ptr[3] >> 14;
  vflip_xor = (oam_ptr[3] & 0x1000) ? 7 : 0;
  char_sub_y = vflip_xor ^ tile_y;
  jlron[0] = (bool)(oam_ptr[1] & 0x8000);
  jlron[1] = (bool)(oam_ptr[1] & 0x4000);
  char_no = oam_ptr[3] & 0x7FF;
  pixels_save = CHR16[char_no * 8 + char_sub_y];

  if(!pixels_save)
   continue;

  for(lr = 0; lr < 2; lr++)
  {
   int32 x;
   if(!(jlron[lr] & lron[lr]))
    continue;

   x = sign_x_to_s32(10, (jx + (lr ? jp : -jp))); /* It may actually be 9, TODO? */

   if(x >= -7 && x < 384)	/* Make sure we always keep the pitch of our 384x8 buffer large enough(with padding before and after the visible space) */
    DrawCharRow(vb, &fb[lr][x], v->JPLT_Row[palette_selector], pixels_save, (oam_ptr[3] >> 13) & 1);
  }
 } while( (oam = (oam - 1) & 1023) != end_oam);

}


void VIP_DrawBlock(Console *vb, uint8 block_no, uint8 *fb_l, uint8 *fb_r)
{
 Vip *v = &vb->vip;
 int y, world, lr;
 for( y = 0; y < 8; y++)
 {
  memset(fb_l + y * 512, v->BKCOL, 384);
  memset(fb_r + y * 512, v->BKCOL, 384);
 }

 v->obj_search_which = 3;

 for(world = 31; world >= 0; world--)
 {
  const uint16 *world_ptr = &v->DRAM[(0x1D800 + world * 0x20) >> 1];

  uint32 bgmap_base = world_ptr[0] & 0xF;
  bool end = world_ptr[0] & 0x40;
  bool over = world_ptr[0] & 0x80;
  uint32 scy = (world_ptr[0] >> 8) & 3;
  uint32 scx = (world_ptr[0] >> 10) & 3;
  uint32 bgm = (world_ptr[0] >> 12) & 3;
  bool lron[2];

  uint16 gx = sign_11_to_s16(world_ptr[1]);
  uint16 gp = sign_9_to_s16(world_ptr[2]);
  uint16 gy = sign_11_to_s16(world_ptr[3]);
  uint16 mx = world_ptr[4];
  uint16 mp = sign_9_to_s16(world_ptr[5]);
  uint16 my = world_ptr[6];
  uint16 window_width = sign_11_to_s16(world_ptr[7]);
  uint16 window_height = (world_ptr[8] & 0x3FF);
  /* PARAM_BASE is a halfword address into DRAM. Affine parameter elements are
   * 8 halfwords (16 bytes) each and HBias elements are 2 halfwords (4 bytes),
   * so only the low 3 bits are insignificant for affine and none are for HBias.
   * Masking off 4 bits forced a 32-byte alignment the hardware does not impose,
   * which collapsed every odd-numbered 16-byte parameter slot onto its even
   * neighbour and rendered such worlds one row out of step. Dragon Hopper
   * double-buffers and animates its affine parameter tables across bases like
   * 0x93a0/0x93a8, so the tower layer snapped back and forth by a row between
   * frames while the camera moved. */
  uint32 param_base = world_ptr[9];
  uint16 overplane_char = world_ptr[10];

  if(end)
   break;

  lron[0] = (bool)(world_ptr[0] & 0x8000);
  lron[1] = (bool)(world_ptr[0] & 0x4000);

  for(y = 0; y < 8; y++)
  {
   uint8 *fb[2];

   fb[0] = &fb_l[y * 512];
   fb[1] = &fb_r[y * 512];

   if(bgm == BGM_OBJ)
    DrawOBJ(vb, fb, (block_no * 8) + y, lron);
   else if(bgm == BGM_AFFINE)
   {
    for(lr = 0; lr < 2; lr++)
    {
     if(lron[lr])
     {
      DrawAffine(vb, fb[lr], (block_no * 8) + y, lr, param_base, bgmap_base * 4096, over, overplane_char, scx, scy,
                        gx + (lr ? gp : -gp), gy, window_width, window_height);
     }
    }
   }
   else
   for(lr = 0; lr < 2; lr++)
   {
    uint16 srcX, srcY;
    uint16 RealY = (block_no * 8) + y;
    uint16 DestX;
    uint16 DestY;

    srcX = mx + (lr ? mp : -mp);
    srcY = my + (RealY - gy);

    DestX = gx + (lr ? gp : -gp);
    DestY = gy;

    if(lron[lr])
    {
     if(bgm == 1)	/* HBias */
      /* The VIP forms HOFSTR's address by OR-ing HOFSTL's with 2, so an odd
       * PARAM_BASE (byte address not divisible by 4) feeds HOFSTL to both eyes.
       * Now that param_base is no longer forced even, OR rather than add.
       * Identical to the previous expression for every even base. */
      srcX += (int16)v->DRAM[((param_base + ((RealY - DestY) * 2)) | lr) & 0xFFFF];

     DrawBG(vb, fb[lr], RealY, lr, bgmap_base, over, overplane_char, (int32)(int16)srcX, (int32)(int16)srcY, scx, scy, DestX, DestY, window_width, window_height);
    }
   }
  }

  if(bgm == BGM_OBJ)
   if(v->obj_search_which)
    v->obj_search_which--;

 }


}

/* RecompArch: in place of Beetle's screen modes. One column of the eye being shown, as brightness
 * (0 to 255, linear); vb_picture.cpp makes colours of it. */
static void CopyColumn(Console *vb)
{
   Vip *v = &vb->vip;
   const int lr = (v->DisplayRegion & 2) >> 1;
   const uint8 *fb_source = &v->FB[v->DisplayFB][lr][64 * v->Column];
   uint8 *target = &v->Eye[lr][0][v->Column];
   int y;

   for(y = 0; y < 224; y++)
      target[y * 384] = v->DisplayActive ? (uint8)v->BrightnessCache[(fb_source[y >> 2] >> ((y & 3) * 2)) & 3] : 0;
}

v810_timestamp_t VIP_Update(Console *vb, const v810_timestamp_t timestamp)
{
   Vip *v = &vb->vip;
   int32 clocks = timestamp - v->last_ts;
   int32 running_timestamp = timestamp;

   while(clocks > 0)
   {
      int32 chunk_clocks = clocks;

      if(v->DrawingCounter > 0 && chunk_clocks > v->DrawingCounter)
         chunk_clocks = v->DrawingCounter;
      if(chunk_clocks > v->ColumnCounter)
         chunk_clocks = v->ColumnCounter;

      running_timestamp += chunk_clocks;

      if(v->DrawingCounter > 0)
      {
         v->DrawingCounter -= chunk_clocks;
         if(v->DrawingCounter <= 0)
         {
            MDFN_ALIGN(8) uint8 DrawingBuffers[2][512 * 8];	/* Don't decrease this from 512 unless you adjust vip_draw.inc(including areas that draw off-visible >= 384 and >= -7 for speed reasons) */

            {
               int lr;
               VIP_DrawBlock(vb, v->DrawingBlock, DrawingBuffers[0] + 8, DrawingBuffers[1] + 8);

               for(lr = 0; lr < 2; lr++)
               {
                  int x;
                  uint8 *FB_Target = v->FB[v->DrawingFB][lr] + v->DrawingBlock * 2;

                  for(x = 0; x < 384; x++)
                  {
                     FB_Target[64 * x + 0] = (DrawingBuffers[lr][8 + x + 512 * 0] << 0)
                        | (DrawingBuffers[lr][8 + x + 512 * 1] << 2)
                        | (DrawingBuffers[lr][8 + x + 512 * 2] << 4)
                        | (DrawingBuffers[lr][8 + x + 512 * 3] << 6);

                     FB_Target[64 * x + 1] = (DrawingBuffers[lr][8 + x + 512 * 4] << 0) 
                        | (DrawingBuffers[lr][8 + x + 512 * 5] << 2)
                        | (DrawingBuffers[lr][8 + x + 512 * 6] << 4) 
                        | (DrawingBuffers[lr][8 + x + 512 * 7] << 6);

                  }
               }
            }

            v->SBOUT_InactiveTime = running_timestamp + 1120;
            v->SB_Latch = v->DrawingBlock;	/* Not exactly correct, but probably doesn't matter. */

            v->DrawingBlock++;
            if(v->DrawingBlock == 28)
            {
               v->DrawingActive = false;

               v->InterruptPending |= INT_XP_END;
               CheckIRQ(vb);
            }
            else
               v->DrawingCounter += 1120 * 4;
         }
      }

      v->ColumnCounter -= chunk_clocks;
      if(v->ColumnCounter == 0)
      {
         if(v->DisplayRegion & 1)
         {
            if(!(v->Column & 3))
            {
               const int lr = (v->DisplayRegion & 2) >> 1;
               uint16 ctdata = VIP_MA16R16(v->DRAM, 0x1DFFE - ((v->Column >> 2) * 2) - (lr ? 0 : 0x200));

               if((ctdata >> 8) != v->Repeat)
               {
                  v->Repeat = ctdata >> 8;
                  RecalcBrightnessCache(vb);
               }
            }
            CopyColumn(vb);
         }

         v->ColumnCounter = 259;
         v->Column++;
         if(v->Column == 384)
         {
            v->Column = 0;

            if(v->DisplayActive)
            {
               if(v->DisplayRegion & 1)	/* Did we just finish displaying an active region? */
               {
                  if(v->DisplayRegion & 2)	/* finished displaying right eye */
                     v->InterruptPending |= INT_RFB_END;
                  else		/* Otherwise, left eye */
                     v->InterruptPending |= INT_LFB_END;

                  CheckIRQ(vb);
               }
            }

            v->DisplayRegion = (v->DisplayRegion + 1) & 3;

            if(v->DisplayRegion == 0)	/* New frame start */
            {
               v->DisplayActive = v->DPCTRL & 0x2;

               if(v->DisplayActive)
               {
                  v->InterruptPending |= INT_FRAME_START;
                  CheckIRQ(vb);
               }
               v->GameFrameCounter++;
               if(v->GameFrameCounter > v->FRMCYC) /* New game frame start? */
               {
                  v->InterruptPending |= INT_GAME_START;
                  CheckIRQ(vb);

                  if(v->XPCTRL & XPCTRL_XP_EN)
                  {
                     v->DisplayFB      = v->DrawingFB;
                     v->DrawingFB     ^= 1;
                     v->DrawingBlock   = 0;
                     v->DrawingActive  = true;
                     v->DrawingCounter = 1120 * 4;
                  }

                  v->GameFrameCounter = 0;
               }

               vb->picture_done = true;
            }
         }
      }

      clocks -= chunk_clocks;
   }

   v->last_ts = timestamp;

   return (timestamp + v->ColumnCounter);
}


} /* namespace vb */
