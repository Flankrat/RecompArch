// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// A game's library is built without a C++ library (../glue.cpp); shared headers ask for this name
#include <stddef.h>

extern "C"
{
void* memcpy(void* to, const void* from, size_t n);
void* memmove(void* to, const void* from, size_t n);
void* memset(void* to, int value, size_t n);
}
