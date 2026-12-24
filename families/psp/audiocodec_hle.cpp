// SPDX-License-Identifier: GPL-3.0-or-later
// RecompArch: joins our sceAudiocodec (audiocodec.cpp) to PPSSPP: the console's memory, the game-facing function table,
// start/stop and save states. Clean-room tier T2, unit A (see audiocodec.h).
// The five function names and argument shapes are PSPSDK's (pspaudiocodec.h, BSD). Their numbers (NIDs) are the first
// four bytes of the SHA-1 of each name, read little-endian, which is how every PSP library function is numbered;
// tools/psp/audiocodec_check.sh computes them again and compares.
#include "Common/Serialize/Serializer.h"
#include "Common/Serialize/SerializeFuncs.h"
#include "Core/HLE/FunctionWrappers.h"
#include "Core/HLE/HLE.h"
#include "Core/HLE/sceAudiocodec.h"
#include "Core/MemMap.h"
#include "audiocodec.h"

namespace {

// a host pointer for a whole range of the console's memory, or nullptr
uint8_t *ConsoleRange(uint32_t address, uint32_t size) {
	if (size == 0 || !Memory::IsValidRange(address, size))
		return nullptr;
	return Memory::GetPointerWriteUnchecked(address);
}

recomp_psp::Audiocodec &Unit() {
	static recomp_psp::Audiocodec unit(ConsoleRange);
	return unit;
}

// every call answers with our own value: 0, or a negative error (audiocodec.h)
int Answer(int result) {
	return result < 0 ? hleLogError(Log::ME, result) : hleLogDebug(Log::ME, result);
}

int sceAudiocodecCheckNeedMem(u32 block, int codec) { return Answer(Unit().CheckNeedMem(block, codec)); }
int sceAudiocodecInit(u32 block, int codec) { return Answer(Unit().Init(block, codec)); }
int sceAudiocodecDecode(u32 block, int codec) { return Answer(Unit().Decode(block, codec)); }
int sceAudiocodecGetEDRAM(u32 block, int codec) { return Answer(Unit().GetEDRAM(block, codec)); }
int sceAudiocodecReleaseEDRAM(u32 block) { return Answer(Unit().ReleaseEDRAM(block)); }

const HLEFunction kAudiocodecFunctions[] = {
	{0x9D3F790C, &WrapI_UI<sceAudiocodecCheckNeedMem>, "sceAudiocodecCheckNeedMem", 'i', "xi", 0},
	{0x5B37EB1D, &WrapI_UI<sceAudiocodecInit>, "sceAudiocodecInit", 'i', "xi", 0},
	{0x70A703F8, &WrapI_UI<sceAudiocodecDecode>, "sceAudiocodecDecode", 'i', "xi", 0},
	{0x3A20A200, &WrapI_UI<sceAudiocodecGetEDRAM>, "sceAudiocodecGetEDRAM", 'i', "xi", 0},
	{0x29681260, &WrapI_U<sceAudiocodecReleaseEDRAM>, "sceAudiocodecReleaseEDRAM", 'i', "x", 0},
};

}  // namespace

void Register_sceAudiocodec() {
	RegisterHLEModule("sceAudiocodec", ARRAY_SIZE(kAudiocodecFunctions), kAudiocodecFunctions);
}

void __AudioCodecInit() {
	Unit().Clear();
}

void __AudioCodecShutdown() {
	Unit().Clear();
}

// Save states: the streams' set-up only (decoder history isn't kept; the next frame starts a fresh decoder).
void __sceAudiocodecDoState(PointerWrap &p) {
	// (minimum version 0: a state saved before this library existed has no such section and must still load; it held
	// no streams, so they are all forgotten. rev-204 F2)
	// (version 2 added the ATRAC3 stereo coding; version 1 states still load, their next frame chooses it)
	auto s = p.Section("RecompArchAudiocodec", 0, 2);
	if (!s) {
		if (p.mode == PointerWrap::MODE_READ)
			Unit().Clear();
		return;
	}
	std::vector<recomp_psp::AcodecSaved> saved;
	if (p.mode != PointerWrap::MODE_READ)
		saved = Unit().Save();
	u32 count = (u32)saved.size();
	Do(p, count);
	if (p.mode == PointerWrap::MODE_READ) {
		if (count > recomp_psp::Audiocodec::kMaxStreams) {   // a damaged state: refuse it
			p.SetError(PointerWrap::ERROR_FAILURE);
			return;
		}
		saved.resize(count);
	}
	for (auto &e : saved) {
		Do(p, e.block);
		Do(p, e.codec);
		Do(p, e.stage);
		Do(p, e.setup);
		Do(p, e.atrac3Frame);
		if (s >= 2) {
			Do(p, e.atrac3Coding);
			Do(p, e.atrac3Sure384);
		}
	}
	if (p.mode == PointerWrap::MODE_READ)
		Unit().Restore(saved);
}
