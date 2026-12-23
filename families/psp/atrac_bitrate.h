// SPDX-License-Identifier: GPL-3.0-or-later
// RecompArch: the bit rate of an ATRAC3 / ATRAC3+ stream, as sceAtracGetBitrate and the ATRAC context report it
// (in kbit/s). Our own unit, rewritten for M2 (lane psp-media, Dec 23 2026) by a writer who has not seen PPSSPP's
// bit-rate code, its sceAudiocodec or newer ATRAC context, nor any module of the system software.
//
// Public facts it rests on:
//   - An ATRAC3 frame holds 1024 samples per channel, an ATRAC3+ frame 2048 (FFmpeg's decoders, LGPL-2.1-or-later:
//     atrac3.c and atrac3plus.h give these frame lengths; the RIFF/WAVE files' own header says the same through
//     nAvgBytesPerSec = nBlockAlign x 44100 / samples per frame).
//   - PSP ATRAC files run at 44,100 samples a second.
//   - The codec numbers are PSPSDK's (pspaudiocodec.h, BSD): 0x1000 ATRAC3+, 0x1001 ATRAC3.
// So one frame of B bytes lasts samples/44100 seconds and the stream carries B x 8 x 44100 / samples bits a second.
//
// Rounding: to the nearest kbit/s (half up). That gives Sony's published ATRAC3 rates 66, 105 and 132 kbit/s for
// frames of 192, 304 and 384 bytes. NOT verified on a PSP: a real console might cut off the fraction instead
// (which would give 104 for 304-byte frames and 352 instead of 353 for 2048-byte ATRAC3+ frames). The exact rate in
// bits a second is kept separately (recomp_atrac_bits_per_second) so a test can compare it with what FFmpeg reads
// from the same file.
#pragma once

namespace recomp_atrac {

constexpr int kCodecAtrac3Plus = 0x1000;     // PSPSDK pspaudiocodec.h: PSP_CODEC_AT3PLUS
constexpr int kCodecAtrac3 = 0x1001;         // PSPSDK pspaudiocodec.h: PSP_CODEC_AT3
constexpr int kSampleRate = 44100;           // samples a second, every PSP ATRAC stream

// Samples per channel in one frame; 0 for anything that isn't ATRAC3 or ATRAC3+.
constexpr int SamplesPerFrame(int codecType) {
	return codecType == kCodecAtrac3 ? 1024 : codecType == kCodecAtrac3Plus ? 2048 : 0;
}

// B x 8 x 44100 / samples, rounded to the nearest whole number after dividing by 'unit' (1 = bits/s, 1000 = kbit/s).
// 64-bit arithmetic: even a frame size of 2^31 - 1 bytes stays far inside the range (about 7.6e14).
constexpr int RoundedRate(int codecType, int bytesPerFrame, long long unit) {
	const long long samples = SamplesPerFrame(codecType);
	if (samples == 0 || bytesPerFrame <= 0)
		return 0;     // not an ATRAC stream, or no frame size known yet: no rate
	const long long numerator = static_cast<long long>(bytesPerFrame) * 8 * kSampleRate;
	const long long denominator = samples * unit;
	return static_cast<int>((numerator + denominator / 2) / denominator);
}

}  // namespace recomp_atrac

// The rate in kbit/s, what a game reads back. codecType: 0x1000 / 0x1001; bytesPerFrame: the frame size of the stream
// (both channels together), as the file header or the low-level set-up gives it.
constexpr int recomp_atrac_bitrate(int codecType, int bytesPerFrame) {
	return recomp_atrac::RoundedRate(codecType, bytesPerFrame, 1000);
}

// The rate in bits a second, rounded to whole bits (for tests: FFmpeg reports this for a RIFF file).
constexpr int recomp_atrac_bits_per_second(int codecType, int bytesPerFrame) {
	return recomp_atrac::RoundedRate(codecType, bytesPerFrame, 1);
}

// Checked when compiled. ATRAC3 stereo frame sizes in use: 384 (132.3 kbit/s), 304 (104.7), 192 (66.2);
// ATRAC3+: 2048 bytes = 352.8 kbit/s exactly (44,100 bytes a second), 376 bytes = 64.8 kbit/s.
static_assert(recomp_atrac_bitrate(recomp_atrac::kCodecAtrac3, 384) == 132, "ATRAC3 384-byte frames: 132 kbit/s");
static_assert(recomp_atrac_bitrate(recomp_atrac::kCodecAtrac3, 304) == 105, "ATRAC3 304-byte frames: 105 kbit/s (104.74 rounded)");
static_assert(recomp_atrac_bitrate(recomp_atrac::kCodecAtrac3, 192) == 66, "ATRAC3 192-byte frames: 66 kbit/s");
static_assert(recomp_atrac_bitrate(recomp_atrac::kCodecAtrac3Plus, 2048) == 353, "ATRAC3+ 2048-byte frames: 353 kbit/s (352.8 rounded)");
static_assert(recomp_atrac_bitrate(recomp_atrac::kCodecAtrac3Plus, 376) == 65, "ATRAC3+ 376-byte frames: 65 kbit/s (64.77 rounded)");
static_assert(recomp_atrac_bits_per_second(recomp_atrac::kCodecAtrac3Plus, 2048) == 352800, "exact: 2048 x 8 x 44100 / 2048");
static_assert(recomp_atrac_bits_per_second(recomp_atrac::kCodecAtrac3, 384) == 132300, "exact: 384 x 8 x 44100 / 1024");
static_assert(recomp_atrac_bitrate(0x1002, 384) == 0 && recomp_atrac_bitrate(recomp_atrac::kCodecAtrac3, 0) == 0 &&
	recomp_atrac_bitrate(recomp_atrac::kCodecAtrac3, -8) == 0, "MP3 / AAC / no frame size: 0");
static_assert(recomp_atrac_bitrate(recomp_atrac::kCodecAtrac3Plus, 0x7FFFFFFF) > 0, "no overflow at the largest frame size");
