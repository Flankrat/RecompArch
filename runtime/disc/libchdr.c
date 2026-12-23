// SPDX-License-Identifier: GPL-3.0-or-later
// libchdr and what it brings along (LZMA, miniz, zstd's decoder, dr_flac) as one object, through its own unity.c.
// The program has other copies of some of these (zstd inside nod), and two definitions of one name don't
// link, so libchdr_names.h gives everything in here a name of its own first.
#include <stddef.h>

// (zstd undefines this macro and then defines the function; declared static first, it stays inside this file)
static unsigned ZSTD_isError(size_t code);

#include "libchdr_names.h"

#include "unity.c"

#include "libchdr_api.h"

size_t discs_inflate(uint8_t* out, size_t room, const uint8_t* in, size_t n)
{
    const size_t got = tinfl_decompress_mem_to_mem(out, room, in, n, 0);
    return got == TINFL_DECOMPRESS_MEM_TO_MEM_FAILED ? 0 : got;
}
