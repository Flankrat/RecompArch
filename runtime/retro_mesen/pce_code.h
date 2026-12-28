/* SPDX-License-Identifier: GPL-3.0-or-later */
/* How recompiled TurboGrafx-16 code (tools/pce/recompile.py) reaches the console that runs it: include this and then the
 * recompiled file. The code lies in a library of its own; it calls the console through the functions its Huc6280's `user`
 * begins with. The console: pce_machine.h. */
#ifndef RECOMPARCH_PCE_CODE_H
#define RECOMPARCH_PCE_CODE_H

#include "huc6280/huc6280_state.h"

enum /* PceCodeBus::set: what */
{
    PCE_SET_VDC = 0,     /* + 0, 2 or 3: ST0, ST1, ST2 */
    PCE_SET_SPEED = 4,   /* 1: fast */
    PCE_SET_MAP = 0x100  /* + which of the eight, one bit each; the value is the bank */
};

typedef struct PceCodeBus
{
    uint32_t (*read)(Huc6280* c, uint32_t addr); /* one cycle, as the write */
    void (*write)(Huc6280* c, uint32_t addr, uint32_t value);
    void (*idle)(Huc6280* c, uint32_t cycles);
    void (*known)(Huc6280* c, uint32_t addr, uint32_t bytes);
    void (*set)(Huc6280* c, uint32_t what, uint32_t value);
    uint32_t (*map)(Huc6280* c, uint32_t which);
} PceCodeBus;

#ifdef PCE_CODE /* a file of recompiled code */
#define PCE_BUS(c) ((const PceCodeBus*)(c)->user)
#define HUC6280_RD(c, a) (PCE_BUS(c)->read(c, a))
#define HUC6280_WR(c, a, v) (PCE_BUS(c)->write(c, a, v))
#define HUC6280_IDLE(c, n) (PCE_BUS(c)->idle(c, n))
#define HUC6280_KNOWN(c, a, n) (PCE_BUS(c)->known(c, a, n))
#define HUC6280_VDC(c, reg, v) (PCE_BUS(c)->set(c, PCE_SET_VDC + (reg), v))
#define HUC6280_SPEED(c, fast) (PCE_BUS(c)->set(c, PCE_SET_SPEED, fast))
#define HUC6280_TAM(c, which, v) (PCE_BUS(c)->set(c, PCE_SET_MAP + (which), v))
#define HUC6280_TMA(c, which) (PCE_BUS(c)->map(c, which))
#include "huc6280/huc6280_blocks.h"
#endif
#endif
