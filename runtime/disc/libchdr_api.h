// SPDX-License-Identifier: GPL-3.0-or-later
// What runtime/disc uses of libchdr (cmake/disc.cmake downloads it) and of the inflater inside it.
#pragma once

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#include <libchdr/chd.h>

// Unpacks one raw deflate stream; what follows it is ignored. How many bytes came out, 0 when it is damaged
// or doesn't fit into `room`.
size_t discs_inflate(uint8_t* out, size_t room, const uint8_t* in, size_t n);

#ifdef __cplusplus
}
#endif
