// SPDX-License-Identifier: GPL-3.0-or-later
// RecompArch: our own sceAudiocodec (the PSP library games call to decode ATRAC3, ATRAC3+, MP3 and AAC frames themselves).
// Clean-room tier T2, unit A: written only from the role-A layout note (facts from LightMP3 (GPL-2.0+) and cooleyes'
// libpmp (GPL-2.0+) via that note, no code taken), PSPSDK's pspaudiocodec.h (BSD: names, prototypes, codec numbers) and
// the decoders this project already has (FFmpeg's ATRAC decoders in at3_standalone, minimp3, optionally the system's
// libavcodec for AAC). Never seen by the writer: PPSSPP's sceAudiocodec, any other emulator's version, Sony's files.
// Every choice the note does not settle is marked "INFERRED" here and in PSP-MEDIA-DESIGN.md 11.5: not verified on a PSP.
//
// This part knows nothing of PPSSPP's memory or HLE tables (audiocodec_hle.cpp joins them), so tests can drive it with a
// pretend console memory (audiocodec_test.cpp).
#pragma once
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <vector>

namespace recomp_psp {

// The console's memory as this unit sees it: a host pointer to [address, address + size), or nullptr if any byte of
// that range is outside the console's memory (or size is 0).
using GuestRange = std::function<uint8_t *(uint32_t address, uint32_t size)>;

// Codec numbers (PSPSDK pspaudiocodec.h, BSD).
enum : int { kAcodecAtrac3Plus = 0x1000, kAcodecAtrac3 = 0x1001, kAcodecMp3 = 0x1002, kAcodecAac = 0x1003 };

// Our own return values (the note: callers only test "negative = failure"; the console's own codes are unknown, so
// these are deliberately not made to look like them). 0 = success for every call (INFERRED: the note gives no value).
enum AcodecResult : int {
	kAcodecOk = 0,
	kAcodecErrBlock = -1,        // the block's 65 words are not all in the console's memory
	kAcodecErrCodec = -2,        // unknown codec number, or a codec this build has no decoder for (AAC without libavcodec)
	kAcodecErrNotReady = -3,     // Decode on a block that had no successful Init (or was released)
	kAcodecErrWrongCodec = -4,   // Decode with another codec number than Init had
	kAcodecErrBuffer = -5,       // input or output range not in memory, or a size word out of range
	kAcodecErrSetup = -6,        // Init's set-up words can't describe a stream we can decode
	kAcodecErrFrame = -7,        // the decoder refused this frame (damaged data)
};

constexpr int kAcodecBlockWords = 65;   // the note: 65 unsigned 32-bit words (260 bytes)

// Word numbers the note gives (byte offset = 4 x word).
enum : int {
	kWordInput = 6,        // input frame address (ATRAC3+: 8-byte prefix, then the frame)
	kWordInputSize = 7,    // MP3/AAC: input frame size; ATRAC3: written back = bytes used
	kWordOutput = 8,       // output buffer address (16-bit stereo PCM)
	kWordOutputSize = 9,   // MP3/AAC: output buffer size in bytes
	kWordSetup = 10,       // ATRAC3: mode (6 = 304-byte frames); ATRAC3+: codec information; AAC: sample rate; MP3: frame size again
};

// One stream's state as a save state keeps it (decoder history is not kept: after loading, the next frame starts a
// fresh decoder, which can be heard as a click at most).
struct AcodecSaved {
	uint32_t block = 0;
	int32_t codec = 0;
	int32_t stage = 0;
	uint32_t setup = 0;
	int32_t atrac3Frame = 0;
	int32_t atrac3Coding = 0;    // 0 = not decided, 1 = channels apart, 2 = joint (0 in states from before it was saved)
	int32_t atrac3Sure384 = 0;   // 1 = a frame with two different halves was seen, so 384 is certain (same)
};

class Audiocodec {
public:
	explicit Audiocodec(GuestRange range);
	~Audiocodec();
	Audiocodec(const Audiocodec &) = delete;
	Audiocodec &operator=(const Audiocodec &) = delete;

	// The five calls; block = the block's console address. ReleaseEDRAM takes no codec.
	int CheckNeedMem(uint32_t block, int codec);
	int GetEDRAM(uint32_t block, int codec);
	int Init(uint32_t block, int codec);
	int Decode(uint32_t block, int codec);
	int ReleaseEDRAM(uint32_t block);

	void Clear();                                   // forget every stream (emulator start / stop)
	std::vector<AcodecSaved> Save() const;
	void Restore(const std::vector<AcodecSaved> &saved);

	static bool HasDecoder(int codec);              // whether this build decodes that codec
	size_t StreamCount() const { return streams_.size(); }
	int Atrac3FrameSize(uint32_t block) const;      // for tests: ATRAC3 frame size last decided for the block (0 = none)
	// for tests: ATRAC3 stereo coding in use for the block (0 = none yet, 1 = channels apart, 2 = joint) and whether it was
	// taken because the other coding, tried or used before it, was refused
	int Atrac3CodingForTest(uint32_t block) const;
	bool Atrac3CodingRetriedForTest(uint32_t block) const;

	static constexpr size_t kMaxStreams = 64;       // blocks remembered at once; the least recently used goes first

	// For tests only: make opening a decoder fail, to reach the paths a real failure would take (rev-204 F1/F3/F4).
	void RefuseAtrac3DecoderForTest(int frameSize) { testRefuseAtrac3Frame_ = frameSize; }   // 0 = off
	void RefuseAtrac3PlusDecoderForTest(bool refuse) { testRefusePlus_ = refuse; }

	struct Stream;

private:
	Stream *Find(uint32_t block);
	Stream &Touch(uint32_t block, int codec);
	bool BlockOk(uint32_t block) const;
	uint32_t Word(uint32_t block, int n) const;
	void SetWord(uint32_t block, int n, uint32_t value) const;
	int DecodeAtrac3(uint32_t block, Stream &s);
	int DecodeAtrac3Plus(uint32_t block, Stream &s);
	int DecodeMp3(uint32_t block, Stream &s);
	int DecodeAac(uint32_t block, Stream &s);

	GuestRange range_;
	std::map<uint32_t, std::unique_ptr<Stream>> streams_;
	uint64_t clock_ = 0;   // use counter for "least recently used"
	int testRefuseAtrac3Frame_ = 0;
	bool testRefusePlus_ = false;
};

// ATRAC3+ codec information (word 10) -> frame size and channels. Public facts (FFmpeg's OMA reader): read as a
// big-endian 16-bit value with the file's first byte high, the low 10 bits are frame size / 8 - 1 and bits 10-12 a
// channel layout number (1 = mono, 2 = stereo, higher = more channels). Word 10 holds the file's first byte LOW (note).
// Bits 13-15 are a sample-rate number (FFmpeg's OMA reader, public): 0-4 = 32000, 44100, 48000, 88200, 96000 Hz; 5-7 are
// not rates (B18: Init refuses them, as it refuses channel layout 0).
struct Atrac3PlusInfo {
	int frameSize = 0;
	int channels = 0;
	int channelId = 0;   // bits 10-12 as they are (0 = invalid, 1 = mono, 2 = stereo, 3-7 = more channels)
	int rateIndex = 0;   // bits 13-15 as they are
	int rate = 0;        // Hz, 0 for rate numbers 5-7
};
constexpr Atrac3PlusInfo DecodeAtrac3PlusInfo(uint32_t word10) {
	const uint32_t fileOrder = ((word10 & 0xFF) << 8) | ((word10 >> 8) & 0xFF);
	const int layout = (int)((fileOrder >> 10) & 7);
	const int rateIndex = (int)((fileOrder >> 13) & 7);
	constexpr int kChannels[8] = {0, 1, 2, 3, 4, 6, 7, 8};
	constexpr int kRates[8] = {32000, 44100, 48000, 88200, 96000, 0, 0, 0};
	return Atrac3PlusInfo{(int)((fileOrder & 0x3FF) + 1) * 8, kChannels[layout], layout, rateIndex, kRates[rateIndex]};
}
// 2048-byte stereo frames at 44.1 kHz are the file bytes 0x28 0xFF (0x28FF: rate number 1, layout 2, 255), so word 10 = 0xFF28
static_assert(DecodeAtrac3PlusInfo(0xFF28).frameSize == 2048 && DecodeAtrac3PlusInfo(0xFF28).channels == 2, "ATRAC3+ info");
static_assert(DecodeAtrac3PlusInfo(0xFF28).rate == 44100 && DecodeAtrac3PlusInfo(0xFFE8).rate == 0, "rate number 1 = 44.1 kHz, 7 = none");
static_assert(DecodeAtrac3PlusInfo(0x0000).channels == 0 && DecodeAtrac3PlusInfo(0xFF24).channels == 1, "layout 0 = none, 1 = mono");

}  // namespace recomp_psp
