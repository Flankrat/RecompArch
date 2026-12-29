/* ss.cpp - Saturn Core Emulation and Support Functions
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
// Modified for RecompArch (Dec 2026): the end of mednafen/ss/ss.cpp (Mednafen 1.32.1, src/ss/ss.cpp). Opens, starts and
// runs the machine for saturn.h: InitCommon, Cleanup, SaveCartNV and LoadCartNV written again without files and settings;
// no BIOS file (bios.cpp writes the BIOS's place), and saves go through callbacks.
#include <chrono>
#include <ctime>

namespace
{
using namespace MDFN_IEN_SS;

saturn::Config s_config;
saturn::Callbacks s_callbacks;
bool s_open, s_pal, s_was_interlaced;
int32 s_master_clock;
uint8 s_pads[12][2];
uint8 s_misc;   // the reset button
bool s_connected[12];
uint32 s_picture[704 * 576];
int32 s_widths[576];
uint32 s_out[704 * 576];
uint32 s_out_width, s_out_height;
int16 s_sound[2 * 8192];
uint32 s_bios_call_high;
bool s_unsaved[2];	// the internal memory and the cartridge: something changed since they were last given to Callbacks::save
uint64 s_save_mark;	// goes up with every frame that changed one of them

uint8* RamByte(uint32 a)
{
 a &= 0x1FFFFFFF;
 if(a >= 0x06000000 && a < 0x08000000)
  return (uint8*)WorkRAMH + ((a & 0xFFFFF) ^ 1);
 if(a >= 0x00200000 && a < 0x00400000)
  return (uint8*)WorkRAML + ((a & 0xFFFFF) ^ 1);
 return nullptr;
}

bool s_disc_ready;

// the region as the console's program finds it (SMPC)
uint8 AreaCode(const saturn::Config& config)
{
 switch(config.area)
 {
  case 'J': return SMPC_AREA_JP;
  case 'T': return SMPC_AREA_ASIA_NTSC;
  case 'U': return SMPC_AREA_NA;
  case 'B': return SMPC_AREA_CSA_NTSC;
  case 'K': return SMPC_AREA_KR;
  case 'A': return SMPC_AREA_ASIA_PAL;
  case 'E': return SMPC_AREA_EU_PAL;
  case 'L': return SMPC_AREA_CSA_PAL;
 }
 return config.pal ? SMPC_AREA_EU_PAL : SMPC_AREA_NA;
}

void Log(bool warning, const char* text) { s_callbacks.log(s_callbacks.user, warning, text); }
}

void MDFN_IEN_SS::RA_BiosCallWrite(uint32 A, uint32 DB)
{
 if(!(A & 2))
  s_bios_call_high = DB & 0xFFFF;
 else
  saturn::BiosCall(s_bios_call_high << 16 | (DB & 0xFFFF));
}

void MDFN_IEN_SS::SaveBackupRAM(void)
{
 s_callbacks.save(s_callbacks.user, saturn::SaveKind::Internal, BackupRAM, sizeof(BackupRAM));
 SaveRTC();
}

void MDFN_IEN_SS::LoadBackupRAM(void)
{
 s_callbacks.load(s_callbacks.user, saturn::SaveKind::Internal, BackupRAM, sizeof(BackupRAM));
}

// (only the backup memory cartridge has anything to keep; its memory is plain bytes)
void MDFN_IEN_SS::SaveCartNV(void)
{
 const char* ext = nullptr;
 void* data = nullptr;
 bool nv16 = false;
 uint64 size = 0;

 CART_GetNVInfo(&ext, &data, &nv16, &size);
 if(ext)
  s_callbacks.save(s_callbacks.user, saturn::SaveKind::Cartridge, data, (size_t)size);
}

void MDFN_IEN_SS::LoadCartNV(void)
{
 const char* ext = nullptr;
 void* data = nullptr;
 bool nv16 = false;
 uint64 size = 0;

 CART_GetNVInfo(&ext, &data, &nv16, &size);
 if(ext)
  s_callbacks.load(s_callbacks.user, saturn::SaveKind::Cartridge, data, (size_t)size);
}

void MDFN_IEN_SS::SaveRTC(void)
{
 uint8 raw[SMPC_NV_SIZE];

 SMPC_SaveNV(raw);
 s_callbacks.save(s_callbacks.user, saturn::SaveKind::Clock, raw, sizeof(raw));
}

void MDFN_IEN_SS::LoadRTC(void)
{
 uint8 raw[SMPC_NV_SIZE];

 if(s_callbacks.load(s_callbacks.user, saturn::SaveKind::Clock, raw, sizeof(raw)))
  SMPC_LoadNV(raw);
}

namespace saturn
{
using namespace MDFN_IEN_SS;

void Open(const Config& config, const Callbacks& callbacks)
{
 if(s_open)
  throw MDFN_Error(0, "a Saturn is already running in this program");

 s_config = config;
 s_callbacks = callbacks;
 s_pal = config.pal;

 NeedEmuICache = config.cache == Config::Cache::Full;
 for(unsigned c = 0; c < 2; c++)
 {
  CPU[c].Init(NeedEmuICache, config.cache == Config::Cache::Bypass);
  CPU[c].SetMD5((bool)c);
 }
 SH7095_mem_timestamp = 0;
 SH7095_DB = 0;
 ss_horrible_hacks = config.quirks;

 memset(BackupRAM, 0x00, sizeof(BackupRAM));

 // (before functions like SOUND_Init())
 InitFastMemMap();
 SS_SetPhysMemMap(0x00000000, 0x000FFFFF, BIOSROM, sizeof(BIOSROM));
 SS_SetPhysMemMap(0x00200000, 0x003FFFFF, WorkRAML, sizeof(WorkRAML), true);
 SS_SetPhysMemMap(0x06000000, 0x07FFFFFF, WorkRAMH, sizeof(WorkRAMH), true);

 ActiveCartType = config.cartridge_mb == 4 ? CART_EXTRAM_4M : config.cartridge_mb == 1 ? CART_EXTRAM_1M :
		  config.memory_cartridge ? CART_BACKUP_MEM : CART_NONE;
 CART_Init(ActiveCartType, nullptr, nullptr, nullptr);

 s_master_clock = s_pal ? 1734687500 : 1746818182;
 MDFNGameInfo->MasterClock = MDFN_MASTERCLOCK_FIXED(s_master_clock);

 SCU_Init();
 SMPC_Init(AreaCode(config), s_master_clock, false);
 VDP1::Init();
 VDP2::Init(s_pal, 0);
 CDB_Init();
 SOUND_Init(false);
 SOUND_SetMIDIOutput(nullptr);
 InitEvents();
 UpdateInputLastBigTS = 0;
 VDP2::SetGetVideoParams(MDFNGameInfo, true, 0, s_pal ? 287 : 239, true, false);

 for(unsigned sp = 0; sp < 2; sp++)
  SMPC_SetMultitap(sp, false);
 for(unsigned vp = 0; vp < 12; vp++)
 {
  s_connected[vp] = false;
  s_pads[vp][0] = s_pads[vp][1] = 0;
  SMPC_SetInput(vp, "none", s_pads[vp]);
 }
 SMPC_SetInput(12, "none", &s_misc);

 LoadRTC();     // (its four bytes of memory: language and the like)
 LoadBackupRAM();
 LoadCartNV();
 BackupRAM_Dirty = false;
 BackupRAM_SaveDelay = 0;
 CART_GetClearNVDirty();
 CartNV_SaveDelay = 0;

 {              // the console's clock shows the computer's time
  const time_t now = config.clock ? (time_t)config.clock : time(nullptr);
  const struct tm* local = localtime(&now);

  if(local)
   SMPC_SetRTC(local, SMPC_RTC_LANG_ENGLISH);
 }

 memset(s_out, 0, sizeof(s_out));
 s_unsaved[0] = s_unsaved[1] = false;
 s_out_width = 320;
 s_out_height = s_pal ? 288 : 240;
 s_was_interlaced = false;
 s_open = true;
}

bool UseCode(const SatLibrary* code) { return RA_CodeUse(code); }

void Start(const Program& program)
{
 SS_Reset(true);

 BiosHost host = {};
 host.read = Peek;
 host.write = Poke;
 host.log = Log;
 host.disc_ready = [] { s_disc_ready = true; };
 s_disc_ready = false;
 host.device[0] = { BackupRAM, sizeof(BackupRAM), kInternalBlock, 0, [] { BackupRAM_Dirty = true; } };
 {
  const char* ext = nullptr;
  void* data = nullptr;
  bool nv16 = false;
  uint64 size = 0;

  CART_GetNVInfo(&ext, &data, &nv16, &size);
  if(ext)
   host.device[1] = { (uint8*)data, (size_t)size, kCartridgeBlock, 0, [] { CartNV_SaveDelay = (int64)3 * s_master_clock; } };
 }
 BiosInstall(BIOSROM, host, s_config, program);

 for(const Program::Part& part : program.parts)
  for(size_t i = 0; i < part.data.size(); i++)
   Poke(part.address + (uint32)i, part.data[i]);
 RA_CodeReset();

 if(program.from_disc)
 {
  Frame unseen;
  int frames = 0;

  while(!s_disc_ready && frames++ < 1200)
   RunFrame(unseen);
  if(!s_disc_ready)
   Log(true, "the console's drive doesn't get ready with this disc");
 }
}

void RunFrame(Frame& out)
{
 static MDFN_Surface surface(s_picture, 704, 576, 704, MDFN_PixelFormat(MDFN_PixelFormat::ARGB32_8888));
 EmulateSpecStruct es;

 es.surface = &surface;
 es.LineWidths = s_widths;
 es.SoundRate = 44100;
 es.SoundBuf = s_sound;
 es.SoundBufMaxSize = sizeof(s_sound) / sizeof(s_sound[0]) / 2;

 Emulate(&es);
 // Mednafen starts a wait of 3 seconds in every frame that changed a memory, and saves when it is over. When to save is for
 // whoever runs the console (SaveMark), so the wait only says here that there was a change
 if(BackupRAM_SaveDelay > 0 || CartNV_SaveDelay > 0)
  s_save_mark++;
 s_unsaved[0] |= BackupRAM_SaveDelay > 0;
 s_unsaved[1] |= CartNV_SaveDelay > 0;
 BackupRAM_SaveDelay = CartNV_SaveDelay = 0;

 // One width for the whole picture: the widest line's. Interlaced: this field's lines go between the last one's
 // (after a change of mode, into them too, so no old picture shows).
 const uint32 top = es.DisplayRect.y, height = es.DisplayRect.h, step = es.InterlaceOn ? 2 : 1;
 const uint32 first = es.InterlaceOn ? es.InterlaceField : 0;
 uint32 width = 1;

 for(uint32 y = first; y < height; y += step)
  width = std::max<uint32>(width, s_widths[top + y]);
 if(width < 320)
  width = s_out_width;  // (picture off: nothing but border lines)
 const bool both = es.InterlaceOn && (!s_was_interlaced || width != s_out_width || height != s_out_height);
 s_was_interlaced = es.InterlaceOn;
 s_out_width = width;
 s_out_height = height;

 for(uint32 y = first; y < height; y += step)
 {
  const uint32* from = s_picture + (top + y) * 704 + es.DisplayRect.x;
  const uint32 have = std::max<int32>(1, s_widths[top + y]);
  uint32* to = s_out + y * 704;

  if(have == width)
   memcpy(to, from, width * sizeof(uint32));
  else
   for(uint32 x = 0; x < width; x++)
    to[x] = from[x * have / width];
  if(both)
   memcpy(s_out + (y ^ 1) * 704, to, width * sizeof(uint32));
 }

 out.pixels = s_out;
 out.width = width;
 out.height = height;
 out.pitch = 704;
 out.aspect = (float)MDFNGameInfo->nominal_width / MDFNGameInfo->nominal_height;
 out.sound = s_sound;
 out.sound_frames = es.SoundBufSize;
 out.seconds = (double)es.MasterCycles / s_master_clock;
}

void SaveChanges()
{
 const bool internal = DropChange(SaveKind::Internal), cartridge = DropChange(SaveKind::Cartridge);

 if(internal)
  SaveBackupRAM();
 if(cartridge)
  SaveCartNV();
}

// (what changed outside of a frame, in Start, is only seen by the next one)
uint64_t SaveMark() { return s_save_mark + (BackupRAM_Dirty || CartNV_SaveDelay > 0); }

bool DropChange(SaveKind kind)
{
 bool changed = false;

 if(kind == SaveKind::Internal)
 {
  changed = s_unsaved[0] || BackupRAM_Dirty;
  BackupRAM_Dirty = false;
  BackupRAM_SaveDelay = 0;
  s_unsaved[0] = false;
 }
 else if(kind == SaveKind::Cartridge)
 {
  changed = CART_GetClearNVDirty() || CartNV_SaveDelay > 0 || s_unsaved[1];
  CartNV_SaveDelay = 0;
  s_unsaved[1] = false;
 }
 return changed;
}

static uint8* SaveMemoryAt(SaveKind kind, size_t& size)
{
 const char* ext = nullptr;
 void* data = nullptr;
 bool nv16 = false;
 uint64 length = 0;

 if(kind == SaveKind::Internal)
 {
  size = sizeof(BackupRAM);
  return BackupRAM;
 }
 if(kind == SaveKind::Cartridge)
  CART_GetNVInfo(&ext, &data, &nv16, &length);
 size = ext ? (size_t)length : 0;
 return ext ? (uint8*)data : nullptr;
}

std::vector<uint8_t> SaveMemory(SaveKind kind)
{
 size_t size;
 const uint8* at = SaveMemoryAt(kind, size);

 return std::vector<uint8_t>(at, at + size);
}

void PutSaveMemory(SaveKind kind, const std::vector<uint8_t>& bytes)
{
 size_t size;
 uint8* at = SaveMemoryAt(kind, size);

 if(size && bytes.size() == size)
  memcpy(at, bytes.data(), size);
 DropChange(kind);
}

bool MemoryFormatted(SaveKind kind)
{
 if(kind == SaveKind::Internal)
  return HasFormat(kind, BackupRAM, sizeof(BackupRAM));

 const char* ext = nullptr;
 void* data = nullptr;
 bool nv16 = false;
 uint64 size = 0;

 if(kind == SaveKind::Cartridge)
  CART_GetNVInfo(&ext, &data, &nv16, &size);
 return !ext || HasFormat(kind, data, (size_t)size);
}

void Close()
{
 if(!s_open)
  return;
 s_open = false;

 SaveChanges();
 SaveRTC();

 CART_Kill();
 VDP1::Kill();
 VDP2::Kill();
 SOUND_Kill();
 CDB_Kill();
}

void SetPad(unsigned port, bool connected, uint16_t buttons)
{
 if(port >= 12)
  return;
 if(connected != s_connected[port])
 {
  s_connected[port] = connected;
  SMPC_SetInput(port, connected ? "gamepad" : "none", s_pads[port]);
 }
 s_pads[port][0] = (uint8)buttons;
 s_pads[port][1] = (uint8)(buttons >> 8);
}

void SetMultitap(unsigned socket, bool on) { if(socket < 2) SMPC_SetMultitap(socket, on); }

uint8_t Peek(uint32_t address) { const uint8* p = RamByte(address); return p ? *p : 0; }
void Poke(uint32_t address, uint8_t value)
{
 if(uint8* p = RamByte(address))
 {
  *p = value;
  RA_CodeWrite((address & 0x1FFFFFFF) >= 0x06000000, address & 0xFFFFF, 1);
 }
}

Counts CountInstructions()
{
 return { { CPU[0].compiled, CPU[1].compiled }, { CPU[0].interpreted, CPU[1].interpreted } };
}

uint64_t StateHash()
{
 uint64 h = 0xCBF29CE484222325ULL;
 const auto add = [&h](const void* data, size_t size)
 {
  const uint8* p = (const uint8*)data;

  for(; size >= 8; size -= 8, p += 8)
  {
   uint64 v;

   memcpy(&v, p, 8);
   h = (h ^ v) * 0x9E3779B97F4A7C15ULL;
   h ^= h >> 29;
  }
  while(size--)
   h = (h ^ *p++) * 0x100000001B3ULL;
 };

 add(WorkRAML, sizeof(WorkRAML));
 add(WorkRAMH, sizeof(WorkRAMH));
 add(&SH7095_mem_timestamp, sizeof(SH7095_mem_timestamp));
 for(unsigned n = 0; n < 2; n++)
 {
  SH7095& c = CPU[n];
  const uint32 left = c.left_at, id = c.Pipe_ID, next = c.Pipe_IF;

  if(left)	// (as the interpreter would have it)
   RaHandOver(c, *ra_pieces[ra_running[n]].code);
  c.Pipe_IF = (uint16)c.Pipe_IF;
  add(c.R, sizeof(c.R));
  add(&c.PC, sizeof(c.PC));
  add(c.CtrlRegs, sizeof(c.CtrlRegs));
  add(c.SysRegs, sizeof(c.SysRegs));
  const int32 clocks[] = { c.timestamp, c.MA_until, c.MM_until, c.write_finish_timestamp, (int32)c.EPending, (int32)c.Pipe_ID, (int32)c.Pipe_IF };
  add(clocks, sizeof(clocks));
  add(c.WB_until, sizeof(c.WB_until));
  add(c.Cache, sizeof(c.Cache));
  add(c.Cache_LRU, sizeof(c.Cache_LRU));
  c.left_at = left;
  c.Pipe_ID = id;
  c.Pipe_IF = next;
 }
 return h;
}
}
