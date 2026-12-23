/* SPDX-License-Identifier: GPL-3.0-or-later */
/* What a game's recompiled code (tools/snes/recompile.py) needs from the console: include this, then the code.
 * It knows nothing of MesenCE, so such code can be built on its own. Plain C or C++. */
#ifndef RECOMPARCH_SNES_CODE_H
#define RECOMPARCH_SNES_CODE_H

#include <stdint.h>

#include "spc700/spc700_state.h"
#include "w65816/w65816_state.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Memory transfers stop the main processor in the middle of an instruction, so the time a cycle took is what the
 * console's clock says afterwards, not only the access's own 6, 8 or 12. cpu->user points to this clock. */
#define SNES_CPU_TOOK(c) (*(const uint64_t*)(c)->user - (c)->cycles)
uint32_t snes_cpu_rd(W65816* c, uint32_t a);
void snes_cpu_rd_known(W65816* c, uint32_t a); /* a byte of the program, already in the compiled code */
void snes_cpu_wr(W65816* c, uint32_t a, uint32_t v);
void snes_cpu_idle(W65816* c);
void snes_cpu_sync(W65816* c);

uint32_t snes_sound_rd(Spc700* c, uint32_t a);
void snes_sound_wr(Spc700* c, uint32_t a, uint32_t v);
void snes_sound_idle(Spc700* c, uint32_t n);
void snes_sound_begin(Spc700* c, uint32_t at); /* before every instruction: see Spc::Run in snes_machine.cpp */

#ifdef __cplusplus
}
#endif

#ifndef W65816_RD
#define W65816_RD(c, a) snes_cpu_rd(c, a)
#define W65816_RD_TIME(c, a, v) snes_cpu_rd_known(c, a)
#define W65816_WR(c, a, v) snes_cpu_wr(c, a, v)
#define W65816_IDLE(c) snes_cpu_idle(c)
#define W65816_COST(c, a) SNES_CPU_TOOK(c)
#define W65816_COST_IDLE SNES_CPU_TOOK(c)
#define W65816_SYNC(c) snes_cpu_sync(c)
#endif
#ifndef SPC700_RD
#define SPC700_RD(c, a) snes_sound_rd(c, a)
#define SPC700_RD_TIME(c, a) ((void)snes_sound_rd(c, a))
#define SPC700_WR(c, a, v) snes_sound_wr(c, a, v)
#define SPC700_IDLE(c, n) snes_sound_idle(c, n)
#define SPC700_BEGIN(c, at) snes_sound_begin(c, at)
#endif

#include "spc700/spc700_blocks.h"
#include "w65816/w65816_blocks.h"

#endif
