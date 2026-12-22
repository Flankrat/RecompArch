// SPDX-License-Identifier: GPL-3.0-or-later
// The GameCube SDK's EXI transfer functions (EXIBios.c) as games link them, for
// native_exi.cpp's checks (cpu/code_shape.h). What varies: the bl targets and Ecb's address (a lis
// and the addi after it). The builds ("shapes", toolbox fn_shapes.py):
//   0: 2003-2005 (Spider-Man 2, Thousand-Year Door, Rebel Strike, Pokemon XD, Call of Duty 1
//      and 2, TimeSplitters Future Perfect, Need for Speed Most Wanted, Batman Begins, ... 16)
//   2: 2001-2002 (Melee, Super Mario Sunshine, Star Fox Adventures, Animal Crossing, Clone Wars,
//      4x4 Evolution 2): the same code scheduled differently; EXISync without the console check
//   3/4: the first SDK (Pikmin, Luigi's Mansion, Rogue Leader): Ecb's entries 56 bytes, not 64;
//      EXISync's USB adapter check only for its first ID
//   (EXIDeselect 5: Melee's own scheduling of shape 2; EXISync 4: Melee's and 4x4's of shape 3)
// The word indices of the calls are the same in every GameCube build of a function (native_exi.cpp;
// the Wii SDK's builds at the end of this file have their own);
// Ecb's lis/addi are at the indices native_exi.cpp's shape list gives.
// EXIImm, shape 0 (151 words)
constexpr CodeShape kEXIImm0(151, "10-11h 13b 22b 33b 37b 141b", 0x966593339596c722, 0x481289b4cf4dfb3a);
// EXIImm, shape 2 (151 words)
constexpr CodeShape kEXIImm2(151, "5h 7h 13b 22b 33b 37b 141b", 0xb85f5bac0f0a6258, 0xec1b537554c1652f);
// EXIImm, shape 3 (151 words)
constexpr CodeShape kEXIImm3(151, "5h 7h 13b 22b 33b 37b 141b", 0xee790c0a5c01fe0c, 0xe3976eadeecda2a7);
// EXIDma, shape 0 (59 words)
constexpr CodeShape kEXIDma0(59, "10-11h 13b 22b 33b 37b 52b", 0x471397d6c515954d, 0x4a2e61819e0d58d6);
// EXIDma, shape 2 (59 words)
constexpr CodeShape kEXIDma2(59, "5h 7h 13b 22b 33b 37b 52b", 0xdae38a6582ee5fe7, 0x9c2767c0f7d30db3);
// EXIDma, shape 3 (59 words)
constexpr CodeShape kEXIDma3(59, "5h 7h 13b 22b 33b 37b 52b", 0x0a52ce77b695800f, 0x9a52470c523892a0);
// EXISelect, shape 0 (75 words)
constexpr CodeShape kEXISelect0(75, "8-9h 11b 24b 34b 63b 66b 68b", 0x2eb3b24be452998c, 0x5016ac1b5e093f20);
// EXISelect, shape 2 (75 words)
constexpr CodeShape kEXISelect2(75, "5h 7h 11b 24b 34b 63b 66b 68b", 0x2ea87268061b04ab, 0xffd1b65a5dacaa67);
// EXISelect, shape 4 (75 words)
constexpr CodeShape kEXISelect4(75, "5h 7h 11b 24b 34b 63b 66b 68b", 0xeb171ce91df1eb0e, 0x7bafd2e6dbc5ef50);
// EXIDeselect, shape 0 (68 words)
constexpr CodeShape kEXIDeselect0(68, "9-10h 12b 18b 41b 44b 46b 52b", 0x5eb0d7b09198ff25, 0xc16c15d6dc11562b);
// EXIDeselect, shape 2 (68 words)
constexpr CodeShape kEXIDeselect2(68, "5h 8h 12b 18b 41b 44b 46b 52b", 0x1fff4635a9318821, 0xc44fc9da185ef7d8);
// EXIDeselect, shape 4 (68 words)
constexpr CodeShape kEXIDeselect4(68, "5h 9h 12b 18b 41b 44b 46b 52b", 0x0be29fb8133b737a, 0x8f665a5b8c640d66);
// EXIDeselect, shape 5 (68 words)
constexpr CodeShape kEXIDeselect5(68, "5h 8h 12b 18b 41b 44b 46b 52b", 0xc2ac35af4501fa2b, 0x2ec3af10171591ed);
// EXISync, shape 0 (147 words)
constexpr CodeShape kEXISync0(147, "5-6h 17b 101b 104b 136b", 0x90d7ed9d78cfd769, 0x5cbe09fba4ab6f4d);
// EXISync, shape 2 (142 words)
constexpr CodeShape kEXISync2(142, "1h 4h 17b 101b 131b", 0x0043c7a9a5693d05, 0xb802b5cbfb322342);
// EXISync, shape 3 (130 words)
constexpr CodeShape kEXISync3(130, "4h 7h 17b 101b 119b", 0xd706aef593d23056, 0xef4bd36ef83c69a4);
// EXISync, shape 4 (130 words)
constexpr CodeShape kEXISync4(130, "1h 4h 17b 101b 119b", 0x51f6d8e56fc7903c, 0x33501e201cbaaae7);

// EXISync, shape 5 (142 words; the Ocarina of Time MultiPack disc at 80014fa0): shape 0 without
// its OSGetConsoleType check (five words fewer from word 104): words 5+6 Ecb's address, word 17
// OSDisableInterrupts, 101 __OSGetDIConfig, 131 OSRestoreInterrupts
constexpr CodeShape kEXISync5(142, "5-6h 17b 101b 131b", 0xc99a1cbfecdff6d5, 0x94680f1f929c841e);

// ---- The Wii SDK's builds (Dec 15 2026): the same EXIBios.c with its registers at 0xCD006800, Ecb[]
// addressed absolutely (lis/addi), the prologues through _savegpr/_restgpr. Two families:
//   A: Brawl, Mario Kart Wii, Metroid Prime Trilogy, Excite Truck, Super Paper Mario, Black Knight,
//      Zero Gravity (11 programs)
//   B: Xenoblade Chronicles, Donkey Kong Country Returns, Kirby's Epic Yarn, Skyward Sword, Angry
//      Birds Trilogy (6): EXIImm, EXIDma, EXISync and __EXIProbe the same code as A; EXISelect and
//      EXIDeselect with the channel test of their interrupt masking compiled otherwise
// The calls' word indices differ from the GameCube builds' (native_exi.cpp's shape list gives them).
// EXIImm, shape 1 (159 words)
constexpr CodeShape kEXIImmWii(159, "4b 11-12h 14b 23b 40b 151b 154b", 0x9fbe8f9fb1f9af94, 0x4f2ddb88a6524fa6);
// EXIDma, shape 1 (62 words)
constexpr CodeShape kEXIDmaWii(62, "4b 11-12h 14b 23b 40b 54b 57b", 0x9abb3fb2262b438d, 0x3b664bcd917e0317);
// EXISync, shape 1 (159 words)
constexpr CodeShape kEXISyncWii(159, "8-9h 19b 111b 114b 145b", 0xdf319e6957867f18, 0xdf70542cbc3801ff);
// EXISelect, shape 1 (76 words)
constexpr CodeShape kEXISelectWiiA(76,
    "4b 9-10h 12b 25b 35b 63b 66b 68b 71b", 0x436b31d982d84221, 0x9d84fce6d3f993c6);
// EXISelect, shape 3 (75 words)
constexpr CodeShape kEXISelectWiiB(75,
    "4b 9-10h 12b 25b 35b 62b 65b 67b 70b", 0xa84f721b22d356ab, 0xc85f3848f5301e9c);
// EXIDeselect, shape 1 (64 words)
constexpr CodeShape kEXIDeselectWiiA(64, "9-10h 12b 17b 39b 42b 44b 50b", 0x7a0c3a92718acdd5, 0xdf0662842fffc350);
// EXIDeselect, shape 2 (63 words)
constexpr CodeShape kEXIDeselectWiiB(63, "9-10h 12b 17b 38b 41b 43b 49b", 0xa80604d036b8dd2c, 0x8e8638ecf09466ee);
// __EXIProbe, shape 1 (96 words)
constexpr CodeShape kProbeWii(96, "9-10h 17b 40b 49b 52b 86b", 0x931b9a344354277a, 0x80bb49e2c5f4c3dd);
