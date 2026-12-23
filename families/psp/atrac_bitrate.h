// SPDX-License-Identifier: GPL-3.0-or-later
// RecompArch: the bit rate an ATRAC3 / ATRAC3+ stream reports to a game (sceAtracGetBitrate), our own.
// PPSSPP's formula is not used (tools/psp/ppsspp_cuts.py cuts it everywhere): ours is the plain physical
// rate from public format facts: a frame of `bytesPerFrame` bytes holds 1024 samples (ATRAC3) or 2048
// samples (ATRAC3+) at 44,100 samples per second, so
//     kbit/s = bytesPerFrame * 8 * 44100 / samplesPerFrame / 1000, rounded to the nearest whole number.
// NOT verified on a PSP: how the console rounds is unknown until a test on hardware exists.
#pragma once

// codecType: PSPSDK's numbers (pspaudiocodec.h, BSD): 0x1000 = ATRAC3+, 0x1001 = ATRAC3
constexpr int recomp_atrac_bitrate(int codecType, int bytesPerFrame) {
	if (bytesPerFrame <= 0)
		return 0;
	const long long samplesPerFrame = codecType == 0x1000 ? 2048 : 1024;
	const long long bitsPerSecond = (long long)bytesPerFrame * 8 * 44100;
	// (bitsPerSecond / samplesPerFrame / 1000, rounded half up)
	return (int)((bitsPerSecond + samplesPerFrame * 500) / (samplesPerFrame * 1000));
}

// The rates the usual frame sizes give (ATRAC3 LP2 / LP4-105 / LP4-66, ATRAC3+ 2048 bytes); checked when compiled, so a
// change to the formula or its rounding can't go unnoticed (without rounding, 353 would be 352 and 105 would be 104).
static_assert(recomp_atrac_bitrate(0x1001, 384) == 132, "ATRAC3 LP2");
static_assert(recomp_atrac_bitrate(0x1001, 304) == 105, "ATRAC3 105 kbit/s");
static_assert(recomp_atrac_bitrate(0x1001, 192) == 66, "ATRAC3 LP4");
static_assert(recomp_atrac_bitrate(0x1000, 2048) == 353, "ATRAC3+ 2048 bytes per frame");
static_assert(recomp_atrac_bitrate(0x1001, 0) == 0 && recomp_atrac_bitrate(0x1000, -1) == 0, "no frame size, no rate");
