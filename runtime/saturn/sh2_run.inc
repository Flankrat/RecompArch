/* sh7095.inc, ss.cpp:
**  Copyright (C) 2015-2023 Mednafen Team
**
** This program is free software; you can redistribute it and/or
** modify it under the terms of the GNU General Public License
** as published by the Free Software Foundation; either version 2
** of the License, or (at your option) any later version.
**
** This program is distributed in the hope that it will be useful,
** but WITHOUT ANY WARRANTY; without even the implied warranty of
** MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
** GNU General Public License for more details.
**
** You should have received a copy of the GNU General Public License
** along with this program; if not, write to the Free Software Foundation, Inc.,
** 51 Franklin Street, Fifth Floor, Boston, MA  02110-1301, USA.
*/
// SPDX-License-Identifier: GPL-2.0-or-later
//
// Modified for RecompArch (Dec 2026): compiled SH-2 code beside Mednafen's interpreter. New here: which compiled piece fits
// what is in memory, entering and leaving it, and noticing when the program changes its own code. The pipeline's state on
// leaving, and when a processor has to give way, follow DoID/FetchIF in sh7095.inc and the run loop in ss.cpp (1.32.1).
// Part of ss.cpp, just before its run loop.
//
// How it stays equal to the interpreter: compiled code runs on by itself only while the run loop would do nothing between
// two instructions (the other processor isn't behind, no event is due, nothing waits). `stop` says how long that is; every
// memory access works it out again. Anything unusual (exceptions, RTE, SLEEP, TAS, a fault) is left to the interpreter,
// which can take over after any instruction, and gives back at the next place compiled code can be entered.

namespace
{
struct RaPiece
{
 const saturn::SatCode* code;
 unsigned ram;		// 0: low work RAM, 1: high
 uint32 offset;		// of its first word there
 bool valid;		// memory holds its words, and writes to them are watched
 uint32 wait, misses;	// not compared with memory again for so many arrivals
};
struct RaPlace { uint32 piece, place, next; };

std::vector<RaPiece> ra_pieces;
std::vector<RaPlace> ra_places;		// [0]: none
std::vector<uint32> ra_entry[2];	// per halfword of work RAM: the first RaPlace that starts there
std::vector<uint32> ra_page[2][0x100000 >> RA_CODE_PAGE];	// valid pieces with a word there
uint32 ra_running[2];	// the piece left_at speaks of
bool ra_killed;		// a valid piece's words were changed

INLINE uint16 RaWord(unsigned ram, uint32 offset) { return (ram ? WorkRAMH : WorkRAML)[offset >> 1]; }

INLINE uint16 RaFetch(SH7095& c, uint32 A)	// as FetchIF
{
 if(MDFN_UNLIKELY((int32)A < 0))
  return c.Cache_ReadDataArray<uint16>(A);
 return *(uint16*)(SH7095_FastMap[A >> SH7095_EXT_MAP_GRAN_BITS] + A);
}

void RaWatch(uint32 n, bool on)
{
 RaPiece& p = ra_pieces[n];
 uint32 last = ~0U;

 for(uint32 i = 0; i < p.code->words; i++)
 {
  const uint32 page = (p.offset + i * 2) >> RA_CODE_PAGE;

  if(page == last || !(p.code->kind[i] & saturn::kSatCode))
   continue;
  last = page;
  std::vector<uint32>& list = ra_page[p.ram][page];

  if(on)
   list.push_back(n);
  else
   list.erase(std::remove(list.begin(), list.end(), n), list.end());
  RA_CodeLive[p.ram][page] = !list.empty();
 }
 p.valid = on;
}

bool RaMatches(const RaPiece& p)
{
 for(uint32 i = 0; i < p.code->words; i++)
  if((p.code->kind[i] & saturn::kSatCode) && RaWord(p.ram, p.offset + i * 2) != p.code->code[i])
   return false;
 return true;
}

// The RaPlace to enter at, from the list that starts with `first`: one whose piece is what memory holds. 0: none.
NO_INLINE uint32 RaFind(uint32 first)
{
 for(uint32 n = first; n; n = ra_places[n].next)
 {
  RaPiece& p = ra_pieces[ra_places[n].piece];

  if(p.valid)
   return n;
  if(p.wait)
  {
   p.wait--;
   continue;
  }
  if(RaMatches(p))
  {
   p.misses = 0;
   RaWatch(ra_places[n].piece, true);
   return n;
  }
  p.misses = std::min<uint32>(p.misses + 1, 10);
  p.wait = 1U << p.misses;
 }
 return 0;
}

// Works out when compiled code has to give way, after anything that may have changed it.
template<unsigned which>
INLINE void RaStop(void)
{
 SH7095& c = CPU[which];

 if(MDFN_UNLIKELY(c.EPending || ra_killed))
  c.stop = INT32_MIN;
 else if(which)
  c.stop = std::min(CPU[0].timestamp, c.FRT_WDT_NextTS);
 else if(MDFN_UNLIKELY(SH7095_mem_timestamp >= next_event_ts || c.DMA_PenaltyKludgeAccum))
  c.stop = INT32_MIN;
 else	// (the second processor runs as soon as it is behind)
  c.stop = std::min(std::min(next_event_ts, c.FRT_WDT_NextTS), std::min<sscpu_timestamp_t>(CPU[1].timestamp, INT32_MAX - 1) + 1);
}

template<unsigned which>
INLINE void RaOwnRegisters(uint32 A)	// they look at the bus's clock, which the run loop keeps from falling behind
{
 if(!which && (A >> 29) == 7 && SH7095_mem_timestamp < CPU[0].prev)
  SH7095_mem_timestamp = CPU[0].prev;
}

template<unsigned which> uint32_t RaRead8(saturn::Sh2*, uint32_t A)  { RaOwnRegisters<which>(A); const uint32 v = CPU[which].MRFP8[A >> 29](A);  RaStop<which>(); return v; }
template<unsigned which> uint32_t RaRead16(saturn::Sh2*, uint32_t A) { RaOwnRegisters<which>(A); const uint32 v = CPU[which].MRFP16[A >> 29](A); RaStop<which>(); return v; }
template<unsigned which> uint32_t RaRead32(saturn::Sh2*, uint32_t A) { RaOwnRegisters<which>(A); const uint32 v = CPU[which].MRFP32[A >> 29](A); RaStop<which>(); return v; }
template<unsigned which> uint32_t RaPool16(saturn::Sh2*, uint32_t A) { RaOwnRegisters<which>(A); const uint32 v = CPU[which].MRFP16_I[A >> 29](A); RaStop<which>(); return v; }
template<unsigned which> uint32_t RaPool32(saturn::Sh2*, uint32_t A) { RaOwnRegisters<which>(A); const uint32 v = CPU[which].MRFP32_I[A >> 29](A); RaStop<which>(); return v; }
template<unsigned which> void RaWrite8(saturn::Sh2*, uint32_t A, uint32_t V)  { RaOwnRegisters<which>(A); CPU[which].MWFP8[A >> 29](A, V);  RaStop<which>(); }
template<unsigned which> void RaWrite16(saturn::Sh2*, uint32_t A, uint32_t V) { RaOwnRegisters<which>(A); CPU[which].MWFP16[A >> 29](A, V); RaStop<which>(); }
template<unsigned which> void RaWrite32(saturn::Sh2*, uint32_t A, uint32_t V) { RaOwnRegisters<which>(A); CPU[which].MWFP32[A >> 29](A, V); RaStop<which>(); }
template<unsigned which> void RaSrWritten(saturn::Sh2*) { CPU[which].RecalcPendingIntPEX(); RaStop<which>(); }

template<unsigned which>
void RaFetchTwo(saturn::Sh2*, uint32_t A, bool held)
{
 SH7095& c = CPU[which];

 c.Pipe_ID = held ? (uint16)c.Pipe_IF : RaFetch(c, A);
 c.Pipe_IF = RaFetch(c, A + 2);
}

template<unsigned which>
void RaConnect(void)
{
 SH7095& c = CPU[which];

 c.read8 = RaRead8<which>;
 c.read16 = RaRead16<which>;
 c.read32 = RaRead32<which>;
 c.pool16 = RaPool16<which>;
 c.pool32 = RaPool32<which>;
 c.write8 = RaWrite8<which>;
 c.write16 = RaWrite16<which>;
 c.write32 = RaWrite32<which>;
 c.sr_written = RaSrWritten<which>;
 c.fetch = RaFetchTwo<which>;
 c.left_at = saturn::kSatNot;
 c.was_reset = false;
 c.compiled = c.interpreted = 0;
}

// Compiled code gave way, and the interpreter has to go on: the pipeline as it would have it.
void RaHandOver(SH7095& c, const saturn::SatCode& code)
{
 const uint32 i = c.left_at >> 3;
 const uint32 word = code.code[i], op = InstrDecodeTab[word];

 if((c.left_at & 7) == saturn::kSatSlot)
  c.Pipe_ID = word | (op | 0x80) << 24;	// (Pipe_IF: RaLeft)
 else
 {
  c.Pipe_ID = word | op << 24;
  c.Pipe_IF = code.code[i + 1];
 }
 c.left_at = saturn::kSatNot;
}

// Right after compiled code returned, before anything else runs.
template<unsigned which>
INLINE void RaLeft(SH7095& c, const RaPiece& p)
{
 const uint32 i = c.left_at >> 3;

 if(!which && SH7095_mem_timestamp < c.prev)
  SH7095_mem_timestamp = c.prev;

 switch(c.left_at & 7)
 {
  case saturn::kSatHold:
	c.PC = p.code->start + i * 2 + 4;
	if(MDFN_LIKELY(!c.EPending && p.valid))
	 c.left_at = i << 3 | saturn::kSatBefore;
	else
	{
	 uint32 epo = c.EPending & ~(1U << (SH7095::PEX_INT + SH7095::EPENDING_PEXBITS_SHIFT));	// as DoID(true)

	 if(!(epo & (0xFF << SH7095::EPENDING_PEXBITS_SHIFT)))
	  epo = 0;
	 c.Pipe_ID = p.code->code[i] | (uint32)InstrDecodeTab[p.code->code[i]] << 24 | epo;
	 c.Pipe_IF = RaFetch(c, c.PC - 2);
	 c.left_at = saturn::kSatNot;
	}
	break;

  case saturn::kSatBefore:
	c.PC = p.code->start + i * 2 + 4;
	break;

  case saturn::kSatGive:
	c.PC = p.code->start + i * 2 + 4;
	RaHandOver(c, *p.code);
	break;

  case saturn::kSatSlot:
	c.Pipe_IF = RaFetch(c, c.PC - 2);
	break;

  case saturn::kSatGone:
	c.Pipe_ID = RaFetch(c, c.PC - 4);
	c.Pipe_IF = RaFetch(c, c.PC - 2);
	[[fallthrough]];
  case saturn::kSatFetched:
	c.Pipe_ID |= (uint32)InstrDecodeTab[c.Pipe_ID] << 24;
	c.left_at = saturn::kSatNot;
	break;
 }

 if(MDFN_UNLIKELY(c.was_reset))	// (by its own watchdog, in an access to its own registers)
 {
  c.was_reset = false;
  c.left_at = saturn::kSatNot;
  c.Pipe_ID = c.EPending;
  c.SR |= 0xF << 4;
  c.VBR = 0;
 }
}

// Runs compiled code if there is some for the next instruction. False: the interpreter has to do it. Also when compiled
// code was entered and left before its first instruction, because that one is the interpreter's (an odd jump, TAS, RTE...):
// then it has to be done in this same turn. Coming back without it would give the events a turn too many, or go on for ever.
template<unsigned which>
INLINE bool RaCompiled(void)
{
 SH7095& c = CPU[which];
 uint32 at, n;

 if(MDFN_LIKELY(c.left_at))
 {
  n = ra_running[which];
  at = c.left_at;
  if(MDFN_UNLIKELY(c.EPending || !ra_pieces[n].valid))
  {
   RaHandOver(c, *ra_pieces[n].code);
   return false;
  }
 }
 else
 {
  const uint32 address = c.PC - 4;
  const uint32 bank = address >> 20;

  if((bank != 0x060 && bank != 0x002) || (address & 1) || c.EPending)
   return false;
  const uint32 first = ra_entry[bank == 0x060][(address & 0xFFFFF) >> 1];

  if(!first)
   return false;
  const uint32 found = RaFind(first);

  if(!found)
   return false;
  n = ra_places[found].piece;
  const uint32 i = ra_places[found].place;
  const saturn::SatCode& code = *ra_pieces[n].code;

  // what was fetched must be these instructions, with nothing special about them
  if(c.Pipe_ID != (code.code[i] | (uint32)InstrDecodeTab[code.code[i]] << 24) || (uint16)c.Pipe_IF != code.code[i + 1])
   return false;
  at = i << 3 | saturn::kSatBefore;
 }

 ra_running[which] = n;
 ra_killed = false;
 c.was_reset = false;
 RaStop<which>();
 const uint64_t before = c.compiled;
 ra_pieces[n].code->run(&c, at);
 RaLeft<which>(c, ra_pieces[n]);
 return c.compiled != before || c.left_at;
}

template<unsigned which>
INLINE void RaStep(void)
{
 SH7095& c = CPU[which];

 if(!ra_pieces.empty())
 {
  if(MDFN_UNLIKELY(c.timestamp >= c.FRT_WDT_NextTS))	// (as Step does first; afterwards it finds nothing left to do)
  {
   c.FRT_WDT_Update();
   c.FRT_WDT_Recalc_NET();
  }
  if(RaCompiled<which>())
   return;
 }
 c.interpreted++;
 c.Step<which, false, false>();
}
}

static NO_INLINE void RA_CodeWritten(unsigned ram, uint32 offset, unsigned size)
{
 const std::vector<uint32> list = ra_page[ram][offset >> RA_CODE_PAGE];

 for(const uint32 n : list)
 {
  const RaPiece& p = ra_pieces[n];

  for(uint32 a = offset & ~1U; a < offset + size; a += 2)
  {
   const uint32 i = (a - p.offset) >> 1;

   if(a >= p.offset && i < p.code->words && (p.code->kind[i] & saturn::kSatCode) && RaWord(ram, a) != p.code->code[i])
   {
    RaWatch(n, false);
    ra_killed = true;
    break;
   }
  }
 }
}

// Memory was filled from outside, with the processors standing still.
static void RA_CodeReset(void)
{
 for(uint32 n = 0; n < ra_pieces.size(); n++)
 {
  if(ra_pieces[n].valid)
   RaWatch(n, false);
  ra_pieces[n].wait = ra_pieces[n].misses = 0;
 }
 RaConnect<0>();
 RaConnect<1>();
}

static bool RA_CodeUse(const saturn::SatLibrary* library)
{
 RA_CodeReset();
 ra_pieces.clear();
 ra_places.assign(1, RaPlace());
 for(auto& e : ra_entry)
  e.clear();
 if(!library)
  return true;
 if(library->abi != saturn::kSatCodeAbi)
  return false;
 for(auto& e : ra_entry)
  e.assign(0x80000, 0);
 for(uint32 k = 0; k < library->count; k++)
 {
  const saturn::SatCode& code = library->pieces[k];
  const uint32 bank = code.start >> 20;
  const unsigned ram = bank == 0x060;
  const uint32 offset = code.start & 0xFFFFF;

  if((bank != 0x060 && bank != 0x002) || (offset & 1) || !code.words || code.words > (0x100000 - offset) / 2)
   continue;
  ra_pieces.push_back({ &code, ram, offset, false, 0, 0 });
  for(uint32 i = 0; i + 1 < code.words; i++)
   if(code.kind[i] & saturn::kSatEntry)
   {
    uint32& entry = ra_entry[ram][(offset >> 1) + i];

    ra_places.push_back({ (uint32)ra_pieces.size() - 1, i, entry });
    entry = (uint32)ra_places.size() - 1;
   }
 }
 return true;
}
