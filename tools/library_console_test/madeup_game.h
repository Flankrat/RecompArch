/* SPDX-License-Identifier: GPL-3.0-or-later */
/* What a made-up game's own library holds (core_madeup.py writes it): the game's one function, compiled. */
#ifndef RECOMP_MADEUP_GAME_H
#define RECOMP_MADEUP_GAME_H
#include <stdint.h>
typedef struct MadeupGame { uint32_t abi, seed; uint32_t (*step)(uint32_t); } MadeupGame;
#ifdef __cplusplus
extern "C"
#endif
const MadeupGame* madeup_game(void);
#endif
