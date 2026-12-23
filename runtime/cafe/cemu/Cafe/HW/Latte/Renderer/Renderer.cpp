// SPDX-License-Identifier: MPL-2.0
// Copyright Cemu contributors (https://github.com/cemu-project/Cemu)
// This Source Code Form is subject to the terms of the Mozilla Public License, v. 2.0. If a copy of the
// MPL was not distributed with this file, You can obtain one at https://mozilla.org/MPL/2.0/.
//
// From Cemu, src/Cafe/HW/Latte/Renderer/Renderer.cpp, commit cf79c58637cd.
// Modified for RecompArch: only the constructor, the destructor and the one renderer are left (see Renderer.h).
#include "Cafe/HW/Latte/Renderer/Renderer.h"

std::unique_ptr<Renderer> g_renderer;

Renderer::Renderer(RendererAPI api)
	: m_rendererAPI(api)
{
}

Renderer::~Renderer() = default;

void Renderer::Initialize()
{
}

void Renderer::Shutdown()
{
}
