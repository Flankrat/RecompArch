// Recording fakes for what renderer.cpp calls outside itself (gfx.h, loaders, decoders,
// platform, logging...), and what the tests read back from them.
#pragma once
#include "gx/gfx.h"
#include "gx/vertex_loader.h"
#include <atomic>
#include <cstdio>
#include <mutex>
#include <string>
#include <vector>

// A fake texture: level 0's bytes kept (rows w * 4 bytes apart)
struct FakeTex : GfxTexture
{
    std::vector<uint8_t> pixels;
    int id = 0;
};
// A fake read back: what Start copied
struct FakeReadback : GfxReadback
{
    std::vector<uint8_t> data;
    uint32_t pitch = 0;
};

namespace fake
{
extern std::atomic<int> liveTextures;     // made and not yet freed
extern std::atomic<int> compiles;          // Gfx_CompileShader calls
extern int drawsIndexed, drawsQuad, decodes;
extern GfxDraw lastDraw;                   // the last Gfx_DrawIndexed's draw
extern std::vector<uint32_t> lastIndices;  // ... and its indices
extern std::vector<uint8_t> lastQuadConstants;   // the last Gfx_DrawQuad's vsConstants bytes
extern std::vector<uint8_t> skipFlags;     // what VertexLoader_Decode hands back as skip flags
extern bool readbackReady;                 // Gfx_MapReadback succeeds
extern std::vector<const GfxReadback*> notReady;   // ... except for these read backs
extern std::mutex logMutex;
extern std::vector<std::pair<int, std::string>> logLines;
extern std::vector<uint8_t> ram;           // guest memory (PhysPtr points in here)
extern bool recordDecodes;                 // GXTex_Decode keeps each call's source bytes in decodeSrc
extern std::vector<std::vector<uint8_t>> decodeSrc;   // ... (GXTex_Size bytes from src, one per call)
extern bool encodeMark;                    // GXTex_EncodeCopy adds 1 to the first byte it is given
extern int shortWrites;                    // the next n TestFwrite calls write half of what is asked
void Reset();                              // the counters and records back to zero
}
// renderer.cpp's fwrite (test_renderer.cpp maps fwrite to it): the real one unless shortWrites
size_t TestFwrite(const void* p, size_t size, size_t count, FILE* f);
