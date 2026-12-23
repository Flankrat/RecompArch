/* SPDX-License-Identifier: MIT (cores/xbox/LICENSE) */
/* recomparch_xbox_fixes_check: two fixes of the toolkit that no picture shows, each with the switch on and
 * off (nv2a_console_fixes, patch 0021), on the toolkit's own files with stand-ins for the rest. No game.
 *
 * Patch 0023: a game's Direct3D raises a flag at each kickoff and spins until the graphics chip clears
 *   it. How many commands does the walk of a frame execute before it looks?
 * Patch 0024: when the sound chip's encode processor leaves reset, its program is loaded from the memory
 *   the game set up. DirectSound looks for a marker in it every frame, and without it resets the sound
 *   hardware and waits 10 ms.
 * (Patch 0022 is checked by recomparch_xbox_check on Windows, 0025 to 0029 by gpu/replay.) */
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "apu/apu_state.h"

static int s_failed;
static void check(int ok, const char *what)
{
    printf("%s  %s\n", ok ? "ok    " : "FAILED", what);
    if (!ok) s_failed = 1;
}

static void set_env(const char *name, const char *value)
{
#ifdef _WIN32
    _putenv_s(name, value);
#else
    setenv(name, value, 1);
#endif
}

/* ---------------------------------------------------------------- 0023 */
#define COMMANDS 2000u
int nv2a_console_fixes;                          /* (nv2a_pb_exec.c's) */
void nv2a_pb_scan(uint32_t put_phys);
void nv2a_pb_resync(uint32_t get_phys);
static uint32_t s_ring[COMMANDS * 2 + 16];       /* the console's memory at 0x80000000 */
static uint32_t s_executed, s_raised_at, s_worst;
static int s_raised;

ptrdiff_t xbox_GetMemoryOffset(void) { return (ptrdiff_t)((uintptr_t)s_ring - 0x80000000u); }
volatile uint32_t *xbox_Nv2aRegPtr(uint32_t offset) { (void)offset; return NULL; }
/* the game's side: as soon as its flag has been cleared it raises it again */
void nv2a_pb_exec_method(uint32_t subch, uint32_t method, uint32_t param)
{
    (void)subch; (void)method; (void)param;
    s_executed++;
    if (!s_raised) { s_raised = 1; s_raised_at = s_executed; }
}
int nv2a_pb_exec_constant_word(uint32_t method, uint32_t param) { (void)method; (void)param; return 0; }
void nv2a_pb_exec_report(void) {}
void nv2a_pb_exec_walk_begin(void) {}
static void answered(void)
{
    if (s_raised && s_executed - s_raised_at > s_worst) s_worst = s_executed - s_raised_at;
    s_raised = 0;
}
void xbox_Nv2aAckFlush(void) { answered(); }
void xbox_Nv2aAckBusyBits(void) { answered(); }

static uint32_t commands_until_answered(int fixes)
{
    uint32_t i;
    for (i = 0; i < COMMANDS; i++) { s_ring[2 * i] = 1u << 18 | 0x0100; s_ring[2 * i + 1] = 0; }  /* a method that does nothing */
    nv2a_console_fixes = fixes;
    s_executed = s_worst = 0;
    s_raised = 0;
    nv2a_pb_resync(0);
    nv2a_pb_scan(COMMANDS * 8);
    return s_worst;
}

static void kickoffs(void)
{
    uint32_t n;
    set_env("RECOMP_PB_EXEC", "1");
    n = commands_until_answered(1);
    check(s_executed == COMMANDS, "0023: every command is executed");
    printf("        with the fix a kickoff waits for %u more commands at most\n", (unsigned)n);
    check(n <= 1, "0023: a kickoff is answered at once");
    n = commands_until_answered(0);
    printf("        without it for %u\n", (unsigned)n);
    check(s_executed == COMMANDS && n >= 200, "0023: off, the walk looks as seldom as before");
}

/* ---------------------------------------------------------------- 0024 */
#define MARKER 0xCCCCCCu                         /* at word 6 of the program */
#define TABLE 0x1000u                            /* pages of the program, not one after the other in memory */
#define PAGE0 0x5000u
#define PAGE1 0x3000u
struct McpxApuDebug g_dbg;
void mcpx_apu_dsp_ep_window(void *window);
static uint32_t s_ram[0x8000 / 4], s_window[0x10000 / 4];
uint8_t *mcpx_apu_phys(uint64_t addr) { return (uint8_t *)s_ram + (addr & 0x7FFF); }
const char *mcpx_apu_phys_class(uint64_t addr) { (void)addr; return "test"; }

static uint32_t program_word(uint32_t i) { return i == 6 ? 0xAB000000u | MARKER : 0x12000000u + i * 5; }
static int program_loaded(void)
{
    uint32_t i;
    for (i = 0; i < 2048; i++)
        if (s_window[NV_PAPU_EPPMEM / 4 + i] != (program_word(i) & 0xFFFFFF)) return 0;
    return 1;
}
static int program_empty(void)
{
    uint32_t i;
    for (i = 0; i < 4096; i++) if (s_window[NV_PAPU_EPPMEM / 4 + i]) return 0;
    return 1;
}

static void encode_program(void)
{
    const uint32_t run = NV_PAPU_GPRST_GPRST | NV_PAPU_GPRST_GPDSPRST;
    MCPXAPUState *d = (MCPXAPUState *)calloc(1, sizeof *d);
    uint32_t i;
    if (!d) { check(0, "0024: memory"); return; }
    set_env("RECOMP_APU_DSP_ACK", "0");          /* (the other half of the poll: not looked at here) */
    d->ram_ptr = (uint8_t *)s_ram;
    d->regs[NV_PAPU_EPSADDR] = TABLE;
    for (i = 0; i < 2048; i++) s_ram[((i < 1024 ? PAGE0 : PAGE1) / 4) + i % 1024] = program_word(i);
    s_window[NV_PAPU_EPRST / 4] = run;
    s_ram[TABLE / 4] = PAGE0; s_ram[TABLE / 4 + 2] = PAGE1;
    mcpx_apu_dsp_ack_poll(d);
    check(program_empty(), "0024: off (the host names no memory), nothing is loaded");
    mcpx_apu_dsp_ep_window(s_window);
    s_window[NV_PAPU_EPRST / 4] = NV_PAPU_GPRST_GPRST;
    mcpx_apu_dsp_ack_poll(d);
    check(program_empty(), "0024: held in reset, nothing is loaded");
    s_window[NV_PAPU_EPRST / 4] = run;
    s_ram[TABLE / 4] = s_ram[TABLE / 4 + 2] = 0;
    mcpx_apu_dsp_ack_poll(d);
    check(program_empty(), "0024: nothing is loaded while the game hasn't said from where");
    s_ram[TABLE / 4] = PAGE0; s_ram[TABLE / 4 + 2] = PAGE1;
    mcpx_apu_dsp_ack_poll(d);
    check(s_window[NV_PAPU_EPPMEM / 4 + 6] == MARKER, "0024: DirectSound finds its marker");
    check(program_loaded(), "0024: all 2048 words are there, 24 bits each");
    s_window[NV_PAPU_EPPMEM / 4 + 6] = 1;
    mcpx_apu_dsp_ack_poll(d);
    check(s_window[NV_PAPU_EPPMEM / 4 + 6] == 1, "0024: it is loaded once, not at every look");
    s_window[NV_PAPU_EPRST / 4] = 0;
    mcpx_apu_dsp_ack_poll(d);
    s_window[NV_PAPU_EPRST / 4] = run;
    mcpx_apu_dsp_ack_poll(d);
    check(program_loaded(), "0024: and again after the next reset");
    free(d);
}

int main(void)
{
    kickoffs();
    encode_program();
    printf("console fixes: %s\n", s_failed ? "FAILED" : "all well");
    return s_failed;
}
