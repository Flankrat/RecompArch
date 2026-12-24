// SPDX-License-Identifier: GPL-3.0-or-later
// RecompArch: tests for our sceAudiocodec (audiocodec.cpp) with a pretend console memory, the way the role-A note says
// callers use the block. Our own test files only (atracdenc / FFmpeg on generated tones), never game files.
//   psp_audiocodec_test decode KIND IN OUT.raw   KIND = at3 | at3plus | mp3 | aac | aacraw (aac with ADTS headers cut off)
//       | silent304 (IN ignored, give "-": 50 silent 304-byte ATRAC3 frames made by the test, word 10 = 6)
//       feeds every frame through CheckNeedMem, GetEDRAM, Init, Decode..., ReleaseEDRAM; writes the 16-bit stereo PCM
//   psp_audiocodec_test pack KIND IN OUT.bin     the same frames for the PSP test program (tools/tests/psp/acodecplay)
//   psp_audiocodec_test selftest AT3_384 AT3_192 AT3PLUS MP3 [MP3_MPEG2 [AAC]]   call order, set-up words, errors,
//       save/restore, caller's words, LRU; MP3_MPEG2 (a rate under 32 kHz) and AAC (ADTS) add their cases; non-zero = failed
//   psp_audiocodec_test fuzz KIND IN COUNT SEED  damaged frames and block words; must end without a crash (ASan/UBSan)
//   psp_audiocodec_test starts IN.at3 [FRAMES]   ATRAC3: a new stream at every frame of the file, clean and with a damaged
//       first frame, FRAMES (20) long; counts streams that never sound right and wrong first frames; non-zero = some never do
//   psp_audiocodec_test info IN.at3              ATRAC3+ codec-information bytes of a RIFF file (word 10's value)
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <random>
#include <string>
#include <vector>

#include "audiocodec.h"
#include "Common/Serialize/Serializer.h"
#include "Common/Serialize/SerializeFuncs.h"
#include "Core/HLE/sceAudiocodec.h"

using namespace recomp_psp;

namespace {

// ---- pretend console memory: 4 MB at the PSP's user-memory address
constexpr uint32_t kBase = 0x08800000, kSize = 4 << 20;
std::vector<uint8_t> g_ram(kSize);
uint8_t *Range(uint32_t address, uint32_t size) {
	if (size == 0 || address < kBase || (uint64_t)address + size > (uint64_t)kBase + kSize)
		return nullptr;
	return g_ram.data() + (address - kBase);
}
// fixed places: the block (64-byte aligned, as every source gives it), input and output buffers
constexpr uint32_t kBlock = kBase + 0x1000, kIn = kBase + 0x2000, kOut = kBase + 0x10000;
void Put(uint32_t block, int word, uint32_t v) { std::memcpy(Range(block + 4 * word, 4), &v, 4); }
uint32_t Get(uint32_t block, int word) { uint32_t v; std::memcpy(&v, Range(block + 4 * word, 4), 4); return v; }
void ZeroBlock(uint32_t block) { std::memset(Range(block, 260), 0, 260); }

std::vector<uint8_t> ReadFile(const char *name) {
	std::vector<uint8_t> d;
	if (FILE *f = fopen(name, "rb")) {
		uint8_t buf[65536];
		size_t n;
		while ((n = fread(buf, 1, sizeof(buf), f)) > 0)
			d.insert(d.end(), buf, buf + n);
		fclose(f);
	}
	return d;
}
uint32_t Le32(const uint8_t *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }
uint16_t Le16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }

// ---- the stream as the test hands it over
struct Stream {
	int codec = 0;
	uint32_t setup = 0;          // word 10
	int frameSize = 0;           // ATRAC: bytes per frame
	std::vector<std::vector<uint8_t>> frames;
	uint32_t rate = 44100;
	bool setupMade = false;      // ATRAC3+: word 10 made by the test (the file doesn't carry the two bytes)
};

// RIFF/WAVE (public layout): fmt chunk (format tag, channels, rate, bytes/s, block align ...) and the data chunk
bool ParseRiff(const std::vector<uint8_t> &d, Stream &s, bool plus) {
	if (d.size() < 12 || std::memcmp(d.data(), "RIFF", 4) || std::memcmp(d.data() + 8, "WAVE", 4))
		return false;
	const uint8_t *fmt = nullptr;
	uint32_t fmtSize = 0;
	for (size_t at = 12; at + 8 <= d.size();) {
		const uint32_t size = Le32(&d[at + 4]);
		if (size > d.size() - at - 8)
			return false;
		if (!std::memcmp(&d[at], "fmt ", 4)) {
			fmt = &d[at + 8];
			fmtSize = size;
		} else if (!std::memcmp(&d[at], "data", 4)) {
			if (!fmt || fmtSize < 16)
				return false;
			s.frameSize = Le16(fmt + 12);
			if (s.frameSize <= 0)
				return false;
			if (plus) {
				// the note: bytes 42-43 of the fmt chunk's data are the codec information; word 10 = second x 256 + first
				if (fmtSize >= 44)
					s.setup = fmt[42] | (uint32_t)fmt[43] << 8;
				if (!s.setup) {
					// atracdenc's files leave these two bytes out (our padded copies hold zeros there), so the test
					// writes them the way FFmpeg's OMA reader reads them: rate number (rate / 100 in 320, 441, 480,
					// 882, 960) << 13 | channel layout << 10 | frame size / 8 - 1, high byte first in the file
					const int channels = Le16(fmt + 2), rate = (int)Le32(fmt + 4);
					const int rates[5] = {32000, 44100, 48000, 88200, 96000};
					int rateIndex = -1;
					for (int i = 0; i < 5; i++)
						if (rates[i] == rate)
							rateIndex = i;
					if (rateIndex < 0 || channels < 1 || channels > 2 || s.frameSize % 8 || s.frameSize > 8192)
						return false;
					const uint32_t fileOrder = (uint32_t)rateIndex << 13 | (uint32_t)channels << 10 | (uint32_t)(s.frameSize / 8 - 1);
					s.setup = (fileOrder >> 8) | (fileOrder & 0xFF) << 8;
					s.setupMade = true;
				}
			} else {
				s.setup = s.frameSize == 304 ? 6 : 4;   // the note: 6 only for 304-byte frames
			}
			for (size_t f = at + 8; f + s.frameSize <= at + 8 + size; f += s.frameSize)
				s.frames.emplace_back(d.begin() + f, d.begin() + f + s.frameSize);
			return true;
		}
		at += 8 + size + (size & 1);
	}
	return false;
}

// MPEG audio frames (public header layout); an ID3v2 tag at the start is skipped. Layer III only.
bool ParseMp3(const std::vector<uint8_t> &d, Stream &s) {
	size_t at = 0;
	if (d.size() > 10 && !std::memcmp(d.data(), "ID3", 3))
		at = 10 + ((d[6] & 0x7F) << 21 | (d[7] & 0x7F) << 14 | (d[8] & 0x7F) << 7 | (d[9] & 0x7F));
	static const int kRates[3] = {44100, 48000, 32000};
	static const int kBits1[16] = {0, 32, 40, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320, 0};
	static const int kBits2[16] = {0, 8, 16, 24, 32, 40, 48, 56, 64, 80, 96, 112, 128, 144, 160, 0};
	while (at + 4 <= d.size()) {
		const uint8_t *h = &d[at];
		if (h[0] != 0xFF || (h[1] & 0xE0) != 0xE0 || ((h[1] >> 1) & 3) != 1) { at++; continue; }   // sync + layer III
		const int version = (h[1] >> 3) & 3;   // 3 = MPEG-1, 2 = MPEG-2, 0 = MPEG-2.5
		const int bitIndex = h[2] >> 4, rateIndex = (h[2] >> 2) & 3, pad = (h[2] >> 1) & 1;
		if (version == 1 || rateIndex == 3 || bitIndex == 0 || bitIndex == 15) { at++; continue; }
		const int rate = kRates[rateIndex] >> (version == 3 ? 0 : version == 2 ? 1 : 2);
		const int bits = (version == 3 ? kBits1 : kBits2)[bitIndex] * 1000;
		const size_t len = (size_t)((version == 3 ? 144 : 72) * bits / rate + pad);
		if (at + len > d.size())
			break;
		s.frames.emplace_back(d.begin() + at, d.begin() + at + len);
		s.rate = rate;
		at += len;
	}
	return !s.frames.empty();
}

// ADTS frames (public header layout); 'cut' drops each frame's header so only the raw AAC frame is handed over
bool ParseAdts(const std::vector<uint8_t> &d, Stream &s, bool cut) {
	static const uint32_t kRates[13] = {96000, 88200, 64000, 48000, 44100, 32000, 24000, 22050, 16000, 12000, 11025, 8000, 7350};
	size_t at = 0;
	while (at + 7 <= d.size()) {
		const uint8_t *h = &d[at];
		if (h[0] != 0xFF || (h[1] & 0xF6) != 0xF0)
			return false;
		const size_t len = (size_t)((h[3] & 3) << 11 | h[4] << 3 | h[5] >> 5);
		const size_t header = (h[1] & 1) ? 7 : 9;
		const int rateIndex = (h[2] >> 2) & 15;
		if (len <= header || at + len > d.size() || rateIndex > 12)
			return false;
		s.rate = kRates[rateIndex];
		s.frames.emplace_back(d.begin() + at + (cut ? header : 0), d.begin() + at + len);
		at += len;
	}
	s.setup = s.rate;
	return !s.frames.empty();
}

bool Load(const std::string &kind, const char *file, Stream &s) {
	if (kind == "silent304") {
		// no file: 50 silent 304-byte ATRAC3 frames made here (zeros, the sound-unit id byte 0xA0 at 0 and 152: each channel
		// one band with nothing coded), word 10 = 6 as callers set it for 304-byte frames (NOTE 4.1 / 6)
		s.codec = kAcodecAtrac3;
		s.setup = 6;
		s.frameSize = 304;
		std::vector<uint8_t> f(304, 0);
		f[0] = f[152] = 0xA0;
		s.frames.assign(50, f);
		return true;
	}
	const std::vector<uint8_t> d = ReadFile(file);
	if (kind == "at3") { s.codec = kAcodecAtrac3; return ParseRiff(d, s, false); }
	if (kind == "at3plus") { s.codec = kAcodecAtrac3Plus; return ParseRiff(d, s, true); }
	if (kind == "mp3") { s.codec = kAcodecMp3; return ParseMp3(d, s); }
	if (kind == "aac" || kind == "aacraw") { s.codec = kAcodecAac; return ParseAdts(d, s, kind == "aacraw"); }
	return false;
}

// ---- the caller's side, as the note describes it
// set-up words before CheckNeedMem (note's table)
void SetupBefore(uint32_t block, const Stream &s) {
	ZeroBlock(block);
	if (s.codec == kAcodecAtrac3Plus) { Put(block, 5, 1); Put(block, 12, 1); Put(block, 14, 1); }
	if (s.codec == kAcodecAtrac3) Put(block, 26, 0x20);
}
// set-up words before Init
void SetupInit(uint32_t block, const Stream &s) {
	if (s.codec == kAcodecAtrac3) { Put(block, 10, s.setup); Put(block, 44, 2); }
	if (s.codec == kAcodecAtrac3Plus || s.codec == kAcodecAac) Put(block, 10, s.setup);
}
int OutBytes(const Stream &s) {
	return s.codec == kAcodecAtrac3 ? 4096 : s.codec == kAcodecAtrac3Plus ? 8192 : s.codec == kAcodecMp3 ? 0x1200 : 0x1000;
}
// PCM bytes of one frame that the tests keep: ATRAC the whole output; MP3/AAC the samples a frame holds (MPEG-1 Layer III
// 1152, MPEG-2/2.5 576, AAC 1024), since the output buffer's size would hide the real length
int KeepBytes(const Stream &s) {
	if (s.codec == kAcodecMp3)
		return (s.rate >= 32000 ? 1152 : 576) * 4;
	return OutBytes(s);
}
// one frame into the input buffer and the per-Decode words
void SetupFrame(uint32_t block, const Stream &s, const std::vector<uint8_t> &f, uint32_t in = kIn, uint32_t out = kOut) {
	uint8_t *p = Range(in, 8 + 8192);
	if (s.codec == kAcodecAtrac3) {
		std::memcpy(p, f.data(), f.size());
		if (f.size() == 192)   // the note: 192-byte frames are copied twice into the 384-byte buffer
			std::memcpy(p + 192, f.data(), 192);
	} else if (s.codec == kAcodecAtrac3Plus) {
		const uint8_t prefix[8] = {0x0F, 0xD0, (uint8_t)s.setup, (uint8_t)(s.setup >> 8), 0, 0, 0, 0};
		std::memcpy(p, prefix, 8);
		std::memcpy(p + 8, f.data(), f.size());
	} else {
		std::memcpy(p, f.data(), f.size());
		Put(block, 7, (uint32_t)f.size());
		Put(block, 9, (uint32_t)OutBytes(s));
		if (s.codec == kAcodecMp3)
			Put(block, 10, (uint32_t)f.size());
	}
	Put(block, 6, in);
	Put(block, 8, out);
}

int g_fails = 0;
void Expect(bool ok, const char *what) {
	if (!ok) {
		printf("FAIL: %s\n", what);
		g_fails++;
	}
}

int Decode(const std::string &kind, const char *in, const char *outName) {
	Stream s;
	if (!Load(kind, in, s)) { printf("refused: can't read %s as %s\n", in, kind.c_str()); return 2; }
	Audiocodec unit(Range);
	SetupBefore(kBlock, s);
	int r1 = unit.CheckNeedMem(kBlock, s.codec), r2 = unit.GetEDRAM(kBlock, s.codec);
	SetupInit(kBlock, s);
	int r3 = unit.Init(kBlock, s.codec);
	printf("checkneedmem %d getedram %d init %d\n", r1, r2, r3);
	if (r1 < 0 || r2 < 0 || r3 < 0)
		return 3;
	FILE *out = fopen(outName, "wb");
	if (!out)
		return 1;
	int bad = 0, n = 0;
	long long bytes = 0;
	uint32_t used7 = 0;
	for (const auto &f : s.frames) {
		SetupFrame(kBlock, s, f);
		std::memset(Range(kOut, OutBytes(s)), 0x55, OutBytes(s));   // (so a short write shows)
		const int r = unit.Decode(kBlock, s.codec);
		if (r < 0) { bad++; continue; }
		if (s.codec == kAcodecAtrac3) used7 = Get(kBlock, 7);
		const int outBytes = KeepBytes(s);
		fwrite(Range(kOut, outBytes), 1, outBytes, out);
		bytes += outBytes;
		n++;
	}
	fclose(out);
	const int frameSize = s.codec == kAcodecAtrac3 ? unit.Atrac3FrameSize(kBlock) : s.frameSize;   // (before the release)
	const int released = unit.ReleaseEDRAM(kBlock);
	printf("frames %zu decoded %d bad %d pcm_bytes %lld frame_size %d word7 %u release %d\n", s.frames.size(), n, bad, bytes,
		frameSize, used7, released);
	return bad ? 4 : 0;
}

// our frames file for the PSP test program: "RAFR", codec, word 10, frame count, then each frame as size + bytes
int Pack(const std::string &kind, const char *in, const char *outName) {
	Stream s;
	if (!Load(kind, in, s)) { printf("refused: can't read %s as %s\n", in, kind.c_str()); return 2; }
	FILE *out = fopen(outName, "wb");
	if (!out)
		return 1;
	auto put = [&](uint32_t v) { fwrite(&v, 4, 1, out); };
	fwrite("RAFR", 1, 4, out);
	put((uint32_t)s.codec);
	put(s.setup);
	put((uint32_t)s.frames.size());
	put((uint32_t)KeepBytes(s));   // PCM bytes per frame the PSP program keeps (as decode writes them)
	for (const auto &f : s.frames) {
		put((uint32_t)f.size());
		fwrite(f.data(), 1, f.size(), out);
	}
	fclose(out);
	printf("packed %zu frames, codec 0x%x, word10 0x%x\n", s.frames.size(), s.codec, s.setup);
	return 0;
}

// all 65 words of a block, and a pattern in every word the caller owns (all but the per-Decode words 6..10)
std::vector<uint32_t> Words(uint32_t block) {
	std::vector<uint32_t> w(kAcodecBlockWords);
	for (int i = 0; i < kAcodecBlockWords; i++)
		w[i] = Get(block, i);
	return w;
}
void Paint(uint32_t block) {
	for (int i = 0; i < kAcodecBlockWords; i++)
		if (i < 6 || i > 10)
			Put(block, i, 0xA5000000u | (uint32_t)i);
}
// one Decode that must succeed and leave every word but 'allowed' (-1 = none) as it was
bool WordsKept(Audiocodec &u, uint32_t block, int codec, int allowed) {
	const std::vector<uint32_t> before = Words(block);
	const int r = u.Decode(block, codec);
	const std::vector<uint32_t> after = Words(block);
	for (int i = 0; i < kAcodecBlockWords; i++)
		if (i != allowed && before[i] != after[i]) {
			printf("  word %d changed %08x -> %08x (decode %d)\n", i, before[i], after[i], r);
			return false;
		}
	return r == kAcodecOk;
}

// ---- psp/audiocodec-tests (PSP-AUDIOCODEC-TASK items 1-4): vectors made here from public ATRAC3 facts, no file needed
// A silent ATRAC3 frame coded with the channels apart: each channel's half starts with the sound-unit id byte 0xA0
// (id 0x28 in the top six bits) and all its other fields are zero (one band, no gain points, no tonal parts, nothing coded).
std::vector<uint8_t> SilentAt3Frame(int size) {
	std::vector<uint8_t> f((size_t)size, 0);
	f[0] = 0xA0;
	f[(size_t)size / 2] = 0xA0;
	return f;
}
// ATRAC3 frame into the caller's 384-byte input buffer (rest zero; a 192-byte frame twice, as callers do), output words
void PutAt3Frame(uint32_t block, const std::vector<uint8_t> &f, uint32_t in = kIn, uint32_t out = kOut) {
	uint8_t *p = Range(in, 384);
	std::memset(p, 0, 384);
	std::memcpy(p, f.data(), f.size());
	if (f.size() == 192)
		std::memcpy(p + 192, f.data(), 192);
	Put(block, 6, in);
	Put(block, 8, out);
}
// one ATRAC3 Decode of silence that must answer exactly 0, set word 7 to 'used' and write exactly 4096 zero bytes
// (the output is filled with 0xAA first, so a refused call or a short / long write shows)
bool SilentDecodeOk(Audiocodec &u, uint32_t block, uint32_t used, int index, const char *tag) {
	uint8_t *o = Range(kOut, 4096 + 256);
	std::memset(o, 0xAA, 4096 + 256);
	Put(block, 7, 0x5A5A5A5A);
	const int r = u.Decode(block, kAcodecAtrac3);
	int nonzero = 0, overrun = 0;
	for (int i = 0; i < 4096; i++)
		nonzero += o[i] != 0;
	for (int i = 4096; i < 4096 + 256; i++)
		overrun += o[i] != 0xAA;
	const bool ok = r == kAcodecOk && Get(block, 7) == used && nonzero == 0 && overrun == 0;
	if (!ok)
		printf("  %s frame %d: decode %d word7 %u nonzero %d overrun %d\n", tag, index, r, Get(block, 7), nonzero, overrun);
	return ok;
}
// ATRAC3+ word 10 from frame size, channel id and rate number (NOTE 4.2): V = rate << 13 | id << 10 | size / 8 - 1,
// big-endian in the file; word 10 holds the file's first byte low, so it is V with its two bytes swapped
uint32_t PlusWord10(int frameBytes, int channelId, int rateIndex) {
	const uint32_t v = (uint32_t)rateIndex << 13 | (uint32_t)channelId << 10 | (uint32_t)(frameBytes / 8 - 1);
	return (v >> 8) | (v & 0xFF) << 8;
}
bool Untouched(uint32_t address, uint32_t size, uint8_t fill) {
	const uint8_t *o = Range(address, size);
	for (uint32_t i = 0; i < size; i++)
		if (o[i] != fill)
			return false;
	return true;
}
// every caller word: paint all words but the per-Decode ones (6-10) and the codec's set-up words with a pattern
void PaintCaller(uint32_t block, const Stream &s) {
	for (int i = 0; i < kAcodecBlockWords; i++) {
		const bool setupWord = (s.codec == kAcodecAtrac3 && (i == 26 || i == 44)) ||
			(s.codec == kAcodecAtrac3Plus && (i == 5 || i == 12 || i == 14));
		if ((i < 6 || i > 10) && !setupWord)
			Put(block, i, 0xC3000000u | (uint32_t)i << 8 | (uint32_t)i);
	}
	Put(block, 43, 0x43434343); Put(block, 59, 0x59595959); Put(block, 60, 0x60606060);
}
// one call that must leave all 65 words as they were, except word 'allowed' (-1 = none)
bool KeepsWords(const char *what, int allowed, const std::function<int()> &call, int *result = nullptr) {
	const std::vector<uint32_t> before = Words(kBlock);
	const int r = call();
	if (result)
		*result = r;
	const std::vector<uint32_t> after = Words(kBlock);
	for (int i = 0; i < kAcodecBlockWords; i++)
		if (i != allowed && before[i] != after[i]) {
			printf("  %s: word %d changed %08x -> %08x (answer %d)\n", what, i, before[i], after[i], r);
			return false;
		}
	return true;
}

void MoreCases(const Stream &a, const Stream &b, const Stream &p, const Stream &m, const std::string &aacFile) {
	// ---- item 1: 50 from-scratch 304-byte frames through the block; Save after 10, Restore into a fresh unit, 40 more
	{
		Stream z;
		z.codec = kAcodecAtrac3;
		z.setup = 6;
		const std::vector<uint8_t> f = SilentAt3Frame(304);
		Audiocodec u(Range);
		SetupBefore(kBlock, z);   // word 26 = 0x20 before CheckNeedMem
		Expect(u.CheckNeedMem(kBlock, kAcodecAtrac3) == kAcodecOk && u.GetEDRAM(kBlock, kAcodecAtrac3) == kAcodecOk, "304: CheckNeedMem, GetEDRAM");
		SetupInit(kBlock, z);     // word 10 = 6, word 44 = 2 before Init
		Expect(u.Init(kBlock, kAcodecAtrac3) == kAcodecOk, "304: Init");
		bool ok = true;
		for (int i = 0; i < 10 && ok; i++) {
			PutAt3Frame(kBlock, f);
			ok = SilentDecodeOk(u, kBlock, 304, i, "304");
		}
		Expect(ok, "304: frames 0-9 answer 0, word 7 = 304, 4096 zero bytes and nothing after them");
		Expect(u.Atrac3FrameSize(kBlock) == 304 && u.Atrac3CodingForTest(kBlock) == 1 && !u.Atrac3CodingRetriedForTest(kBlock),
			"304: frame size 304, channels apart chosen from byte 152 at the first try");
		const std::vector<AcodecSaved> saved = u.Save();
		Audiocodec v(Range);
		v.Restore(saved);
		ok = true;
		for (int i = 10; i < 50 && ok; i++) {
			PutAt3Frame(kBlock, f);
			ok = SilentDecodeOk(v, kBlock, 304, i, "304 restored");
		}
		Expect(ok, "304: after Save/Restore frames 10-49 answer 0, word 7 = 304, 4096 zero bytes (B19)");
	}
	// ---- item 2 (B17, INFERRED rule): stereo coding found from the frames, frame size decided first
	// (b) 192-byte frames coded apart (0xA0 at 0 and 96), each doubled in the 384-byte buffer
	{
		Stream z;
		z.codec = kAcodecAtrac3;
		z.setup = 4;
		const std::vector<uint8_t> f = SilentAt3Frame(192);
		Audiocodec u(Range);
		SetupBefore(kBlock, z);
		u.CheckNeedMem(kBlock, kAcodecAtrac3);
		u.GetEDRAM(kBlock, kAcodecAtrac3);
		SetupInit(kBlock, z);
		Expect(u.Init(kBlock, kAcodecAtrac3) == kAcodecOk, "192 apart: Init");
		bool ok = true;
		for (int i = 0; i < 50 && ok; i++) {
			PutAt3Frame(kBlock, f);
			ok = SilentDecodeOk(u, kBlock, 192, i, "192 apart");
		}
		Expect(ok, "192 apart: 50 doubled frames answer 0, word 7 = 192, 4096 zero bytes");
		// (joint is tried first at 192 bytes and refuses this frame, so this stream decodes only through the retry)
		Expect(u.Atrac3FrameSize(kBlock) == 192 && u.Atrac3CodingForTest(kBlock) == 1 && u.Atrac3CodingRetriedForTest(kBlock),
			"192 apart: frame size 192, channels apart taken at the second try, after joint was refused");
	}
	// (a) our two real files: the 384 file is coded apart, the LP4 192 file jointly; each chosen at the first try
	// (bit-for-bit equality with psp_atrac_test is checked by tools/psp/audiocodec_check.sh)
	{
		struct Case { const Stream *s; int coding; const char *name; } list[] = {
			{&a, 1, "coding: 384 file -> channels apart, first try"}, {&b, 2, "coding: 192 LP4 file -> joint, first try"}};
		for (const Case &c : list) {
			Audiocodec u(Range);
			SetupBefore(kBlock, *c.s); SetupInit(kBlock, *c.s);
			bool ok = u.Init(kBlock, kAcodecAtrac3) == kAcodecOk;
			for (size_t i = 0; ok && i < c.s->frames.size(); i++) {
				SetupFrame(kBlock, *c.s, c.s->frames[i]);
				ok = u.Decode(kBlock, kAcodecAtrac3) == kAcodecOk;
			}
			Expect(ok && u.Atrac3CodingForTest(kBlock) == c.coding && !u.Atrac3CodingRetriedForTest(kBlock), c.name);
		}
	}
	// a joint 192 stream keeps working after Save/Restore (B19; more in ChoiceCases)
	{
		Audiocodec u(Range);
		SetupBefore(kBlock, b); SetupInit(kBlock, b);
		u.Init(kBlock, kAcodecAtrac3);
		SetupFrame(kBlock, b, b.frames[0]);
		u.Decode(kBlock, kAcodecAtrac3);
		Audiocodec v(Range);
		v.Restore(u.Save());
		bool ok = true;
		for (size_t i = 1; ok && i < b.frames.size(); i++) {
			SetupFrame(kBlock, b, b.frames[i]);
			ok = v.Decode(kBlock, kAcodecAtrac3) == kAcodecOk;
		}
		Expect(ok && v.Atrac3CodingForTest(kBlock) == 2 && v.Atrac3FrameSize(kBlock) == 192, "coding: joint 192 stream after Save/Restore");
	}
	// ---- item 3 (NOTE 4.2, B18): ATRAC3+ codec information
	{
		const uint32_t w = PlusWord10(2048, 2, 1);
		Expect(w == 0xFF28, "ATRAC3+: word 10 from (2048 bytes, channel id 2, rate 1) = 0xFF28");
		Expect(DecodeAtrac3PlusInfo(w).frameSize == 2048 && DecodeAtrac3PlusInfo(w).channelId == 2 && DecodeAtrac3PlusInfo(w).rate == 44100,
			"ATRAC3+: 0xFF28 -> 2048 bytes, stereo, 44100 Hz");
		Stream q = p;
		q.setup = w;
		Audiocodec u(Range);
		SetupBefore(kBlock, q); SetupInit(kBlock, q);
		bool ok = u.Init(kBlock, kAcodecAtrac3Plus) == kAcodecOk;
		for (size_t i = 0; ok && i < q.frames.size(); i++) {
			SetupFrame(kBlock, q, q.frames[i]);
			ok = u.Decode(kBlock, kAcodecAtrac3Plus) == kAcodecOk;
		}
		Expect(ok, "ATRAC3+: our 2048-byte file decodes with word 10 = 0xFF28, every frame 0");
		auto initWith = [&](uint32_t word10) {
			Audiocodec t(Range);
			SetupBefore(kBlock + 0x200, q);
			Put(kBlock + 0x200, 10, word10);
			return t.Init(kBlock + 0x200, kAcodecAtrac3Plus);
		};
		Expect(initWith(PlusWord10(2048, 0, 1)) < 0, "ATRAC3+: channel id 0 -> Init negative");
		for (int rate : {5, 6, 7}) {
			const std::string what = "ATRAC3+: rate number " + std::to_string(rate) + " -> Init negative";
			Expect(initWith(PlusWord10(2048, 2, rate)) < 0, what.c_str());
		}
		for (int rate : {0, 2, 3, 4}) {
			const std::string what = "ATRAC3+: rate number " + std::to_string(rate) + " -> Init 0";
			Expect(initWith(PlusWord10(2048, 2, rate)) == kAcodecOk, what.c_str());
		}
		Expect(initWith(PlusWord10(8192, 2, 1)) == kAcodecOk, "ATRAC3+: frame field 1023 (8192 bytes) -> Init 0");
		Expect(DecodeAtrac3PlusInfo(PlusWord10(8192, 2, 1)).frameSize == 8192, "ATRAC3+: field 1023 = 8192 bytes");
		for (int id = 3; id <= 7; id++) {   // our documented choice: more than two channels refused at Init
			const std::string what = "ATRAC3+: channel id " + std::to_string(id) + " -> Init negative (documented)";
			Expect(initWith(PlusWord10(2048, id, 1)) == kAcodecErrSetup, what.c_str());
		}
		// mono (id 1): documented as accepted, 8192 bytes out (both sides). We have no mono material: a stereo frame
		// either decodes (exactly 8192 bytes written) or is refused (output untouched, B15)
		{
			Audiocodec t(Range);
			Stream mono = q;
			mono.setup = PlusWord10(2048, 1, 1);
			SetupBefore(kBlock, mono); SetupInit(kBlock, mono);
			Expect(t.Init(kBlock, kAcodecAtrac3Plus) == kAcodecOk, "ATRAC3+: channel id 1 (mono) -> Init 0 (documented)");
			SetupFrame(kBlock, mono, q.frames[1]);
			std::memset(Range(kOut, 8192 + 256), 0xAA, 8192 + 256);
			const int r = t.Decode(kBlock, kAcodecAtrac3Plus);
			Expect((r == kAcodecOk && Untouched(kOut + 8192, 256, 0xAA)) || (r == kAcodecErrFrame && Untouched(kOut, 8192 + 256, 0xAA)),
				"ATRAC3+ mono: 8192 bytes written, or refused with the output untouched");
			printf("  ATRAC3+ mono with a stereo frame: %d\n", r);
		}
		// Decode: input W6 .. W6 + 8 + frame crossing the end of memory -> negative, output untouched; exactly at the end -> 0
		{
			const uint32_t fit = kBase + kSize - (8 + 2048);
			uint8_t *at = Range(fit, 8 + 2048);
			const uint8_t prefix[8] = {0x0F, 0xD0, (uint8_t)q.setup, (uint8_t)(q.setup >> 8), 0, 0, 0, 0};
			std::memcpy(at, prefix, 8);
			std::memcpy(at + 8, q.frames[2].data(), 2048);
			Put(kBlock, 6, fit);
			Put(kBlock, 8, kOut);
			std::memset(Range(kOut, 8192), 0xAA, 8192);
			Expect(u.Decode(kBlock, kAcodecAtrac3Plus) == kAcodecOk, "ATRAC3+: input ending exactly at the end of memory -> 0");
			Put(kBlock, 6, fit + 1);
			std::memset(Range(kOut, 8192), 0xAA, 8192);
			Expect(u.Decode(kBlock, kAcodecAtrac3Plus) == kAcodecErrBuffer && Untouched(kOut, 8192, 0xAA),
				"ATRAC3+: input crossing the end of memory -> negative, output untouched");
		}
	}
	// ---- item 4: edge table lines #204 does not cover yet (B10, B11, B13, B15, B16, B20)
	// B10: every error a distinct negative number
	{
		const int errs[] = {kAcodecErrBlock, kAcodecErrCodec, kAcodecErrNotReady, kAcodecErrWrongCodec, kAcodecErrBuffer, kAcodecErrSetup, kAcodecErrFrame};
		bool ok = true;
		for (size_t i = 0; i < 7; i++)
			for (size_t j = 0; j < 7; j++)
				ok = ok && errs[i] < 0 && (i == j || errs[i] != errs[j]);
		Expect(ok, "B10: error values negative and distinct");
	}
	// B13: Decode with a codec number other than Init's, both ways and an unknown number: refused, output untouched,
	// the stream still decodes with the right number
	{
		Audiocodec u(Range);
		SetupBefore(kBlock, m);
		u.Init(kBlock, kAcodecMp3);
		SetupFrame(kBlock, m, m.frames[0]);
		std::memset(Range(kOut, 0x1200), 0xAA, 0x1200);
		const int r1 = u.Decode(kBlock, kAcodecAtrac3), r2 = u.Decode(kBlock, kAcodecAtrac3Plus), r3 = u.Decode(kBlock, 0x1004);
		Expect(r1 == kAcodecErrWrongCodec && r2 == kAcodecErrWrongCodec && r3 < 0 && Untouched(kOut, 0x1200, 0xAA),
			"B13: MP3 stream decoded as ATRAC3 / ATRAC3+ / unknown -> refused, output untouched");
		Expect(u.Decode(kBlock, kAcodecMp3) == kAcodecOk, "B13: the MP3 stream still decodes afterwards");
		SetupBefore(kBlock + 0x200, p); SetupInit(kBlock + 0x200, p);
		u.Init(kBlock + 0x200, kAcodecAtrac3Plus);
		SetupFrame(kBlock + 0x200, p, p.frames[0], kIn + 0x4000, kOut + 0x4000);
		std::memset(Range(kOut + 0x4000, 8192), 0xAA, 8192);
		Expect(u.Decode(kBlock + 0x200, kAcodecAtrac3) == kAcodecErrWrongCodec && u.Decode(kBlock + 0x200, kAcodecMp3) == kAcodecErrWrongCodec &&
			Untouched(kOut + 0x4000, 8192, 0xAA), "B13: ATRAC3+ stream decoded as ATRAC3 / MP3 -> refused, output untouched");
		Expect(u.Decode(kBlock + 0x200, kAcodecAtrac3Plus) == kAcodecOk, "B13: the ATRAC3+ stream still decodes afterwards");
	}
	// B11: output (and MP3 input) ranges crossing the end of memory: refused, nothing written to the part inside memory
	{
		const uint32_t end = kBase + kSize;
		Audiocodec u(Range);
		SetupBefore(kBlock, a); SetupInit(kBlock, a);
		u.Init(kBlock, kAcodecAtrac3);
		SetupFrame(kBlock, a, a.frames[0], kIn, end - 4000);
		std::memset(Range(end - 4000, 4000), 0xAA, 4000);
		Expect(u.Decode(kBlock, kAcodecAtrac3) == kAcodecErrBuffer && Untouched(end - 4000, 4000, 0xAA), "B11: ATRAC3 output crossing the end -> refused, untouched");
		SetupBefore(kBlock + 0x200, p); SetupInit(kBlock + 0x200, p);
		u.Init(kBlock + 0x200, kAcodecAtrac3Plus);
		SetupFrame(kBlock + 0x200, p, p.frames[0], kIn + 0x4000, end - 8191);
		std::memset(Range(end - 8191, 8191), 0xAA, 8191);
		Expect(u.Decode(kBlock + 0x200, kAcodecAtrac3Plus) == kAcodecErrBuffer && Untouched(end - 8191, 8191, 0xAA),
			"B11: ATRAC3+ output crossing the end -> refused, untouched");
		SetupBefore(kBlock + 0x400, m);
		u.Init(kBlock + 0x400, kAcodecMp3);
		SetupFrame(kBlock + 0x400, m, m.frames[0], kIn + 0x8000, end - 0x1000);   // word 9 = 0x1200: 0x200 bytes past the end
		std::memset(Range(end - 0x1000, 0x1000), 0xAA, 0x1000);
		Expect(u.Decode(kBlock + 0x400, kAcodecMp3) == kAcodecErrBuffer && Untouched(end - 0x1000, 0x1000, 0xAA),
			"B11: MP3 output (word 8 + word 9) crossing the end -> refused, untouched");
		const uint32_t len = (uint32_t)m.frames[0].size();
		std::memcpy(Range(end - len + 1, len - 1), m.frames[0].data(), len - 1);
		Put(kBlock + 0x400, 6, end - len + 1);
		Put(kBlock + 0x400, 8, kOut + 0x8000);
		std::memset(Range(kOut + 0x8000, 0x1200), 0xAA, 0x1200);
		Expect(u.Decode(kBlock + 0x400, kAcodecMp3) == kAcodecErrBuffer && Untouched(kOut + 0x8000, 0x1200, 0xAA),
			"B11: MP3 input (word 6 + word 7) crossing the end -> refused, untouched");
	}
	// B15: a frame the decoder rejects -> negative, output untouched (our choice), the next good frame decodes
	{
		Audiocodec u(Range);
		SetupBefore(kBlock, a); SetupInit(kBlock, a);
		u.Init(kBlock, kAcodecAtrac3);
		SetupFrame(kBlock, a, a.frames[0]);
		const int first = u.Decode(kBlock, kAcodecAtrac3);
		std::vector<uint8_t> bad = a.frames[1];
		bad[0] = 0x00;   // no sound-unit id: the decoder can't take it
		SetupFrame(kBlock, a, bad);
		std::memset(Range(kOut, 4096), 0xAA, 4096);
		Put(kBlock, 7, 0x77777777);
		const int r = u.Decode(kBlock, kAcodecAtrac3);
		Expect(first == kAcodecOk && r == kAcodecErrFrame && Untouched(kOut, 4096, 0xAA) && Get(kBlock, 7) == 0x77777777,
			"B15: ATRAC3 rejected frame -> negative, output and word 7 untouched");
		SetupFrame(kBlock, a, a.frames[2]);
		Expect(u.Decode(kBlock, kAcodecAtrac3) == kAcodecOk, "B15: ATRAC3 stream decodes the next frame");
		SetupBefore(kBlock + 0x400, m);
		u.Init(kBlock + 0x400, kAcodecMp3);
		SetupFrame(kBlock + 0x400, m, m.frames[0], kIn + 0x8000, kOut + 0x8000);
		std::memset(Range(kIn + 0x8000, 4), 0, 4);
		std::memset(Range(kOut + 0x8000, 0x1200), 0xAA, 0x1200);
		Expect(u.Decode(kBlock + 0x400, kAcodecMp3) == kAcodecErrFrame && Untouched(kOut + 0x8000, 0x1200, 0xAA),
			"B15: MP3 rejected frame -> negative, output untouched");
		SetupFrame(kBlock + 0x400, m, m.frames[1], kIn + 0x8000, kOut + 0x8000);
		Expect(u.Decode(kBlock + 0x400, kAcodecMp3) == kAcodecOk, "B15: MP3 stream decodes the next frame");
	}
	// B16 / B20: caller words (43, 59, 60 with caller data, every other word but 6-10) kept by every one of the five calls,
	// refused calls included; CheckNeedMem, GetEDRAM, Init and ReleaseEDRAM change no word at all, Decode only ATRAC3's word 7
	{
		Stream aac;
		const bool haveAac = !aacFile.empty() && Audiocodec::HasDecoder(kAcodecAac) && Load("aac", aacFile.c_str(), aac);
		const Stream *list[] = {&a, &b, &p, &m, &aac};
		for (const Stream *s : list) {
			if (s == &aac && !haveAac)
				continue;
			Audiocodec u(Range);
			const int c = s->codec;
			const int w7 = c == kAcodecAtrac3 ? 7 : -1;
			char tag[64];
			snprintf(tag, sizeof(tag), "B16/B20 codec 0x%x frame %d", c, s->frameSize);
			SetupBefore(kBlock, *s); SetupInit(kBlock, *s); PaintCaller(kBlock, *s);
			int r = 0;
			bool ok = KeepsWords("release first", -1, [&] { return u.ReleaseEDRAM(kBlock); });
			ok = KeepsWords("CheckNeedMem", -1, [&] { return u.CheckNeedMem(kBlock, c); }) && ok;
			ok = KeepsWords("GetEDRAM", -1, [&] { return u.GetEDRAM(kBlock, c); }) && ok;
			ok = KeepsWords("Decode before Init", -1, [&] { return u.Decode(kBlock, c); }) && ok;
			ok = KeepsWords("Init", -1, [&] { return u.Init(kBlock, c); }, &r) && ok && r == kAcodecOk;
			SetupFrame(kBlock, *s, s->frames[0]);
			ok = KeepsWords("Decode", w7, [&] { return u.Decode(kBlock, c); }, &r) && ok && r == kAcodecOk;
			ok = KeepsWords("Decode, wrong codec", -1, [&] { return u.Decode(kBlock, c == kAcodecMp3 ? kAcodecAtrac3 : kAcodecMp3); }) && ok;
			Put(kBlock, 8, 0x100);
			ok = KeepsWords("Decode, bad output", -1, [&] { return u.Decode(kBlock, c); }) && ok;
			Put(kBlock, 8, kOut);
			ok = KeepsWords("CheckNeedMem, unknown codec", -1, [&] { return u.CheckNeedMem(kBlock, 0x1004); }) && ok;
			ok = KeepsWords("Init again", -1, [&] { return u.Init(kBlock, c); }) && ok;
			ok = KeepsWords("release", -1, [&] { return u.ReleaseEDRAM(kBlock); }) && ok;
			ok = KeepsWords("release twice", -1, [&] { return u.ReleaseEDRAM(kBlock); }) && ok;
			ok = ok && Get(kBlock, 43) == 0x43434343 && Get(kBlock, 59) == 0x59595959 && Get(kBlock, 60) == 0x60606060;
			Expect(ok, tag);
		}
	}
}

// ---- frame size and stereo coding found from the frames, and found again when a choice was wrong
constexpr int kApart = 1, kJoint = 2;
// After a wrong or a fresh start the decoder's own history (overlap with earlier frames) still differs for a few frames, so
// PCM is compared from this many frames after both streams use the same size and coding.
constexpr int kSettle = 4;
using Pcm = std::vector<uint8_t>;

void Begin(Audiocodec &u, const Stream &s) {
	SetupBefore(kBlock, s);
	SetupInit(kBlock, s);
	Expect(u.Init(kBlock, s.codec) == kAcodecOk, "choice: Init");
}
// one frame through the block; the answer, and its PCM
int Feed(Audiocodec &u, const Stream &s, const std::vector<uint8_t> &frame, Pcm *pcm = nullptr) {
	const int bytes = OutBytes(s);
	std::memset(Range(kOut, bytes), 0x55, bytes);
	SetupFrame(kBlock, s, frame);
	const int r = u.Decode(kBlock, s.codec);
	if (pcm)
		pcm->assign(Range(kOut, bytes), Range(kOut, bytes) + bytes);
	return r;
}
bool Uses(const Audiocodec &u, int frameSize, int coding) {
	return u.Atrac3FrameSize(kBlock) == frameSize && u.Atrac3CodingForTest(kBlock) == coding;
}
// a stream that starts out with the right frame size and coding, to compare with
void BeginKnown(Audiocodec &u, const Stream &s, int coding) {
	AcodecSaved e;
	e.block = kBlock; e.codec = kAcodecAtrac3; e.stage = 3; e.setup = s.setup;
	e.atrac3Frame = s.frameSize; e.atrac3Coding = coding; e.atrac3Sure384 = s.frameSize == 384;
	u.Restore({e});
}
enum Damage { kClean, kHalfWayId, kFlips, kSecondHalf };
const char *const kDamageNames[] = {"clean", "first frame's half-way byte 0xA0-0xA3", "first frame damaged", "first frame's second half damaged"};
struct Starts {
	int starts = 0;
	int dead = 0;          // not decoding exactly as the known-good stream at the end
	int wrongFirst = 0;    // first frame refused, or decoded with another size or coding than the stream's
	int firstRefused = 0;  // (of those: refused)
	int late = 0;          // the most frames any stream needed until its size and coding were right
};
// a new stream at every frame of the file, 'length' frames long, its first frame damaged as asked
Starts TryStarts(const Stream &s, int coding, int length, Damage damage) {
	Starts n;
	std::mt19937 rng(20261223u + damage);
	for (size_t i = 0; i + length <= s.frames.size(); i++) {
		Audiocodec u(Range), known(Range);
		Begin(u, s);
		BeginKnown(known, s, coding);
		std::vector<uint8_t> first = s.frames[i];
		const size_t half = first.size() / 2;
		if (damage == kHalfWayId) {
			first[half] = (uint8_t)(0xA0 + i % 4);
		} else if (damage != kClean) {
			const size_t from = damage == kSecondHalf ? half : 0;
			for (int flips = 1 + (int)(rng() % 12); flips > 0; flips--) {
				const size_t at = from + rng() % (first.size() - from);
				first[at] ^= (uint8_t)(1 + rng() % 255);
			}
		}
		int right = length;   // first frame since which size and coding have been right
		bool good = false;
		for (int k = 0; k < length; k++) {
			Pcm got, want;
			const std::vector<uint8_t> &f = k == 0 ? first : s.frames[i + k];
			const int r = Feed(u, s, f, &got);
			Feed(known, s, f, &want);
			const bool chosen = r == kAcodecOk && Uses(u, s.frameSize, coding);
			if (!chosen)
				right = length;
			else if (right == length)
				right = k;
			if (k == 0 && !chosen) {
				n.wrongFirst++;
				n.firstRefused += r != kAcodecOk;
			}
			good = chosen && k - right >= kSettle && got == want;
		}
		n.starts++;
		n.dead += !good;
		n.late = std::max(n.late, right);
	}
	return n;
}
bool PrintStarts(const Stream &s, int length) {
	const int coding = s.frameSize == 192 ? kJoint : kApart;   // (as our encoder makes them)
	bool ok = s.codec == kAcodecAtrac3 && length > kSettle;
	for (Damage d : {kClean, kHalfWayId, kFlips, kSecondHalf}) {
		const Starts n = TryStarts(s, coding, length, d);
		printf("starts %d-byte, %s: %d streams, dead %d, first frame wrong %d (refused %d), right after at most %d frames\n",
			s.frameSize, kDamageNames[d], n.starts, n.dead, n.wrongFirst, n.firstRefused, n.late);
		ok = ok && n.starts > 0 && n.dead == 0;
	}
	return ok;
}
// a 384-byte stream with the same sound on both sides: the left channel of our file in both halves
Stream SameSides(const Stream &a) {
	Stream s = a;
	for (auto &f : s.frames)
		std::copy(f.begin(), f.begin() + 192, f.begin() + 192);
	return s;
}

void ChoiceCases(const Stream &a, const Stream &b) {
	const Stream same = SameSides(a);
	struct { const Stream *s; int coding; const char *name; } files[] = {
		{&a, kApart, "384"}, {&b, kJoint, "192 joint"}, {&same, kApart, "384 with the same sides"}};
	for (const auto &e : files)
		for (Damage d : {kClean, kHalfWayId, kFlips, kSecondHalf}) {
			const Starts n = TryStarts(*e.s, e.coding, 12, d);
			const std::string what = std::string("starts: ") + e.name + ", " + kDamageNames[d] + ": every stream comes right";
			printf("  %s: %d streams, dead %d, first frame wrong %d, late %d\n", e.name, n.starts, n.dead, n.wrongFirst, n.late);
			Expect(n.starts > 10 && n.dead == 0, what.c_str());
			// a joint stream's half-way byte that looks like the sound-unit id must not even cost its first frame
			if (e.s == &b && d == kHalfWayId)
				Expect(n.wrongFirst == 0, "starts: 192 joint with byte 96 = 0xA0-0xA3 is joint from its first frame");
		}
	// changes in mid-stream: joint 192 -> apart 192 -> joint 192 -> 384 with the same sides -> joint 192 -> 384: each
	// change is found at its first frame, except 384 -> 192 with equal halves (two frames in a row)
	Stream quiet = b;
	quiet.frames.assign(6, SilentAt3Frame(192));
	const struct { const Stream *s; int size, coding, wait; const char *name; } parts[] = {
		{&b, 192, kJoint, 0, "joint 192"}, {&quiet, 192, kApart, 0, "joint 192 -> apart 192"}, {&b, 192, kJoint, 0, "apart 192 -> joint 192"},
		{&same, 384, kApart, 0, "192 -> 384 with the same sides"}, {&b, 192, kJoint, 2, "unsure 384 -> joint 192"}, {&a, 384, kApart, 0, "192 -> 384"}};
	Audiocodec u(Range);
	Begin(u, b);
	for (const auto &e : parts) {
		bool ok = true;
		for (int k = 0; k < 6; k++) {
			const int r = Feed(u, *e.s, e.s->frames[k]);
			if (r != kAcodecOk || (k >= e.wait && (!Uses(u, e.size, e.coding) || Get(kBlock, 7) != (uint32_t)e.size))) {
				printf("  %s: frame %d answer %d size %d coding %d\n", e.name, k, r, u.Atrac3FrameSize(kBlock), u.Atrac3CodingForTest(kBlock));
				ok = false;
			}
		}
		const std::string what = std::string("change in mid-stream: ") + e.name;
		Expect(ok, what.c_str());
	}
	// a frame nothing can decode changes nothing: the stream goes on bit for bit as if the frame had not come
	{
		Audiocodec x(Range), y(Range);
		Begin(x, b);
		Begin(y, b);
		bool ok = true;
		for (int k = 0; k < 12; k++) {
			if (k == 6)
				ok = ok && Feed(x, b, std::vector<uint8_t>(192, 0)) == kAcodecErrFrame && Uses(x, 192, kJoint);
			Pcm px, py;
			ok = ok && Feed(x, b, b.frames[k], &px) == kAcodecOk && Feed(y, b, b.frames[k], &py) == kAcodecOk;
			ok = ok && (k < 6 + kSettle || px == py);
		}
		Expect(ok, "an undecodable frame leaves size, coding and the later sound alone");
	}
}

// Save and Restore in the middle of a stream: every later answer, word 7, size and coding as without them, and the same
// sound once the fresh decoder has its history (kSettle frames)
void RestoreCases(const Stream &a, const Stream &b, const Stream &p) {
	Stream mark = b, quiet = b;
	const Stream same = SameSides(a);
	mark.frames[0][96] = 0xA0;
	quiet.frames.assign(20, SilentAt3Frame(192));
	const struct { const Stream *s; const char *name; } list[] = {{&a, "384"}, {&b, "192 joint"}, {&mark, "192 joint, first byte 96 = 0xA0"},
		{&quiet, "192 apart"}, {&same, "384 with the same sides"}};
	for (const auto &e : list)
		for (int cut = 1; cut <= 5; cut++) {
			Audiocodec u(Range);
			Begin(u, *e.s);
			for (int k = 0; k < cut; k++)
				Feed(u, *e.s, e.s->frames[k]);
			Audiocodec v(Range);
			v.Restore(u.Save());
			bool ok = Uses(v, u.Atrac3FrameSize(kBlock), u.Atrac3CodingForTest(kBlock)) && u.Atrac3CodingForTest(kBlock) != 0;
			for (int k = cut; k < 20; k++) {
				Pcm pu, pv;
				const int ru = Feed(u, *e.s, e.s->frames[k], &pu);
				const uint32_t w = Get(kBlock, 7);
				const int rv = Feed(v, *e.s, e.s->frames[k], &pv);
				ok = ok && ru == kAcodecOk && rv == ru && Get(kBlock, 7) == w && Uses(v, u.Atrac3FrameSize(kBlock), u.Atrac3CodingForTest(kBlock));
				ok = ok && (k < cut + kSettle || pu == pv);
			}
			const std::string what = std::string("restore after ") + std::to_string(cut) + " frames goes on as before: " + e.name;
			Expect(ok, what.c_str());
		}
	// a certain 384 stays certain: after Restore a doubled 192-byte frame doesn't turn it into 192
	{
		Audiocodec u(Range);
		Begin(u, a);
		Feed(u, a, a.frames[0]);
		Audiocodec v(Range);
		v.Restore(u.Save());
		for (int k = 0; k < 6; k++)
			Feed(v, b, b.frames[k]);
		Expect(v.Atrac3FrameSize(kBlock) == 384, "restore: a 384 stream seen with different halves stays 384");
	}
	// ATRAC3+ rate numbers 5-7 (no rate) in a saved stream: Restore refuses them as Init does, so Decode is not ready
	for (int rate : {1, 5, 6, 7}) {
		Stream q = p;
		q.setup = PlusWord10(2048, 2, rate);
		AcodecSaved e;
		e.block = kBlock; e.codec = kAcodecAtrac3Plus; e.stage = 3; e.setup = q.setup;
		Audiocodec u(Range);
		u.Restore({e});
		SetupBefore(kBlock, q); SetupInit(kBlock, q);
		const std::string what = "restore: ATRAC3+ rate number " + std::to_string(rate) + (rate == 1 ? " decodes" : " is not ready (-3)");
		Expect(Feed(u, q, q.frames[0]) == (rate == 1 ? kAcodecOk : kAcodecErrNotReady), what.c_str());
	}
	// through the game-facing save state: version 1 (before the coding was saved) loads; version 2 brings size, coding
	// and certainty back; made-up values are dropped
	{
		auto load = [](std::vector<int32_t> words, int version) {   // one stream's fields as the state holds them
			std::vector<u8> buf(256, 0);
			u8 *w = buf.data();
			PointerWrap pw(&w, PointerWrap::MODE_WRITE);
			{
				auto s = pw.Section("RecompArchAudiocodec", version);
				u32 count = 1;
				Do(pw, count);
				for (int32_t &v : words)
					Do(pw, v);
			}
			u8 *r = buf.data();
			PointerWrap pr(&r, PointerWrap::MODE_READ);
			__sceAudiocodecDoState(pr);
			return pr.error == PointerWrap::ERROR_NONE;
		};
		auto store = [] {
			std::vector<u8> buf(256, 0);
			u8 *w = buf.data();
			PointerWrap pw(&w, PointerWrap::MODE_WRITE);
			__sceAudiocodecDoState(pw);
			u8 *r = buf.data();
			PointerWrap pr(&r, PointerWrap::MODE_READ);
			std::vector<int32_t> words(7, -1);
			auto s = pr.Section("RecompArchAudiocodec", 2);
			u32 count = 0;
			Do(pr, count);
			for (int32_t &v : words)
				Do(pr, v);
			return count == 1 ? words : std::vector<int32_t>();
		};
		const int32_t at = (int32_t)kBlock, codec = kAcodecAtrac3;
		using V = std::vector<int32_t>;
		Expect(load({at, codec, 3, 4, 192}, 1) && store() == V({at, codec, 3, 4, 192, 0, 0}), "save state version 1 loads, coding open");
		Expect(load({at, codec, 3, 4, 192, 1, 0}, 2) && store() == V({at, codec, 3, 4, 192, 1, 0}), "save state version 2 keeps size and coding");
		Expect(load({at, codec, 3, 4, 384, 1, 1}, 2) && store() == V({at, codec, 3, 4, 384, 1, 1}), "save state version 2 keeps a certain 384");
		Expect(load({at, codec, 3, 4, 192, 9, 1}, 2) && store() == V({at, codec, 3, 4, 192, 0, 0}), "save state: made-up coding dropped");
		std::vector<u8> none(256, 0);   // (leave the game-facing unit empty again)
		u8 *w = none.data();
		PointerWrap pw(&w, PointerWrap::MODE_WRITE);
		{ auto s = pw.Section("SomethingElse", 1); }
		u8 *r = none.data();
		PointerWrap pr(&r, PointerWrap::MODE_READ);
		__sceAudiocodecDoState(pr);
	}
}

// NOTE B12: an output size (word 9) below this frame's own output is refused, nothing is written, and the stream is where it
// was: the same frame then decodes exactly as in a stream that never had the refused call
void OutputSizeCases(const Stream &m, const Stream &m2, const std::string &aacFile) {
	Stream aac;
	const bool haveAac = !aacFile.empty() && Audiocodec::HasDecoder(kAcodecAac) && Load("aac", aacFile.c_str(), aac);
	const struct { const Stream *s; uint32_t need; const char *name; } list[] = {
		{&m, 4608, "MP3 MPEG-1, 4608"}, {&m2, 2304, "MP3 MPEG-2, 2304"}, {&aac, 4096, "AAC, 4096"}};
	for (const auto &e : list) {
		if (e.s->frames.size() < 12 || (e.s == &aac && !haveAac))
			continue;
		Audiocodec u(Range), v(Range);
		Begin(u, *e.s);
		Begin(v, *e.s);
		bool refused = true, exact = true;
		for (int k = 0; k < 12; k++) {
			auto decode = [&](Audiocodec &x, uint32_t outSize, Pcm &pcm) {
				SetupFrame(kBlock, *e.s, e.s->frames[k]);
				Put(kBlock, 9, outSize);
				std::memset(Range(kOut, 0x1400), 0xAA, 0x1400);
				const int r = x.Decode(kBlock, e.s->codec);
				pcm.assign(Range(kOut, 0x1400), Range(kOut, 0x1400) + 0x1400);
				return r;
			};
			Pcm pu, pv;
			for (uint32_t small : {e.need - 1, e.need / 2, 4u})
				refused = refused && decode(u, small, pu) == kAcodecErrBuffer && Untouched(kOut, 0x1400, 0xAA);
			exact = exact && decode(u, e.need, pu) == kAcodecOk && Untouched(kOut + e.need, 0x1400 - e.need, 0xAA);
			exact = exact && decode(v, 0x1200, pv) == kAcodecOk && pu == pv;
		}
		const std::string what = std::string("B12: output size below one frame refused, nothing written: ") + e.name;
		Expect(refused, what.c_str());
		const std::string what2 = std::string("B12: exactly one frame's output is enough, refused calls moved nothing: ") + e.name;
		Expect(exact, what2.c_str());
	}
}

int SelfTest(const char *at3, const char *at3lp, const char *at3plus, const char *mp3, const std::string &mp3Mpeg2,
	const std::string &aacFile) {
	Stream a, b, p, m, m2;
	if (!Load("at3", at3, a) || !Load("at3", at3lp, b) || !Load("at3plus", at3plus, p) || !Load("mp3", mp3, m) ||
		a.frameSize != 384 || b.frameSize != 192 || a.frames.size() < 4 || b.frames.size() < 4 || p.frames.size() < 2 ||
		(!mp3Mpeg2.empty() && (!Load("mp3", mp3Mpeg2.c_str(), m2) || m2.rate >= 32000))) {
		printf("refused: test files (ATRAC3 384, ATRAC3 192, ATRAC3+, MP3 [, MPEG-2 MP3 [, AAC]])\n");
		return 2;
	}
	Audiocodec unit(Range);
	// bad blocks: outside memory, or running off its end
	Expect(unit.CheckNeedMem(0, kAcodecAtrac3) == kAcodecErrBlock, "block at 0 refused");
	Expect(unit.Init(kBase + kSize - 100, kAcodecAtrac3) == kAcodecErrBlock, "block running off memory refused");
	Expect(unit.Decode(0xFFFFFFF0u, kAcodecAtrac3) == kAcodecErrBlock, "block address near 4 GB refused");
	Expect(unit.ReleaseEDRAM(0) == kAcodecErrBlock, "release of an unreadable block refused");
	// unknown codec numbers
	for (int c : {0, 0x0FFF, 0x1004, -1, 0x7FFFFFFF})
		Expect(unit.CheckNeedMem(kBlock, c) == kAcodecErrCodec && unit.Init(kBlock, c) == kAcodecErrCodec, "unknown codec refused");
	Expect(unit.HasDecoder(kAcodecAac) == (unit.CheckNeedMem(kBlock, kAcodecAac) == kAcodecOk), "AAC answer matches the build");
	unit.Clear();
	// the note: ReleaseEDRAM on a block that never had GetEDRAM, and twice, is harmless
	ZeroBlock(kBlock);
	Expect(unit.ReleaseEDRAM(kBlock) == kAcodecOk && unit.ReleaseEDRAM(kBlock) == kAcodecOk, "release without GetEDRAM is harmless");
	// Decode before Init, after CheckNeedMem only, with another codec, after release
	SetupBefore(kBlock, a);
	Expect(unit.Decode(kBlock, kAcodecAtrac3) == kAcodecErrNotReady, "Decode before anything refused");
	Expect(unit.CheckNeedMem(kBlock, kAcodecAtrac3) == kAcodecOk, "CheckNeedMem ok");
	Expect(unit.Decode(kBlock, kAcodecAtrac3) == kAcodecErrNotReady, "Decode after CheckNeedMem only refused");
	Expect(unit.GetEDRAM(kBlock, kAcodecAtrac3) == kAcodecOk, "GetEDRAM ok");
	SetupInit(kBlock, a);
	// the callers' own words must survive every call (note: words 43, 59, 60 may hold caller bookkeeping)
	Put(kBlock, 43, 0x11111111); Put(kBlock, 59, 0x22222222); Put(kBlock, 60, 0x33333333); Put(kBlock, 64, 0x44444444);
	Expect(unit.Init(kBlock, kAcodecAtrac3) == kAcodecOk, "Init ok");
	SetupFrame(kBlock, a, a.frames[0]);
	Expect(unit.Decode(kBlock, kAcodecAtrac3Plus) == kAcodecErrWrongCodec, "Decode with another codec refused");
	Expect(unit.Decode(kBlock, kAcodecAtrac3) == kAcodecOk, "first ATRAC3 Decode ok");
	Expect(Get(kBlock, 7) == (uint32_t)a.frameSize, "word 7 = bytes used");
	Expect(Get(kBlock, 43) == 0x11111111 && Get(kBlock, 59) == 0x22222222 && Get(kBlock, 60) == 0x33333333 &&
		Get(kBlock, 64) == 0x44444444 && Get(kBlock, 26) == 0x20 && Get(kBlock, 44) == 2 && Get(kBlock, 10) == a.setup,
		"caller's words untouched");
	// bad buffers: input / output outside memory; output running off its end
	Put(kBlock, 6, 0x100);
	Expect(unit.Decode(kBlock, kAcodecAtrac3) == kAcodecErrBuffer, "input outside memory refused");
	Put(kBlock, 6, kIn); Put(kBlock, 8, kBase + kSize - 4000);
	Expect(unit.Decode(kBlock, kAcodecAtrac3) == kAcodecErrBuffer, "output running off memory refused");
	Put(kBlock, 8, kOut);
	Expect(unit.Decode(kBlock, kAcodecAtrac3) == kAcodecOk, "Decode works again after the bad calls");
	Expect(unit.ReleaseEDRAM(kBlock) == kAcodecOk && unit.Decode(kBlock, kAcodecAtrac3) == kAcodecErrNotReady, "Decode after release refused");
	// Init without CheckNeedMem/GetEDRAM (ours: allowed)
	SetupBefore(kBlock, a); SetupInit(kBlock, a);
	Expect(unit.Init(kBlock, kAcodecAtrac3) == kAcodecOk, "Init alone allowed");
	// ATRAC3+: set-up words the decoder can't take are refused, a good one works; a refused Init leaves no stream
	SetupBefore(kBlock + 0x200, p);
	Put(kBlock + 0x200, 10, 0x0000);   // channel layout 0
	Expect(unit.Init(kBlock + 0x200, kAcodecAtrac3Plus) == kAcodecErrSetup, "ATRAC3+ layout 0 refused");
	Put(kBlock + 0x200, 10, 0xFF3C);   // file bytes 0x3C 0xFF: layout 7 (8 channels)
	Expect(unit.Init(kBlock + 0x200, kAcodecAtrac3Plus) == kAcodecErrSetup, "ATRAC3+ 8 channels refused");
	Expect(unit.Decode(kBlock + 0x200, kAcodecAtrac3Plus) == kAcodecErrNotReady, "no stream after a refused Init");
	SetupInit(kBlock + 0x200, p);
	Expect(unit.Init(kBlock + 0x200, kAcodecAtrac3Plus) == kAcodecOk, "ATRAC3+ Init ok");
	Expect(DecodeAtrac3PlusInfo(p.setup).frameSize == p.frameSize, "ATRAC3+ frame size from word 10 = the file's block size");
	SetupFrame(kBlock + 0x200, p, p.frames[0], kIn + 0x4000, kOut + 0x4000);
	Expect(unit.Decode(kBlock + 0x200, kAcodecAtrac3Plus) == kAcodecOk, "ATRAC3+ Decode ok (two blocks at once)");
	Expect(Get(kBlock + 0x200, 7) == 0, "ATRAC3+ writes nothing back into word 7");
	// MP3: size words out of range
	SetupBefore(kBlock + 0x400, m);
	Expect(unit.CheckNeedMem(kBlock + 0x400, kAcodecMp3) == kAcodecOk && unit.Init(kBlock + 0x400, kAcodecMp3) == kAcodecOk, "MP3 Init ok");
	SetupFrame(kBlock + 0x400, m, m.frames[0], kIn + 0x8000, kOut + 0x8000);
	Put(kBlock + 0x400, 7, 0);
	Expect(unit.Decode(kBlock + 0x400, kAcodecMp3) == kAcodecErrBuffer, "MP3 size 0 refused");
	Put(kBlock + 0x400, 7, 0xFFFFFFF0u);
	Expect(unit.Decode(kBlock + 0x400, kAcodecMp3) == kAcodecErrBuffer, "MP3 huge size refused");
	Put(kBlock + 0x400, 7, (uint32_t)m.frames[0].size()); Put(kBlock + 0x400, 9, 0);
	Expect(unit.Decode(kBlock + 0x400, kAcodecMp3) == kAcodecErrBuffer, "MP3 output size 0 refused");
	Put(kBlock + 0x400, 9, 0x1200);
	std::memset(Range(kIn + 0x8000, 4), 0, 4);   // not a frame header any more
	Expect(unit.Decode(kBlock + 0x400, kAcodecMp3) == kAcodecErrFrame, "MP3 non-frame refused");
	SetupFrame(kBlock + 0x400, m, m.frames[0], kIn + 0x8000, kOut + 0x8000);
	Put(kBlock + 0x400, 9, 16);                   // a tiny output buffer: refused, nothing written (B12; more in OutputSizeCases)
	std::memset(Range(kOut + 0x8000, 32), 0x55, 32);
	Expect(unit.Decode(kBlock + 0x400, kAcodecMp3) == kAcodecErrBuffer && Untouched(kOut + 0x8000, 32, 0x55), "MP3 output size below one frame refused");
	// ATRAC3 frame size rule (inferred): 192-byte doubled frames -> 192; different halves -> 384 for good;
	// a 384-byte frame with both channels the same -> 384; a frame neither decoder takes -> still undecided
	{
		Audiocodec u(Range);
		SetupBefore(kBlock, b); SetupInit(kBlock, b);
		Expect(u.Init(kBlock, kAcodecAtrac3) == kAcodecOk, "rule: Init");
		SetupFrame(kBlock, b, b.frames[0]);
		Expect(u.Decode(kBlock, kAcodecAtrac3) == kAcodecOk && u.Atrac3FrameSize(kBlock) == 192 && Get(kBlock, 7) == 192,
			"doubled 192-byte frame -> 192, word 7 = 192");
		SetupFrame(kBlock, b, b.frames[1]);
		Expect(u.Decode(kBlock, kAcodecAtrac3) == kAcodecOk && u.Atrac3FrameSize(kBlock) == 192, "stays 192");
		SetupFrame(kBlock, a, a.frames[3]);
		Expect(u.Decode(kBlock, kAcodecAtrac3) == kAcodecOk && u.Atrac3FrameSize(kBlock) == 384, "different halves -> 384");
		SetupFrame(kBlock, b, b.frames[2]);
		u.Decode(kBlock, kAcodecAtrac3);
		Expect(u.Atrac3FrameSize(kBlock) == 384, "stays 384 for good");
		Put(kBlock, 10, 6);
		u.Init(kBlock, kAcodecAtrac3);
		Expect(u.Atrac3FrameSize(kBlock) == 304, "word 10 = 6 -> 304");
		Put(kBlock, 10, 4);
		u.Init(kBlock, kAcodecAtrac3);
		std::vector<uint8_t> z(192, 0x00);   // neither decoder takes it: an error, and nothing decided yet
		SetupFrame(kBlock, b, z);
		Expect(u.Decode(kBlock, kAcodecAtrac3) == kAcodecErrFrame && u.Atrac3FrameSize(kBlock) == 0, "undecodable frame: error, undecided");
		std::vector<uint8_t> both(a.frames[0].begin(), a.frames[0].begin() + 192);   // a 384 frame, channel 1 in both halves
		SetupFrame(kBlock, b, both);
		Expect(u.Decode(kBlock, kAcodecAtrac3) == kAcodecOk && u.Atrac3FrameSize(kBlock) == 384, "384 frame with both sides the same -> 384");
	}
	// save state: streams come back ready, ATRAC3 frame size kept; a later Decode works
	{
		std::vector<AcodecSaved> saved = unit.Save();
		Audiocodec u(Range);
		u.Restore(saved);
		Expect(u.StreamCount() == unit.StreamCount(), "restore: same streams");
		SetupFrame(kBlock + 0x200, p, p.frames[1], kIn + 0x4000, kOut + 0x4000);
		Expect(u.Decode(kBlock + 0x200, kAcodecAtrac3Plus) == kAcodecOk, "restore: ATRAC3+ decodes");
		std::vector<AcodecSaved> junk(3);
		junk[0] = {kBlock, 0x1001, 3, 4, 999};
		junk[1] = {kBlock + 64, 0x1000, 3, 0, 0};
		junk[2] = {kBlock + 128, 77, 3, 0, 0};
		u.Restore(junk);
		Expect(u.Atrac3FrameSize(kBlock) == 0 && u.Decode(kBlock + 64, kAcodecAtrac3Plus) == kAcodecErrNotReady && u.StreamCount() == 2,
			"restore: damaged entries made harmless");
	}
	// more than 64 blocks: the oldest is forgotten, the newest kept
	{
		Audiocodec u(Range);
		for (uint32_t i = 0; i < 70; i++) {
			const uint32_t b = kBase + 0x200000 + i * 0x200;
			SetupBefore(b, m);
			u.Init(b, kAcodecMp3);
		}
		Expect(u.StreamCount() == Audiocodec::kMaxStreams, "64 streams at most");
		Expect(u.Decode(kBase + 0x200000, kAcodecMp3) == kAcodecErrNotReady, "oldest forgotten");
	}
	// rev-204 F1: an Init whose decoder fails to open leaves the earlier stream on that block working
	{
		Audiocodec u(Range);
		SetupBefore(kBlock, p); SetupInit(kBlock, p);
		Expect(u.Init(kBlock, kAcodecAtrac3Plus) == kAcodecOk, "F1: first Init");
		u.RefuseAtrac3PlusDecoderForTest(true);
		Expect(u.Init(kBlock, kAcodecAtrac3Plus) == kAcodecErrSetup, "F1: Init with a decoder that fails to open refused");
		u.RefuseAtrac3PlusDecoderForTest(false);
		SetupFrame(kBlock, p, p.frames[0]);
		Expect(u.Decode(kBlock, kAcodecAtrac3Plus) == kAcodecOk, "F1: earlier ATRAC3+ stream still decodes");
		if (Audiocodec::HasDecoder(kAcodecAac)) {
			const uint32_t ab = kBlock + 0x600;
			Stream aac;
			aac.codec = kAcodecAac;
			aac.setup = 44100;
			SetupBefore(ab, aac); SetupInit(ab, aac);
			Expect(u.Init(ab, kAcodecAac) == kAcodecOk, "F1: AAC Init");
			Put(ab, 10, 12345);   // not one of AAC's 13 sample rates
			Expect(u.Init(ab, kAcodecAac) == kAcodecErrSetup, "F1: AAC rate outside the table refused");
			if (!aacFile.empty()) {   // (a real frame: the earlier stream must still decode it, not just "be there")
				Stream real;
				if (Load("aac", aacFile.c_str(), real)) {
					SetupFrame(ab, real, real.frames[0], kIn + 0xC000, kOut + 0xC000);
					Expect(u.Decode(ab, kAcodecAac) == kAcodecOk, "F1: earlier AAC stream still decodes (0)");
				} else {
					Expect(false, "F1: AAC test file readable");
				}
			}
			// F3 for AAC: a restored stream whose decoder can't open is not ready
			std::vector<AcodecSaved> bad(1);
			bad[0] = {ab, kAcodecAac, 3, 12345, 0};
			u.Restore(bad);
			Expect(u.Decode(ab, kAcodecAac) == kAcodecErrNotReady, "F3: restored AAC stream without a decoder answers -3");
		}
	}
	// rev-204 F3: a restored ATRAC3+ stream whose decoder can't be made is not ready (-3, as after a refused Init)
	{
		Audiocodec u(Range);
		u.RefuseAtrac3PlusDecoderForTest(true);
		std::vector<AcodecSaved> saved(1);
		saved[0] = {kBlock + 0x200, kAcodecAtrac3Plus, 3, p.setup, 0};
		u.Restore(saved);
		SetupFrame(kBlock + 0x200, p, p.frames[0], kIn + 0x4000, kOut + 0x4000);
		Expect(u.Decode(kBlock + 0x200, kAcodecAtrac3Plus) == kAcodecErrNotReady, "F3: restored ATRAC3+ without a decoder answers -3");
	}
	// rev-204 F4: the 192 trial's decoder can't be made, the 384 decode works -> success, not -6
	{
		Audiocodec u(Range);
		u.RefuseAtrac3DecoderForTest(192);
		SetupBefore(kBlock, b); SetupInit(kBlock, b);
		u.Init(kBlock, kAcodecAtrac3);
		std::vector<uint8_t> both(a.frames[0].begin(), a.frames[0].begin() + 192);   // identical halves -> 192 is tried first
		SetupFrame(kBlock, b, both);
		Expect(u.Decode(kBlock, kAcodecAtrac3) == kAcodecOk && u.Atrac3FrameSize(kBlock) == 384, "F4: failed 192 trial, 384 works -> 0");
	}
	// rev-204 F2: a PSP save state from before this library (no section of ours) still loads; a round trip works
	{
		std::vector<u8> buf(256, 0);
		u8 *w = buf.data();
		PointerWrap pw(&w, PointerWrap::MODE_WRITE);
		{
			auto other = pw.Section("SomethingElse", 1);
			u32 x = 7;
			Do(pw, x);
		}
		u8 *r = buf.data();
		PointerWrap pr(&r, PointerWrap::MODE_READ);
		__sceAudiocodecDoState(pr);
		Expect(pr.error != PointerWrap::ERROR_FAILURE, "F2: state without our section loads");
		std::vector<u8> scratch(4096, 0);   // (measuring from a real buffer: a null start trips UBSan's null-offset check)
		u8 *measured = scratch.data();
		PointerWrap pm(&measured, PointerWrap::MODE_MEASURE);
		__sceAudiocodecDoState(pm);
		std::vector<u8> round(pm.Offset() + 16, 0);
		u8 *w2 = round.data();
		PointerWrap pw2(&w2, PointerWrap::MODE_WRITE);
		__sceAudiocodecDoState(pw2);
		u8 *r2 = round.data();
		PointerWrap pr2(&r2, PointerWrap::MODE_READ);
		__sceAudiocodecDoState(pr2);
		Expect(pw2.error != PointerWrap::ERROR_FAILURE && pr2.error == PointerWrap::ERROR_NONE, "F2: save and load round trip");
	}
	// The cases below come from the hands-on review (rev-204h C1-C4, ported to this file) plus the 304-byte restore.
	// C1: every codec's Decode leaves the caller's words alone over many frames (only ATRAC3 writes word 7)
	{
		Audiocodec u(Range);
		Stream aac;
		const bool haveAac = !aacFile.empty() && Audiocodec::HasDecoder(kAcodecAac) && Load("aac", aacFile.c_str(), aac);
		struct Case { Stream *s; int allowed; const char *name; } list[] = {
			{&a, 7, "ATRAC3 384"}, {&b, 7, "ATRAC3 192"}, {&p, -1, "ATRAC3+"}, {&m, -1, "MP3"}, {&m2, -1, "MPEG-2 MP3"}, {&aac, -1, "AAC"}};
		for (const Case &e : list) {
			if (e.s->frames.empty() || (e.s == &aac && !haveAac))
				continue;
			SetupBefore(kBlock, *e.s); SetupInit(kBlock, *e.s); Paint(kBlock);
			bool ok = u.Init(kBlock, e.s->codec) == kAcodecOk;
			for (size_t f = 0; ok && f < std::min<size_t>(e.s->frames.size(), 20); f++) {
				SetupFrame(kBlock, *e.s, e.s->frames[f]);
				ok = WordsKept(u, kBlock, e.s->codec, e.allowed);
			}
			const std::string what = std::string("C1: caller's words untouched over 20 Decodes: ") + e.name;
			Expect(ok, what.c_str());
			u.ReleaseEDRAM(kBlock);
		}
	}
	// C2: "least recently used" counts Decodes, not only Inits: 64 streams, the first one decodes, a 65th block arrives
	{
		Audiocodec u(Range);
		auto blk = [](uint32_t i) { return kBase + 0x200000 + i * 0x200; };
		for (uint32_t i = 0; i < 64; i++) {
			SetupBefore(blk(i), m);
			u.Init(blk(i), kAcodecMp3);
		}
		SetupFrame(blk(0), m, m.frames[0]);
		const int first = u.Decode(blk(0), kAcodecMp3);
		SetupBefore(blk(64), m);
		u.Init(blk(64), kAcodecMp3);
		SetupFrame(blk(0), m, m.frames[1]);
		const int kept = u.Decode(blk(0), kAcodecMp3);
		SetupFrame(blk(1), m, m.frames[1]);
		const int gone = u.Decode(blk(1), kAcodecMp3);
		Expect(first == kAcodecOk && kept == kAcodecOk && gone == kAcodecErrNotReady && u.StreamCount() == 64,
			"C2: the recently decoded block is kept, the least recently used one forgotten");
	}
	// C3: Save keeps each stream's own stage and the decided ATRAC3 192 size; a stream that only had GetEDRAM stays not ready
	{
		Audiocodec u(Range);
		SetupBefore(kBlock, b); SetupInit(kBlock, b);
		u.Init(kBlock, kAcodecAtrac3);
		SetupFrame(kBlock, b, b.frames[0]);
		u.Decode(kBlock, kAcodecAtrac3);
		SetupBefore(kBlock + 0x400, m);
		u.CheckNeedMem(kBlock + 0x400, kAcodecMp3);
		u.GetEDRAM(kBlock + 0x400, kAcodecMp3);
		Audiocodec v(Range);
		v.Restore(u.Save());
		SetupFrame(kBlock, b, b.frames[1]);
		const int r = v.Decode(kBlock, kAcodecAtrac3);
		SetupFrame(kBlock + 0x400, m, m.frames[0], kIn + 0x8000, kOut + 0x8000);
		Expect(v.Atrac3FrameSize(kBlock) == 192 && r == kAcodecOk && Get(kBlock, 7) == 192 &&
			v.Decode(kBlock + 0x400, kAcodecMp3) == kAcodecErrNotReady, "C3: restore keeps the 192 decision; a GetEDRAM-only stream stays not ready");
	}
	// 304: word 10 = 6 survives Save/Restore (no 304-byte material exists, so this is the only guard of that path)
	{
		Audiocodec u(Range);
		SetupBefore(kBlock, a); SetupInit(kBlock, a);
		Put(kBlock, 10, 6);
		Expect(u.Init(kBlock, kAcodecAtrac3) == kAcodecOk && u.Atrac3FrameSize(kBlock) == 304, "304: Init with word 10 = 6");
		std::vector<AcodecSaved> saved = u.Save();
		Audiocodec v(Range);
		v.Restore(saved);
		Expect(v.Atrac3FrameSize(kBlock) == 304, "304: Save/Restore keeps 304");
		for (auto &e : saved)
			e.atrac3Frame = 0;   // (a state that lost the size: Restore works it out again from word 10)
		v.Restore(saved);
		Expect(v.Atrac3FrameSize(kBlock) == 304, "304: Restore works 304 out from word 10");
	}
	// C4: an MPEG-2 frame the decoder can't sound yet (its bit reservoir starts in an earlier frame) gives exactly 576
	// samples of silence and nothing after them
	if (!m2.frames.empty()) {
		Audiocodec u(Range);
		int tried = 0, good = 0;
		for (size_t f = 3; f < m2.frames.size() && tried < 8; f++) {
			SetupBefore(kBlock, m2); SetupInit(kBlock, m2);
			if (u.Init(kBlock, kAcodecMp3) != kAcodecOk)
				break;
			SetupFrame(kBlock, m2, m2.frames[f]);
			uint8_t *o = Range(kOut, 0x1200);
			std::memset(o, 0x55, 0x1200);
			if (u.Decode(kBlock, kAcodecMp3) != kAcodecOk)
				continue;
			bool silent = true;
			for (int i = 0; i < 576 * 4; i++)
				silent = silent && o[i] == 0;
			if (!silent)
				continue;   // (that frame needed no reservoir)
			tried++;
			good += o[576 * 4] == 0x55;
		}
		printf("  C4: %d reservoir frames tried\n", tried);
		Expect(tried > 0 && good == tried, "C4: MPEG-2 reservoir frame -> 576 silent samples, not 1152");
	}
	MoreCases(a, b, p, m, aacFile);
	ChoiceCases(a, b);
	RestoreCases(a, b, p);
	OutputSizeCases(m, m2, aacFile);
	printf("selftest: %d failures\n", g_fails);
	return g_fails ? 1 : 0;
}

// damaged input: flipped bytes in frames, random words in the block, random calls; only a crash (ASan) can fail it
int Fuzz(const std::string &kind, const char *in, int count, unsigned seed) {
	Stream s;
	if (!Load(kind, in, s)) { printf("refused\n"); return 2; }
	std::mt19937 rng(seed);
	Audiocodec unit(Range);
	long ok = 0, errors = 0;
	for (int i = 0; i < count; i++) {
		SetupBefore(kBlock, s);
		unit.CheckNeedMem(kBlock, s.codec);
		SetupInit(kBlock, s);
		if (rng() % 8 == 0) Put(kBlock, 10, rng());
		unit.Init(kBlock, s.codec);
		for (int k = 0; k < 6; k++) {
			std::vector<uint8_t> f = s.frames[rng() % s.frames.size()];
			const int flips = rng() % 12;
			for (int j = 0; j < flips && !f.empty(); j++)
				f[rng() % f.size()] ^= (uint8_t)(1 + rng() % 255);
			if (rng() % 10 == 0 && f.size() > 2) f.resize(rng() % f.size());
			SetupFrame(kBlock, s, f);
			switch (rng() % 12) {
			case 0: {   // a random pointer or size word (drawn into locals first: the order arguments are worked out in differs between compilers)
				const int word = 6 + (int)(rng() % 5);
				const uint32_t value = rng();
				Put(kBlock, word, value);
				break;
			}
			case 1: Put(kBlock, 7, rng() % 20000); break;
			case 2: Put(kBlock, 8, kBase + kSize - rng() % 9000); break;  // output near the end of memory
			case 3: unit.ReleaseEDRAM(kBlock); break;
			case 4: unit.Init(kBlock, s.codec); break;
			default: break;
			}
			const int r = unit.Decode(kBlock, rng() % 20 ? s.codec : 0x1000 + rng() % 4);
			(r < 0 ? errors : ok)++;
		}
	}
	printf("fuzz %s: %d rounds, %ld decodes ok, %ld refused\n", kind.c_str(), count, ok, errors);
	return 0;
}

}  // namespace

int main(int argc, char **argv) {
	const std::string mode = argc > 1 ? argv[1] : "";
	if (mode == "decode" && argc == 5) return Decode(argv[2], argv[3], argv[4]);
	if (mode == "pack" && argc == 5) return Pack(argv[2], argv[3], argv[4]);
	if (mode == "selftest" && argc >= 6 && argc <= 8)
		return SelfTest(argv[2], argv[3], argv[4], argv[5], argc > 6 ? argv[6] : "", argc > 7 ? argv[7] : "");
	if (mode == "fuzz" && argc == 6) return Fuzz(argv[2], argv[3], atoi(argv[4]), (unsigned)strtoul(argv[5], nullptr, 10));
	if (mode == "starts" && (argc == 3 || argc == 4)) {
		Stream s;
		if (!Load("at3", argv[2], s)) return 2;
		return PrintStarts(s, argc == 4 ? atoi(argv[3]) : 20) ? 0 : 1;
	}
	if (mode == "info" && argc == 3) {
		Stream s;
		if (!Load("at3plus", argv[2], s)) return 2;
		const Atrac3PlusInfo info = DecodeAtrac3PlusInfo(s.setup);
		printf("word10 0x%04x%s frame %d (file says %d) channels %d\n", s.setup, s.setupMade ? " (made by the test)" : "",
			info.frameSize, s.frameSize, info.channels);
		return info.frameSize == s.frameSize ? 0 : 1;
	}
	fprintf(stderr, "usage: see the top of families/psp/audiocodec_test.cpp\n");
	return 1;
}
