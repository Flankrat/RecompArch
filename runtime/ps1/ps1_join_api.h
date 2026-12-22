/* SPDX-License-Identifier: GPL-3.0-or-later */
/* ps1_join_api.h: what the family's own code calls in the patched core (ps1_join.h). */
#ifndef RECOMPARCH_PS1_JOIN_API_H
#define RECOMPARCH_PS1_JOIN_API_H

#include "ps1_bus.h"

/* Asked before every instruction or function the dispatcher starts: 1 when it did the work itself (a system
 * call; it has set s->pc and s->cycles), 0 to let the program run. */
typedef int (*Ps1System)(MipsState* s);

int ps1_join_init(Ps1System system); /* once the core has its memory; `system` may be NULL */
void ps1_join_free(void);
int ps1_join_add(const MipsPiece* piece);
MipsState* ps1_join_state(void);
void ps1_join_written(uint32_t addr, uint32_t bytes); /* memory changed without the processor (DMA) */
void ps1_join_flush(void); /* FlushCache: nobody goes on with instructions that memory no longer holds */
void ps1_join_start(uint32_t pc);

#endif
