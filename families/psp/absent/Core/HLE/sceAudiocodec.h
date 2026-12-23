// SPDX-License-Identifier: GPL-3.0-or-later
// RecompArch: stands in for a part of PPSSPP that is not used here (tools/psp/ppsspp_cuts.py): only
// the names the rest of PPSSPP mentions, and nothing behind them.
#pragma once
#include "Common/CommonTypes.h"
class PointerWrap;
// (the numbers are PSPSDK's, pspaudiocodec.h, BSD)
enum PSPAudioType { PSP_CODEC_AT3PLUS = 0x1000, PSP_CODEC_AT3 = 0x1001, PSP_CODEC_MP3 = 0x1002, PSP_CODEC_AAC = 0x1003 };
struct SceAudiocodecCodec;
inline void __AudioCodecInit() {}
inline void __AudioCodecShutdown() {}
inline void Register_sceAudiocodec() {}
inline void __sceAudiocodecDoState(PointerWrap &) {}
