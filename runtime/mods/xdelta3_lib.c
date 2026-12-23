/* SPDX-License-Identifier: GPL-3.0-or-later
 * xdelta3 (cmake/mod_deps.cmake) as one file, with a limit on the memory one request may take.
 * A patch says itself how big its unpacked parts are, and xdelta3 asks for that much before it
 * reads them. Its windows are at most 64 MB, so no good patch comes near the limit here. Above it
 * the request fails and xdelta3 ends with its "out of memory" error (patch_apply.cpp: the patch
 * can't be applied). */
#include <stddef.h>
#include <stdlib.h>
#include <string.h>

static void* RecompXdeltaAlloc(size_t size)
{
    return size <= ((size_t)512 << 20) ? malloc(size) : NULL;
}
#define malloc RecompXdeltaAlloc
#include "xdelta3.c"
