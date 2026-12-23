// SPDX-License-Identifier: GPL-3.0-or-later
// What Mednafen's Saturn code expects from the rest of Mednafen (threads, messages, settings...), written for
// RecompArch on the C++ library. Parts the Saturn family never reaches (arcade board, cartridges that need a ROM file,
// save states) answer with an error.
#include <mednafen/mednafen.h>
#include <mednafen/MThreading.h>
#include <mednafen/mempatcher.h>
#include <mednafen/video/surface.h>
#include <mednafen/Time.h>
#include <mednafen/resampler/resampler.h>
#include <mednafen/state.h>
#include <mednafen/string/string.h>

#include <chrono>
#include <cstdarg>
#include <semaphore>
#include <thread>

#include "mednafen/ss/ss.h"
#include "mednafen/ss/cart.h"
#include "mednafen/ss/cart/ar4mp.h"
#include "mednafen/ss/cart/bootrom.h"
#include "mednafen/ss/cart/stv.h"
#include "mednafen/ss/stvio.h"

namespace Mednafen
{

static std::string Text(const char* format, va_list args)
{
 va_list again;
 va_copy(again, args);
 const int length = vsnprintf(nullptr, 0, format, again);
 va_end(again);
 std::string text(length > 0 ? length : 0, '\0');
 if(length > 0) vsnprintf(&text[0], text.size() + 1, format, args);
 return text;
}

MDFN_Error::MDFN_Error(int code, const char* format, ...) noexcept : errno_code(code)
{
 va_list args;
 va_start(args, format);
 const std::string text = Text(format, args);
 va_end(args);
 error_message = strdup(text.c_str());
}
MDFN_Error::MDFN_Error(const MDFN_Error& e) noexcept : errno_code(e.errno_code), error_message(e.error_message ? strdup(e.error_message) : nullptr) {}
MDFN_Error::~MDFN_Error() noexcept { free(error_message); }
const char* MDFN_Error::what() const noexcept { return error_message ? error_message : "error"; }
int MDFN_Error::GetErrno() const noexcept { return errno_code; }

std::string MDFN_sprintf(const char* format, ...)
{
 va_list args;
 va_start(args, format);
 std::string text = Text(format, args);
 va_end(args);
 return text;
}

// (progress messages for Mednafen's own window)
void MDFN_printf(const char*, ...) noexcept {}
void MDFN_Notify(MDFN_NoticeType, const char*, ...) noexcept {}
void MDFND_OutputNotice(MDFN_NoticeType, const char*) noexcept {}

void MDFN_MidSync(EmulateSpecStruct*, const unsigned) {}   // (sound and pads in the middle of a frame)
void MDFNMP_Init(uint32, uint32) {}                        // (cheats: later, the hub's own)
void MDFNMP_ApplyPeriodicCheats() {}

int MDFN_strazicmp(const std::string& a, const char* b, size_t n)
{
 for(size_t i = 0; i < n; i++)
 {
  const auto low = [](char c) { return c >= 'A' && c <= 'Z' ? c + 32 : (unsigned char)c; };
  const int x = low(a.c_str()[i]), y = low(b[i]);
  if(x != y || !x) return x - y;
 }
 return 0;
}

// (always on memory of ours, 32 bits a dot)
MDFN_Surface::MDFN_Surface(void* const p, const uint32 width, const uint32 height, const uint32 pitch, const MDFN_PixelFormat& f, const bool)
    : pixels8(nullptr), pixels16(nullptr), pixels((uint32*)p), palette(nullptr), pixels_is_external(true), w(width), h(height), pitchinpix(pitch), format(f) {}
MDFN_Surface::~MDFN_Surface() {}

// The two settings the frame function asks for: the mouse's speed and the resampler's quality.
double MDFN_GetSettingF(const char*) { return 1.0; }
uint64 MDFN_GetSettingUI(const char*) { return 4; }

bool MDFNSS_StateAction(StateMem*, const unsigned, const bool, const SFORMAT*, const char*, const bool) noexcept { return false; }

static const std::vector<InputPortInfoStruct> s_no_ports;
static const std::vector<CheatFormatStruct> s_no_formats;
static const CheatInfoStruct s_no_cheats = { nullptr, nullptr, nullptr, nullptr, s_no_formats, false };
static MDFNGI s_game = [] { return MDFNGI{ .PortInfo = s_no_ports, .CheatInfo = s_no_cheats }; }();
MDFNGI* MDFNGameInfo = &s_game;

IDIISG::IDIISG() : InputByteSize(0) {}
IDIISG::IDIISG(std::initializer_list<InputDeviceInputInfoStruct> l) : std::vector<InputDeviceInputInfoStruct>(l), InputByteSize(0) {}
const IDIISG IDII_Empty;

namespace Time
{
void SleepMS(uint32 ms) noexcept { std::this_thread::sleep_for(std::chrono::milliseconds(ms)); }
}

namespace MThreading
{
struct Thread { std::thread thread; int result = 0; };
struct Sem { std::counting_semaphore<> count{ 0 }; };

Thread* Thread_Create(int (*fn)(void*), void* data, const char*)
{
 Thread* t = new Thread;
 t->thread = std::thread([t, fn, data] { t->result = fn(data); });
 return t;
}
void Thread_Wait(Thread* t, int* status)
{
 t->thread.join();
 if(status) *status = t->result;
 delete t;
}
uint64 Thread_SetAffinity(Thread*, uint64) { return 0; }
Sem* Sem_Create() { return new Sem; }
void Sem_Destroy(Sem* s) noexcept { delete s; }
bool Sem_Wait(Sem* s) noexcept { s->count.acquire(); return true; }
bool Sem_TimedWait(Sem* s, unsigned ms) noexcept { return s->count.try_acquire_for(std::chrono::milliseconds(ms)); }
bool Sem_Post(Sem* s) noexcept { s->count.release(); return true; }
}

}

using namespace Mednafen;

// Sound leaves the machine at its own 44,100 Hz, so Mednafen never resamples.
SpeexResamplerState* speex_resampler_init(spx_uint32_t, spx_uint32_t, spx_uint32_t, int, int* err) { if(err) *err = 1; return nullptr; }
void speex_resampler_destroy(SpeexResamplerState*) {}
int speex_resampler_process_interleaved_int(SpeexResamplerState*, const spx_int16_t*, spx_uint32_t*, spx_int16_t*, spx_uint32_t*) { return 1; }

namespace MDFN_IEN_SS
{
void CART_AR4MP_Init(CartInfo*, Stream*) { throw MDFN_Error(0, "this cartridge isn't supported"); }
void CART_BootROM_Init(CartInfo*, Stream*) { throw MDFN_Error(0, "this cartridge isn't supported"); }
void CART_STV_Init(CartInfo*, GameFile*, const STVGameInfo*) { throw MDFN_Error(0, "arcade games aren't supported"); }
uint8 CART_STV_PeekROM(uint32) { return 0; }
void STVIO_Reset(bool) {}
void STVIO_UpdateInput(int32) {}
void STVIO_WriteIOGA(const sscpu_timestamp_t, uint8, uint8) {}
uint8 STVIO_ReadIOGA(const sscpu_timestamp_t, uint8) { return 0xFF; }
}
