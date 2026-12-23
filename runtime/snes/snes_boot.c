/* SPDX-License-Identifier: GPL-3.0-or-later
 *
 * RecompArch: the SNES sound processor's power-on conversation with the game.
 * See DESIGN.md for the reasons behind each choice.
 */
#include "snes_boot.h"

#include <string.h>

enum { PHASE_GREETING, PHASE_LOADING, PHASE_LAUNCHED };

enum {
    GREETING_PORT0 = 0xAA,
    GREETING_PORT1 = 0xBB,
    FIRST_REQUEST = 0xCC,
    CLEARED_RAM = 0xF0, /* 0000 to 00EF */
    START_STACK = 0xEF
};

static void greet(SnesBoot *boot, const SnesBootMachine *machine)
{
    boot->phase = PHASE_GREETING;
    boot->have_seen = 0;
    machine->outgoing[0] = GREETING_PORT0;
    machine->outgoing[1] = GREETING_PORT1;
}

void snes_boot_begin(SnesBoot *boot, const SnesBootMachine *machine,
                     SnesBootReason reason)
{
    if (reason == SNES_BOOT_RESET) {
        memset(boot, 0, sizeof *boot);
        machine->outgoing[2] = 0;
        machine->outgoing[3] = 0;
    }
    memset(machine->incoming, 0, 4);
    memset(machine->ram, 0, CLEARED_RAM);
    greet(boot, machine);
}

/* A game may write number and byte with one 16-bit store, number first. Acting
 * only on values that two looks in a row agree on keeps such pairs together. */
static int ports_settled(SnesBoot *boot, const uint8_t *incoming)
{
    if (boot->have_seen && memcmp(boot->seen, incoming, 4) == 0)
        return 1;
    memcpy(boot->seen, incoming, 4);
    boot->have_seen = 1;
    return 0;
}

static void answer(SnesBoot *boot, const SnesBootMachine *machine, uint8_t number)
{
    boot->answered = number;
    machine->outgoing[0] = number;
}

static void take_request(SnesBoot *boot, const SnesBootMachine *machine)
{
    const uint8_t *in = machine->incoming;

    if (in[0] == 0)
        boot->zero_requests++;
    boot->address = (uint16_t)(in[2] | (in[3] << 8));
    boot->block_used = 0;
    boot->idle = in[0];
    boot->phase = in[1] ? PHASE_LOADING : PHASE_LAUNCHED;
    answer(boot, machine, in[0]);
}

static void take_byte(SnesBoot *boot, const SnesBootMachine *machine)
{
    uint8_t number = machine->incoming[0];
    uint8_t value = machine->incoming[1];
    uint16_t address = boot->address;

    if ((address & 0xFFF0) == 0x00F0) {
        if (address <= 0x00F1)
            boot->control_bytes++;
        machine->store_register(machine->user, address, value);
    } else {
        machine->ram[address] = value;
    }
    /* Read again: a store to 00F1 may just have cleared the port, and that
     * must not pass for something the game wrote. */
    boot->idle = machine->incoming[0];
    boot->address = (uint16_t)(address + 1); /* FFFF is followed by 0000 */
    boot->block_used = 1;
    answer(boot, machine, number);
}

static void look_while_loading(SnesBoot *boot, const SnesBootMachine *machine)
{
    uint8_t number = machine->incoming[0];
    uint8_t next = boot->block_used ? (uint8_t)(boot->answered + 1) : 0;

    if (number == next)
        take_byte(boot, machine);
    else if (number != boot->idle)
        take_request(boot, machine);
}

int snes_boot_step(SnesBoot *boot, const SnesBootMachine *machine,
                   SnesBootStart *start, unsigned *cost)
{
    *cost = SNES_BOOT_LOOK_CYCLES;

    if (boot->phase > PHASE_LAUNCHED) /* damaged save state */
        greet(boot, machine);

    if (boot->phase != PHASE_LAUNCHED && ports_settled(boot, machine->incoming)) {
        if (boot->phase == PHASE_LOADING)
            look_while_loading(boot, machine);
        else if (machine->incoming[0] == FIRST_REQUEST)
            take_request(boot, machine);
    }

    if (boot->phase != PHASE_LAUNCHED)
        return -1;
    memset(start, 0, sizeof *start);
    start->pc = boot->address;
    start->sp = START_STACK;
    return boot->address;
}
