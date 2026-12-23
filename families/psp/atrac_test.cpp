// SPDX-License-Identifier: GPL-3.0-or-later
// RecompArch: test of the ATRAC music path (psp/atrac3). Reads an ATRAC3 or ATRAC3+ RIFF file (.at3) that WE
// made (tools: atracdenc, from a generated tone), parses it with PPSSPP's AtracTrack, builds the decoder the
// way sceAtrac's (older) context does, decodes every frame and writes 16-bit stereo PCM.
//   psp_atrac_test IN.at3 OUT.raw      prints: codec, channels, bytes per frame, bit rate, frames, samples
// tools/psp/atrac_compare.sh compares OUT.raw with FFmpeg's own decode of the same file.
// Exit codes: 0 = decoded, 2 = the file was refused (a refusal is a pass for damaged files), 1 = usage/read error.
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>
#include "Common/Log.h"     // (AtracBase.h uses PPSSPP's assert macros without including them itself)
#include "Core/Util/AtracTrack.h"
#include "Core/HW/Atrac3Standalone.h"

int main(int argc, char **argv) {
	if (argc != 3) {
		fprintf(stderr, "usage: psp_atrac_test IN.at3 OUT.raw\n");
		return 1;
	}
	// the whole file into memory (a test file is small; anything over 64 MB is refused)
	FILE *f = fopen(argv[1], "rb");
	if (!f)
		return 1;
	std::vector<u8> file;
	u8 chunk[65536];
	size_t n;
	while ((n = fread(chunk, 1, sizeof(chunk), f)) > 0 && file.size() < (64u << 20))
		file.insert(file.end(), chunk, chunk + n);
	fclose(f);

	// what the header says
	Track track;
	std::string error;
	if (AnalyzeAtracTrack(file.data(), (u32)file.size(), &track, &error) < 0) {
		printf("refused: %s\n", error.c_str());
		return 2;
	}
	if (track.bytesPerFrame == 0 || track.channels < 1 || track.channels > 2 || track.dataByteOffset < 0 || (size_t)track.dataByteOffset > file.size()) {
		printf("refused: header values out of range\n");
		return 2;
	}

	// the decoder, set up as AtracCtx.cpp's Atrac::CreateDecoder does
	AudioDecoder *decoder;
	if (track.codecType == PSP_CODEC_AT3) {
		const bool joint = IsAtrac3StreamJointStereo(track.codecType, track.bytesPerFrame, track.channels);
		uint8_t extra[14]{};
		extra[0] = 1;
		extra[3] = track.channels << 3;
		extra[6] = joint;
		extra[8] = joint;
		extra[10] = 1;
		decoder = CreateAtrac3Audio(track.channels, track.bytesPerFrame, extra, sizeof(extra));
	} else {
		decoder = CreateAtrac3PlusAudio(track.channels, track.bytesPerFrame);
	}
	printf("codec %s, channels %d, bytes per frame %d, bit rate (ours) %d kbit/s, header %u bit/s, first sample offset %d\n",
		track.codecType == PSP_CODEC_AT3 ? "ATRAC3" : "ATRAC3+", track.channels, track.bytesPerFrame, track.Bitrate(),
		track.bitrate, track.firstSampleOffset);

	// every whole frame
	FILE *out = fopen(argv[2], "wb");
	if (!out)
		return 1;
	std::vector<int16_t> pcm(2048 * 2);
	int frames = 0, bad = 0;
	long long samples = 0;
	for (size_t at = track.dataByteOffset; at + track.bytesPerFrame <= file.size(); at += track.bytesPerFrame) {
		int consumed = 0, got = 0;
		if (!decoder->Decode(file.data() + at, track.bytesPerFrame, &consumed, 2, pcm.data(), &got) || got < 0 || got > 2048) {
			bad++;
			continue;
		}
		fwrite(pcm.data(), 4, got, out);
		samples += got;
		frames++;
	}
	fclose(out);
	delete decoder;
	printf("frames %d, bad frames %d, samples %lld\n", frames, bad, samples);
	return 0;
}
