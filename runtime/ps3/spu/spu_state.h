// SPDX-License-Identifier: GPL-3.0-or-later
// RecompArch: the PS3's SPU, its state, its door to the rest of the console, and its local store.
#pragma once

#include <atomic>
#include <bit>
#include <cstdint>

#include "quad.h"

#if !defined(__GNUC__) && !defined(__clang__)
#error "ps3/spu needs GCC, clang or clang-cl"
#endif

// The five double-precision compare and test instructions are optional and new in version 1.2 (pp.226-230). The PS3's chip is older.
#ifndef PS3_SPU_HAS_DOUBLE_COMPARE
#define PS3_SPU_HAS_DOUBLE_COMPARE 0
#endif

namespace ps3::spu {

inline constexpr bool kHasDoubleCompare = PS3_SPU_HAS_DOUBLE_COMPARE != 0;

inline constexpr std::uint32_t kLocalStoreSize = 256 * 1024;
// The Local Storage Limit Register (p.31): every address is cut to it, so addresses wrap at the end of local store.
inline constexpr std::uint32_t kAddressLimit = kLocalStoreSize - 1;
inline constexpr std::uint32_t kQuadAddressMask = kAddressLimit & ~15u;
inline constexpr std::uint32_t kCodeAddressMask = kAddressLimit & ~3u;

// What became of an instruction. Only Done, Stopped and Halted change anything.
enum class Outcome : std::uint8_t {
  Done,
  WaitingForChannel,  // nothing changed; the same instruction can run again
  Stopped,            // stop or stopd; code holds stop's 14 bits, or kNoStopCode; pc is the next instruction
  Halted,             // a halt-if instruction's condition was true; pc is the next instruction
  NotAnInstruction,
  NotImplemented,     // the document leaves the result open, and nothing was chosen here
};

// stopd's "code": more than 14 bits hold, so it is never one of stop's.
inline constexpr std::uint16_t kNoStopCode = 0xffff;

struct Answer {
  Outcome outcome = Outcome::Done;
  std::uint16_t code = 0;
  friend constexpr bool operator==(const Answer&, const Answer&) = default;
};

struct Spu;

enum class ChannelReply : std::uint8_t {
  Taken,
  NotNow,         // no data, or no room: ask again
  NoSuchChannel,  // not a channel for this direction; answered as NotImplemented, since pp.248 and 250 don't fix where the SPU stops
};

// Everything outside the SPU. Which channels exist, and what they do, is decided behind it. The two channels for the interrupt return
// address (p.252) can use Spu::interruptReturn.
class Door {
 public:
  virtual ~Door() = default;
  // `value` is only used when the answer is Taken. A channel with 32 bits uses word 0 (pp.248, 250).
  virtual ChannelReply readChannel(Spu& spu, unsigned channel, Quad& value) = 0;
  virtual ChannelReply writeChannel(Spu& spu, unsigned channel, const Quad& value) = 0;
  virtual std::uint32_t channelCount(Spu& spu, unsigned channel) = 0;
  // Asked by bisled, and before each instruction while interrupts are on.
  virtual bool eventWaiting(Spu& spu) = 0;
};

struct Spu {
  Quad reg[128]{};
  std::uint8_t* localStore = nullptr;  // kLocalStoreSize bytes, aligned to 16
  Door* door = nullptr;
  std::uint32_t pc = 0;
  std::uint32_t interruptReturn = 0;  // SRR0 (p.251)
  bool interruptsOn = false;
  Quad floatStatus{};                 // FPSCR (pp.200-201); its unused bits are always zero here
};

// Local store and other threads.
// Guarantee: a quadword load or store is two atomic accesses of 8 bytes, an instruction fetch one of 4 bytes. Another thread that uses
// atomic accesses never sees or causes a mixture inside one of these 8-byte halves, and the program has no data race. The two halves are
// separate: another thread may see one new and one old. Nothing is promised about order between different accesses;
// sync and dsync are full memory fences.
namespace detail {
typedef std::uint64_t __attribute__((__may_alias__)) SharedDword;
typedef std::uint32_t __attribute__((__may_alias__)) SharedWord;

constexpr std::uint64_t bigEndian(std::uint64_t v) {
  return std::endian::native == std::endian::little ? __builtin_bswap64(v) : v;
}
constexpr std::uint32_t bigEndian(std::uint32_t v) {
  return std::endian::native == std::endian::little ? __builtin_bswap32(v) : v;
}
}  // namespace detail

inline Quad loadQuad(const Spu& spu, std::uint32_t address) {
  const auto* p = reinterpret_cast<const detail::SharedDword*>(spu.localStore + (address & kQuadAddressMask));
  return quadFromDwords(detail::bigEndian(std::uint64_t{__atomic_load_n(p, __ATOMIC_RELAXED)}),
                        detail::bigEndian(std::uint64_t{__atomic_load_n(p + 1, __ATOMIC_RELAXED)}));
}

inline void storeQuad(Spu& spu, std::uint32_t address, const Quad& value) {
  auto* p = reinterpret_cast<detail::SharedDword*>(spu.localStore + (address & kQuadAddressMask));
  __atomic_store_n(p, detail::bigEndian(value.dword(0)), __ATOMIC_RELAXED);
  __atomic_store_n(p + 1, detail::bigEndian(value.dword(1)), __ATOMIC_RELAXED);
}

inline std::uint32_t fetchInstruction(const Spu& spu, std::uint32_t address) {
  const auto* p = reinterpret_cast<const detail::SharedWord*>(spu.localStore + (address & kCodeAddressMask));
  return detail::bigEndian(std::uint32_t{__atomic_load_n(p, __ATOMIC_RELAXED)});
}

// The parts of an instruction word (2.3). Bit 0 is the leftmost.
struct Fields {
  std::uint32_t word;
  constexpr unsigned rt() const { return word & 127; }          // bits 25-31; also the count of a channel's or halt's unused target
  constexpr unsigned ra() const { return word >> 7 & 127; }     // bits 18-24; also the channel number
  constexpr unsigned rb() const { return word >> 14 & 127; }    // bits 11-17
  constexpr unsigned rc() const { return word & 127; }          // three-source form: the third source
  constexpr unsigned rt4() const { return word >> 21 & 127; }   // three-source form: the target, bits 4-10
  constexpr std::uint32_t i7() const { return extended(word >> 14, 7); }
  constexpr std::uint32_t i8() const { return word >> 14 & 255; }
  constexpr std::uint32_t i10() const { return extended(word >> 14, 10); }
  constexpr std::uint32_t i16() const { return word >> 7 & 0xffff; }
  constexpr std::uint32_t i16Extended() const { return extended(word >> 7, 16); }
  constexpr std::uint32_t i18() const { return word >> 7 & 0x3ffff; }
  constexpr std::uint32_t codeOffset() const { return i16Extended() << 2; }

 private:
  static constexpr std::uint32_t extended(std::uint32_t v, unsigned bits) {
    return static_cast<std::uint32_t>(static_cast<std::int32_t>(v << (32 - bits)) >> (32 - bits));
  }
};

// Every instruction is a function of this shape.
using Operation = Answer (*)(Spu&, std::uint32_t);

#define PS3_SPU_OPERATION [[gnu::always_inline]] inline Answer

}  // namespace ps3::spu
