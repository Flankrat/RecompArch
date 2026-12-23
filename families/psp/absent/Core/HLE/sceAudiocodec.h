// SPDX-License-Identifier: GPL-3.0-or-later
// RecompArch: stands in for a part of PPSSPP that is not used here (tools/psp/ppsspp_cuts.py): the names the
// rest of PPSSPP mentions. Written without looking at PPSSPP's sceAudiocodec files (lane psp-media, Dec 23 2026);
// the library behind the four functions at the end is our own clean-room unit A (families/psp/audiocodec*.cpp).
#pragma once
#include "Common/CommonTypes.h"
class PointerWrap;
// (the numbers are PSPSDK's, pspaudiocodec.h, BSD)
enum PSPAudioType { PSP_CODEC_AT3PLUS = 0x1000, PSP_CODEC_AT3 = 0x1001, PSP_CODEC_MP3 = 0x1002, PSP_CODEC_AAC = 0x1003 };
// The decoder's state block that sits at the start of each ATRAC context in the game's memory. Only its size is
// ours to know (128 bytes, the room AtracBase.h's context gives it); PPSSPP's older ATRAC context, the one used
// here, keeps its own state outside the console's memory, so nothing in this block is read or written by us.
struct SceAudiocodecCodec {
	u8 opaque[128];
};
static_assert(sizeof(SceAudiocodecCodec) == 128, "the ATRAC context gives the codec block 128 bytes");
// Whether an ATRAC3 stream set up without a file header (sceAtracLowLevelInitDecoder) uses joint stereo. Ours,
// from public ATRAC3 facts: the two 132 kbit/s-and-up modes code both channels apart (192 bytes and more per
// channel and frame), the lower-rate stereo modes code them jointly. NOT verified on a PSP.
constexpr bool IsAtrac3StreamJointStereo(int codecType, int bytesPerFrame, int channels) {
	return codecType == PSP_CODEC_AT3 && channels == 2 && bytesPerFrame < 384;
}
// The stereo frame sizes in use: 384 (132 kbit/s, channels apart), 304 (105 kbit/s) and 192 (66 kbit/s, both joint).
// Checked when compiled: tools/psp/atrac_compare.sh only has test files of 384 and 192 bytes, none of 304.
static_assert(!IsAtrac3StreamJointStereo(PSP_CODEC_AT3, 384, 2) && IsAtrac3StreamJointStereo(PSP_CODEC_AT3, 304, 2) &&
	IsAtrac3StreamJointStereo(PSP_CODEC_AT3, 192, 2), "ATRAC3 joint stereo below 384 bytes per frame");
static_assert(!IsAtrac3StreamJointStereo(PSP_CODEC_AT3, 192, 1) && !IsAtrac3StreamJointStereo(PSP_CODEC_AT3PLUS, 192, 2), "mono / ATRAC3+: never");
// The library itself is ours (unit A, psp/audiocodec): families/psp/audiocodec.cpp decodes, audiocodec_hle.cpp gives
// these four to the rest of PPSSPP (start, stop, the game-facing function table, save states).
void __AudioCodecInit();
void __AudioCodecShutdown();
void Register_sceAudiocodec();
void __sceAudiocodecDoState(PointerWrap &p);
