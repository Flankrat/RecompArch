// SPDX-License-Identifier: MPL-2.0
// Copyright Cemu contributors (https://github.com/cemu-project/Cemu)
// This Source Code Form is subject to the terms of the Mozilla Public License, v. 2.0. If a copy of the
// MPL was not distributed with this file, You can obtain one at https://mozilla.org/MPL/2.0/.
//
// From Cemu, src/Common/CafeString.h, commit cf79c58637cd.
// Modified for RecompArch: only the strings of single bytes are here.
#pragma once
#include "betype.h"

/* Helper classes to represent CafeOS strings in emulated memory */
template <size_t N>
class CafeString // fixed buffer size, null-terminated, PPC char
{
  public:
	constexpr static size_t Size()
	{
		return N;
	}

	// checks whether the string and a null terminator can fit into the buffer
	bool CanHoldString(std::string_view sv) const
	{
		return sv.size() < N;
	}

	bool assign(std::string_view sv)
	{
		if (sv.size() >= N)
		{
			memcpy(data, sv.data(), N-1);
			data[N-1] = '\0';
			return false;
		}
		memcpy(data, sv.data(), sv.size());
		data[sv.size()] = '\0';
		return true;
	}

	void Copy(CafeString<N>& other)
	{
		memcpy(data, other.data, N);
	}

	bool empty() const
	{
		return data[0] == '\0';
	}

	const char* c_str() const
	{
		return (const char*)data;
	}

	void ClearAllBytes()
	{
		memset(data, 0, N);
	}

	auto operator<=>(const CafeString<N>& other) const
	{
		for (size_t i = 0; i < N; i++)
		{
			if (data[i] != other.data[i])
				return data[i] <=> other.data[i];
			if (data[i] == '\0')
				return std::strong_ordering::equal;
		}
		return std::strong_ordering::equal;
	}

	bool operator==(const CafeString<N>& other) const
	{
		for (size_t i = 0; i < N; i++)
		{
			if (data[i] != other.data[i])
				return false;
			if (data[i] == '\0')
				return true;
		}
		return true;
	}

	uint8be data[N];
};
