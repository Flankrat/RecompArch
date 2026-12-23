// SPDX-License-Identifier: MPL-2.0
// Copyright Cemu contributors (https://github.com/cemu-project/Cemu)
// This Source Code Form is subject to the terms of the Mozilla Public License, v. 2.0. If a copy of the
// MPL was not distributed with this file, You can obtain one at https://mozilla.org/MPL/2.0/.
//
// From Cemu, src/Common/CafeStaticVar.cpp, commit cf79c58637cd.
// Modified for RecompArch: the IOSU half left out; the memory comes from cafe::AllocSystem; the mutex is
// never destroyed.
#include "../cafe_base.h"

namespace
{
	uint32 AlignOffset(uint32 offset, uint32 alignment)
	{
		cemu_assert_debug((offset+alignment) >= offset);
		uint64 aligned = (offset + alignment - 1u) & ~(alignment - 1u);
		return static_cast<uint32>(aligned);
	}

	// Used by the constructors and destructors of static objects in many files, whose order nobody sets. So it is
	// made when it is first needed and never destroyed: on macOS (libc++) locking a destroyed mutex throws, and
	// every program ended with that after its last line. Elsewhere destroying a mutex does nothing, and it went
	// unnoticed (tools/tests/test_cafe_static_var.py shows it on every system).
	std::mutex& StaticDataMutex()
	{
		static std::mutex* const s_mutex = new std::mutex;
		return *s_mutex;
	}
}

CafeStaticVarBase::CafeStaticVarBase(CafeStaticData& owner, uint32 size, uint32 alignment)
	: m_owner(&owner), m_size(size), m_alignment(alignment)
{
	std::unique_lock _l(StaticDataMutex());
	if (!owner.m_vars)
		owner.m_vars = new std::vector<CafeStaticVarBase*>();
	owner.m_vars->push_back(this);
}

CafeStaticVarBase::~CafeStaticVarBase()
{
	std::unique_lock _l(StaticDataMutex());
	if (m_owner)
	{
		cemu_assert(!m_owner->IsAllocated());
		std::erase(*m_owner->m_vars, this);
	}
}

void CafeStaticData::Allocate()
{
	std::unique_lock _l(StaticDataMutex());
	if (!m_vars)
		return; // empty
	cemu_assert_debug(!m_allocation);
	// calculate total allocation size
	uint32 size = 0;
	uint32 alignment = 32;
	for (auto& var : *m_vars)
	{
		size = AlignOffset(size, var->m_alignment);
		cemu_assert(var->m_size < 1024 * 1024 * 128); // sanity check size
		size += var->m_size;
		alignment = std::max(alignment, var->m_alignment);
	}
	cemu_assert_debug(size > 0); // zero sized variables are not allowed
	m_allocation = MEMPTR<void>(cafe::AllocSystem(size, alignment)).GetPtr();
	cemu_assert(m_allocation);
	uint32 offset = 0;
	for (auto& var : *m_vars)
	{
		offset = AlignOffset(offset, var->m_alignment);
		var->m_memory = static_cast<uint8*>(m_allocation) + offset;
		offset += var->m_size;
	}
	for (auto& var : *m_vars)
		var->Initialize();
}

void CafeStaticData::Deallocate()
{
	std::unique_lock _l(StaticDataMutex());
	if (!m_vars)
		return; // empty
	cemu_assert(m_allocation);
	for (auto& var : *m_vars)
		var->m_memory = nullptr;
	m_allocation = nullptr;   // (the system area is given back as a whole, cafe::ResetSystem)
}

CafeStaticData::~CafeStaticData()
{
	std::unique_lock _l(StaticDataMutex());
	if (!m_vars)
		return;
	for (auto& it : *m_vars)
		it->m_owner = nullptr;
	delete m_vars;
}
