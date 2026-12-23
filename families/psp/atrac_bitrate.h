// SPDX-License-Identifier: GPL-3.0-or-later
// RecompArch: the bit rate an ATRAC3 / ATRAC3+ stream reports to a game (sceAtracGetBitrate), our own.
// PPSSPP's formula is not used (tools/psp/ppsspp_cuts.py cuts it everywhere): ours is the plain physical
// rate from public format facts: a frame of `bytesPerFrame` bytes holds 1024 samples (ATRAC3) or 2048
// samples (ATRAC3+) at 44,100 samples per second, so
//     kbit/s = bytesPerFrame * 8 * 44100 / samplesPerFrame / 1000, rounded to the nearest whole number.
// NOT verified on a PSP: how the console rounds is unknown until a test on hardware exists.
#pragma once

// codecType: PSPSDK's numbers (pspaudiocodec.h, BSD): 0x1000 = ATRAC3+, 0x1001 = ATRAC3
inline int recomp_atrac_bitrate(int codecType, int bytesPerFrame) {
	if (bytesPerFrame <= 0)
		return 0;
	const long long samplesPerFrame = codecType == 0x1000 ? 2048 : 1024;
	const long long bitsPerSecond = (long long)bytesPerFrame * 8 * 44100;
	// (bitsPerSecond / samplesPerFrame / 1000, rounded half up)
	return (int)((bitsPerSecond + samplesPerFrame * 500) / (samplesPerFrame * 1000));
}
