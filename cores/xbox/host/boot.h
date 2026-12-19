// SPDX-License-Identifier: MIT (cores/xbox/LICENSE)
/* The boot of an original Xbox game (boot.c), in two halves, for the game's own program
 * (main.c) and its console family library (family.c, inside RecompArch's program). */
#ifndef RECOMPARCH_XBOX_BOOT_H
#define RECOMPARCH_XBOX_BOOT_H

#define RA_XBOX_BOOT_OK 0
#define RA_XBOX_BOOT_NO_XBE 1    /* no readable default.xbe in the game's folder */
#define RA_XBOX_BOOT_NO_MEMORY 2 /* the Xbox's memory layout could not be set up */

/* First half: installs the crash handler that turns trapped hardware-register accesses into
 * the emulated chips' work (and passes every other fault on to the next handler), reads
 * <game_dir>\default.xbe, chooses the runtime's switches from the XBE's own sections, and
 * reserves the guest's memory. load_symbols: also set up dbghelp for the crash lines (the
 * program does; inside RecompArch's program its own crash handler owns dbghelp). */
int ra_xbox_boot_load(const char *game_dir, int load_symbols);

/* Second half: the APU, the USB controller, the kernel, the file paths (save_dir: where the
 * game's saves go; NULL: xboxrecomp's default, %LOCALAPPDATA%\xboxrecomp), then the game's
 * entry point on this thread. Returns only if the game returns (it normally never does). */
int ra_xbox_boot_run(const char *save_dir);

/* The game's folder as ra_xbox_boot_load took it */
const char *ra_xbox_boot_game_dir(void);
/* Writes the indirect-call feedback now (icall_targets.dump next to default.xbe) */
void ra_xbox_boot_icall_dump(void);

#endif
