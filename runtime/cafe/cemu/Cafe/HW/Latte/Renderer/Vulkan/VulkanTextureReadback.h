// SPDX-License-Identifier: MPL-2.0
// Copyright Cemu contributors (https://github.com/cemu-project/Cemu)
// This Source Code Form is subject to the terms of the Mozilla Public License, v. 2.0. If a copy of the
// MPL was not distributed with this file, You can obtain one at https://mozilla.org/MPL/2.0/.
//
// From Cemu, src/Cafe/HW/Latte/Renderer/Vulkan/VulkanTextureReadback.h, commit cf79c58637cd.
// Modified for RecompArch: nothing but this notice.
#pragma once
#include "Cafe/HW/Latte/Core/LatteTextureReadbackInfo.h"

class LatteTextureReadbackInfoVk : public LatteTextureReadbackInfo
{
public:
	LatteTextureReadbackInfoVk(VkDevice device, LatteTextureView* textureView);
	~LatteTextureReadbackInfoVk();

	static uint32 GetImageSize(LatteTextureView* textureView);

	void StartTransfer() override;

	bool IsFinished() override;
	void ForceFinish() override;

	uint8* GetData() override
	{
		return m_buffer_ptr + m_buffer_offset;
	}

	uint32 GetImageSize() const
	{
		return m_image_size;
	}

	void SetBuffer(VkBuffer buffer, uint8* buffer_ptr, const uint32 buffer_offset)
	{
		m_buffer = buffer;
		m_buffer_ptr = buffer_ptr;
		m_buffer_offset = buffer_offset;
	}

private:
	VkDevice m_device = nullptr;

	VkBuffer m_buffer = nullptr;
	uint8* m_buffer_ptr = nullptr;
	uint32 m_buffer_offset = 0;
	uint64 m_associatedCommandBufferId = 0;
};
