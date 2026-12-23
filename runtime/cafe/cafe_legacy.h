// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// For Cemu's older system functions, which take their parameters out of the registers themselves:
// the helpers they use for that, and the few data items the game shares with coreinit.
#include <optional>

#include "cafe_base.h"
#include "cafe_loader.h"

#define PPC_PARAMETER(index) (hCPU->r[3 + (index)])
#define ppcDefineParamU32(name, index) uint32 name = PPC_PARAMETER(index)
#define ppcDefineParamU16(name, index) uint16 name = (uint16)PPC_PARAMETER(index)
#define ppcDefineParamS32(name, index) sint32 name = (sint32)PPC_PARAMETER(index)
#define ppcDefineParamMPTR(name, index) MPTR name = PPC_PARAMETER(index)
#define ppcDefineParamMEMPTR(name, type, index) MEMPTR<type> name{PPC_PARAMETER(index)}
#define ppcDefineParamStructPtr(name, type, index) type* name = (type*)memory_getPointerFromVirtualOffsetAllowNull(PPC_PARAMETER(index))
#define ppcDefineParamU32BEPtr(name, index) ppcDefineParamStructPtr(name, uint32be, index)
#define osLib_returnFromFunction(cpu, value) ((void)((cpu)->r[3] = (uint32)(value)))
#define osLib_addFunction(library, name, function) cafe::AddExport(library, name, &cafeOldExport<function>)

inline uint8* memory_getPointerFromVirtualOffset(uint32 address) { return memory_base + address; }
inline uint8* memory_getPointerFromVirtualOffsetAllowNull(uint32 address) { return address ? memory_base + address : nullptr; }

template <void (*function)(PPCContext*)>
void cafeOldExport(PPCContext& __restrict cpu, uint8_t* __restrict)
{
    function(&cpu);
    cafe::ChargeCall(cpu);
}

#define cemu_assert_unimplemented() cemu_assert(!"not made yet")
#define assert_dbg() cemu_assert_suspicious()
#define debug_printf(...) ((void)0)
#define HAS_FLAG(flags, flag) (((flags) & (flag)) == (flag))
#define ENABLE_BITMASK_OPERATORS(Type) \
    constexpr Type operator|(Type a, Type b) { return (Type)((std::underlying_type_t<Type>)a | (std::underlying_type_t<Type>)b); } \
    constexpr Type operator&(Type a, Type b) { return (Type)((std::underlying_type_t<Type>)a & (std::underlying_type_t<Type>)b); }
template <class T>
constexpr uint32 ppcsizeof() { return (uint32)sizeof(T); }

// Pointers a game may put functions of its own into ("weak links"); each lies where the game's import
// of it was linked to.
struct CoreinitSharedData
{
    MEMPTR<void>& MEMAllocFromDefaultHeap;
    MEMPTR<void>& MEMAllocFromDefaultHeapEx;
    MEMPTR<void>& MEMFreeToDefaultHeap;
    MEMPTR<void>& __atexit_cleanup;
    MEMPTR<void>& __stdio_cleanup;
};
extern std::optional<CoreinitSharedData> gCoreinitData;

namespace coreinit
{
void* OSAllocFromSystem(uint32 size, uint32 alignment);
void OSFreeToSystem(void* ptr);
}
