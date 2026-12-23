// SPDX-License-Identifier: GPL-3.0-or-later
// The Wii SDK's SI library (SIBios.c) as games link it, for native_si.cpp's checks
// (cpu/code_shape.h). What varies: the bl targets, the library's blocks' addresses (a lis and the
// loads, stores and addi that use it) and the small-data offsets (r13). Two builds:
//   A: Brawl, Mario Kart Wii, Metroid Prime Trilogy (4 programs), Excite Truck, Super Paper Mario,
//      Black Knight, Zero Gravity
//   B: Xenoblade Chronicles, Donkey Kong Country Returns, Kirby's Epic Yarn, Skyward Sword (2
//      programs), Angry Birds Trilogy: the same code, a few instructions scheduled otherwise
//      (SIInterruptHandler words 226-227, __SITransfer 26-30, CompleteTransfer 68-128 and 178-179)
// The SI's registers at 0xCD006400; the Si block starts at its channel field (as the 2001-2002
// GameCube builds') and has one more word before the four types (they are at +24, not +20).
// SIInterruptHandler calls CompleteTransfer (its word 17) and does SIGetResponseRaw's work itself
// (words 123-171), its variables in the packets block: the inputs at +384, their flags at +416,
// the input's VI lines at +432, the RDST handlers at +448; the alarms at +192, 48 bytes each.
// SIInterruptHandler, shape 1 (251 words)
constexpr CodeShape kSiIrqWiiA(251,
    "4b 6h 10h 15-16h 17b 18h 37b 53b 59b 75h 81h 94-95h 102h 106h 110h 118b 123b 124-126h 130h 139b 150b 172h "
    "174h 246b", 0xf65c30430459dd65, 0x25e697d03a4d3160);
// SIInterruptHandler, shape 3 (251 words)
constexpr CodeShape kSiIrqWiiB(251,
    "4b 6h 10h 15-16h 17b 18h 37b 53b 59b 75h 81h 94-95h 102h 106h 110h 118b 123b 124-126h 130h 139b 150b 172h "
    "174h 246b", 0xa109b444e047ea02, 0xc44ad684a5797deb);
// __SITransfer, shape 1 (108 words)
constexpr CodeShape kSiTransferWiiA(108,
    "4b 11b 12-13h 16b 26h 30h 100b 103b", 0xc1e8be535e7d218b, 0x8b7f005c62203038);
// __SITransfer, shape 3 (108 words)
constexpr CodeShape kSiTransferWiiB(108,
    "4b 11b 12-13h 16b 27h 29h 100b 103b", 0x41cee43126aaa16e, 0xc113c075d2e5070d);
// CompleteTransfer, shape 0 (189 words)
constexpr CodeShape kSiCompleteWiiA(189,
    "5h 13h 16b 17-19h 21h 73-74h 148-149h 156h 158h 168b 169-172h 179-180h", 0xefdf8f02d6e1f553, 0x33b85fb712de79af);
// CompleteTransfer, shape 1 (189 words)
constexpr CodeShape kSiCompleteWiiB(189,
    "5h 13h 16b 17-19h 21h 73-74h 148-149h 156h 158h 168b 169-172h 178h 180h", 0x5b42ad84448f9500, 0x93790fc4d7326cac);
