/* SPDX-License-Identifier: GPL-3.0-or-later */
/* What tools/build_rom_code.py adds to a Master System game's library (tools/library_cores/core_sms.py), for the family's test. */
#include "retro_mesen/sms_game.h"

#ifdef _WIN32
#define EXPORT __declspec(dllexport)
#else
#define EXPORT __attribute__((visibility("default")))
#endif

const SmsGame* sms_game(uint32_t abi);
EXPORT const SmsGame* recomp_sms_game(uint32_t abi) { return sms_game(abi); }
