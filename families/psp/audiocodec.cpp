// SPDX-License-Identifier: GPL-3.0-or-later
// RecompArch: our own sceAudiocodec, the part that decodes (see audiocodec.h for where its facts come from).
// The block's layout below follows the role-A note only; "INFERRED" marks what we chose where the note is silent.
#include "audiocodec.h"

#include <algorithm>
#include <cmath>
#include <cstring>

#include "Core/HW/SimpleAudioDec.h"
#include "Core/HW/Atrac3Standalone.h"
#include "ext/minimp3/minimp3.h"

#ifdef RECOMP_PSP_SYSTEM_AAC
extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/channel_layout.h>
}
#endif

namespace recomp_psp {

namespace {

// Output sizes (the note): ATRAC3 1024 stereo frames, ATRAC3+ 2048, both 16-bit interleaved.
constexpr int kAtrac3Samples = 1024;
constexpr int kAtrac3PlusSamples = 2048;
constexpr int kAtrac3Buffer = 384;          // callers' ATRAC3 input buffers (192-byte frames arrive twice in it)
constexpr int kAtrac3PlusPrefix = 8;        // 0x0F 0xD0, the two codec-information bytes, 4 zero bytes
constexpr uint32_t kMaxCodedFrame = 8192;   // largest MP3/AAC input frame we take (our limit; MP3 frames are under 3 KB)
constexpr uint32_t kMaxOutput = 0x10000;    // largest MP3/AAC output size word we take (our limit)

int16_t ToS16(float f) {   // float sample -> 16-bit, clamped (our own rounding: nearest)
	const float v = std::nearbyint(f * 32767.0f);
	return (int16_t)std::clamp(v, -32768.0f, 32767.0f);
}

#ifdef RECOMP_PSP_SYSTEM_AAC
// AAC through the system's libavcodec (LGPL, linked only when RECOMP_PSP_SYSTEM_AAC is set at build time).
class AacDecoder {
public:
	~AacDecoder() {
		avcodec_free_context(&ctx_);
		av_packet_free(&packet_);
		av_frame_free(&frame_);
	}
	// AAC-LC, stereo, at the rate word 10 gives. The decoder still follows an ADTS header if the frames carry one.
	bool Open(uint32_t rate) {
		static const uint32_t kRates[13] = {96000, 88200, 64000, 48000, 44100, 32000, 24000, 22050, 16000, 12000, 11025, 8000, 7350};
		int index = -1;
		for (int i = 0; i < 13; i++)
			if (kRates[i] == rate)
				index = i;
		const AVCodec *codec = avcodec_find_decoder(AV_CODEC_ID_AAC);
		if (index < 0 || !codec)
			return false;
		ctx_ = avcodec_alloc_context3(codec);
		packet_ = av_packet_alloc();
		frame_ = av_frame_alloc();
		if (!ctx_ || !packet_ || !frame_)
			return false;
		// AudioSpecificConfig (ISO/IEC 14496-3, public): 5 bits object type 2 (LC), 4 bits rate index, 4 bits channels 2
		ctx_->extradata = (uint8_t *)av_mallocz(2 + AV_INPUT_BUFFER_PADDING_SIZE);
		if (!ctx_->extradata)
			return false;
		ctx_->extradata[0] = (uint8_t)((2 << 3) | (index >> 1));
		ctx_->extradata[1] = (uint8_t)(((index & 1) << 7) | (2 << 3));
		ctx_->extradata_size = 2;
		ctx_->sample_rate = (int)rate;
		av_channel_layout_default(&ctx_->ch_layout, 2);
		return avcodec_open2(ctx_, codec, nullptr) >= 0;
	}
	// One frame in; stereo 16-bit out. Returns samples per channel (0 = the decoder held it back), or -1.
	int Decode(const uint8_t *in, uint32_t size, int16_t *out, int maxSamples) {
		scratch_.assign(in, in + size);
		scratch_.resize(size + AV_INPUT_BUFFER_PADDING_SIZE, 0);   // (libavcodec reads a little past the end)
		packet_->data = scratch_.data();
		packet_->size = (int)size;
		if (avcodec_send_packet(ctx_, packet_) < 0)
			return -1;
		const int got = avcodec_receive_frame(ctx_, frame_);
		if (got == AVERROR(EAGAIN))
			return 0;
		if (got < 0)
			return -1;
		const int channels = frame_->ch_layout.nb_channels;
		const int n = std::min(frame_->nb_samples, maxSamples);
		if (channels < 1)
			return -1;
		for (int i = 0; i < n; i++) {
			for (int c = 0; c < 2; c++) {
				const int from = c < channels ? c : 0;   // mono: both sides the same
				int16_t v = 0;
				switch (frame_->format) {
				case AV_SAMPLE_FMT_FLTP: v = ToS16(((const float *)frame_->extended_data[from])[i]); break;
				case AV_SAMPLE_FMT_FLT: v = ToS16(((const float *)frame_->extended_data[0])[i * channels + from]); break;
				case AV_SAMPLE_FMT_S16P: v = ((const int16_t *)frame_->extended_data[from])[i]; break;
				case AV_SAMPLE_FMT_S16: v = ((const int16_t *)frame_->extended_data[0])[i * channels + from]; break;
				default: return -1;
				}
				out[i * 2 + c] = v;
			}
		}
		av_frame_unref(frame_);
		return n;
	}

private:
	AVCodecContext *ctx_ = nullptr;
	AVPacket *packet_ = nullptr;
	AVFrame *frame_ = nullptr;
	std::vector<uint8_t> scratch_;
};
#endif

}  // namespace

// One block's stream. Kept here, outside the console's memory, keyed by the block's address: the note says callers'
// own words must not be overwritten and nobody knows which words the console's library keeps its state in (gap 1).
struct Audiocodec::Stream {
	int codec = 0;
	int stage = 0;          // 1 after CheckNeedMem, 2 after GetEDRAM, 3 after a successful Init
	uint32_t setup = 0;     // word 10 as Init saw it
	uint64_t lastUse = 0;
	// ATRAC3: the frame size in use (0 = not decided yet) and a decoder per frame size
	int atrac3Frame = 0;
	std::unique_ptr<AudioDecoder> atrac3[3];   // 192, 304, 384 bytes
	// ATRAC3 stereo coding (B17, INFERRED: decided in band from the first frame, see DecodeAtrac3): 0 = not yet,
	// 1 = channels coded apart ("single"), 2 = joint; and whether the first choice failed and the other one was taken
	int atrac3Coding = 0;
	bool atrac3CodingRetried = false;
	// ATRAC3+
	std::unique_ptr<AudioDecoder> atrac3plus;
	int plusFrame = 0;
	// MP3
	std::unique_ptr<mp3dec_t> mp3;
#ifdef RECOMP_PSP_SYSTEM_AAC
	std::unique_ptr<AacDecoder> aac;
#endif
	void DropDecoders() {
		for (auto &d : atrac3)
			d.reset();
		atrac3plus.reset();
		mp3.reset();
#ifdef RECOMP_PSP_SYSTEM_AAC
		aac.reset();
#endif
		atrac3Frame = 0;
		ForgetAtrac3Coding();
		plusFrame = 0;
	}
	// a new frame size (or a new stream) chooses its stereo coding again; decoders made for the old choice go
	void ForgetAtrac3Coding() {
		for (auto &d : atrac3)
			d.reset();
		atrac3Coding = 0;
		atrac3CodingRetried = false;
	}
};

Audiocodec::Audiocodec(GuestRange range) : range_(std::move(range)) {}
Audiocodec::~Audiocodec() = default;

bool Audiocodec::HasDecoder(int codec) {
	switch (codec) {
	case kAcodecAtrac3:
	case kAcodecAtrac3Plus:
	case kAcodecMp3:
		return true;
	case kAcodecAac:
#ifdef RECOMP_PSP_SYSTEM_AAC
		return avcodec_find_decoder(AV_CODEC_ID_AAC) != nullptr;
#else
		return false;
#endif
	default:
		return false;
	}
}

bool Audiocodec::BlockOk(uint32_t block) const {
	return range_(block, kAcodecBlockWords * 4) != nullptr;
}

uint32_t Audiocodec::Word(uint32_t block, int n) const {
	const uint8_t *p = range_(block + 4 * n, 4);
	return p ? (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24 : 0;
}

void Audiocodec::SetWord(uint32_t block, int n, uint32_t value) const {
	if (uint8_t *p = range_(block + 4 * n, 4)) {
		p[0] = (uint8_t)value;
		p[1] = (uint8_t)(value >> 8);
		p[2] = (uint8_t)(value >> 16);
		p[3] = (uint8_t)(value >> 24);
	}
}

Audiocodec::Stream *Audiocodec::Find(uint32_t block) {
	auto it = streams_.find(block);
	return it == streams_.end() ? nullptr : it->second.get();
}

// The block's stream, made if new; another codec than before starts it over. INFERRED: when 64 blocks are in use the
// least recently used is forgotten (a game that never releases its blocks still gets new ones).
Audiocodec::Stream &Audiocodec::Touch(uint32_t block, int codec) {
	Stream *s = Find(block);
	if (!s) {
		if (streams_.size() >= kMaxStreams) {
			auto oldest = std::min_element(streams_.begin(), streams_.end(),
				[](const auto &a, const auto &b) { return a.second->lastUse < b.second->lastUse; });
			streams_.erase(oldest);
		}
		s = (streams_[block] = std::make_unique<Stream>()).get();
	}
	if (s->codec != codec) {
		s->DropDecoders();
		s->codec = codec;
		s->stage = 0;
	}
	s->lastUse = ++clock_;
	return *s;
}

// CheckNeedMem: INFERRED: answers success and writes nothing. The note: no homebrew reads its answer, and which word
// would carry it is unknown (gap 1); we need no memory of the game's, so there is nothing to ask for.
int Audiocodec::CheckNeedMem(uint32_t block, int codec) {
	if (!BlockOk(block))
		return kAcodecErrBlock;
	if (!HasDecoder(codec))
		return kAcodecErrCodec;
	Stream &s = Touch(block, codec);
	s.DropDecoders();
	s.stage = 1;
	return kAcodecOk;
}

// GetEDRAM: INFERRED: we use no EDRAM, so success and nothing written (gap 1). Not required before Init.
int Audiocodec::GetEDRAM(uint32_t block, int codec) {
	if (!BlockOk(block))
		return kAcodecErrBlock;
	if (!HasDecoder(codec))
		return kAcodecErrCodec;
	Stream &s = Touch(block, codec);
	s.stage = std::max(s.stage, 2);
	return kAcodecOk;
}

// Init reads the set-up words the note lists for each codec and opens the decoder. INFERRED: works without
// CheckNeedMem/GetEDRAM first (every source calls them; nothing says the console insists).
int Audiocodec::Init(uint32_t block, int codec) {
	if (!BlockOk(block))
		return kAcodecErrBlock;
	if (!HasDecoder(codec))
		return kAcodecErrCodec;
	const uint32_t setup = Word(block, kWordSetup);
	// Everything that can refuse (set-up words, opening the decoder) happens before the block's stream is touched, so a
	// refused Init leaves an earlier stream on that block as it was (review rev-204 F1).
	std::unique_ptr<AudioDecoder> plus;
	int plusFrame = 0;
#ifdef RECOMP_PSP_SYSTEM_AAC
	std::unique_ptr<AacDecoder> aac;
#endif
	switch (codec) {
	case kAcodecAtrac3Plus: {
		const Atrac3PlusInfo info = DecodeAtrac3PlusInfo(setup);
		// (B18: rate numbers 5-7 name no rate and layout 0 no channels: refused. Our decoder wrapper gives one or two
		// channels, so layouts 3-7 are refused too. INFERRED: mono is decoded and sent to both sides, 8192 bytes out)
		if (info.rate == 0 || info.channels < 1 || info.channels > 2)
			return kAcodecErrSetup;
		if (!testRefusePlus_)
			plus.reset(CreateAtrac3PlusAudio(info.channels, info.frameSize));
		if (!plus)
			return kAcodecErrSetup;
		plusFrame = info.frameSize;
		break;
	}
	case kAcodecAac:
#ifdef RECOMP_PSP_SYSTEM_AAC
		aac = std::make_unique<AacDecoder>();
		if (!aac->Open(setup))   // (refuses a rate outside AAC's 13 sample rates)
			return kAcodecErrSetup;
		break;
#else
		return kAcodecErrCodec;
#endif
	default:
		break;
	}
	Stream &s = Touch(block, codec);
	s.DropDecoders();
	s.setup = setup;
	switch (codec) {
	case kAcodecAtrac3:
		// ATRAC3: word 10 = 6 means 304-byte frames (note); for 4 the frame size is decided at the first Decode (gap 6).
		// Word 44 (the note: most likely the channel count, always 2) is not read: INFERRED: always stereo (gap 4).
		if (setup == 6)
			s.atrac3Frame = 304;
		break;
	case kAcodecAtrac3Plus:
		s.atrac3plus = std::move(plus);
		s.plusFrame = plusFrame;
		break;
	case kAcodecMp3:
		s.mp3 = std::make_unique<mp3dec_t>();
		mp3dec_init(s.mp3.get());
		break;
#ifdef RECOMP_PSP_SYSTEM_AAC
	case kAcodecAac:
		s.aac = std::move(aac);
		break;
#endif
	}
	s.stage = 3;
	return kAcodecOk;
}

int Audiocodec::Decode(uint32_t block, int codec) {
	if (!BlockOk(block))
		return kAcodecErrBlock;
	Stream *s = Find(block);
	if (!s || s->stage != 3)
		return kAcodecErrNotReady;
	if (s->codec != codec)
		return kAcodecErrWrongCodec;
	s->lastUse = ++clock_;
	switch (codec) {
	case kAcodecAtrac3: return DecodeAtrac3(block, *s);
	case kAcodecAtrac3Plus: return DecodeAtrac3Plus(block, *s);
	case kAcodecMp3: return DecodeMp3(block, *s);
	case kAcodecAac: return DecodeAac(block, *s);
	default: return kAcodecErrCodec;
	}
}

// The note: ReleaseEDRAM may come on a block that never had GetEDRAM, or twice; it must be harmless.
int Audiocodec::ReleaseEDRAM(uint32_t block) {
	if (!BlockOk(block))
		return kAcodecErrBlock;
	streams_.erase(block);
	return kAcodecOk;
}

// ATRAC3. The frame size is not in the block (note, gap 6). INFERRED rule:
//   word 10 = 6 -> 304. Otherwise 384 bytes are read. 192-byte frames arrive as two identical copies (note), but a
//   384-byte frame can have identical halves too (both channels the same, e.g. silence). So at the first frame after
//   Init that decodes at all: halves that differ -> 384; identical halves -> tried as a 192-byte frame first (FFmpeg's
//   decoder refuses a frame whose second sound unit doesn't start the way the stream's stereo coding needs, which a
//   384-byte frame's first half normally doesn't), 192 if the decoder takes it, else 384. The stereo coding of each
//   try comes from the frame itself (decodeAs below, B17).
//   Later frames keep that size, except that halves that differ switch a 192 decision to 384 for good (a caller
//   doubling 192-byte frames never sends different halves). Known risk: a 384-byte stream whose first frame has
//   identical halves that the decoder also takes as joint stereo is decoded wrongly until its first frame with
//   different halves (tools/psp/audiocodec_check.sh measures this with a file whose two sides are the same).
int Audiocodec::DecodeAtrac3(uint32_t block, Stream &s) {
	const uint32_t inAddr = Word(block, kWordInput), outAddr = Word(block, kWordOutput);
	const int readSize = s.atrac3Frame == 304 ? 304 : kAtrac3Buffer;
	const uint8_t *in = range_(inAddr, readSize);
	uint8_t *out = range_(outAddr, kAtrac3Samples * 4);
	if (!in || !out)
		return kAcodecErrBuffer;
	int16_t pcm[kAtrac3Samples * 2] = {};
	bool setupFailed = false;
	// make the decoder for one frame size and stereo coding. FFmpeg's ATRAC3 decoder takes RIFF-style extradata
	// (public): LE16 1, 4 bytes we fill with the 2-channel value, LE16 coding mode twice (0 = apart, 1 = joint), LE16 1.
	auto open = [&](std::unique_ptr<AudioDecoder> &decoder, int frame, bool joint) {
		uint8_t extra[14]{};
		extra[0] = 1;
		extra[3] = 2 << 3;
		extra[6] = joint;
		extra[8] = joint;
		extra[10] = 1;
		decoder.reset();
		if (frame != testRefuseAtrac3Frame_)
			decoder.reset(CreateAtrac3Audio(2, frame, extra, sizeof(extra)));
		if (!decoder || !decoder->IsOK()) {
			decoder.reset();
			setupFailed = true;
			return false;
		}
		return true;
	};
	auto run = [&](AudioDecoder &decoder, int frame) {
		int used = 0, got = 0;
		std::memset(pcm, 0, sizeof(pcm));
		return decoder.Decode(in, frame, &used, 2, pcm, &got) && got >= 0 && got <= kAtrac3Samples;
	};
	// decode one frame of the given size. The stereo coding is not in the block (W10 is 4 for both 384-byte frames, coded
	// apart, and 192-byte ones, joint), so it is chosen in band, once per stream: INFERRED (B17, NOTE 4.1). With channels
	// coded apart, the second channel's half starts with the same sound-unit id 0x28 (top six bits 101000) as the first;
	// joint coding stores that half differently. So the frame's byte at frame size / 2 (96, 152 or 192 bytes into the
	// frame; for a doubled 192-byte frame that is byte 96, never the second copy at 192) picks the first try; if the
	// first frame fails with it, the other coding is tried once. Nothing is decided if both fail.
	auto decodeAs = [&](int frame) {
		std::unique_ptr<AudioDecoder> &decoder = s.atrac3[frame == 192 ? 0 : frame == 304 ? 1 : 2];
		if (s.atrac3Coding != 0) {
			if (!decoder && !open(decoder, frame, s.atrac3Coding == 2))
				return false;
			return run(*decoder, frame);
		}
		const bool firstJoint = (in[frame / 2] & 0xFC) != 0xA0;
		for (int attempt = 0; attempt < 2; attempt++) {
			const bool joint = attempt == 0 ? firstJoint : !firstJoint;
			if (!open(decoder, frame, joint))
				return false;
			if (run(*decoder, frame)) {
				s.atrac3Coding = joint ? 2 : 1;
				s.atrac3CodingRetried = attempt == 1;
				return true;
			}
		}
		decoder.reset();
		return false;
	};
	bool ok;
	if (s.atrac3Frame == 304) {
		ok = decodeAs(304);
	} else {
		const bool same = std::memcmp(in, in + 192, 192) == 0;
		if (s.atrac3Frame == 0 && same) {
			ok = decodeAs(192);
			if (ok) {
				s.atrac3Frame = 192;
			} else {
				s.atrac3[0].reset();   // (the trial's decoder history is thrown away)
				setupFailed = false;   // (only the 384 attempt's answer counts now: rev-204 F4)
				ok = decodeAs(384);
				if (ok)
					s.atrac3Frame = 384;
			}
		} else {
			if (!same && s.atrac3Frame != 384) {
				s.ForgetAtrac3Coding();   // (a 192 decision was wrong: the 384 frames choose their coding afresh)
				s.atrac3Frame = 0;
			}
			ok = decodeAs(s.atrac3Frame == 192 ? 192 : 384);
			if (ok)
				s.atrac3Frame = s.atrac3Frame == 192 ? 192 : 384;
		}
	}
	if (setupFailed)
		return kAcodecErrSetup;
	if (!ok)
		return kAcodecErrFrame;
	const int frame = s.atrac3Frame;
	std::memcpy(out, pcm, sizeof(pcm));   // (a short frame: the rest stays silent)
	// The note: word 7 = input bytes used, read back by callers that feed 384-byte frames straight from a file.
	// INFERRED for 192/304 (gap 3): the frame size, not the 384 bytes a doubling caller handed over.
	SetWord(block, kWordInputSize, (uint32_t)frame);
	return kAcodecOk;
}

// ATRAC3+: word 6 points at the 8-byte prefix; the frame follows. INFERRED: the prefix bytes are not checked (the frame
// size and channels come from word 10 at Init); nothing is written back (the note knows of nothing).
int Audiocodec::DecodeAtrac3Plus(uint32_t block, Stream &s) {
	const uint32_t inAddr = Word(block, kWordInput), outAddr = Word(block, kWordOutput);
	const uint8_t *in = range_(inAddr, kAtrac3PlusPrefix + s.plusFrame);
	uint8_t *out = range_(outAddr, kAtrac3PlusSamples * 4);
	if (!s.atrac3plus)
		return kAcodecErrNotReady;
	if (!in || !out)
		return kAcodecErrBuffer;
	int16_t pcm[kAtrac3PlusSamples * 2] = {};
	int used = 0, got = 0;
	if (!s.atrac3plus->Decode(in + kAtrac3PlusPrefix, s.plusFrame, &used, 2, pcm, &got) || got < 0 || got > kAtrac3PlusSamples)
		return kAcodecErrFrame;
	std::memcpy(out, pcm, sizeof(pcm));
	return kAcodecOk;
}

// MP3: one whole MPEG audio frame (header included) of word 7's size; up to word 9 bytes of stereo PCM out.
// INFERRED: MPEG-2/2.5 frames give their 576 samples (gap 5); mono goes to both sides (gap 4); a frame the decoder
// recognises but can't sound yet (its bit reservoir starts in an earlier frame) gives silence of the frame's length;
// nothing is written back (gap 3).
int Audiocodec::DecodeMp3(uint32_t block, Stream &s) {
	const uint32_t inAddr = Word(block, kWordInput), size = Word(block, kWordInputSize);
	const uint32_t outAddr = Word(block, kWordOutput), outSize = Word(block, kWordOutputSize);
	if (size < 4 || size > kMaxCodedFrame || outSize < 4 || outSize > kMaxOutput)
		return kAcodecErrBuffer;
	const uint8_t *in = range_(inAddr, size);
	uint8_t *out = range_(outAddr, outSize);
	if (!in || !out || !s.mp3)
		return kAcodecErrBuffer;
	// minimp3 only trusts a frame when the next frame's header follows it, so the frame's own header is put after it
	// (our way to hand over exactly one frame, as the console's callers do).
	std::vector<uint8_t> buffer(in, in + size);
	buffer.insert(buffer.end(), in, in + 4);
	int16_t pcm[MINIMP3_MAX_SAMPLES_PER_FRAME] = {};
	mp3dec_frame_info_t info{};
	int samples = mp3dec_decode_frame(s.mp3.get(), buffer.data(), (int)buffer.size(), pcm, &info);
	if (info.frame_bytes <= 0 || info.channels < 1 || info.channels > 2)
		return kAcodecErrFrame;
	if (samples == 0)   // (recognised, nothing to sound yet: the frame's length of silence)
		samples = info.layer == 1 ? 384 : (info.layer == 3 && info.hz < 32000) ? 576 : 1152;
	const int n = std::min<int>(samples, (int)(outSize / 4));
	std::vector<int16_t> stereo((size_t)n * 2);
	for (int i = 0; i < n; i++) {
		stereo[i * 2] = pcm[i * info.channels];
		stereo[i * 2 + 1] = pcm[i * info.channels + info.channels - 1];
	}
	std::memcpy(out, stereo.data(), stereo.size() * 2);
	return kAcodecOk;
}

// AAC: one frame of word 7's size; up to word 9 bytes out (the note: 0x1000, 1024 stereo samples). INFERRED: frames with
// or without an ADTS header are both taken (the note doesn't say which the console wants); a frame the decoder holds
// back gives 1024 samples of silence; an HE-AAC frame's 2048 samples are cut at word 9; nothing is written back.
int Audiocodec::DecodeAac(uint32_t block, Stream &s) {
#ifdef RECOMP_PSP_SYSTEM_AAC
	if (!s.aac)   // (no decoder: not ready, as for ATRAC3+)
		return kAcodecErrNotReady;
	const uint32_t inAddr = Word(block, kWordInput), size = Word(block, kWordInputSize);
	const uint32_t outAddr = Word(block, kWordOutput), outSize = Word(block, kWordOutputSize);
	if (size < 1 || size > kMaxCodedFrame || outSize < 4 || outSize > kMaxOutput)
		return kAcodecErrBuffer;
	const uint8_t *in = range_(inAddr, size);
	uint8_t *out = range_(outAddr, outSize);
	if (!in || !out || !s.aac)
		return kAcodecErrBuffer;
	const int maxSamples = (int)(outSize / 4);
	std::vector<int16_t> pcm((size_t)std::max(maxSamples, 1024) * 2, 0);
	int got = s.aac->Decode(in, size, pcm.data(), maxSamples);
	if (got < 0)
		return kAcodecErrFrame;
	if (got == 0)
		got = std::min(1024, maxSamples);
	std::memcpy(out, pcm.data(), (size_t)got * 4);
	return kAcodecOk;
#else
	(void)block;
	(void)s;
	return kAcodecErrCodec;
#endif
}

void Audiocodec::Clear() {
	streams_.clear();
}

int Audiocodec::Atrac3FrameSize(uint32_t block) const {
	auto it = streams_.find(block);
	return it == streams_.end() ? 0 : it->second->atrac3Frame;
}

int Audiocodec::Atrac3CodingForTest(uint32_t block) const {
	auto it = streams_.find(block);
	return it == streams_.end() ? 0 : it->second->atrac3Coding;
}

bool Audiocodec::Atrac3CodingRetriedForTest(uint32_t block) const {
	auto it = streams_.find(block);
	return it != streams_.end() && it->second->atrac3CodingRetried;
}

std::vector<AcodecSaved> Audiocodec::Save() const {
	std::vector<AcodecSaved> saved;
	for (const auto &[block, s] : streams_)
		saved.push_back(AcodecSaved{block, s->codec, s->stage, s->setup, s->atrac3Frame});
	return saved;
}

// Each stream comes back with fresh decoders (an Init again, without reading the block: its words may have changed).
void Audiocodec::Restore(const std::vector<AcodecSaved> &saved) {
	Clear();
	for (const AcodecSaved &e : saved) {
		if (streams_.size() >= kMaxStreams || !HasDecoder(e.codec))
			continue;
		Stream &s = Touch(e.block, e.codec);
		s.setup = e.setup;
		s.stage = e.stage == 3 ? 0 : std::clamp(e.stage, 0, 2);
		if (e.stage != 3)
			continue;
		bool ok = true;
		switch (e.codec) {
		case kAcodecAtrac3:
			// word 10 = 6 always means 304 (as Init has it), even if the saved size was lost; 192/384 are taken as saved,
			// otherwise worked out again at the next frame (rev-204h). The stereo coding isn't saved: the fresh decoder
			// chooses it again from the next frame's half-way byte (B17/B19; the save-state layout stays as it was)
			if (e.setup == 6)
				s.atrac3Frame = 304;
			else
				s.atrac3Frame = (e.atrac3Frame == 192 || e.atrac3Frame == 384) ? e.atrac3Frame : 0;
			break;
		case kAcodecAtrac3Plus: {
			const Atrac3PlusInfo info = DecodeAtrac3PlusInfo(e.setup);
			ok = info.rate != 0 && info.channels >= 1 && info.channels <= 2;   // (as Init checks it)
			if (ok) {
				s.plusFrame = info.frameSize;
				if (!testRefusePlus_)
					s.atrac3plus.reset(CreateAtrac3PlusAudio(info.channels, info.frameSize));
				ok = s.atrac3plus != nullptr;   // (no decoder: not ready, so Decode answers -3 as after a refused Init; rev-204 F3)
			}
			break;
		}
		case kAcodecMp3:
			s.mp3 = std::make_unique<mp3dec_t>();
			mp3dec_init(s.mp3.get());
			break;
		case kAcodecAac:
#ifdef RECOMP_PSP_SYSTEM_AAC
			s.aac = std::make_unique<AacDecoder>();
			ok = s.aac->Open(e.setup);
			if (!ok)
				s.aac.reset();
#else
			ok = false;
#endif
			break;
		}
		if (ok)
			s.stage = 3;
	}
}

}  // namespace recomp_psp
