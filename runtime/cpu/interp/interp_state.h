// Copyright 2008 Dolphin Emulator Project
// Copyright 2014 Dolphin Emulator Project
// Copyright 2018 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// Modified for RecompArch (lane 6, 2026-12): contains register definitions from Dolphin's
// Source/Core/Core/PowerPC/Gekko.h, ConditionRegister.h and PowerPC.h, the FPRF update and
// paired-single accessors from PowerPC.cpp (commit 44f6a70), rebound to PPCContext as
// described below; BitField's deleted copy assignment is the one of Common/BitField.h.
//
// interp_state.h: the state adapter between the ported Dolphin interpreter handlers
// (Interpreter_*.cpp in this folder) and RecompArch's PPCContext.
//
// The handlers are Dolphin's text, kept as close to it as possible. They talk to
// "ppc_state" (Dolphin's PowerPC::PowerPCState), "m_mmu" (Dolphin's PowerPC::MMU) and a few
// helper types and macros from Dolphin's Gekko.h / PowerPC.h / ConditionRegister.h. This
// file gives them those names, but every one of them reads and writes the PPCContext of
// the thread being run (ppc_context.h; its layout is fixed and not changed here), and memory
// goes through ppc_context.h's accessors.
//
// Field layouts below (the instruction word fields, FPSCR, MSR, XER, GQR bits and the CR
// encoding constants) follow Dolphin's Source/Core/Core/PowerPC/Gekko.h and
// ConditionRegister.h (Dolphin Emulator Project, GPL-2.0-or-later), which describe the
// Gekko/Broadway registers as the PowerPC 750CL user's manual does.
//
// What the adapter changes on purpose (the instruction semantics stay Dolphin's):
//  * CR is one byte per bit in the context (cr[4n+0] LT, +1 GT, +2 EQ, +3 SO), not Dolphin's
//    64-bit-per-field form: ConditionRegister below converts at its interface.
//  * XER is xer_so/xer_ov/xer_ca/xer_bc in the context. Dolphin's xer_stringctrl also keeps
//    the byte-compare field (bits 8-15, used only by lscbx, which Gekko doesn't have); the
//    context has no room for it, so it reads back as 0.
//  * The FPRs' second slot (ps1) is a double in the context: its bits are copied both ways,
//    never converted through arithmetic.
//  * Exceptions is always 0: memory never raises a DSI here (ppc_mmu_* deliver page faults
//    themselves), so Dolphin's "if (!(Exceptions & EXCEPTION_DSI))" tests always pass.
//  * Alignment exceptions, the external-control (EAR) DSI of eciwx/ecowx, the HID0.DCE check
//    of dcbz/dcbz_l, the HID2 checks (PSE, LSQE, LCE) and MSR.FP (FP unavailable) are not
//    delivered: RecompArch has no path for them and recompiled code ignores them too, and
//    the interpreter must agree with it. Their checks are constant (kAlignmentChecks,
//    kExternalControlChecks, HID0()/HID2() below).
//  * Program exceptions are recorded (GenerateProgramException) and handed to the execute
//    function (interp_exec.cpp), which turns them into its outcome.
//  * Build option RECOMP_INTERP_SKIP_FPSCR_STATUS (default 0, plan 7.4): set to 1 for a
//    program whose games' code is built without the floating-point flags, it skips the FPSCR
//    status the arithmetic sets (FPRF, FI, FR and the exception bits; Interpreter_FPUtils.h
//    SetFPException), which is most of the floating-point instructions' cost. Results, and
//    the game's own FPSCR writes (mtfsf, mtfsfi, mtfsb0/1), are unchanged. FPCC is part of
//    FPRF, so with the option on the compares (fcmpu, fcmpo, ps_cmp*) do not write FPSCR[FPCC]
//    either, although recompiled code's compares do; their CR field is still written.
//  * The host rounding mode and flush-to-zero are never changed (recompiled code shares the
//    host FP environment and runs round-to-nearest): PowerPC::RoundingModeUpdated is a no-op
//    and cpu_info.bFlushToZero is false, so Dolphin's own software flush handles FPSCR.NI.
#pragma once

#include "../ppc_context.h"
#include "../cpu.h"

#include <bit>
#include <cstdint>
#include <cstring>
#include <type_traits>

// ------------------------------------------------------------------ Dolphin's basic types
#include "FloatUtils.h"
#include "interp_types.h"

// Dolphin's logging and assertion macros: nothing is logged from the handlers here
#define DEBUG_LOG_FMT(...) ((void)0)
#define INFO_LOG_FMT(...) ((void)0)
#define NOTICE_LOG_FMT(...) ((void)0)
#define PanicAlertFmt(...) ((void)0)
#define ASSERT_MSG(...) ((void)0)
#define DEBUG_ASSERT_MSG(...) ((void)0)

namespace Common
{
inline u16 swap16(u16 v) { return ppc_bswap16(v); }
inline u32 swap32(u32 v) { return ppc_bswap32(v); }

namespace FPU
{
// FPSCR[RN] values (Dolphin Common/FPURoundMode.h)
enum class RoundMode : u32
{
  Nearest = 0,
  TowardZero = 1,
  TowardPositiveInfinity = 2,
  TowardNegativeInfinity = 3,
};
}  // namespace FPU
}  // namespace Common

// Dolphin's cpu_info: only bFlushToZero is read by the handlers. False: the host's
// flush-to-zero is never switched on here, so the handlers flush in software (FPSCR.NI).
struct InterpCpuInfo
{
  bool bFlushToZero = false;
};
inline constexpr InterpCpuInfo cpu_info{};

// The build option above (default off)
#ifndef RECOMP_INTERP_SKIP_FPSCR_STATUS
#define RECOMP_INTERP_SKIP_FPSCR_STATUS 0
#endif
inline constexpr bool kSkipFpscrStatus = RECOMP_INTERP_SKIP_FPSCR_STATUS != 0;

// ------------------------------------------------------------------ bit fields
// A field of Pos..Pos+Bits-1 inside a 32-bit register value (the role of Dolphin's BitField)
template <unsigned Pos, unsigned Bits, typename T = u32>
struct BitField
{
  u32 storage;
  static constexpr u32 kMask = (Bits >= 32 ? 0xFFFFFFFFu : ((1u << Bits) - 1u)) << Pos;
  constexpr T Value() const { return static_cast<T>((storage & kMask) >> Pos); }
  constexpr operator T() const { return Value(); }
  // "a.X = b.X" would copy the whole register: not allowed (as Dolphin's BitField); write
  // "a.X = b.X.Value()" instead
  BitField& operator=(const BitField&) = delete;
  BitField& operator=(T value)
  {
    storage = (storage & ~kMask) | ((static_cast<u32>(value) << Pos) & kMask);
    return *this;
  }
};

// An FPSCR status field the arithmetic writes (FPRF, FI, FR): with the build option on, such
// writes are dropped (the value written is still computed by the handler, then ignored)
template <unsigned Pos, unsigned Bits>
struct SkippedStatusField : BitField<Pos, Bits, u32>
{
  SkippedStatusField& operator=(u32) { return *this; }
};
template <unsigned Pos, unsigned Bits>
using FpscrStatusField =
    std::conditional_t<kSkipFpscrStatus, SkippedStatusField<Pos, Bits>, BitField<Pos, Bits, u32>>;

// ------------------------------------------------------------------ instruction word
// Field names and positions as in Dolphin's Gekko.h (bit 0 is the least significant bit)
union UGeckoInstruction
{
  u32 hex = 0;

  UGeckoInstruction() = default;
  UGeckoInstruction(u32 hex_) : hex(hex_) {}
  struct
  {
    u32 Rc : 1;
    u32 SUBOP10 : 10;
    u32 RB : 5;
    u32 RA : 5;
    u32 RD : 5;
    u32 OPCD : 6;
  };
  struct
  {
    signed SIMM_16 : 16;
    u32 : 5;
    u32 TO : 5;
    u32 OPCD_2 : 6;
  };
  struct
  {
    u32 Rc_2 : 1;
    u32 : 10;
    u32 : 5;
    u32 : 5;
    u32 RS : 5;
    u32 OPCD_3 : 6;
  };
  struct
  {
    u32 UIMM : 16;
    u32 : 5;
    u32 : 5;
    u32 OPCD_4 : 6;
  };
  struct
  {
    u32 LK : 1;
    u32 AA : 1;
    u32 LI : 24;
    u32 OPCD_5 : 6;
  };
  struct
  {
    u32 LK_2 : 1;
    u32 AA_2 : 1;
    u32 BD : 14;
    u32 BI : 5;
    u32 BO : 5;
    u32 OPCD_6 : 6;
  };
  struct
  {
    u32 LK_3 : 1;
    u32 XO : 10;
    u32 : 5;
    u32 BI_2 : 5;
    u32 BO_2 : 5;
    u32 OPCD_7 : 6;
  };
  struct
  {
    u32 : 11;
    u32 RB_2 : 5;
    u32 RA_2 : 5;
    u32 L : 1;
    u32 : 1;
    u32 CRFD : 3;
    u32 OPCD_8 : 6;
  };
  struct
  {
    u32 : 16;
    u32 SR : 4;
    u32 : 1;
    u32 RS_2 : 5;
    u32 OPCD_C : 6;
  };
  struct
  {
    u32 Rc_4 : 1;
    u32 SUBOP5 : 5;
    u32 RC : 5;
    u32 : 5;
    u32 RA_6 : 5;
    u32 RD_2 : 5;
    u32 OPCD_D : 6;
  };
  struct
  {
    u32 : 10;
    u32 OE : 1;
    u32 SPR : 10;
    u32 : 11;
  };
  struct
  {
    u32 : 10;
    u32 OE_3 : 1;
    u32 SPRU : 5;
    u32 SPRL : 5;
    u32 : 11;
  };
  struct
  {
    u32 Rc_3 : 1;
    u32 ME : 5;
    u32 MB : 5;
    u32 SH : 5;
    u32 : 16;
  };
  struct
  {
    u32 : 11;
    u32 CRBB : 5;
    u32 CRBA : 5;
    u32 CRBD : 5;
    u32 : 6;
  };
  struct
  {
    u32 : 11;
    u32 TBR : 10;
    u32 : 11;
  };
  struct
  {
    u32 : 18;
    u32 CRFS : 3;
    u32 : 2;
    u32 CRFD_5 : 3;
    u32 : 6;
  };
  struct
  {
    u32 : 12;
    u32 CRM : 8;
    u32 : 1;
    u32 FD : 5;
    u32 : 6;
  };
  struct
  {
    u32 : 6;
    u32 FC : 5;
    u32 FB : 5;
    u32 FA : 5;
    u32 FS : 5;
    u32 : 6;
  };
  struct
  {
    u32 : 17;
    u32 FM : 8;
    u32 : 7;
  };
  struct
  {
    u32 : 1;
    u32 SUBOP6 : 6;
    u32 Ix : 3;
    u32 Wx : 1;
    u32 : 1;
    u32 I : 3;
    u32 W : 1;
    u32 : 16;
  };
  struct
  {
    signed SIMM_12 : 12;
    u32 : 20;
  };
  struct
  {
    u32 : 11;
    u32 NB : 5;
  };
};
static_assert(sizeof(UGeckoInstruction) == 4);

// rlwimi / rlwinm / rlwnm mask (Dolphin Gekko.h MakeRotationMask)
inline u32 MakeRotationMask(u32 mb, u32 me)
{
  const u32 begin = 0xFFFFFFFF >> mb;
  const u32 end = 0x7FFFFFFF >> me;
  const u32 mask = begin ^ end;
  if (me < mb)
    return ~mask;
  return mask;
}

constexpr s32 SignExt16(s16 x)
{
  return (s32)x;
}
constexpr s32 SignExt26(u32 x)
{
  return x & 0x2000000 ? (s32)(x | 0xFC000000) : (s32)(x);
}

// BO field bits
enum
{
  BO_BRANCH_IF_CTR_0 = 2,
  BO_DONT_DECREMENT_FLAG = 4,
  BO_BRANCH_IF_TRUE = 8,
  BO_DONT_CHECK_CONDITION = 16,
};

// The special purpose register numbers the handlers name
enum
{
  SPR_XER = 1,
  SPR_LR = 8,
  SPR_CTR = 9,
  SPR_DSISR = 18,
  SPR_DAR = 19,
  SPR_DEC = 22,
  SPR_SDR = 25,
  SPR_SRR0 = 26,
  SPR_SRR1 = 27,
  SPR_TL = 268,
  SPR_TU = 269,
  SPR_TL_W = 284,
  SPR_TU_W = 285,
  SPR_PVR = 287,
  SPR_EAR = 282,
  SPR_GQR0 = 912,
  SPR_HID2 = 920,
};

// Dolphin's exception flags (only DSI and SYSCALL are named by the handlers)
enum
{
  EXCEPTION_SYSCALL = 0x00000002,
  EXCEPTION_DSI = 0x00000008,
  EXCEPTION_ALIGNMENT = 0x00000020,
  EXCEPTION_PROGRAM = 0x00000080,
};

// ------------------------------------------------------------------ registers
// quantize types
enum EQuantizeType : u32
{
  QUANTIZE_FLOAT = 0,
  QUANTIZE_INVALID1 = 1,
  QUANTIZE_INVALID2 = 2,
  QUANTIZE_INVALID3 = 3,
  QUANTIZE_U8 = 4,
  QUANTIZE_U16 = 5,
  QUANTIZE_S8 = 6,
  QUANTIZE_S16 = 7,
};

// GQR
union UGQR
{
  BitField<0, 3, EQuantizeType> st_type;
  BitField<8, 6, u32> st_scale;
  BitField<16, 3, EQuantizeType> ld_type;
  BitField<24, 6, u32> ld_scale;

  u32 Hex = 0;

  UGQR() = default;
  explicit UGQR(u32 hex_) : Hex{hex_} {}
};

#define XER_CA_SHIFT 29
#define XER_OV_SHIFT 30
#define XER_SO_SHIFT 31
// XER
union UReg_XER
{
  BitField<0, 7, u32> BYTE_COUNT;
  BitField<8, 8, u32> BYTE_CMP;
  BitField<29, 1, u32> CA;
  BitField<30, 1, u32> OV;
  BitField<31, 1, u32> SO;

  u32 Hex = 0;

  UReg_XER() = default;
  explicit UReg_XER(u32 hex_) : Hex{hex_} {}
};

// Machine State Register
union UReg_MSR
{
  BitField<0, 1, u32> LE;
  BitField<1, 1, u32> RI;
  BitField<2, 1, u32> PM;
  BitField<4, 1, u32> DR;
  BitField<5, 1, u32> IR;
  BitField<6, 1, u32> IP;
  BitField<8, 1, u32> FE1;
  BitField<9, 1, u32> BE;
  BitField<10, 1, u32> SE;
  BitField<11, 1, u32> FE0;
  BitField<12, 1, u32> MCHECK;
  BitField<13, 1, u32> FP;
  BitField<14, 1, u32> PR;
  BitField<15, 1, u32> EE;
  BitField<16, 1, u32> ILE;
  BitField<18, 1, u32> POW;

  u32 Hex;
};
static_assert(sizeof(UReg_MSR) == 4);

#define FPRF_SHIFT 12
#define FPRF_WIDTH 5
#define FPRF_MASK (0x1F << FPRF_SHIFT)
#define FPCC_MASK (0xF << FPRF_SHIFT)

// FPSCR exception flags
enum FPSCRExceptionFlag : u32
{
  FPSCR_FX = 1U << (31 - 0),
  FPSCR_FEX = 1U << (31 - 1),
  FPSCR_VX = 1U << (31 - 2),
  FPSCR_OX = 1U << (31 - 3),
  FPSCR_UX = 1U << (31 - 4),
  FPSCR_ZX = 1U << (31 - 5),
  FPSCR_XX = 1U << (31 - 6),
  FPSCR_VXSNAN = 1U << (31 - 7),
  FPSCR_VXISI = 1U << (31 - 8),
  FPSCR_VXIDI = 1U << (31 - 9),
  FPSCR_VXZDZ = 1U << (31 - 10),
  FPSCR_VXIMZ = 1U << (31 - 11),
  FPSCR_VXVC = 1U << (31 - 12),
  FPSCR_VXSOFT = 1U << (31 - 21),
  FPSCR_VXSQRT = 1U << (31 - 22),
  FPSCR_VXCVI = 1U << (31 - 23),
  FPSCR_VE = 1U << (31 - 24),
  FPSCR_OE = 1U << (31 - 25),
  FPSCR_UE = 1U << (31 - 26),
  FPSCR_ZE = 1U << (31 - 27),
  FPSCR_XE = 1U << (31 - 28),

  FPSCR_VX_ANY = FPSCR_VXSNAN | FPSCR_VXISI | FPSCR_VXIDI | FPSCR_VXZDZ | FPSCR_VXIMZ | FPSCR_VXVC |
                 FPSCR_VXSOFT | FPSCR_VXSQRT | FPSCR_VXCVI,

  FPSCR_ANY_X = FPSCR_OX | FPSCR_UX | FPSCR_ZX | FPSCR_XX | FPSCR_VX_ANY,

  FPSCR_ANY_E = FPSCR_VE | FPSCR_OE | FPSCR_UE | FPSCR_ZE | FPSCR_XE,
};

// Floating Point Status and Control Register
union UReg_FPSCR
{
  BitField<0, 2, Common::FPU::RoundMode> RN;
  BitField<2, 1, u32> NI;
  BitField<3, 1, u32> XE;
  BitField<4, 1, u32> ZE;
  BitField<5, 1, u32> UE;
  BitField<6, 1, u32> OE;
  BitField<7, 1, u32> VE;
  BitField<8, 1, u32> VXCVI;
  BitField<9, 1, u32> VXSQRT;
  BitField<10, 1, u32> VXSOFT;
  BitField<11, 1, u32> reserved;
  FpscrStatusField<12, 5> FPRF;
  FpscrStatusField<17, 1> FI;
  FpscrStatusField<18, 1> FR;
  BitField<19, 1, u32> VXVC;
  BitField<20, 1, u32> VXIMZ;
  BitField<21, 1, u32> VXZDZ;
  BitField<22, 1, u32> VXIDI;
  BitField<23, 1, u32> VXISI;
  BitField<24, 1, u32> VXSNAN;
  BitField<25, 1, u32> XX;
  BitField<26, 1, u32> ZX;
  BitField<27, 1, u32> UX;
  BitField<28, 1, u32> OX;
  BitField<29, 1, u32> VX;
  BitField<30, 1, u32> FEX;
  BitField<31, 1, u32> FX;

  u32 Hex;

  // bit 20 (11 from the least significant end) is reserved: writes to it are ignored
  static constexpr u32 mask = 0xFFFFF7FF;

  UReg_FPSCR& operator=(u32 value)
  {
    Hex = value & mask;
    return *this;
  }

  UReg_FPSCR& operator|=(u32 value)
  {
    Hex |= value & mask;
    return *this;
  }

  UReg_FPSCR& operator&=(u32 value)
  {
    Hex &= value;
    return *this;
  }

  UReg_FPSCR& operator^=(u32 value)
  {
    Hex ^= value & mask;
    return *this;
  }

  void ClearFIFR()
  {
    FI = 0;
    FR = 0;
  }
};
static_assert(sizeof(UReg_FPSCR) == 4);

// HID0 / HID2 as the handlers see them: the cache and paired-single feature checks always
// pass (dcbz's DCE check, psq_l/psq_st's LSQE, dcbz_l's LCE): not delivered here (file note)
struct InterpHid0View
{
  static constexpr u32 DCE = 1;
};
struct InterpHid2View
{
  static constexpr u32 PSE = 1;
  static constexpr u32 LSQE = 1;
  static constexpr u32 LCE = 1;
};
#define HID0(ppc_state) (InterpHid0View{})
#define HID2(ppc_state) (InterpHid2View{})

// The alignment exceptions and the external-control DSI (EAR) are never raised (file note)
inline constexpr bool kAlignmentChecks = false;
inline constexpr bool kExternalControlChecks = false;

// ------------------------------------------------------------------ the CPU state
namespace PowerPC
{
// Dolphin's ConditionRegister.h constants
enum CRBits
{
  CR_SO = 1,
  CR_EQ = 2,
  CR_GT = 4,
  CR_LT = 8,

  CR_SO_BIT = 0,
  CR_EQ_BIT = 1,
  CR_GT_BIT = 2,
  CR_LT_BIT = 3,

  CR_EMU_SO_BIT = 59,
  CR_EMU_LT_BIT = 62,
};

// CR over the context's 32 bytes (one per bit, 0/1; cr[4n+0] is field n's LT). A field
// value is 4 bits with LT the most significant, as in Dolphin's GetField/SetField.
struct ConditionRegister
{
  u8* bits;

  // One field written in Dolphin's 64-bit form (Helper_UpdateCR0): decoded the way Dolphin's
  // ConditionRegister::GetField reads it (LT bit 62, SO bit 59, EQ low word zero, GT > 0)
  struct FieldRef
  {
    u8* b;
    void operator=(u64 cr_val) const
    {
      b[0] = (cr_val >> CR_EMU_LT_BIT) & 1;
      b[1] = static_cast<s64>(cr_val) > 0;
      b[2] = (cr_val & 0xFFFFFFFF) == 0;
      b[3] = (cr_val >> CR_EMU_SO_BIT) & 1;
    }
  };
  struct Fields
  {
    u8* b;
    FieldRef operator[](u32 i) const { return FieldRef{b + 4 * i}; }
  };
  Fields fields;

  explicit ConditionRegister(u8* b) : bits(b), fields{b} {}

  void SetField(u32 cr_field, u32 value)
  {
    u8* b = bits + 4 * cr_field;
    b[0] = (value >> 3) & 1;
    b[1] = (value >> 2) & 1;
    b[2] = (value >> 1) & 1;
    b[3] = value & 1;
  }

  u32 GetField(u32 cr_field) const
  {
    const u8* b = bits + 4 * cr_field;
    return (u32{b[0]} << 3) | (u32{b[1]} << 2) | (u32{b[2]} << 1) | u32{b[3]};
  }

  u32 GetBit(u32 bit) const { return bits[bit] & 1; }

  void SetBit(u32 bit, u32 value) { bits[bit] = value & 1; }

  // the whole 32-bit CR (field 0 in the top four bits)
  void Set(u32 new_cr)
  {
    for (u32 i = 0; i < 32; i++)
      bits[i] = (new_cr >> (31 - i)) & 1;
  }
  u32 Get() const
  {
    u32 v = 0;
    for (u32 i = 0; i < 32; i++)
      v |= u32{static_cast<u8>(bits[i] & 1)} << (31 - i);
    return v;
  }
};

// One FPR as Dolphin's PairedSingle: two 64-bit patterns. PS0 is the context's u64; PS1's
// pattern is the bits of the context's ps1 double (copied, never converted).
struct PairedSingle
{
  PPCFPR* r;

  u64 PS0AsU64() const { return r->u64; }
  u64 PS1AsU64() const
  {
    u64 v;
    memcpy(&v, &r->ps1, 8);
    return v;
  }

  u32 PS0AsU32() const { return static_cast<u32>(PS0AsU64()); }
  u32 PS1AsU32() const { return static_cast<u32>(PS1AsU64()); }

  double PS0AsDouble() const { return std::bit_cast<double>(PS0AsU64()); }
  double PS1AsDouble() const { return std::bit_cast<double>(PS1AsU64()); }

  void SetPS0(u64 value) const { r->u64 = value; }
  void SetPS0(double value) const { r->u64 = std::bit_cast<u64>(value); }

  void SetPS1(u64 value) const { memcpy(&r->ps1, &value, 8); }
  void SetPS1(double value) const { SetPS1(std::bit_cast<u64>(value)); }

  void SetBoth(u64 lhs, u64 rhs) const
  {
    SetPS0(lhs);
    SetPS1(rhs);
  }
  void SetBoth(double lhs, double rhs) const
  {
    SetPS0(lhs);
    SetPS1(rhs);
  }

  void Fill(u64 value) const { SetBoth(value, value); }
  void Fill(double value) const { SetBoth(value, value); }

  // ps[d] = ps[b]: both slots' patterns are copied (the handle itself is copied as usual)
  PairedSingle(PPCFPR* p) : r(p) {}
  PairedSingle(const PairedSingle&) = default;
  const PairedSingle& operator=(const PairedSingle& other) const
  {
    const u64 a = other.PS0AsU64(), b = other.PS1AsU64();
    SetBoth(a, b);
    return *this;
  }
};

struct PairedSingleArray
{
  PPCFPR* f;
  PairedSingle operator[](u32 i) const { return PairedSingle{&f[i]}; }
};

// XER's SO and OV as Dolphin's xer_so_ov ((SO << 1) | OV); only ever assigned by the handlers
struct XerSoOvRef
{
  PPCContext* c;
  XerSoOvRef& operator=(u32 v)
  {
    c->xer_so = (v >> 1) & 1;
    c->xer_ov = v & 1;
    return *this;
  }
  operator u32() const { return (u32{c->xer_so} << 1) | c->xer_ov; }
};

// XER's string byte count as Dolphin's xer_stringctrl (BYTE_COUNT | BYTE_CMP << 8); the
// byte-compare half has no place in the context (file note)
struct XerStringCtrlRef
{
  PPCContext* c;
  XerStringCtrlRef& operator=(u32 v)
  {
    c->xer_bc = static_cast<u8>(v & 0x7F);
    return *this;
  }
  operator u16() const { return c->xer_bc; }
};

// The SPRs the handlers index directly: LR, CTR, SRR0/1, DAR, DSISR, EAR and the GQRs live
// in the context. (mfspr/mtspr of any other register go to the runtime's hooks.)
struct SprArray
{
  PPCContext* c;
  u32& operator[](u32 index) const
  {
    switch (index)
    {
    case SPR_LR: return c->lr;
    case SPR_CTR: return c->ctr;
    case SPR_SRR0: return c->srr0;
    case SPR_SRR1: return c->srr1;
    case SPR_DAR: return c->dar;
    case SPR_DSISR: return c->dsisr;
    case SPR_EAR: return c->ear;
    default:
      if (index - SPR_GQR0 < 8)
        return c->gqr[index - SPR_GQR0];
      // no other index reaches here today; a handler change that indexes another SPR must
      // stop loudly rather than read or write a GQR
      __builtin_trap();
    }
  }
};

// The next pc: a branch handler assigns its target; the execute function reads whether
// one did (a taken branch to pc + 4 is still a taken branch for the run loop)
struct NextPC
{
  u32 value = 0;
  bool set = false;
  NextPC& operator=(u32 v)
  {
    value = v;
    set = true;
    return *this;
  }
  operator u32() const { return value; }
};

struct PowerPCState
{
  PPCContext& ctx;
  uint8_t* base;

  u32 pc;
  NextPC npc;

  u32* const gpr;
  PairedSingleArray ps;
  ConditionRegister cr;
  UReg_MSR& msr;
  UReg_FPSCR& fpscr;
  SprArray spr;

  // no exception flag is ever set by memory (file note)
  static constexpr u32 Exceptions = 0;
  // program exceptions recorded by GenerateProgramException (ExceptionUtils.h)
  u32 program_exception = 0;

  u8& xer_ca;
  XerSoOvRef xer_so_ov;
  XerStringCtrlRef xer_stringctrl;

  u32& reserve_address;
  u32& reserve;

  // Dolphin's data cache emulation is off (its default): dcbf/dcbz take that branch
  static constexpr bool m_enable_dcache = false;

  PowerPCState(PPCContext& c, uint8_t* b, u32 pc_)
      : ctx(c), base(b), pc(pc_), gpr(c.r), ps{c.f}, cr(c.cr),
        msr(*reinterpret_cast<UReg_MSR*>(&c.msr)), fpscr(*reinterpret_cast<UReg_FPSCR*>(&c.fpscr)),
        spr{&c}, xer_ca(c.xer_ca), xer_so_ov{&c}, xer_stringctrl{&c}, reserve_address(c.reserve_addr),
        reserve(c.reserve)
  {
  }
  PowerPCState(const PowerPCState&) = delete;
  PowerPCState& operator=(const PowerPCState&) = delete;

  void UpdateCR1()
  {
    cr.SetField(1, (fpscr.FX << 3) | (fpscr.FEX << 2) | (fpscr.VX << 1) | fpscr.OX);
  }

  void SetCarry(u32 ca) { xer_ca = static_cast<u8>(ca); }

  u32 GetCarry() const { return xer_ca; }

  UReg_XER GetXER() const
  {
    u32 xer = 0;
    xer |= static_cast<u16>(xer_stringctrl);
    xer |= u32{xer_ca} << XER_CA_SHIFT;
    xer |= static_cast<u32>(xer_so_ov) << XER_OV_SHIFT;
    return UReg_XER{xer};
  }

  void SetXER(UReg_XER new_xer)
  {
    xer_stringctrl = new_xer.BYTE_COUNT + (new_xer.BYTE_CMP << 8);
    xer_ca = static_cast<u8>(new_xer.CA.Value());
    xer_so_ov = (new_xer.SO << 1) + new_xer.OV;
  }

  u32 GetXER_SO() const { return ctx.xer_so & 1; }

  void SetXER_SO(bool value) { ctx.xer_so |= static_cast<u8>(value); }

  u32 GetXER_OV() const { return ctx.xer_ov & 1; }

  void SetXER_OV(bool value)
  {
    ctx.xer_ov = static_cast<u8>(value);
    SetXER_SO(value);
  }

  void UpdateFPRFDouble(double dvalue);
  void UpdateFPRFSingle(float fvalue);
};

// FPSCR[FPRF] from a result's class (Dolphin PowerPC.cpp PowerPCState::UpdateFPRFDouble/Single)
// (with the build option RECOMP_INTERP_SKIP_FPSCR_STATUS: nothing, not even the class)
inline void PowerPCState::UpdateFPRFDouble(double dvalue)
{
  if constexpr (!kSkipFpscrStatus)
    fpscr.FPRF = Common::ClassifyDouble(dvalue);
}
inline void PowerPCState::UpdateFPRFSingle(float fvalue)
{
  if constexpr (!kSkipFpscrStatus)
    fpscr.FPRF = Common::ClassifyFloat(fvalue);
}

// The host rounding mode is never changed here (file note)
inline void RoundingModeUpdated(PowerPCState&)
{
}

// Memory as Dolphin's MMU::Read<T>/Write<T> (big-endian), through ppc_context.h: the plain
// accessors (MMIO and the gather pipe handled there), or for a paging game (g_mmuGame) the
// ppc_mmu_* ones, which translate, split page-crossing accesses and deliver DSIs themselves
struct MMU
{
  PPCContext& ctx;
  uint8_t* base;

  template <typename T>
  T Read(u32 ea);

  template <typename T>
  void Write(T var, u32 ea);

  void Write_U16_Swap(u32 var, u32 address);
  void Write_U32_Swap(u32 var, u32 address);
};

template <>
inline u8 MMU::Read<u8>(u32 ea)
{
  if (g_mmuGame) [[unlikely]]
    return static_cast<u8>(ld8(base, ppc_mmu_ea(ctx, base, ea, 0)));
  return static_cast<u8>(ld8(base, ea));
}
template <>
inline u16 MMU::Read<u16>(u32 ea)
{
  if (g_mmuGame) [[unlikely]]
    return static_cast<u16>(ppc_mmu_ld16(ctx, base, ea));
  return static_cast<u16>(ld16(base, ea));
}
template <>
inline u32 MMU::Read<u32>(u32 ea)
{
  if (g_mmuGame) [[unlikely]]
    return ppc_mmu_ld32(ctx, base, ea);
  return ld32(base, ea);
}
template <>
inline u64 MMU::Read<u64>(u32 ea)
{
  if (g_mmuGame) [[unlikely]]
    return ppc_mmu_ld64(ctx, base, ea);
  return ld64(base, ea);
}
template <>
inline void MMU::Write<u8>(u8 var, u32 ea)
{
  if (g_mmuGame) [[unlikely]]
  {
    st8(base, ppc_mmu_ea(ctx, base, ea, 1), var);
    return;
  }
  st8(base, ea, var);
}
template <>
inline void MMU::Write<u16>(u16 var, u32 ea)
{
  if (g_mmuGame) [[unlikely]]
  {
    ppc_mmu_st16(ctx, base, ea, var);
    return;
  }
  st16(base, ea, var);
}
template <>
inline void MMU::Write<u32>(u32 var, u32 ea)
{
  if (g_mmuGame) [[unlikely]]
  {
    ppc_mmu_st32(ctx, base, ea, var);
    return;
  }
  st32(base, ea, var);
}
template <>
inline void MMU::Write<u64>(u64 var, u32 ea)
{
  if (g_mmuGame) [[unlikely]]
  {
    ppc_mmu_st64(ctx, base, ea, var);
    return;
  }
  st64(base, ea, var);
}
inline void MMU::Write_U16_Swap(u32 var, u32 address)
{
  Write<u16>((var & 0xFFFF0000) | Common::swap16(static_cast<u16>(var)), address);
}
inline void MMU::Write_U32_Swap(u32 var, u32 address)
{
  Write<u32>(Common::swap32(var), address);
}
}  // namespace PowerPC

// Dolphin's SPR shorthand macros (PowerPC.h) for the registers that live in the context
#define LR(ppc_state) ((ppc_state).ctx.lr)
#define CTR(ppc_state) ((ppc_state).ctx.ctr)
#define SRR0(ppc_state) ((ppc_state).ctx.srr0)
#define SRR1(ppc_state) ((ppc_state).ctx.srr1)
#define GQR(ppc_state, x) ((ppc_state).ctx.gqr[(x)])

// Dolphin's branch recorder (debugger): never recording here
namespace Core
{
struct BranchWatch
{
  static constexpr bool GetRecordingActive() { return false; }
  void HitTrue(u32, u32, UGeckoInstruction, bool) {}
  void HitFalse(u32, u32, UGeckoInstruction, bool) {}
};
}  // namespace Core
