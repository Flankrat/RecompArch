/* SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Tests for snes_boot.c: a game's side of the conversation, written here.
 * Build: cc -std=c11 -Wall -Wextra snes_boot.c snes_boot_test.c -o t && ./t
 */
#include "snes_boot.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define RAM_SIZE 65536u
#define PATIENCE 64 /* looks the game's side waits for an answer */
#define LOG_SIZE 64

static int failures, checks;
#define CHECK(c) do { checks++; if (!(c)) { failures++; \
    if (failures < 20) printf("FAILED line %d: %s\n", __LINE__, #c); } } while (0)

enum { BYTE_FIRST, NUMBER_FIRST };

typedef struct {
    SnesBoot boot;
    SnesBootStart start;
    uint8_t in[4], out[4];
    uint8_t *ram;      /* its own allocation, so the checkers see any overrun */
    uint8_t *expected; /* what ram must be */
    unsigned stores;   /* register stores seen, and the first of them */
    uint16_t store_address[LOG_SIZE];
    uint8_t store_value[LOG_SIZE];
    uint8_t echo_at_store; /* outgoing port 0 while the last one ran */
    uint8_t number;    /* last number the game used */
    int order;         /* which port of a number and byte pair goes first */
    int slowness;      /* extra looks between any two port writes */
    int result;        /* last value of snes_boot_step */
} Machine;

/* The machine's own register store: 00F1 clears the incoming ports here, and
 * 00F4 to 00F7 are the outgoing ports. */
static void store_register(void *user, uint16_t address, uint8_t value)
{
    Machine *m = user;
    CHECK(address >= 0xF0 && address <= 0xFF);
    m->echo_at_store = m->out[0];
    if (m->stores < LOG_SIZE) {
        m->store_address[m->stores] = address;
        m->store_value[m->stores] = value;
    }
    m->stores++;
    if (address == 0xF1)
        memset(m->in, 0, 4);
    if (address >= 0xF4 && address <= 0xF7)
        m->out[address - 0xF4] = value;
}

static SnesBootMachine links(Machine *m)
{
    SnesBootMachine l = {m->in, m->out, m->ram, store_register, m};
    return l;
}

static void begin(Machine *m, SnesBootReason reason)
{
    SnesBootMachine l = links(m);
    snes_boot_begin(&m->boot, &l, reason);
    memset(m->expected, 0, 0xF0);
    m->result = -1;
}

static void look(Machine *m, int times)
{
    SnesBootMachine l = links(m);
    while (times-- > 0) {
        unsigned cost = 0;
        m->result = snes_boot_step(&m->boot, &l, &m->start, &cost);
        CHECK(cost == 12);
    }
}

static void power_on(Machine *m)
{
    memset(m, 0, sizeof *m);
    m->ram = malloc(RAM_SIZE);
    m->expected = malloc(RAM_SIZE);
    if (!m->ram || !m->expected)
        abort();
    memset(m->ram, 0x5E, RAM_SIZE);
    memset(m->expected, 0x5E, RAM_SIZE);
    memset(m->in, 0xCC, 4); /* left from before the reset */
    memset(m->out, 0x99, 4);
    begin(m, SNES_BOOT_RESET);
}

static void power_off(Machine *m)
{
    CHECK(memcmp(m->ram, m->expected, RAM_SIZE) == 0);
    free(m->ram);
    free(m->expected);
}

static void put(Machine *m, int port, unsigned value)
{
    m->in[port] = (uint8_t)value;
    look(m, m->slowness);
}

static int wait_port0(Machine *m, uint8_t value)
{
    for (int i = 0; i < PATIENCE; i++) {
        look(m, 1);
        if (m->out[0] == value)
            return 1;
    }
    return 0;
}

static int wait_ready(Machine *m)
{
    return wait_port0(m, 0xAA) && m->out[1] == 0xBB;
}

static void request(Machine *m, unsigned address, unsigned kind, unsigned number)
{
    put(m, 3, address >> 8);
    put(m, 2, address);
    put(m, 1, kind);
    put(m, 0, number);
    m->number = (uint8_t)number;
    CHECK(wait_port0(m, m->number));
}

/* The next request is the last number plus a step, in 8 bits, stepping past 0. */
static unsigned next_request(const Machine *m, unsigned step)
{
    uint8_t n = (uint8_t)(m->number + step);
    return n ? n : 1u;
}

static void send_byte(Machine *m, unsigned index, uint8_t value)
{
    if (m->order == NUMBER_FIRST) {
        m->in[0] = (uint8_t)index;
        look(m, 1); /* a look falls between the halves of a 16-bit store */
        m->in[1] = value;
    } else {
        put(m, 1, value);
        put(m, 0, index);
    }
    m->number = (uint8_t)index;
}

static void send_block(Machine *m, unsigned address, unsigned length, unsigned seed)
{
    unsigned lost = 0;
    for (unsigned i = 0; i < length; i++) {
        uint8_t value = (uint8_t)(seed + i * 7 + (i >> 8) * 31);
        unsigned spot = (address + i) & 0xFFFF;
        send_byte(m, i, value);
        lost += !wait_port0(m, m->number);
        if (spot < 0xF0 || spot > 0xFF)
            m->expected[spot] = value;
        lost += m->result != -1;
    }
    CHECK(lost == 0);
}

static void launch(Machine *m, unsigned address, unsigned number)
{
    CHECK(m->result == -1);
    memset(&m->start, 0x33, sizeof m->start);
    request(m, address, 0, number);
    CHECK(m->result == (int)address && m->start.pc == address);
    CHECK(m->start.sp == 0xEF && m->start.flags == 0);
    CHECK(m->start.a == 0 && m->start.x == 0 && m->start.y == 0);
}

static void test_one_block(unsigned address, unsigned length, int order, int slowness)
{
    Machine m;
    power_on(&m);
    m.order = order;
    m.slowness = slowness;
    CHECK(wait_ready(&m));
    request(&m, address, 1, 0xCC);
    send_block(&m, address, length, length);
    launch(&m, address, next_request(&m, 2));
    power_off(&m);
}

static void test_several_blocks(void)
{
    static const unsigned at[] = {0x0200, 0x12F0, 0x8000, 0x0400, 0xFFC0};
    static const unsigned len[] = {3, 40, 700, 255, 64};
    Machine m;
    for (unsigned step = 2; step < 255; step += 11) {
        power_on(&m);
        CHECK(wait_ready(&m));
        for (unsigned b = 0; b < 5; b++) {
            request(&m, at[b], 1 + b * 60, b ? next_request(&m, step) : 0xCC);
            send_block(&m, at[b], len[b], b + step);
        }
        launch(&m, 0x1234, next_request(&m, step));
        power_off(&m);
    }
}

/* A public loader's rule, last number plus 34 in 8 bits: from every last
 * number, once into a further block and once into the start. */
static void test_requests_that_wrap(void)
{
    unsigned smaller = 0;
    for (unsigned length = 1; length <= 256; length++) {
        Machine m;
        power_on(&m);
        CHECK(wait_ready(&m));
        request(&m, 0x2000, 1, 0xCC);
        send_block(&m, 0x2000, length, 5);
        smaller += next_request(&m, 34) < m.number;
        request(&m, 0x6000, 1, next_request(&m, 34));
        send_block(&m, 0x6000, length, 6);
        launch(&m, 0x2000, next_request(&m, 34));
        CHECK(m.boot.zero_requests == 0);
        power_off(&m);
    }
    CHECK(smaller == 34);
}

static void test_same_request_number(void)
{
    Machine m;
    power_on(&m);
    CHECK(wait_ready(&m));
    request(&m, 0x0300, 1, 0xCC);
    send_block(&m, 0x0300, 5, 1);
    request(&m, 0x0500, 1, 0xCC);
    send_block(&m, 0x0500, 256, 2); /* last number FF: CC is a step back */
    launch(&m, 0x0300, 0xCC);
    power_off(&m);
}

static void test_empty_blocks(void)
{
    Machine m;
    power_on(&m);
    CHECK(wait_ready(&m));
    request(&m, 0x0300, 1, 0xCC);
    request(&m, 0x0400, 1, 0xCE);
    request(&m, 0x0500, 1, 0x02);
    send_block(&m, 0x0500, 4, 2);
    request(&m, 0x0600, 1, 0x50);
    launch(&m, 0x0500, 0x51); /* one higher is no byte before the first byte */
    power_off(&m);
}

static void test_start_without_block(void)
{
    Machine m;
    uint8_t shown[4];
    power_on(&m);
    CHECK(wait_ready(&m));
    launch(&m, 0xFFFF, 0xCC);
    memcpy(shown, m.out, 4);
    CHECK(shown[0] == 0xCC && shown[1] == 0xBB);
    for (int i = 0; i < 300; i++) { /* the game talks on: nothing may move */
        m.in[0] = (uint8_t)i;
        m.in[1] = 0x77;
        look(&m, 2);
        CHECK(m.result == 0xFFFF && memcmp(shown, m.out, 4) == 0);
    }
    power_off(&m);
}

static void test_greeting_waits(void)
{
    Machine m;
    power_on(&m);
    for (int n = 0; n < 256; n++) { /* no number but CC gets past the greeting */
        if (n == 0xCC)
            continue;
        m.in[0] = (uint8_t)n;
        m.in[1] = 1;
        look(&m, 3);
        CHECK(m.result == -1 && m.out[0] == 0xAA && m.out[1] == 0xBB);
    }
    launch(&m, 0x0700, 0xCC);
    power_off(&m);
}

/* Every last number against every following one. */
static void test_all_number_pairs(void)
{
    for (int last = 0; last < 256; last++) {
        Machine base;
        power_on(&base);
        CHECK(wait_ready(&base));
        request(&base, 0x2000, 1, 0xCC);
        send_block(&base, 0x2000, (unsigned)last + 1, 4);
        for (int n = 0; n < 256; n++) {
            Machine m = base; /* shares ram; a byte taken is put back below */
            unsigned spot = 0x2000u + (unsigned)last + 1;
            m.in[0] = (uint8_t)n;
            m.in[1] = 0;
            m.in[2] = 0x34;
            m.in[3] = 0x12;
            look(&m, 2);
            if (n == ((last + 1) & 0xFF)) {
                CHECK(m.result == -1 && m.out[0] == n && m.ram[spot] == 0);
                m.ram[spot] = 0x5E;
            } else if (n == last) {
                CHECK(m.result == -1 && m.out[0] == last);
            } else {
                CHECK(m.result == 0x1234 && m.out[0] == n);
                CHECK(m.boot.zero_requests == (uint32_t)(n == 0));
            }
        }
        power_off(&base);
    }
}

/* Numbered 0: a start works; a block's first byte is taken at once. */
static void test_request_numbered_zero(void)
{
    Machine m;
    power_on(&m);
    CHECK(wait_ready(&m));
    request(&m, 0x0300, 1, 0xCC);
    send_block(&m, 0x0300, 9, 1);
    launch(&m, 0x0300, 0);
    CHECK(m.boot.zero_requests == 1);
    begin(&m, SNES_BOOT_RETURN);
    CHECK(wait_ready(&m));
    request(&m, 0x0300, 1, 0xCC);
    send_block(&m, 0x0300, 9, 1);
    request(&m, 0x0900, 0x42, 0);
    look(&m, 10);
    CHECK(m.boot.zero_requests == 2); /* a return keeps the count */
    m.expected[0x0900] = 0x42;        /* once, not once per look */
    power_off(&m);
}

/* Two-byte blocks at 00F2: how games write sound registers without a program. */
static void test_register_pairs(void)
{
    Machine m;
    power_on(&m);
    CHECK(wait_ready(&m));
    for (unsigned i = 0; i < 20; i++) {
        request(&m, 0x00F2, 1, i ? next_request(&m, 34) : 0xCC);
        send_byte(&m, 0, (uint8_t)(0x10 + i));
        CHECK(wait_port0(&m, 0));
        CHECK(m.echo_at_store != 0); /* stored first, answered after */
        send_byte(&m, 1, (uint8_t)(0xE0 - i));
        CHECK(wait_port0(&m, 1));
    }
    CHECK(m.stores == 40);
    for (unsigned i = 0; i < 20; i++) {
        CHECK(m.store_address[2 * i] == 0xF2 && m.store_value[2 * i] == 0x10 + i);
        CHECK(m.store_address[2 * i + 1] == 0xF3 && m.store_value[2 * i + 1] == 0xE0 - i);
    }
    CHECK(m.boot.control_bytes == 0);
    power_off(&m);
}

/* A block over all sixteen registers and both edges. Its byte for 00F1 clears
 * the ports: the conversation must go on, also if the game is slow. */
static void test_register_block(void)
{
    for (int slowness = 0; slowness < 9; slowness += 4) {
        Machine m;
        power_on(&m);
        m.slowness = slowness;
        CHECK(wait_ready(&m));
        request(&m, 0x00EE, 1, 0xCC);
        send_block(&m, 0x00EE, 20, 0x60);
        CHECK(m.stores == 16 && m.boot.control_bytes == 2);
        for (unsigned i = 0; i < 16; i++)
            CHECK(m.store_address[i] == 0xF0 + i &&
                  m.store_value[i] == (uint8_t)(0x60 + (i + 2) * 7));
        CHECK(m.out[1] == m.store_value[5]); /* what the game put there stays */
        request(&m, 0x00F1, 1, next_request(&m, 34));
        send_block(&m, 0x00F1, 1, 0x80); /* its number is 0, as is the port */
        look(&m, 200);
        CHECK(m.result == -1 && m.stores == 17 && m.boot.control_bytes == 3);
        launch(&m, 0x0200, next_request(&m, 34));
        power_off(&m);
    }
}

static void test_begin_does_the_duties(void)
{
    for (int reason = SNES_BOOT_RESET; reason <= SNES_BOOT_RETURN; reason++) {
        Machine m;
        int kept = reason == SNES_BOOT_RETURN;
        power_on(&m);
        CHECK(wait_ready(&m));
        request(&m, 0x0010, 1, 0xCC);
        send_block(&m, 0x0010, 0xE1, 3); /* up to and with 00F0 */
        launch(&m, 0x0010, next_request(&m, 2));
        CHECK(m.ram[0x10] == 3 && m.boot.control_bytes == 1);
        memset(m.in, 0xCC, 4);
        m.out[0] = m.out[1] = m.out[2] = m.out[3] = 0x44;
        begin(&m, (SnesBootReason)reason);
        CHECK(m.in[0] == 0 && m.in[1] == 0 && m.in[2] == 0 && m.in[3] == 0);
        CHECK(m.out[0] == 0xAA && m.out[1] == 0xBB);
        CHECK(m.out[2] == (kept ? 0x44 : 0) && m.out[3] == (kept ? 0x44 : 0));
        CHECK(m.boot.control_bytes == (unsigned)kept);
        CHECK(m.ram[0xEF] == 0 && m.ram[0xF0] == 0x5E);
        look(&m, 50); /* the old CC must not start anything */
        CHECK(m.result == -1 && m.out[0] == 0xAA);
        power_off(&m);
    }
}

static void test_stops_half_way(void)
{
    Machine m;
    power_on(&m);
    CHECK(wait_ready(&m));
    request(&m, 0x3000, 1, 0xCC);
    send_block(&m, 0x3000, 100, 3);
    look(&m, 100000); /* the game has died; the caller keeps its turn */
    CHECK(m.result == -1 && m.out[0] == 99);
    power_off(&m);
}

/* Reset at each point of an upload, then a complete one. */
static void test_reset_in_the_middle(void)
{
    for (unsigned cut = 0; cut < 12; cut++) {
        Machine m;
        power_on(&m);
        CHECK(wait_ready(&m));
        if (cut > 0)
            request(&m, 0x4000, 1, 0xCC);
        if (cut > 1)
            send_block(&m, 0x4000, cut - 1, cut);
        begin(&m, SNES_BOOT_RESET);
        CHECK(wait_ready(&m));
        CHECK(m.result == -1);
        request(&m, 0x4100, 1, 0xCC);
        send_block(&m, 0x4100, 257, cut);
        launch(&m, 0x4100, next_request(&m, 3));
        power_off(&m);
    }
}

static void test_second_upload(void)
{
    Machine m;
    power_on(&m);
    for (unsigned round = 0; round < 3; round++) {
        if (round)
            begin(&m, SNES_BOOT_RETURN);
        CHECK(wait_ready(&m));
        request(&m, 0x0600 + round, 1, 0xCC);
        send_block(&m, 0x0600 + round, 600, round);
        launch(&m, 0x0600 + round, next_request(&m, 2));
    }
    power_off(&m);
}

static void test_save_state(void)
{
    Machine m, saved;
    power_on(&m);
    CHECK(wait_ready(&m));
    request(&m, 0x5000, 1, 0xCC);
    send_block(&m, 0x5000, 10, 1);
    saved = m; /* RAM does not change between here and the restore */
    launch(&m, 0x5000, next_request(&m, 2));
    m = saved;
    look(&m, 5);
    CHECK(m.result == -1 && m.out[0] == 9);
    launch(&m, 0x5001, 0x40);
    memset(&m.boot, 0xFF, sizeof m.boot); /* a damaged state greets again */
    m.in[0] = 0;
    CHECK(wait_ready(&m) && m.result == -1);
    launch(&m, 0x5002, 0xCC);
    power_off(&m);
}

/* Random writes: the checkers watch for overruns, this for impossible results. */
static void test_nonsense(void)
{
    uint32_t seed = 0x1357;
    Machine m;
    unsigned launches = 0;
    power_on(&m);
    for (long i = 0; i < 3000000; i++) {
        seed = seed * 1664525u + 1013904223u;
        uint32_t r = seed >> 8;
        if (r % 3 == 0)
            m.in[(r >> 4) & 3] = (uint8_t)(r >> 8);
        else if (r % 7 == 0)
            m.in[0] = (uint8_t)(m.out[0] + 1);
        else if (r % 101 == 0)
            m.in[0] = (r & 0x1000) ? 0xCC : 0;
        else if (r % 103 == 0)
            m.in[1] = 0; /* or a start would almost never come up */
        look(&m, 1);
        if (m.result < -1 || m.result > 0xFFFF)
            CHECK(m.result == -1); /* counted only when it goes wrong */
        if (m.result >= 0) {
            launches++;
            begin(&m, (r & 0x4000) ? SNES_BOOT_RESET : SNES_BOOT_RETURN);
        }
    }
    CHECK(launches > 100);
    memcpy(m.expected, m.ram, RAM_SIZE); /* any content is fine here */
    power_off(&m);
}

int main(void)
{
    static const unsigned lengths[] = {1, 2, 255, 256, 257, 5000};
    for (unsigned i = 0; i < sizeof lengths / sizeof *lengths; i++)
        for (int order = BYTE_FIRST; order <= NUMBER_FIRST; order++)
            for (int slowness = 0; slowness < 6; slowness += 5)
                test_one_block(0x0200, lengths[i], order, slowness);
    test_one_block(0x02FE, 5, BYTE_FIRST, 0);    /* crosses a page */
    test_one_block(0x7FFF, 300, BYTE_FIRST, 40); /* crosses two, slowly */
    test_one_block(0xFFF0, 40, BYTE_FIRST, 0);   /* runs over FFFF */
    test_one_block(0x0000, 65536, BYTE_FIRST, 0);
    test_several_blocks();
    test_requests_that_wrap();
    test_same_request_number();
    test_empty_blocks();
    test_start_without_block();
    test_greeting_waits();
    test_all_number_pairs();
    test_request_numbered_zero();
    test_register_pairs();
    test_register_block();
    test_begin_does_the_duties();
    test_stops_half_way();
    test_reset_in_the_middle();
    test_second_upload();
    test_save_state();
    test_nonsense();
    printf("%d checks, %d failed\n", checks, failures);
    return failures != 0;
}
