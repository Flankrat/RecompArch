// SPDX-License-Identifier: MPL-2.0
// Copyright Cemu contributors (https://github.com/cemu-project/Cemu)
// This Source Code Form is subject to the terms of the Mozilla Public License, v. 2.0. If a copy of the
// MPL was not distributed with this file, You can obtain one at https://mozilla.org/MPL/2.0/.
//
// From Cemu, src/Cafe/OS/libs/gx2/GX2_TilingAperture.cpp, commit cf79c58637cd.
// Modified for RecompArch: the work done elsewhere is the scheduler's HostWork: the game sees it done at a moment of guest time;
// the copies between a tiled picture and its plain view are written new, on cafe_surfaces.h, and the view's size counts blocks of 4 x 4 pixels right.
#include "Cafe/OS/common/OSCommon.h"
#include "GX2.h"
#include "GX2_Resource.h"
#include "GX2_Surface.h"
#include "cafe/cafe_threads.h"

#define GX2_MAX_ACTIVE_TILING_APERTURES	(32)

namespace GX2
{
	struct TilingAperture
	{
		uint32 addr;
		uint32 size;
		uint32 endianMode;
		// surface info
		GX2Surface surface;
		uint32 mipLevel;
		uint32 sliceIndex;
	};

	std::mutex s_apertureMtx;
	TilingAperture s_tilingApertures[GX2_MAX_ACTIVE_TILING_APERTURES];
	uint32 s_apertureUseMask{0};

	MPTR GX2TilingAperture_AllocateTilingMemory(uint32 size)
	{
		uint32 currentOffset = 0;
		while( true )
		{
			// align offset
			currentOffset = (currentOffset+0xFFF)&~0xFFF;
			// check if out of range
			if( (currentOffset+size) >= MEMORY_TILINGAPERTURE_AREA_SIZE )
				break;
			// check if range intersects with any already allocated range
			bool isAvailable = true;
			uint32 nextOffset = 0xFFFFFFFF;
			for (uint32 i=0; i<GX2_MAX_ACTIVE_TILING_APERTURES; i++)
			{
				if (!HAS_FLAG(s_apertureUseMask, (1u<<i)))
					continue;
				auto& other = s_tilingApertures[i];
				uint32 startA = currentOffset;
				uint32 endA = startA+size;
				uint32 startB = other.addr - MEMORY_TILINGAPERTURE_AREA_ADDR;
				uint32 endB = startB+other.size;
				if( startA < endB && endA >= startB )
				{
					isAvailable = false;
					nextOffset = std::min(nextOffset, endB);
				}
			}
			if( isAvailable )
				return currentOffset + MEMORY_TILINGAPERTURE_AREA_ADDR;
			currentOffset = nextOffset;
		}
		return MPTR_NULL;
	}

	std::optional<uint32> GX2TilingAperture_GetFreeHandle()
	{
		for (uint32 i=0; i<GX2_MAX_ACTIVE_TILING_APERTURES; i++)
		{
			if (!HAS_FLAG(s_apertureUseMask, (1u<<i)))
				return i;
		}
		return std::nullopt;
	}

	void GX2TilingAperture_RetileTextureAsync(TilingAperture* tilingAperture, bool doWrite)
	{
		GX2Surface& surface = tilingAperture->surface;
		const uint32 mip = tilingAperture->mipLevel;
		const cafe::tiles::Level stored = LevelOf(&surface, mip);
		const cafe::surfaces::Turns turns = cafe::surfaces::TurnsOf(surface.swizzle);
		const uint32 side = Latte::IsCompressedFormat((Latte::E_GX2SURFFMT)surface.format) ? 4 : 1;
		const uint32 columns = (std::max<uint32>((uint32)surface.width >> mip, 1) + side - 1) / side;
		const uint32 rows = (std::max<uint32>((uint32)surface.height >> mip, 1) + side - 1) / side;
		const size_t stride = (size_t)stored.width * stored.elementBits / 8;
		uint8* view = (uint8*)memory_getPointerFromVirtualOffset(tilingAperture->addr);
		uint8* tiled = (uint8*)memory_getPointerFromVirtualOffset(mip == 0 ? (uint32)surface.imagePtr : mip == 1 ? (uint32)surface.mipPtr : (uint32)surface.mipPtr + (uint32)surface.mipOffset[mip - 1]);
		if (stored.elementBits != 8)
		{
			if (doWrite)
				cafe::surfaces::CopyIn(stored, turns, tilingAperture->sliceIndex, columns, rows, tiled, view, stride);
			else
				cafe::surfaces::CopyOut(stored, turns, tilingAperture->sliceIndex, columns, rows, tiled, view, stride);
			return;
		}
		// elements of 8 bits appear in another order in the view (as in Cemu): x with bit 3 turned over, y with bit 1
		std::vector<uint8> plain((size_t)columns * rows);
		if (!doWrite)
			cafe::surfaces::CopyOut(stored, turns, tilingAperture->sliceIndex, columns, rows, tiled, plain.data(), columns);
		for (uint32 y = 0; y < rows; y++)
		{
			for (uint32 x = 0; x < columns; x++)
			{
				uint8& seen = view[(x ^ 8) + (y ^ 2) * stride];
				if (doWrite)
					plain[(size_t)y * columns + x] = seen;
				else
					seen = plain[(size_t)y * columns + x];
			}
		}
		if (doWrite)
			cafe::surfaces::CopyIn(stored, turns, tilingAperture->sliceIndex, columns, rows, tiled, plain.data(), columns);
	}

	void GX2TilingAperture_RetileTexture(TilingAperture* tilingAperture, bool doWrite)
	{
		// retiling can be expensive so avoid blocking the CPU emulation thread for bigger textures
		if (tilingAperture->surface.width < 16 && tilingAperture->surface.height < 16)
		{
			GX2TilingAperture_RetileTextureAsync(tilingAperture, doWrite);
		}
		else
		{
			// offload to thread and execute other PPC threads in the meantime
			// (guest time for it: 4 bytes a cycle)
			cafe::HostWork(1000 + tilingAperture->size / 4, [=] { GX2TilingAperture_RetileTextureAsync(tilingAperture, doWrite); });
		}
	}

	void GX2AllocateTilingApertureEx(GX2Surface* surface, uint32 mipLevel, uint32 sliceIndex, uint32 endianMode, uint32be* handleOut, MEMPTR<void>* apertureMemOut)
	{
		cemuLog_log(LogType::GX2, "GX2AllocateTilingApertureEx Tex: {:08x} {}x{} Swizzle: {:08x} tm: {} fmt: {:04x} use: {:02x}", (uint32)surface->imagePtr, (uint32)surface->width, (uint32)surface->height, (uint32)surface->swizzle, (uint32)surface->tileMode.value(), (uint32)surface->format.value(), (uint32)surface->resFlag);

		std::unique_lock _l(s_apertureMtx);
		// get aperture handle
		std::optional<uint32> handle = GX2TilingAperture_GetFreeHandle();
		if (!handle)
		{
			cemuLog_log(LogType::APIErrors, "GX2AllocateTilingApertureEx: Exceeded more than 32 tiling apertures");
			return;
		}
		s_apertureUseMask |= (1u<<*handle);

		// calculate size of texture: rows as long as level 0's, a multiple of 4 of them (and 16 bytes, see the order of 8-bit elements)
		const cafe::tiles::Level stored = LevelOf(surface, 0);
		const uint32 side = Latte::IsCompressedFormat((Latte::E_GX2SURFFMT)surface->format) ? 4 : 1;
		const uint32 rows = (std::max<uint32>((uint32)surface->height >> mipLevel, 1) + side - 1) / side;
		const uint32 tilingSize = stored.width * ((rows + 3) & ~3u) * stored.elementBits / 8 + (stored.elementBits == 8 ? 16 : 0);
		// allocate memory for tiling space
		MPTR tilingAddress = GX2TilingAperture_AllocateTilingMemory(tilingSize);
		if( tilingAddress == MPTR_NULL )
		{
			cemuLog_log(LogType::APIErrors, "GX2AllocateTilingApertureEx: Exceeded available tiling aperture memory");
			s_apertureUseMask &= ~(1u<<*handle);
			return;
		}
		// add tiling aperture entry
		auto& apertureEntry = s_tilingApertures[*handle];
		apertureEntry.addr = tilingAddress;
		apertureEntry.size = tilingSize;
		apertureEntry.endianMode = endianMode;
		apertureEntry.sliceIndex = sliceIndex;
		apertureEntry.mipLevel = mipLevel;
		memcpy(&apertureEntry.surface, surface, sizeof(GX2Surface));
		// return values
		*handleOut = *handle;
		*apertureMemOut = MEMPTR<void>(tilingAddress);
		// load texture data into tiling area
		_l.unlock();
		GX2TilingAperture_RetileTexture(&apertureEntry, false);
	}

	void GX2FreeTilingAperture(uint32 apertureHandle)
	{
		std::unique_lock _l(s_apertureMtx);
		if (apertureHandle >= GX2_MAX_ACTIVE_TILING_APERTURES || !HAS_FLAG(s_apertureUseMask, (1u<<apertureHandle)))
		{
			cemuLog_log(LogType::APIErrors, "GX2FreeTilingAperture: Invalid handle");
			return;
		}
		TilingAperture& tilingAperture = s_tilingApertures[apertureHandle];
		// heuristic for when writes can be skipped
		bool canSkipWrite = false;
		if (tilingAperture.surface.width > 100 && tilingAperture.surface.format == Latte::E_GX2SURFFMT::D24_S8_UNORM && HAS_FLAG(tilingAperture.surface.resFlag, GX2_RESFLAG_USAGE_COLOR_BUFFER) ) // TP depth buffer (as color) read-only access
			canSkipWrite = true;
		// store texture from tiling area
		_l.unlock();
		if (!canSkipWrite)
			GX2TilingAperture_RetileTexture(&tilingAperture, true);
		_l.lock();
		// remove entry
		tilingAperture = {};
		s_apertureUseMask &= ~(1u<<apertureHandle);
	}

	void GX2ApertureInit()
	{
		cafeExportRegister("gx2", GX2AllocateTilingApertureEx, LogType::GX2);
		cafeExportRegister("gx2", GX2FreeTilingAperture, LogType::GX2);

		s_apertureUseMask = 0;
		for (auto& it : s_tilingApertures)
			it = {};
	}

	void GX2ApertureShutdown()
	{
	}

}
