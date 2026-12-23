// SPDX-License-Identifier: GPL-3.0-or-later
// The functions recompiled code and the interpreter call by name (ppc_context.h PPC_HOST_FUNCS), answered
// for a Wii U game: by programs that hold a game's code themselves (tools/cafe_run) directly, by a game's
// code library through its table (cafe_library.cpp).
#include "cafe_cpu.h"
#include "cafe_loader.h"
#include "../cpu/interp/FloatUtils.h"

static volatile uint32_t s_irqPending = 0;
extern "C" PPCGuestVars g_ppcGuest{&s_irqPending};
extern "C" void ppc_check_irq(PPCContext& ctx, uint8_t*) { cafe::StopPoint(ctx); }
extern "C" uint32_t ppc_mfspr(PPCContext& ctx, uint32_t spr) { return spr == PPC_SPR_FP_EXCEPTION ? 0 : cafe::host::ReadRegister(ctx, spr); }
extern "C" void ppc_mtspr(PPCContext& ctx, uint8_t*, uint32_t spr, uint32_t v) { if (spr != PPC_SPR_FP_EXCEPTION) cafe::host::WriteRegister(ctx, spr, v); }
extern "C" void ppc_mtmsr(PPCContext& ctx, uint8_t*, uint32_t v) { cafe::host::WriteRegister(ctx, 0, v); }
extern "C" void ppc_sc(PPCContext& ctx, uint8_t*, uint32_t address) { cafe::GameFailed(std::format("The game called the console's kernel itself (from {:08X}).", address ? address : ctx.lr)); }
extern "C" void ppc_rfi(PPCContext& ctx, uint8_t*) { cafe::GameFailed(std::format("The game used rfi, which only the console's kernel may (from {:08X}).", ctx.lr)); }
extern "C" void ppc_lr_jump(PPCContext& ctx, uint8_t*, uint32_t entrySp) { cafe::GoOnAtLr(ctx, entrySp); }
extern "C" void ppc_trap(PPCContext& ctx, uint8_t*, uint32_t address, uint32_t to, uint32_t a, uint32_t b) { cafe::host::Trap(ctx, address, to, a, b); }
extern "C" bool ppc_illegal(PPCContext& ctx, uint8_t*, uint32_t address, uint32_t word, uint32_t) { return cafe::host::Illegal(ctx, address, word); }
extern "C" void ppc_lswi(PPCContext& ctx, uint8_t* base, uint32_t ea, uint32_t rd, uint32_t n) { cafe::host::LoadString(ctx, base, ea, rd, n ? n : 32); }
extern "C" void ppc_stswi(PPCContext& ctx, uint8_t* base, uint32_t ea, uint32_t rs, uint32_t n) { cafe::host::StoreString(ctx, base, ea, rs, n ? n : 32); }
extern "C" void ppc_lswx(PPCContext& ctx, uint8_t* base, uint32_t ea, uint32_t rd) { cafe::host::LoadString(ctx, base, ea, rd, ctx.xer_bc); }
extern "C" void ppc_stswx(PPCContext& ctx, uint8_t* base, uint32_t ea, uint32_t rs) { cafe::host::StoreString(ctx, base, ea, rs, ctx.xer_bc); }
extern "C" double ppc_fres(double v) { return Common::ApproximateReciprocal(v); }
extern "C" double ppc_frsqrte(double v) { return Common::ApproximateReciprocalSquareRoot(v); }
extern "C" void ppc_icbi(uint8_t*, uint32_t) {}
extern "C" uint32_t ppc_mmu_translate(PPCContext&, uint8_t*, uint32_t ea, uint32_t) { return ea; }
extern "C" void ppc_tlbie(PPCContext&) {}
void Interp_DataCacheFlushHint(uint32_t) {}
extern "C" PPCFunc ppc_lookup(uint32_t address) { return cafe::FindFunction(address); }
extern "C" void ppc_call_indirect(PPCContext& ctx, uint8_t*, uint32_t address)
{
    // (not CallGuest: that is for calls by the system. A jump out of what is called here, longjmp or an
    // exception, may go on in the function that called: its ESPRESSO_CAME_BACK sees to that)
    espresso(ctx).target = address;
    cafe::FindFunction(address)(ctx, memory_base);
}
extern "C" uint32_t ppc_mftb(PPCContext&, uint32_t tbr) { return (uint32_t)(tbr == 269 ? cafe::Ticks() >> 32 : cafe::Ticks()); }
// (a Wii U game has no hardware registers in its address space)
extern "C" uint32_t mmio_read8(uint32_t address) { FATAL("read of a hardware register at {:08X}", address); }
extern "C" uint32_t mmio_read16(uint32_t address) { FATAL("read of a hardware register at {:08X}", address); }
extern "C" uint32_t mmio_read32(uint32_t address) { FATAL("read of a hardware register at {:08X}", address); }
extern "C" void mmio_write8(uint32_t address, uint32_t) { FATAL("write to a hardware register at {:08X}", address); }
extern "C" void mmio_write16(uint32_t address, uint32_t) { FATAL("write to a hardware register at {:08X}", address); }
extern "C" void mmio_write32(uint32_t address, uint32_t) { FATAL("write to a hardware register at {:08X}", address); }
extern "C" void gx_pipe_flush() {}
// (patches of GameCube and Wii games; there are none here)
extern "C" bool Gecko_HookOn(uint32_t) { return false; }
extern "C" bool ppc_patch_site(PPCContext&, uint8_t*, uint32_t, uint32_t) { return false; }
