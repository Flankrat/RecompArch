/* SPDX-License-Identifier: GPL-3.0-or-later */
/* How recompiled Master System, Game Gear and SG-1000 code (tools/sms/recompile.py) reaches the console that runs it: include this
 * and then the recompiled file. The code lies in a library of its own; it calls the console through the functions its Z80's `user`
 * begins with. The console: sms_machine.h. */
#ifndef RECOMPARCH_SMS_CODE_H
#define RECOMPARCH_SMS_CODE_H

#include "z80/z80_state.h"

typedef struct SmsCodeBus /* `cycles`: how long the access takes; the caller counts them in Z80::cycles afterwards */
{
    uint32_t (*read)(Z80* c, uint32_t addr, uint32_t cycles);
    void (*known)(Z80* c, uint32_t addr, uint32_t cycles); /* a byte of the program whose value is known */
    void (*write)(Z80* c, uint32_t addr, uint32_t value);
    uint32_t (*in)(Z80* c, uint32_t port);
    void (*out)(Z80* c, uint32_t port, uint32_t value);
    void (*idle)(Z80* c, uint32_t cycles);
} SmsCodeBus;

#ifdef SMS_CODE /* a file of recompiled code */
#define SMS_BUS(c) ((const SmsCodeBus*)(c)->user)
#define Z80_FETCH(c, a) (SMS_BUS(c)->read(c, a, 4))
#define Z80_FETCH_TIME(c, a) (SMS_BUS(c)->known(c, a, 4))
#define Z80_RD(c, a) (SMS_BUS(c)->read(c, a, 3))
#define Z80_RD_TIME(c, a) (SMS_BUS(c)->known(c, a, 3))
#define Z80_WR(c, a, v) (SMS_BUS(c)->write(c, a, v))
#define Z80_IN(c, p) (SMS_BUS(c)->in(c, p))
#define Z80_OUT(c, p, v) (SMS_BUS(c)->out(c, p, v))
#define Z80_IDLE(c, n) (SMS_BUS(c)->idle(c, n))
#include "z80/z80_blocks.h"
#endif
#endif
