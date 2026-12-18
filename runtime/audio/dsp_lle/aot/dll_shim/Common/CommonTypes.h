// Copyright 2026 Flankrat
// SPDX-License-Identifier: GPL-2.0-or-later
// The fully native mode's freestanding build of the DSP's instruction handlers (aot/dll_shim, in
// a game's library: no C++ library): Common/CommonTypes.h from clang's own headers.
#pragma once
#include <stddef.h>
#include <stdint.h>

using u8 = uint8_t;
using u16 = uint16_t;
using u32 = uint32_t;
using u64 = uint64_t;
using s8 = int8_t;
using s16 = int16_t;
using s32 = int32_t;
using s64 = int64_t;
