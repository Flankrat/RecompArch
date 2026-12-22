// Copyright (c) 2012- PPSSPP Project.
// SPDX-License-Identifier: GPL-2.0-or-later
// Modified for RecompArch (2026-12; used here under GPL-3.0-or-later): PPSSPP's GPU/GPU.cpp (commit
// 161d8cfd7f0f7b5327a786b1db1f9cd28ab36866) with the software renderer as the only one so far.
#include "GPU/Debugger/Stepping.h"
#include "GPU/GPU.h"
#include "GPU/GPUCommon.h"
#include "GPU/Software/SoftGpu.h"

GPUStatistics gpuStats;
GPUCommon *gpu;

bool GPU_Init(GPUCore, GraphicsContext *context, Draw::DrawContext *draw)
{
    gpu = new SoftGPU(context, draw);
    return true;
}
void GPU_Shutdown()
{
    GPUStepping::Reset();
    delete gpu;
    gpu = nullptr;
}
const char *RasterChannelToString(RasterChannel channel) { return channel == RASTER_COLOR ? "COLOR" : "DEPTH"; }
