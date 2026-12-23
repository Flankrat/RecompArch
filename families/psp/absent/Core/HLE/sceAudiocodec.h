// SPDX-License-Identifier: GPL-3.0-or-later
// RecompArch: stands in for a part of PPSSPP that is not used here (tools/psp/ppsspp_cuts.py): only
// the names the rest of PPSSPP mentions, and nothing behind them. Written without looking at PPSSPP's
// sceAudiocodec files (lane psp-media, Dec 23 2026).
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
inline bool IsAtrac3StreamJointStereo(int codecType, int bytesPerFrame, int channels) {
	return codecType == PSP_CODEC_AT3 && channels == 2 && bytesPerFrame < 384;
}
inline void __AudioCodecInit() {}
inline void __AudioCodecShutdown() {}
inline void Register_sceAudiocodec() {}
inline void __sceAudiocodecDoState(PointerWrap &) {}
