// SPDX-License-Identifier: MPL-2.0
// Copyright Cemu contributors (https://github.com/cemu-project/Cemu)
// This Source Code Form is subject to the terms of the Mozilla Public License, v. 2.0. If a copy of the
// MPL was not distributed with this file, You can obtain one at https://mozilla.org/MPL/2.0/.
//
// From Cemu, src/Cafe/HW/Latte/Common/RegisterSerializer.cpp, commit cf79c58637cd.
// Modified for RecompArch: not compressed further with zstd and its dictionary, whose origin is not stated; the dictionary is not here.
#include "Cafe/HW/Latte/ISA/RegDefines.h"
#include "Cafe/HW/Latte/Core/Latte.h"
#include "Cafe/HW/Latte/Common/RegisterSerializer.h"

struct GPURegSerializerMapping
{
	uint32 regAddr;
	uint32 regCount;
};

GPURegSerializerMapping g_gpuRegSerializerMapping_v1[] =
{
	// tied to GPUCompactedRegisterState - DO NOT MODIFY
	// this list is based on the same list used internally by GX2ContextState, excluding ALU constants
	// Config register
	{0x2232, 0x2},
	{0x2235, 0x1},
	{0x223A, 0x1},
	{0x2256, 0x1},
	{0x22C8, 0x1},
	{0x2300, 0x6},
	{0x2310, 0xC},
	{0x2363, 0x1},
	{0x2404, 0x2},
	{0x2542, 0x1},
	{0x25C5, 0x1},
	{0x260C, 0x1},
	{0x2900, 0x48}, // sampler border color VS
	{0x2980, 0x48}, // sampler border color PS
	{0x2A00, 0x48}, // sampler border color GS
	// Context register
	{0xA000, 0x2},
	{0xA003, 0x3},
	{0xA00A, 0x4},
	{0xA010, 0x38}, // color buffer registers + others
	{0xA050, 0x34}, // SQ_ALU_CONST_BUFFER_SIZE_PS_0
	{0xA08C, 0x1},
	{0xA08E, 0x4},
	{0xA094, 0x40},
	{0xA0D5, 0x1},
	{0xA0E0, 0x20},
	{0xA100, 0x9},
	{0xA10C, 0x3},
	{0xA10F, 0x60}, // mostly PA_CL_VPORT_* registers
	{0xA185, 0xA},
	{0xA191, 0x27},
	{0xA1E0, 0x9},
	{0xA200, 0x1},
	{0xA202, 0x7},
	{0xA210, 0x29},
	{0xA250, 0x34},
	{0xA284, 0xC},
	{0xA290, 0x1},
	{0xA292, 0x2},
	{0xA29B, 0x1},
	{0xA2A1, 0x1},
	{0xA2A5, 0x1},
	{0xA2A8, 0x2},
	{0xA2AC, 0x3},
	{0xA2B4, 0x3},
	{0xA2B8, 0x3},
	{0xA2BC, 0x3},
	{0xA2C0, 0x3},
	{0xA2C8, 0x1},
	{0xA2CA, 0x1},
	{0xA2CC, 0x1},
	{0xA2CE, 0x1},
	{0xA300, 0x9},
	{0xA30C, 0x1},
	{0xA312, 0x1},
	{0xA316, 0x2},
	{0xA343, 0x2},
	{0xA349, 0x3},
	{0xA34C, 0x2},
	{0xA351, 0x1},
	{0xA37E, 0x6},
	// Resource registers
	{0xE000, 0x70},
	{0xE380, 0x70},
	{0xE460, 0x70},
	{0xE7E0, 0x70},
	{0xE8B9, 0x7},
	{0xE8C0, 0x70},
	{0xE930, 0x70},
	{0xECB0, 0x70},
	{0xED89, 0x7},
	// Sampler registers
	{0xF000, 0x36},
	{0xF036, 0x36},
	{0xF06C, 0x36},
	// Loop const registers
	{0xF880, 0x60}
};

namespace Latte
{
	void StoreGPURegisterState(const LatteContextRegister& contextRegister, GPUCompactedRegisterState& registerStateOut)
	{
		uint32* regView = contextRegister.GetRawView();
		// read mapped registers into linear array
		uint32* writePtr = registerStateOut.rawArray;
		for (auto& itr : g_gpuRegSerializerMapping_v1)
		{
			uint32* readPtr = contextRegister.GetRawView() + itr.regAddr;
			for (uint32 i = 0; i < itr.regCount; i++)
			{
				*writePtr = *readPtr;
				readPtr++;
				writePtr++;
			}
		}
		uint32 numStoredRegs = (uint32)(writePtr - registerStateOut.rawArray);
		cemu_assert(numStoredRegs * 4 == sizeof(registerStateOut.rawArray));
	}

	void LoadGPURegisterState(LatteContextRegister& contextRegisterOut, const GPUCompactedRegisterState& registerState)
	{
		uint32* regView = contextRegisterOut.GetRawView();
		// read mapped registers into linear array
		const uint32* readPtr = registerState.rawArray;
		for (auto& itr : g_gpuRegSerializerMapping_v1)
		{
			uint32* writePtr = contextRegisterOut.GetRawView() + itr.regAddr;
			for (uint32 i = 0; i < itr.regCount; i++)
			{
				*writePtr = *readPtr;
				writePtr++;
				readPtr++;
			}
		}
		uint32 numStoredRegs = (uint32)(readPtr - registerState.rawArray);
		cemu_assert(numStoredRegs * 4 == sizeof(registerState.rawArray));
	}

	// register data is mostly zero words
	// this very simple RLE compression will collapse all the zero-byte ranges giving a pretty substantial compression ratio on its own
	void _CompressZeros(uint32* regArray, uint32 regCount, MemStreamWriter& memWriter)
	{
		uint32 index = 0;
		uint8 numZeroWords = 0;
		while (index < regCount)
		{
			if (regArray[index] == 0)
			{
				numZeroWords++;
				if (numZeroWords == 0x7F)
				{
					memWriter.writeBE<uint8>(0x80 | numZeroWords);
					numZeroWords = 0;
				}
				index++;
				continue;
			}
			if (numZeroWords != 0)
			{
				memWriter.writeBE<uint8>(0x80 | numZeroWords);
				numZeroWords = 0;
			}
			// count how many set words follow
			uint32 tempIndex = index + 1;
			uint32 scanEnd = std::min(index + 0x7F, regCount);
			while (tempIndex < scanEnd)
			{
				if (regArray[tempIndex] == 0)
					break;
				tempIndex++;
			}
			uint32 numSetWords = tempIndex - index;
			memWriter.writeBE<uint8>((uint8)numSetWords);
			// store word data
			while (index < tempIndex)
			{
				memWriter.writeBE<uint32>(regArray[index]);
				index++;
			}
		}
		if (numZeroWords != 0)
			memWriter.writeBE<uint8>(0x80 | numZeroWords);
	}

	bool _UncompressZeros(uint32* regArray, uint32 regCount, MemStreamReader& memReader)
	{
		uint32 index = 0;
		while (index < regCount)
		{
			uint8 pattern = memReader.readBE<uint8>();
			uint8 count = pattern & 0x7F;
			if (count == 0)
				return false;
			if ((index + count) > regCount)
				return false;
			if (pattern & 0x80)
			{
				// zero words
				while (count--)
				{
					regArray[index] = 0;
					index++;
				}
			}
			else
			{
				// data words
				while (count--)
				{
					regArray[index] = memReader.readBE<uint32>();
					index++;
				}
			}
		}
		return !memReader.hasError() && memReader.isEndOfStream();
	}

	void SerializeRegisterState(GPUCompactedRegisterState& regState, MemStreamWriter& memWriter)
	{
		// convert regState into a platform independent representation in memory (we use a big-endian array)
		uint32be regArray[GPUCompactedRegisterState::NUM_REGS];
		for (uint32 i = 0; i < GPUCompactedRegisterState::NUM_REGS; i++)
			regArray[i] = regState.rawArray[i];
		// first, use simple RLE-style compression to get a more compact data representation
		MemStreamWriter tmpBufferWriter(1024 * 4);
		_CompressZeros(regState.rawArray, GPUCompactedRegisterState::NUM_REGS, tmpBufferWriter);
		auto rleCompressedData = tmpBufferWriter.getResult();
		// serialize
		memWriter.writeBE<uint8>(0x02); // version (Cemu's own: 1)
		memWriter.writeBE<uint16>((uint16)rleCompressedData.size());
		memWriter.writeData(rleCompressedData.data(), rleCompressedData.size());
	}

	bool DeserializeRegisterState(GPUCompactedRegisterState& regState, MemStreamReader& memReader)
	{
		if (memReader.readBE<uint8>() != 2)
			return false; // unknown version
		// read compressed register data into buffer
		uint8 buffer[8 * 1024];
		uint16 compressedSize = memReader.readBE<uint16>();
		if (compressedSize >= sizeof(buffer))
			return false;
		memReader.readData(buffer, compressedSize);
		if (memReader.hasError())
			return false;
		// decompress RLE
		MemStreamReader rleReader(buffer, compressedSize);
		if (!_UncompressZeros(regState.rawArray, GPUCompactedRegisterState::NUM_REGS, rleReader))
			return false;
		return true;
	}

	void UnitTestPipelineSerialization()
	{
		GPUCompactedRegisterState inputState{};
		GPUCompactedRegisterState outputState{};
		for (int i = 0; i < inputState.NUM_REGS; i++)
		{
			if ((0x1037778e >> ((i / 3) & 31)) & 1)
				inputState.rawArray[i] = i + i * 17 + i * 23;
			else
				inputState.rawArray[i] = 0;
		}
		// serialize and deserialize
		MemStreamWriter writer(1024 * 8);
		SerializeRegisterState(inputState, writer);
		auto writerRes = writer.getResult();
		MemStreamReader reader(writerRes.data(), (sint32)writerRes.size());
		bool r = DeserializeRegisterState(outputState, reader);
		cemu_assert_debug(r);
		cemu_assert_debug(memcmp(&inputState, &outputState, sizeof(GPUCompactedRegisterState)) == 0);
	}
}
