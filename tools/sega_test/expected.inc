/* SPDX-License-Identifier: GPL-3.0-or-later */
/* What genesis.bin works out, by BlastEm with its OWN processors (libretro/blastem b910633a, built with
 * NEW_CORE and NEW_Z80; Dec 22 2026): the 68000's checksum and the Z80's, after these frames. All 300
 * frames were compared then, and all were the same as RecompArch's.
 *
 * Its pictures are NOT the same, and can't be: its 68000 reads one word ahead instead of two, starts
 * 16 cycles sooner after a reset, takes an interrupt in 10 cycles fewer and times a few instructions
 * differently (tools/m68k_test checks all of these against published numbers), so the line interrupts
 * change the colours a few pixels elsewhere. The pictures below are our own, kept so that a change is
 * noticed; `recomparch_sega_test <frame> <file.ppm>` writes one to look at. */
static const Expected expected[] = {
    {19, 0x3F51F4A2, 0x077C},
    {39, 0x54FC5124, 0xD785},
    {59, 0x9F1B26A2, 0x3016},
    {79, 0xB1FD09E2, 0x8A20},
    {99, 0x6623497D, 0x8ECF},
    {119, 0x86F405E9, 0x3244},
    {139, 0x36204923, 0xCCAF},
    {159, 0x65E0FE2B, 0xCDF4},
    {179, 0x48A3FE0A, 0xED77},
    {199, 0xB6E6906D, 0x55DA},
    {219, 0x68E747DD, 0x29AE},
    {239, 0xF0DA1064, 0xE4BA},
    {259, 0x53227E05, 0xEBDC},
    {279, 0xD9BD04E0, 0x5356},
    {299, 0x82977E01, 0x8A5A},
};
static const uint64_t expected_pictures[] = {
    0xaaf046c3fff44131ull,
    0x27c902b528904530ull,
    0x0d35211c9181fe42ull,
    0xd46f8db4fdcf4f24ull,
    0x4d2584f42f03c645ull,
    0x089dc4ab5a08f854ull,
    0x3110ab749cc9e786ull,
    0x4d4b8c34452ca580ull,
    0xf2299148b422b8e4ull,
    0x6f0d0f8cae247e34ull,
    0x67e9f8c8b7c4fd28ull,
    0x7c40cbb91b3cb620ull,
    0xea749fe25e716e66ull,
    0x005af7ef50816a75ull,
    0xea48c11f18d9fc31ull,
};
