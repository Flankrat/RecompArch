// C3f unit tests: renderer.cpp included whole (its file-static parts reachable), with the
// recording fakes of fakes.cpp in place of the backend, loaders, decoders and platform.
// Covers what can be checked without a GPU (C3f-NOTE.md section 16). Run by run_tests.sh.
// renderer.cpp's fwrite calls go through TestFwrite (fakes.cpp), so a test can make a write come
// up short: the standard headers are read first, then fwrite is mapped, then renderer.cpp.
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <format>
#include <regex>
#include <string>
#include <vector>
size_t TestFwrite(const void* p, size_t size, size_t count, FILE* f);
#define fwrite TestFwrite
#include "gx/renderer.cpp"
#include "fakes.h"
#include "../test_harness/run_folder.h"

static int g_checks = 0, g_fails = 0;
#define CHECK(c)                                                                     \
    do                                                                               \
    {                                                                                \
        g_checks++;                                                                  \
        if (!(c))                                                                    \
        {                                                                            \
            g_fails++;                                                               \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c);                      \
        }                                                                            \
    } while (0)
// A check listed as expected to fail (the code does not follow it; the lane decides): reported
// as XFAIL / XPASS, not counted as a failure
static int g_xfails = 0, g_xpasses = 0;
#define XCHECK(c)                                                                    \
    do                                                                               \
    {                                                                                \
        if (!(c))                                                                    \
        {                                                                            \
            g_xfails++;                                                              \
            printf("XFAIL %s:%d: %s\n", __FILE__, __LINE__, #c);                     \
        }                                                                            \
        else                                                                         \
        {                                                                            \
            g_xpasses++;                                                             \
            printf("XPASS %s:%d: %s\n", __FILE__, __LINE__, #c);                     \
        }                                                                            \
    } while (0)

// ---------------------------------------------------------------- helpers
static FakeTex* AsFake(GfxTexture* t) { return static_cast<FakeTex*>(t); }
// an XF register by its XF address (0x1000 + register), as XFFloat reads it
static void SetXF(uint32_t addr, float v) { memcpy(&g_gx.xfregs[addr - 0x1000], &v, 4); }
static std::vector<uint8_t> ReadAll(const std::filesystem::path& p)
{
    std::vector<uint8_t> out;
    if (FILE* f = fopen(p.string().c_str(), "rb"))
    {
        int c;
        while ((c = fgetc(f)) != EOF) out.push_back((uint8_t)c);
        fclose(f);
    }
    return out;
}
static void WriteAll(const std::filesystem::path& p, const void* data, size_t n)
{
    FILE* f = fopen(p.string().c_str(), "wb");
    fwrite(data, 1, n, f);
    fclose(f);
}
template <typename K> static K ZeroKey()
{
    K k;
    memset(&k, 0, sizeof(k));
    return k;
}
// The EFB covered by the viewport and scissor, one TEV stage, no culling: a batch can be drawn
static void DrawableState()
{
    memset(g_gx.bp, 0, sizeof(g_gx.bp));
    g_gx.bp[0x21] = (639u << 12) | 527u;   // scissor bottom right
    SetXF(0x1000 + XF_VIEWPORT + 0, 320.0f);
    SetXF(0x1000 + XF_VIEWPORT + 1, -264.0f);
    SetXF(0x1000 + XF_VIEWPORT + 2, 16777215.0f);
    SetXF(0x1000 + XF_VIEWPORT + 3, 320.0f);
    SetXF(0x1000 + XF_VIEWPORT + 4, 264.0f);
    SetXF(0x1000 + XF_VIEWPORT + 5, 16777215.0f);
    g_gx.xfregs[XF_PROJECTION + 6] = 1;   // orthographic
}

// ---------------------------------------------------------------- 1. the hash
static void TestHash()
{
    std::vector<uint8_t> buf(5000);
    uint32_t s = 12345;
    for (auto& b : buf) b = (uint8_t)((s = s * 1103515245u + 12345u) >> 16);
    // any byte change shows, at every length class (whole lanes, words, tail bytes)
    for (size_t n : { 1, 7, 8, 9, 31, 32, 33, 63, 64, 65, 100, 255, 256, 1000, 4097 })
    {
        const uint64_t base = Hash64(buf.data(), n);
        bool allDiffer = true;
        for (size_t i = 0; i < n; i++)
        {
            buf[i] ^= 0x01;
            allDiffer = allDiffer && Hash64(buf.data(), n) != base;
            buf[i] ^= 0x01;
            buf[i] ^= 0x80;
            allDiffer = allDiffer && Hash64(buf.data(), n) != base;
            buf[i] ^= 0x80;
        }
        CHECK(allDiffer);
    }
    // seeds give other results; length counts; unaligned input reads the same bytes
    CHECK(Hash64(buf.data(), 64, 1) != Hash64(buf.data(), 64, 2));
    CHECK(Hash64(buf.data(), 64) != Hash64(buf.data(), 64, 0));
    std::vector<uint8_t> zeros(64, 0);
    CHECK(Hash64(zeros.data(), 0) != Hash64(zeros.data(), 1));
    CHECK(Hash64(zeros.data(), 8) != Hash64(zeros.data(), 16));
    CHECK(Hash64(zeros.data(), 32) != Hash64(zeros.data(), 64));
    std::vector<uint8_t> shifted(buf.size() + 1);
    memcpy(shifted.data() + 1, buf.data(), buf.size());
    CHECK(Hash64(shifted.data() + 1, 1000) == Hash64(buf.data(), 1000));
    CHECK(Hash64(nullptr, 0) == Hash64(buf.data(), 0));
    // KeyHash is the key's bytes
    VSKey k = ZeroKey<VSKey>();
    k.components = 5;
    CHECK(KeyHash<VSKey>()(k) == (size_t)Hash64(&k, sizeof(k)));
    // speed (reported; sanitizers slow it a lot)
    std::vector<uint8_t> big(64u << 20, 1);
    auto t0 = std::chrono::steady_clock::now();
    uint64_t sink = 0;
    for (int i = 0; i < 4; i++) sink ^= Hash64(big.data(), big.size(), (uint64_t)i);
    double secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    printf("  Hash64: %.2f GB/s (%llx)\n", 4.0 * big.size() / secs / 1e9, (unsigned long long)(sink & 0xF));
}

// ---------------------------------------------------------------- 2. cache files
static void TestCacheFiles()
{
    const std::filesystem::path name = ShaderCachePath("abc", "vs_t").filename();
    CHECK(std::regex_match(name.string(), std::regex("vs_t_[0-9a-f]{16}_3\\.cso")));
    const std::string src31(31, 'x');
    CHECK(std::regex_match(ShaderCachePath(src31, "ps_t").filename().string(), std::regex("ps_t_[0-9a-f]{16}_1f\\.cso")));
    CHECK(ShaderCachePath("abc", "vs_t").parent_path() == ShaderCacheDir());
    CHECK(ShaderCachePath("abc", "vs_t") != ShaderCachePath("abd", "vs_t"));
    CHECK(ShippedShaderCacheDir().empty());   // (the fake exe folder has none)
    // whole files
    const std::filesystem::path p = ShaderCacheDir() / "write_test.bin";
    WriteCacheFile(p, { 1, 2, 3 });
    CHECK(ReadAll(p) == std::vector<uint8_t>({ 1, 2, 3 }));
    CHECK(!std::filesystem::exists(std::filesystem::path(p.string() + ".tmp")));
    // a write that can't be made leaves the file as it was (its .tmp made a folder)
    std::filesystem::create_directory(p.string() + ".tmp");
    WriteCacheFile(p, { 9, 9, 9, 9 });
    CHECK(ReadAll(p) == std::vector<uint8_t>({ 1, 2, 3 }));
    const std::filesystem::path q = ShaderCacheDir() / "write_test_absent.bin";
    std::filesystem::create_directory(q.string() + ".tmp");
    WriteCacheFile(q, { 4 });
    CHECK(!std::filesystem::exists(q));
    // LoadCachedCode finds what CompileHLSL wrote
    std::vector<uint8_t> code;
    CHECK(CompileHLSL("// cache test\n", GfxStage::Pixel, code));
    const int before = fake::compiles.load();
    CHECK(LoadCachedCode("// cache test\n", GfxStage::Pixel, code) && !code.empty());
    CHECK(CompileHLSL("// cache test\n", GfxStage::Pixel, code) && fake::compiles.load() == before);
}

// ---------------------------------------------------------------- 3. LogShaderFailure
static void TestShaderFailureLog()
{
    s_brokenShaderTotal = 0;
    fake::Reset();
    for (int i = 1; i <= 105; i++) LogShaderFailure("ps_t", std::format("msg{}", i), "SOURCE_TEXT");
    int errors = 0, withSource = 0, numbered = 0;
    std::lock_guard lk(fake::logMutex);
    for (auto& [level, line] : fake::logLines)
    {
        if (level != 3) continue;
        errors++;
        if (line.find("SOURCE_TEXT") != std::string::npos) withSource++;
        if (line.find("failure 100") != std::string::npos) numbered++;
    }
    CHECK(errors == 101);   // the explanation once, then failures 1-100
    CHECK(withSource == 3);
    CHECK(numbered == 1);
    CHECK(s_brokenShaderTotal.load() == 105);
}

// ---------------------------------------------------------------- 4. key lists, compile queue
static bool WaitPendingZero()
{
    for (int i = 0; i < 1000 && s_outstandingBuilds.load() != 0; i++)
    {
        CollectCompiled();
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    return s_outstandingBuilds.load() == 0;
}

static void TestKeyLists()
{
    const std::filesystem::path file = ShaderCacheDir() / "ps_keys.bin";
    PSKey a = ZeroKey<PSKey>(), b = ZeroKey<PSKey>(), u = ZeroKey<PSKey>(), d = ZeroKey<PSKey>();
    a.numTevStages = 1;
    b.numTevStages = 2;
    u.numTevStages = 3;
    u.flags = PSF_PIXEL_LIGHTING;   // (per-pixel lighting is off in this run: not usable here)
    d.numTevStages = 4;
    d.numTexGens = 7;
    std::vector<uint8_t> code;
    CHECK(CompileHLSL(GeneratePixelShader(a), GfxStage::Pixel, code));
    CHECK(CompileHLSL(GeneratePixelShader(b), GfxStage::Pixel, code));
    const PSKey list[] = { a, b, a, u, u, b };
    WriteAll(file, list, sizeof(list));
    std::unordered_map<PSKey, GfxShader*, KeyHash<PSKey>> cache;
    g_asyncShaders = false;
    CHECK(PreloadKind<PSKey>("ps", cache, &GeneratePixelShader, GfxStage::Pixel) == 2);
    CHECK(cache.size() == 2 && cache[a] && cache[b]);
    std::vector<uint8_t> back = ReadAll(file);
    CHECK(back.size() == 3 * sizeof(PSKey));
    if (back.size() == 3 * sizeof(PSKey))
    {
        PSKey k[3];
        memcpy(k, back.data(), sizeof(k));
        CHECK((k[0] == a && k[1] == b) || (k[0] == b && k[1] == a));
        CHECK(k[2] == u);   // (kept, at the end, for a run that can use it)
    }
    // compiling on the spot: a key without code is left to its first draw
    std::unordered_map<PSKey, GfxShader*, KeyHash<PSKey>> cache2;
    const PSKey list2[] = { a, d };
    WriteAll(file, list2, sizeof(list2));
    CHECK(PreloadKind<PSKey>("ps", cache2, &GeneratePixelShader, GfxStage::Pixel) == 1);
    CHECK(cache2.count(a) == 1 && cache2.count(d) == 0);
    // in the background: queued, then collected
    std::unordered_map<PSKey, GfxShader*, KeyHash<PSKey>> cache3;
    WriteAll(file, list2, sizeof(list2));
    g_asyncShaders = true;
    PSKey e = ZeroKey<PSKey>();
    e.numTevStages = 4;
    e.numTexGens = 6;
    const PSKey list3[] = { e };
    WriteAll(file, list3, sizeof(list3));
    CHECK(PreloadKind<PSKey>("ps", cache3, &GeneratePixelShader, GfxStage::Pixel) == 0);
    CHECK(cache3.count(e) == 1 && cache3[e] == nullptr);
    CHECK(s_outstandingBuilds.load() >= 1);
    CHECK(WaitPendingZero());
    CHECK(s_psCache.count(e) == 1 && s_psCache[e] != nullptr);   // (results go to the renderer's maps)
    g_asyncShaders = false;
}

static void TestPrecompile()
{
    PSKey k1 = ZeroKey<PSKey>(), k2 = ZeroKey<PSKey>(), k3 = ZeroKey<PSKey>(), k4 = ZeroKey<PSKey>(), bad = ZeroKey<PSKey>();
    k1.numTevStages = 5;
    k2.numTevStages = 5;
    k2.numIndStages = 1;   // (another key, the same source)
    k3.numTevStages = 6;
    k4.numTevStages = 13;  // (the fake compiler rejects its source)
    bad.numTevStages = 7;
    bad.flags = PSF_PIXEL_LIGHTING;
    const PSKey list[] = { k1, k2, k1, k3, bad, k4, k3 };
    const std::filesystem::path file = ShaderCacheDir() / "pc_keys.bin";
    WriteAll(file, list, sizeof(list));
    int compiled = 0;
    CHECK(PrecompileKind<PSKey>("pc_keys.bin", &GeneratePixelShader, GfxStage::Pixel, compiled) == 1);
    CHECK(compiled == 2);
    std::vector<uint8_t> back = ReadAll(file);
    CHECK(back.size() == 4 * sizeof(PSKey));
    if (back.size() == 4 * sizeof(PSKey))
    {
        PSKey k[4];
        memcpy(k, back.data(), sizeof(k));
        CHECK(k[0] == k1 && k[1] == k2 && k[2] == k3 && k[3] == k4);   // (first-seen order)
    }
    compiled = 0;
    CHECK(PrecompileKind<PSKey>("pc_keys.bin", &GeneratePixelShader, GfxStage::Pixel, compiled) == 1);
    CHECK(compiled == 0);   // (cached already: skipped)
}

static void TestCompileQueue()
{
    for (uint32_t i = 0; i < 5; i++)
    {
        VSKey k = ZeroKey<VSKey>();
        k.components = 0x5000 + i;
        s_vsCache[k] = nullptr;
        QueueCompile(GfxStage::Vertex, GenerateVertexShader(k), k);
    }
    bool done = false;
    std::thread collector([&] { done = WaitPendingZero(); });   // (collected on another thread)
    collector.join();
    CHECK(done);
    int made = 0;
    for (uint32_t i = 0; i < 5; i++)
    {
        VSKey k = ZeroKey<VSKey>();
        k.components = 0x5000 + i;
        made += s_vsCache[k] != nullptr;
    }
    CHECK(made == 5);
    CHECK(s_outstandingBuilds.load() == 0);
}

// ---------------------------------------------------------------- 5. batches and indices
static VertexLayout s_layout;
static std::vector<HostVertex> s_input;
static void ResetBatch(uint32_t components = VC_POS3)
{
    s_verts.clear();
    s_indices.clear();
    s_batchKind = BatchKind::Triangles;
    s_batchVertexFields = components;
    fake::skipFlags.clear();
}
static void Draw(int prim, uint32_t count, uint32_t components = VC_POS3)
{
    s_input.resize(std::max<uint32_t>(count, 1));
    for (uint32_t i = 0; i < count; i++)
    {
        memset(&s_input[i], 0, sizeof(HostVertex));
        s_input[i].pos[0] = (float)i;
        s_input[i].nrm[0] = (float)i + 0.5f;
        s_input[i].tan[1] = (float)i + 0.25f;
        s_input[i].bin[2] = (float)i + 0.75f;
    }
    s_layout.size = components;
    Render_Draw(prim, 0, count, (const uint8_t*)s_input.data(), s_layout);
}
static std::vector<uint32_t> Idx() { return std::vector<uint32_t>(s_indices.begin(), s_indices.end()); }

static void TestIndices()
{
    using V = std::vector<uint32_t>;
    ResetBatch();
    Draw(0, 4);
    CHECK(Idx() == V({ 0, 1, 2, 0, 2, 3 }));
    ResetBatch();
    Draw(1, 6);   // (quads2; two left over)
    CHECK(Idx() == V({ 0, 1, 2, 0, 2, 3 }));
    ResetBatch();
    Draw(0, 8);
    CHECK(Idx().size() == 12);
    ResetBatch();
    Draw(2, 5);
    CHECK(Idx() == V({ 0, 1, 2 }));
    ResetBatch();
    Draw(3, 5);
    CHECK(Idx() == V({ 0, 1, 2, 2, 1, 3, 2, 3, 4 }));
    ResetBatch();
    Draw(4, 5);
    CHECK(Idx() == V({ 0, 1, 2, 0, 2, 3, 0, 3, 4 }));
    ResetBatch();
    Draw(3, 2);
    Draw(4, 1);
    Draw(2, 0);
    CHECK(Idx().empty());
    // a second draw's indices start at its first vertex
    ResetBatch();
    Draw(2, 3);
    Draw(2, 3);
    CHECK(Idx() == V({ 0, 1, 2, 3, 4, 5 }));
    // the index storage is trimmed to what was written
    CHECK(s_indices.size() == 6);
    // skipped vertices: dropped in order, the primitive made of the rest
    ResetBatch();
    fake::skipFlags = { 0, 1, 0, 0 };
    Draw(2, 4);
    CHECK(s_verts.size() == 3);
    CHECK(Idx() == V({ 0, 1, 2 }));
    CHECK(s_verts.size() == 3 && s_verts[1].pos[0] == 2.0f && s_verts[2].pos[0] == 3.0f);
    ResetBatch();
    fake::skipFlags = { 0, 0, 0, 0, 1 };   // (a strip of five with its last dropped: two triangles)
    Draw(3, 5);
    CHECK(Idx() == V({ 0, 1, 2, 2, 1, 3 }));
    fake::skipFlags.clear();
    // the last normal, tangent and binormal are kept for later vertices without them
    ResetBatch(VC_POS3 | VC_NRM | VC_NBT);
    Draw(2, 3, VC_POS3 | VC_NRM | VC_NBT);
    CHECK(s_cachedNormal[0] == 2.5f && s_cachedTangent[1] == 2.25f && s_cachedBinormal[2] == 2.75f);
    ResetBatch(VC_POS3);
    Draw(2, 3, VC_POS3);
    CHECK(s_cachedNormal[0] == 2.5f);   // (unchanged by vertices without a normal)
    ResetBatch(VC_POS3 | VC_NRM);
    Draw(2, 6, VC_POS3 | VC_NRM);
    CHECK(s_cachedNormal[0] == 5.5f && s_cachedTangent[1] == 2.25f);
    // points: a quad each
    ResetBatch();
    s_batchKind = BatchKind::Points;
    Draw(7, 2);
    CHECK(s_verts.size() == 8 && s_indices.size() == 12);
    ResetBatch();
}

static void TestBatchFlushes()
{
    DrawableState();
    g_shaderMode = 0;
    g_asyncShaders = false;
    fake::Reset();
    ResetBatch();
    Draw(2, 3);
    CHECK(fake::drawsIndexed == 0 && s_indices.size() == 3);
    // another kind of primitive: the batch is drawn first
    Draw(5, 2);
    CHECK(fake::drawsIndexed == 1 && fake::lastIndices == std::vector<uint32_t>({ 0, 1, 2 }));
    CHECK(s_batchKind == BatchKind::Lines && s_verts.size() == 4 && s_indices.size() == 6);
    // other components: drawn first too
    Draw(5, 2, VC_POS3 | VC_COL0);
    CHECK(fake::drawsIndexed == 2 && s_verts.size() == 4);
    // the same kind and components: joined
    Draw(5, 2, VC_POS3 | VC_COL0);
    CHECK(fake::drawsIndexed == 2 && s_verts.size() == 8);
    Render_Flush();
    CHECK(fake::drawsIndexed == 3 && s_verts.empty() && s_indices.empty());
    // above 60,000 vertices: drawn at once
    Draw(2, 60003);
    CHECK(fake::drawsIndexed == 4 && s_verts.empty());
    // cull all: nothing drawn, the batch emptied
    g_gx.bp[0x00] = 3u << 14;
    Draw(2, 3);
    Render_Flush();
    CHECK(fake::drawsIndexed == 4 && s_indices.empty() && s_verts.empty());
    g_gx.bp[0x00] = 0;
    // no shader (failed to compile): skipped, batch emptied
    g_gx.bp[0x00] = 12u << 10;   // (13 TEV stages: the fake compiler rejects the pixel shader)
    Draw(2, 3);
    Render_Flush();
    CHECK(fake::drawsIndexed == 4 && s_indices.empty());
    g_gx.bp[0x00] = 0;
    // the draw's state: depth, cull, vertex parts, textures unbound
    g_gx.bp[0x40] = 1 | (3 << 1) | (1 << 4);
    g_gx.bp[0x00] = 1u << 14;   // cull back
    Draw(2, 3);
    Render_Flush();
    CHECK(fake::drawsIndexed == 5 && fake::lastDraw.depth.test == 1 && fake::lastDraw.depth.func == 3 && fake::lastDraw.depth.write == 1);
    CHECK(fake::lastDraw.cull == GfxCull::Back && fake::lastDraw.vertexMask == VertexMaskOf(VC_POS3));
    CHECK(fake::lastDraw.numTextures == 8 && fake::lastDraw.textures[0] == nullptr);
    g_gx.bp[0x00] = 0;
    g_gx.bp[0x40] = 0;
    ResetBatch();
}

// ---------------------------------------------------------------- 6. keys, depth, constants
static void TestKeys()
{
    memset(g_gx.bp, 0, sizeof(g_gx.bp));
    memset(g_gx.xfregs, 0, sizeof(g_gx.xfregs));
    g_gx.bp[0x00] = 2 | (1 << 4) | ((3 - 1) << 10) | (1 << 16);
    g_gx.xfregs[XF_DUALTEX] = 1;
    g_gx.xfregs[XF_TEXMTXINFO + 0] = 0xFFFFFFFF;
    g_gx.xfregs[XF_TEXMTXINFO + 1] = 0x12345;
    g_gx.xfregs[XF_TEXMTXINFO + 2] = 0xAAAA;   // (beyond the texgen count)
    g_gx.xfregs[XF_POSTMTXINFO + 0] = 0xFFFF;
    g_gx.xfregs[XF_COLOR0CNTRL] = 0xFFFF;      // lit
    g_gx.xfregs[XF_COLOR1CNTRL] = 0x7FFD;      // unlit: material and ambient sources only
    g_gx.xfregs[XF_ALPHA0CNTRL] = 0x0042;
    s_batchVertexFields = 0x123;
    VSKey v;
    memset(&v, 0xCC, sizeof(v));
    BuildVSKey(v);
    CHECK(v.components == 0x123 && v.numTexGens == 2 && v.numColorChans == 1 && v.dualTex == 1);
    CHECK(v.texMtxInfo[0] == 0x3FFFE && v.texMtxInfo[1] == 0x12344 && v.texMtxInfo[2] == 0);
    CHECK(v.postMtxInfo[0] == 0x13F && v.postMtxInfo[1] == 0);
    CHECK(v.chan[0] == 0x7FFF && v.chan[1] == 0x41 && v.chan[2] == 0x42 && v.chan[3] == 0);
    g_gx.xfregs[XF_DUALTEX] = 0;
    BuildVSKey(v);
    CHECK(v.postMtxInfo[0] == 0);

    for (uint32_t i = 0; i < 16; i++)
    {
        g_gx.bp[0xC0 + 2 * i] = 0xFF000000 | (0x100 + i);
        g_gx.bp[0xC1 + 2 * i] = 0xFF000000 | (0x200 + i);
        g_gx.bp[0x10 + i] = 0xFFFFFFFF;
    }
    for (uint32_t i = 0; i < 8; i++)
    {
        g_gx.bp[0x28 + i] = 0xAB000000 | (0x1000 + i);
        g_gx.bp[0xF6 + i] = 0xFF000000 | (0x300 + i);
    }
    g_gx.bp[0x27] = 0xFF123456;
    g_gx.bp[0xF3] = (5u << 16) | (3u << 19) | (2u << 22) | 0x1234;
    g_gx.bp[0xF5] = 0xF;
    g_gx.bp[0xF1] = (4u << 21) | (1u << 20);
    g_gx.bp[0xE8] = 1u << 10;
    g_gx.bp[0x43] = 2;
    PSKey p;
    memset(&p, 0xCC, sizeof(p));
    BuildPSKey(p);
    CHECK(p.numTexGens == 2 && p.numTevStages == 3 && p.numIndStages == 1);
    CHECK(p.colorComb[0] == 0x100 && p.colorComb[2] == 0x102 && p.colorComb[3] == 0);
    CHECK(p.alphaComb[1] == 0x201 && p.alphaComb[3] == 0);
    CHECK(p.tevInd[2] == 0x1FFFFF && p.tevInd[3] == 0);
    CHECK(p.tevOrder[0] == 0x001000 && p.tevOrder[1] == 0x001001 && p.tevOrder[2] == 0);
    CHECK(p.ksel[0] == 0x300 && p.ksel[7] == 0x307);
    CHECK(p.indOrder == 0x123456);
    CHECK(p.alphaFunc == (5u | (3u << 3) | (2u << 6)));
    CHECK(p.zTexType == 0xF);
    CHECK(p.fogType == (4u | 8u | 16u));
    CHECK(p.pixelFormat == 2);
    g_gx.bp[0x00] &= ~(7u << 16);   // no indirect stages: no indirect order
    BuildPSKey(p);
    CHECK(p.indOrder == 0);
    g_videoConfig.dolphinFlags = DF_NO_FAST_TEXTURE_SAMPLING;
    BuildPSKey(p);
    CHECK(p.flags & PSF_MANUAL_SAMPLING);
    g_gx.bp[0x00] &= ~15u;   // (no texgens: no manual sampling)
    BuildPSKey(p);
    CHECK(!(p.flags & PSF_MANUAL_SAMPLING));
    g_videoConfig.dolphinFlags = 0;
    memset(g_gx.bp, 0, sizeof(g_gx.bp));
    memset(g_gx.xfregs, 0, sizeof(g_gx.xfregs));
}

static void TestDepth()
{
    g_gx.bp[0x40] = 1 | (3 << 1) | (1 << 4);
    GfxDepth d = BuildDepth();
    CHECK(d.test == 1 && d.func == 3 && d.write == 1);
    g_gx.bp[0x40] = 1 | (6 << 1);
    d = BuildDepth();
    CHECK(d.test == 1 && d.func == 6 && d.write == 0);
    g_gx.bp[0x40] = 0x1E;   // (test off: no write either)
    d = BuildDepth();
    CHECK(d.test == 0 && d.write == 0 && d.func == 7);
    g_dbgNoDepth = 1;
    g_gx.bp[0x40] = 0x1F;
    d = BuildDepth();
    CHECK(d.test == 0 && d.write == 0);
    g_dbgNoDepth = 0;
    g_gx.bp[0x40] = 0;
}

static void TestPSConstants()
{
    memset(g_gx.bp, 0, sizeof(g_gx.bp));
    const uint32_t texW[8] = { 64, 1, 1, 1, 1, 1, 1, 1 }, texH[8] = { 32, 1, 1, 1, 1, 1, 1, 1 };
    g_gx.bp[0xE0] = 0x7FF | (0x400u << 12);   // red -1, alpha -1024
    g_gx.bp[0xE1] = 0x3FF | (5u << 12);       // blue 1023, green 5
    g_gx.bp[0x06] = 0x7FF | (3u << 11) | (2u << 22);
    g_gx.bp[0x07] = 1 | (0x400u << 11) | (1u << 22);
    g_gx.bp[0x08] = 2 | (4u << 11) | (3u << 22);
    g_gx.bp[0x25] = 0x1234;
    g_gx.bp[0x30] = 99;
    g_gx.bp[0x31] = 49;
    g_gx.bp[0xF3] = 0x3412;
    g_gx.bp[0x42] = 0x77;
    g_gx.bp[0xF4] = 0x123456;
    g_gx.bp[0xEE] = 0x400 | (127u << 11);   // 1.5
    g_gx.bp[0xF1] = 128u << 11;              // 2.0
    g_gx.bp[0xEF] = 0xABCDEF;
    g_gx.bp[0xF0] = 0x3F;
    g_gx.bp[0xF2] = 0x112233;
    g_tevKonst[2][1] = 99;
    PSConstants c;
    FillPSConstants(c, texW, texH);
    CHECK(c.colors[0][0] == -1 && c.colors[0][1] == 5 && c.colors[0][2] == 1023 && c.colors[0][3] == -1024);
    CHECK(c.konst[2][1] == 99);
    CHECK(c.alphaRef[0] == 0x12 && c.alphaRef[1] == 0x34 && c.alphaRef[2] == 0x77);
    CHECK(c.texDim[0][0] == 64 && c.texDim[0][1] == 32 && c.texDim[0][2] == 100 && c.texDim[0][3] == 50);
    CHECK(c.indTexScale[0][0] == 4 && c.indTexScale[0][1] == 3 && c.indTexScale[1][0] == 2 && c.indTexScale[1][1] == 1);
    CHECK(c.indTexScale[2][0] == 0);
    CHECK(c.indTexMtx[0][0] == -1 && c.indTexMtx[0][1] == 1 && c.indTexMtx[0][2] == 2 && c.indTexMtx[0][3] == -37);
    CHECK(c.indTexMtx[1][0] == 3 && c.indTexMtx[1][1] == -1024 && c.indTexMtx[1][2] == 4 && c.indTexMtx[1][3] == -37);
    CHECK(c.indTexMtx[2][3] == 17);   // (all exponent bits zero: 0 - 17, negated)
    CHECK(c.zBias[0][0] == 0 && c.zBias[0][3] == 1 && c.zBias[1][3] == 0x123456);
    g_gx.bp[0xF5] = 1;
    FillPSConstants(c, texW, texH);
    CHECK(c.zBias[0][0] == 1 && c.zBias[0][1] == 0 && c.zBias[0][2] == 0 && c.zBias[0][3] == 256);
    g_gx.bp[0xF5] = 2;
    FillPSConstants(c, texW, texH);
    CHECK(c.zBias[0][0] == 65536 && c.zBias[0][1] == 256 && c.zBias[0][2] == 1 && c.zBias[0][3] == 0);
    CHECK(c.fogF[0] == 1.5f && c.fogF[1] == 2.0f);
    CHECK(c.fogI[1] == 0xABCDEF && c.fogI[3] == 0x1F);
    CHECK(c.fogColor[0] == 0x11 && c.fogColor[1] == 0x22 && c.fogColor[2] == 0x33);
    CHECK(c.fogF[2] == 0.0f && c.fogF[3] == 1.0f);   // (no range fog)
    // fog parameters both infinite: fog all or nothing, never NaN
    g_gx.bp[0xEE] = 255u << 11;
    g_gx.bp[0xF1] = 255u << 11;
    FillPSConstants(c, texW, texH);
    CHECK(c.fogF[0] == 0.0f && std::isinf(c.fogF[1]) && c.fogF[1] < 0);
    g_gx.bp[0xF1] = (255u << 11) | (1u << 19);
    FillPSConstants(c, texW, texH);
    CHECK(std::isinf(c.fogF[1]) && c.fogF[1] > 0);
    // range fog
    g_gx.bp[0xE8] = (1u << 10) | (342 + 100);
    g_gx.bp[0xE9] = (256u << 12) | 512;
    SetXF(0x1000 + XF_VIEWPORT + 0, 320.0f);
    FillPSConstants(c, texW, texH);
    CHECK(std::fabs(c.fogF[2] - (100.0f / 640.0f * 2.0f - 1.0f)) < 1e-6f);
    CHECK(c.fogF[3] == 640.0f * (float)s_scale);
    CHECK(c.fogRange[0][0] == 4.0f && c.fogRange[0][1] == 8.0f && c.fogRange[0][2] == 0.0f);
    CHECK(c.efbScale[0] == 1.0f / (float)s_scale);
    g_tevKonst[2][1] = 0;
    memset(g_gx.bp, 0, sizeof(g_gx.bp));
    memset(g_gx.xfregs, 0, sizeof(g_gx.xfregs));
}

static void TestKonstWrites()
{
    memset(g_gx.bp, 0, sizeof(g_gx.bp));
    g_gx.bp[0xE2] = 0x123;   // the colour register's old value
    const uint32_t v = (1u << 23) | 0x45 | (0x67u << 12);
    g_gx.bp[0xE2] = v;       // (the GP writes it, then tells the renderer)
    Render_OnBP(0xE2, 0x123, v);
    CHECK(g_tevKonst[1][0] == 0x45 && g_tevKonst[1][3] == 0x67);
    CHECK(g_gx.bp[0xE2] == 0x123);
    const uint32_t w = (1u << 23) | 0x11 | (0x22u << 12);
    g_gx.bp[0xE3] = w;
    Render_OnBP(0xE3, 0, w);
    CHECK(g_tevKonst[1][2] == 0x11 && g_tevKonst[1][1] == 0x22 && g_gx.bp[0xE3] == 0);
    // a colour write (bit 23 clear) stays
    g_gx.bp[0xE4] = 0x55;
    Render_OnBP(0xE4, 0, 0x55);
    CHECK(g_gx.bp[0xE4] == 0x55);
    // TLUT load: RAM to TMEM
    memset(fake::ram.data() + 0x200000, 0x5A, 64);
    g_gx.bp[0x64] = 0x200000 >> 5;
    Render_OnBP(0x65, 0, 3 | (2u << 10));   // TMEM 3 x 512, 2 x 32 bytes
    CHECK(s_tmem[3 * 512] == 0x5A && s_tmem[3 * 512 + 63] == 0x5A && s_tmem[3 * 512 + 64] == 0);
    memset(s_tmem + 3 * 512, 0, 64);
    memset(fake::ram.data() + 0x200000, 0, 64);
    memset(g_tevKonst, 0, sizeof(g_tevKonst));
    memset(g_gx.bp, 0, sizeof(g_gx.bp));
}

// ---------------------------------------------------------------- 7. GetTexture
static GfxTexture* Look(int map = 0, uint32_t* w = nullptr, uint32_t* h = nullptr, bool* mips = nullptr)
{
    uint32_t tw, th;
    bool m, a;
    GfxTexture* t = GetTexture(map, &tw, &th, &m, &a);
    if (w) *w = tw;
    if (h) *h = th;
    if (mips) *mips = m;
    return t;
}
static void SetTex(uint32_t addr, uint32_t w, uint32_t h, uint32_t fmt, uint32_t mode0 = 0, uint32_t mode1 = 0)
{
    g_gx.bp[0x88] = (w - 1) | ((h - 1) << 10) | (fmt << 20);
    g_gx.bp[0x94] = addr >> 5;
    g_gx.bp[0x80] = mode0;
    g_gx.bp[0x84] = mode1;
    g_gx.bp[0x8C] = 0;
}

static void TestGetTexture()
{
    memset(g_gx.bp, 0, sizeof(g_gx.bp));
    const uint32_t addr = 0x00100000;
    for (int i = 0; i < 64; i++) fake::ram[addr + i] = (uint8_t)i;
    SetTex(addr, 4, 4, TF_RGBA8);
    fake::decodes = 0;
    uint32_t w = 0, h = 0;
    bool mips = true;
    GfxTexture* t1 = Look(0, &w, &h, &mips);
    CHECK(t1 && fake::decodes == 1 && w == 4 && h == 4 && !mips);
    CHECK(t1 && AsFake(t1)->pixels[5] == 5);
    // the cache key's bit layout
    const uint64_t key = (uint64_t)addr | ((uint64_t)TF_RGBA8 << 32) | (4ull << 36) | (4ull << 47);
    CHECK(s_texCache.count(key) == 1);
    // again in the same frame: the fast path
    CHECK(Look() == t1 && fake::decodes == 1);
    // RAM changed within the frame: decoded again
    fake::ram[addr + 3] = 0xEE;
    GfxTexture* t2 = Look();
    CHECK(t2 && fake::decodes == 2 && AsFake(t2)->pixels[3] == 0xEE);
    // next frame, unchanged: hashed, not decoded
    s_frame++;
    CHECK(Look() == t2 && fake::decodes == 2);
    // mip levels: the maximum LOD rounded up (1.5 -> 2), not past 1x1
    SetTex(addr, 4, 4, TF_RGBA8, 1u << 5, 0x18u << 8);
    Look(0, nullptr, nullptr, &mips);
    CHECK(mips && s_texCache.count(key | (1ull << 58)) == 1 && AsFake(s_texCache[key | (1ull << 58)].tex)->levels == 3);
    SetTex(addr, 4, 4, TF_RGBA8, 1u << 5, 0x10u << 8);
    Look();
    CHECK(AsFake(s_texCache[key | (1ull << 58)].tex)->levels == 2);
    SetTex(addr, 4, 4, TF_RGBA8, 1u << 5, 0xFFu << 8);
    Look();
    CHECK(AsFake(s_texCache[key | (1ull << 58)].tex)->levels == 3);   // (4x4, 2x2, 1x1)
    // outside RAM: nothing
    SetTex(0x01900000, 4, 4, TF_RGBA8);
    CHECK(Look() == nullptr);

    // palettes: two alternating make two entries, decoded once each
    const uint32_t ci = 0x00110000;
    memset(&fake::ram[ci], 0x12, 32);
    for (uint32_t p = 0; p < 10; p++)
    {
        memset(s_tmem + p * 512, 0, 512);
        s_tmem[p * 512] = (uint8_t)(0x40 + p);   // (each palette's first word differs)
    }
    SetTex(ci, 8, 8, TF_C4);
    s_frame++;
    fake::decodes = 0;
    GfxTexture* pa = nullptr;
    GfxTexture* pb = nullptr;
    for (int i = 0; i < 6; i++)
    {
        g_gx.bp[0x98] = (uint32_t)(i & 1);
        GfxTexture* t = Look();
        if (i == 0) pa = t;
        if (i == 1) pb = t;
        CHECK(t == ((i & 1) ? pb : pa));
    }
    CHECK(fake::decodes == 2 && pa != pb);
    // eight palettes fill the slots; a ninth replaces the one used longest ago (palette 0)
    for (uint32_t p = 2; p < 8; p++)
    {
        s_frame++;
        g_gx.bp[0x98] = p;
        Look();
    }
    s_frame++;
    g_gx.bp[0x98] = 1;
    Look();   // (palette 1 used again: palette 0 is now the oldest)
    CHECK(fake::decodes == 8);
    s_frame++;
    g_gx.bp[0x98] = 8;
    Look();
    CHECK(fake::decodes == 9);
    g_gx.bp[0x98] = 1;
    Look();
    CHECK(fake::decodes == 9);   // (still there)
    g_gx.bp[0x98] = 0;
    Look();
    CHECK(fake::decodes == 10);  // (it was the one replaced)
    int slots = 0;
    for (auto& [k, e] : s_texCache)
        if ((uint32_t)k == ci && e.tex) slots++;
    CHECK(slots == 8);
    g_gx.bp[0x98] = 0;

    // key bit 59 = "the texture's format is a palette format" (C4, C8, C14X2), whatever the TLUT
    // format (TLUT register bits 10-11); the other formats leave it 0
    {
        const uint32_t fmts[] = { TF_C4, TF_C8, TF_C14X2 };
        uint32_t at = 0x00140000;
        for (uint32_t f : fmts)
            for (uint32_t pf = 0; pf < 4; pf++)
            {
                at += 0x1000;
                memset(&fake::ram[at], 0x12, 0x400);
                SetTex(at, 8, 8, f);
                g_gx.bp[0x98] = pf << 10;
                s_frame++;
                CHECK(Look() != nullptr);
                int found = 0;
                for (auto& [k, e] : s_texCache)
                    if ((uint32_t)k == at && e.tex)
                    {
                        found++;
                        CHECK(((k >> 59) & 1) == 1);
                        CHECK(((k >> 32) & 0xF) == f);   // (the first fields are as before)
                    }
                CHECK(found == 1);
            }
        // one C8 texture and palette memory drawn with TLUT format 0, then 2: bit 59 is 1 both times
        // and the two entries differ only in the slot (bits 60-62)
        const uint32_t c8 = 0x00160000;
        memset(&fake::ram[c8], 0x12, 0x400);
        SetTex(c8, 8, 8, TF_C8);
        g_gx.bp[0x98] = 0u << 10;
        s_frame++;
        Look();
        g_gx.bp[0x98] = 2u << 10;
        s_frame++;
        Look();
        uint64_t seen[8];
        int n = 0;
        for (auto& [k, e] : s_texCache)
            if ((uint32_t)k == c8 && e.tex && n < 8) seen[n++] = k;
        CHECK(n == 2);
        for (int i = 0; i < n; i++) CHECK(((seen[i] >> 59) & 1) == 1);
        if (n == 2) CHECK((seen[0] & 0x0FFFFFFFFFFFFFFFull) == (seen[1] & 0x0FFFFFFFFFFFFFFFull));
        // an I8 texture: bit 59 is 0 whatever the TLUT register holds
        const uint32_t i8 = 0x00170000;
        memset(&fake::ram[i8], 0x34, 0x400);
        SetTex(i8, 8, 8, TF_I8);
        g_gx.bp[0x98] = 1u << 10;
        s_frame++;
        Look();
        int foundI8 = 0;
        for (auto& [k, e] : s_texCache)
            if ((uint32_t)k == i8 && e.tex)
            {
                foundI8++;
                CHECK(((k >> 59) & 1) == 0);
            }
        CHECK(foundI8 == 1);
        g_gx.bp[0x98] = 0;
    }

    // preloaded RGBA8: its top level from both TMEM banks, 32 bytes of each per 64-byte block
    for (int i = 0; i < 32; i++)
    {
        s_tmem[0x2000 + i] = (uint8_t)(0xA0 + i);
        s_tmem[0x4000 + i] = (uint8_t)(0x10 + i);
    }
    SetTex(0x00120000, 4, 4, TF_RGBA8);
    g_gx.bp[0x8C] = (0x2000 / 32) | (1u << 21);
    g_gx.bp[0x90] = 0x4000 / 32;
    GfxTexture* pre = Look();
    CHECK(pre != nullptr);
    if (pre)
    {
        const std::vector<uint8_t>& px = AsFake(pre)->pixels;
        CHECK(px[0] == 0xA0 && px[31] == 0xA0 + 31 && px[32] == 0x10 && px[63] == 0x10 + 31);
    }
    CHECK(s_texCache.count((uint64_t)(0xF0000000u | 0x2000) | ((uint64_t)TF_RGBA8 << 32) | (4ull << 36) | (4ull << 47)) == 1);
    g_gx.bp[0x8C] = 0;
    g_gx.bp[0x90] = 0;

    // an EFB copy at the address: used while RAM still holds what the copy left
    const uint32_t ea = 0x00130000;
    memset(&fake::ram[ea], 0x33, 64);
    TexEntry& e = s_efbCopies[ea];
    CreateTexture(e, 4 * 3, 4 * 3, 1, nullptr, true);
    e.copySX = e.copySY = 3.0f;
    e.ramSize = 64;
    e.ramHash = Hash64(&fake::ram[ea], 64);
    e.hashedFrame = ~0u;
    SetTex(ea, 4, 4, TF_RGBA8);
    fake::decodes = 0;
    CHECK(Look() == s_efbCopies[ea].tex && fake::decodes == 0);
    // read at a bigger size: the copy in the corner of a texture of that size
    SetTex(ea, 8, 8, TF_RGBA8);
    GfxTexture* padded = Look();
    CHECK(padded && padded != s_efbCopies[ea].tex && padded->w == 24 && padded->h == 24);
    // overwritten (next frame, RAM changed): dropped, a texture as any other
    s_frame++;
    fake::ram[ea + 5] = 0x99;
    SetTex(ea, 4, 4, TF_RGBA8);
    GfxTexture* plain = Look();
    CHECK(s_efbCopies.count(ea) == 0 && plain && fake::decodes == 1);

    // a copy made at different scales across and down (a graphics mod's scale): read at its own size it is
    // used as it is, the height judged by the vertical scale (a test with the same scale both ways cannot
    // tell the two scales apart; R2a review mutant E1 used the horizontal one for the height)
    const uint32_t eb = 0x00132000;
    memset(&fake::ram[eb], 0x44, 64);
    TexEntry& wide = s_efbCopies[eb];
    CreateTexture(wide, 4 * 2, 4 * 3, 1, nullptr, true);
    wide.copySX = 2.0f;
    wide.copySY = 3.0f;
    wide.ramSize = 64;
    wide.ramHash = Hash64(&fake::ram[eb], 64);
    wide.hashedFrame = ~0u;
    SetTex(eb, 4, 4, TF_RGBA8);
    fake::decodes = 0;
    CHECK(Look() == s_efbCopies[eb].tex && fake::decodes == 0);
    // read at a bigger size it is placed in a texture of that size (twice and three times as wide and high)
    SetTex(eb, 8, 8, TF_RGBA8);
    GfxTexture* widePadded = Look();
    CHECK(widePadded && widePadded != s_efbCopies[eb].tex && widePadded->w == 16 && widePadded->h == 24);

    // RAM under a copy changing within the frame the copy was last checked in: the copy stays valid until the
    // next frame (the check against RAM is made once per frame; R2a review mutant E4 removed that shortcut)
    const uint32_t ec = 0x00133000;
    memset(&fake::ram[ec], 0x55, 64);
    TexEntry& checked = s_efbCopies[ec];
    CreateTexture(checked, 4 * 3, 4 * 3, 1, nullptr, true);
    checked.copySX = checked.copySY = 3.0f;
    checked.ramSize = 64;
    checked.ramHash = Hash64(&fake::ram[ec], 64);
    checked.hashedFrame = s_frame;   // (checked in this frame)
    fake::ram[ec + 5] = 0x99;        // (RAM changed after that check)
    SetTex(ec, 4, 4, TF_RGBA8);
    fake::decodes = 0;
    CHECK(Look() == s_efbCopies[ec].tex && s_efbCopies.count(ec) == 1 && fake::decodes == 0);
    // the next frame compares with RAM again: the copy is dropped and the texture decoded
    s_frame++;
    GfxTexture* decoded = Look();
    CHECK(s_efbCopies.count(ec) == 0 && decoded && fake::decodes == 1);
    memset(g_gx.bp, 0, sizeof(g_gx.bp));
}

// ---------------------------------------------------------------- 8. EFB copies
static UtilCB LastQuad()
{
    UtilCB cb{};
    if (fake::lastQuadConstants.size() == sizeof(cb)) memcpy(&cb, fake::lastQuadConstants.data(), sizeof(cb));
    return cb;
}
static void TestEfbCopy()
{
    memset(g_gx.bp, 0, sizeof(g_gx.bp));
    const uint32_t dest = 0x00140000;
    g_gx.bp[0x49] = 16 | (8u << 10);
    g_gx.bp[0x4A] = 63 | (31u << 10);   // 64 x 32
    g_gx.bp[0x4B] = dest >> 5;
    g_gx.bp[0x4D] = 4;                  // (a destination stride: the copy is made)
    g_gx.bp[0x52] = (6u << 4) | (1u << 9);   // RGBA8, half size
    fake::Reset();
    DoEFBCopy();
    CHECK(s_efbCopies.count(dest) == 1);
    if (s_efbCopies.count(dest))
    {
        TexEntry& e = s_efbCopies[dest];
        CHECK(e.tex && e.w == 32u * s_scale && e.h == 16u * s_scale && e.isEfbCopy && e.hashedFrame == s_frame);
        CHECK(e.ramSize == 32 * 16 * 32 / 8);
        CHECK(e.copySX == (float)s_scale);
    }
    UtilCB cb = LastQuad();
    CHECK(cb.iparams[0] == 6 && cb.iparams[1] == 0 && cb.iparams[2] == 0 && cb.iparams[3] == 1);
    CHECK(cb.uv[0] == 16.0f / 640.0f && cb.uv[1] == 8.0f / 528.0f && cb.uv[2] == 80.0f / 640.0f && cb.uv[3] == 40.0f / 528.0f);
    CHECK(cb.params[2] == 1.0f / 640.0f && cb.rect[0] == -1.0f && cb.rect[3] == -1.0f);
    // the format's low bit moved to the top (bits 4-6 then bit 3): bits 3 and 4 set is 9; full size
    g_gx.bp[0x52] = (1u << 3) | (1u << 4) | (1u << 15) | (1u << 16);   // + intensity and auto conversion
    DoEFBCopy();
    cb = LastQuad();
    CHECK(cb.iparams[0] == 9 && cb.iparams[1] == 1 && cb.iparams[3] == 0);
    CHECK(s_efbCopies[dest].ramSize == 64 * 32 * 8 / 8 && s_efbCopies[dest].w == 64u * s_scale);
    // RAM size table: never below 32 bytes (a 1x1 4-bit copy)
    g_gx.bp[0x4A] = 0;
    g_gx.bp[0x52] = 0;
    DoEFBCopy();
    CHECK(s_efbCopies[dest].ramSize == 32);
    // a depth source (Z24)
    g_gx.bp[0x43] = 3;
    g_gx.bp[0x4A] = 63 | (31u << 10);
    DoEFBCopy();
    CHECK(LastQuad().iparams[2] == 1);
    g_gx.bp[0x43] = 0;
    // with a clear: the clear quad comes last, with the clear depth
    g_gx.bp[0x51] = 0x800000;
    g_gx.bp[0x40] = 1u << 4;
    g_gx.bp[0x52] = 1u << 11;
    const int quads = fake::drawsQuad;
    DoEFBCopy();
    CHECK(fake::drawsQuad == quads + 2);
    CHECK(LastQuad().params[0] == 0.5f);
    // a display copy ends a frame
    const uint32_t frame = s_frame, shown = g_framesPresented;
    g_gx.bp[0x52] = 1u << 14;
    DoEFBCopy();
    CHECK(s_frame == frame + 1 && g_framesPresented == shown + 1);
    memset(g_gx.bp, 0, sizeof(g_gx.bp));
}

// ---------------------------------------------------------------- 9. peeks
static void TestPeeks()
{
    memset(g_gx.bp, 0, sizeof(g_gx.bp));
    // before the first snapshot: far depth, opaque black
    const uint32_t at = 0xC8000000u | (20u << 12) | (10u << 2);
    s_readbackColors.clear();
    s_readbackDepths.clear();
    CHECK(EFB_Read32(at | (1u << 22)) == 0x00FFFFFF);
    CHECK(EFB_Read32(at) == 0xFF000000u);
    // the EFB's pixel at native (10, 20), read from the middle of its 3x3 (at the internal scale)
    const uint32_t sc = (uint32_t)s_scale;
    const size_t ix = (size_t)((20 * sc + sc / 2) * s_efbColor->w + 10 * sc + sc / 2) * 4;
    uint8_t* col = AsFake(s_efbColor)->pixels.data();
    col[ix + 0] = 0x11;
    col[ix + 1] = 0x22;
    col[ix + 2] = 0x33;
    col[ix + 3] = 0x44;
    const float half = 0.5f;
    memcpy(AsFake(EFBDepthTex())->pixels.data() + ix, &half, 4);
    // the frame's end: started; the next frame's end: read in (the readback was done)
    RefreshPeeks();
    CHECK(s_readbackColors.empty());
    RefreshPeeks();
    CHECK(!s_readbackColors.empty());
    CHECK(EFB_Read32(at) == 0xFF112233u);   // RGB8: alpha reads 0xFF
    g_gx.bp[0x43] = 1;
    CHECK(EFB_Read32(at) == 0x44112233u);   // RGBA6: its alpha
    g_gx.bp[0x43] = 0;
    CHECK(EFB_Read32(at | (1u << 22)) == 0x800000);
    CHECK(EFB_Read32(0xC8000000u | (700u << 2)) == 0);   // (outside the EFB)
    // a readback not done yet stays pending, never waited for
    fake::readbackReady = false;
    RefreshPeeks();
    RefreshPeeks();
    CHECK(s_peekPending[0] || s_peekPending[1]);
    fake::readbackReady = true;
    // a game that stops peeking: after 120 frames no more readbacks
    s_peekIdle = 121;
    const bool pend0 = s_peekPending[0], pend1 = s_peekPending[1];
    const int slot = s_readbackNextSlot;
    RefreshPeeks();
    CHECK(s_readbackNextSlot == slot && s_peekPending[0] == pend0 && s_peekPending[1] == pend1);
}

// ---------------------------------------------------------------- 10. pictures
static void TestBmp()
{
    // a 6x4 texture: the picture is 3x2, pixel (x, y) the texture's (2x, 2y); rows padded to 12
    std::vector<uint32_t> px(6 * 4);
    for (uint32_t y = 0; y < 4; y++)
        for (uint32_t x = 0; x < 6; x++) px[y * 6 + x] = (x * 10) | ((y * 20) << 8) | ((x + y + 1) << 16) | 0xFF000000u;
    const void* level = px.data();
    GfxTexture* t = Gfx_CreateTexture(6, 4, 1, GfxFormat::RGBA8, 0, &level);
    const std::filesystem::path bmpPath = Platform_UserDir() / "bmp_test.bmp";   // (not the working folder)
    SaveTextureBMP(t, bmpPath);
    std::vector<uint8_t> f = ReadAll(bmpPath);
    auto u32 = [&](size_t o) { return (uint32_t)f[o] | ((uint32_t)f[o + 1] << 8) | ((uint32_t)f[o + 2] << 16) | ((uint32_t)f[o + 3] << 24); };
    auto u16 = [&](size_t o) { return (uint32_t)f[o] | ((uint32_t)f[o + 1] << 8); };
    CHECK(f.size() == 54 + 12 * 2);
    if (f.size() == 54 + 24)
    {
        CHECK(f[0] == 'B' && f[1] == 'M' && u32(2) == 78 && u32(6) == 0 && u32(10) == 54);
        CHECK(u32(14) == 40 && u32(18) == 3 && u32(22) == 2 && u16(26) == 1 && u16(28) == 24 && u32(30) == 0);
        CHECK(u32(34) == 24 && u32(38) == 0 && u32(42) == 0 && u32(46) == 0 && u32(50) == 0);
        // the first row stored is the picture's bottom (texture row 2), B G R
        std::vector<uint8_t> want;
        for (int y : { 2, 0 })
        {
            for (int x : { 0, 2, 4 })
            {
                const uint32_t p = px[y * 6 + x];
                want.push_back((uint8_t)(p >> 16));
                want.push_back((uint8_t)(p >> 8));
                want.push_back((uint8_t)p);
            }
            want.insert(want.end(), 3, 0);   // (padding)
        }
        CHECK(std::vector<uint8_t>(f.begin() + 54, f.end()) == want);
    }
    // nothing for no texture
    SaveTextureBMP(nullptr, Platform_UserDir() / "bmp_none.bmp");
    CHECK(!std::filesystem::exists(Platform_UserDir() / "bmp_none.bmp"));
    Gfx_Release(t);
}

// ---------------------------------------------------------------- 11. fix round 2: one test per item
// Textures of 8192 bytes are past what the in-frame quick check hashes whole (texSamples 128 x 32
// bytes): it samples 8-byte words 64 bytes apart and the last word, so byte 8 is never sampled
static constexpr uint32_t kUnsampled = 8;
static void Fill(uint8_t* p, uint32_t n, uint32_t mul)
{
    for (uint32_t i = 0; i < n; i++) p[i] = (uint8_t)(i * mul + 1);
}

// #1 the key keeps a 1024-texel width, and a copy into RAM over the texture (past its first
// 1024 bytes, on a byte the quick check doesn't sample) makes it decode again
static void TestWideKey()
{
    memset(g_gx.bp, 0, sizeof(g_gx.bp));
    s_frame++;
    const uint32_t at = 0x00400000;
    Fill(&fake::ram[at], 8192, 7);
    SetTex(at, 1024, 8, TF_I8);   // (8192 bytes)
    fake::decodes = 0;
    CHECK(Look() != nullptr && fake::decodes == 1);
    int found = 0;
    for (auto& [k, e] : s_texCache)
        if ((uint32_t)k == at && e.tex)
        {
            found++;
            CHECK(((k >> 36) & 0x7FF) == 1024);
        }
    CHECK(found == 1);
    // the copy: 8x4 I8 (32 bytes) at 2080 bytes in; the fake encoder adds 1 to its first byte
    const uint8_t was = fake::ram[at + 2080];
    g_gx.bp[0x4D] = 1;
    UtilCB cb{};
    fake::encodeMark = true;
    EFBCopyToRam(at + 2080, cb, 1, 8, 4);
    FlushRamCopies();
    fake::encodeMark = false;
    SetEFBTarget();
    CHECK(fake::ram[at + 2080] == (uint8_t)(was + 1));
    SetTex(at, 1024, 8, TF_I8);
    CHECK(Look() != nullptr && fake::decodes == 2);
    memset(g_gx.bp, 0, sizeof(g_gx.bp));
}

// #2 next frame, a byte the quick check doesn't sample changed: decoded again
static void TestNextFrameUnsampled()
{
    memset(g_gx.bp, 0, sizeof(g_gx.bp));
    s_frame++;
    const uint32_t at = 0x00410000;
    Fill(&fake::ram[at], 8192, 3);
    SetTex(at, 64, 32, TF_RGBA8);   // (8192 bytes)
    fake::decodes = 0;
    CHECK(Look() != nullptr && fake::decodes == 1);
    s_frame++;
    fake::ram[at + kUnsampled] ^= 0xFF;
    CHECK(Look() != nullptr && fake::decodes == 2);
    memset(g_gx.bp, 0, sizeof(g_gx.bp));
}

// #3 a preloaded texture whose TMEM is loaded again in the same frame (on a byte the quick check
// doesn't sample): decoded again, no quick path for preloaded textures
static void TestPreloadedInFrame()
{
    memset(g_gx.bp, 0, sizeof(g_gx.bp));
    s_frame++;
    const uint32_t even = 0x10000;
    Fill(s_tmem + even, 8192, 5);
    SetTex(0x00420000, 128, 64, TF_I8);   // (8192 bytes, from TMEM)
    g_gx.bp[0x8C] = (even / 32) | (1u << 21);
    fake::decodes = 0;
    CHECK(Look() != nullptr && fake::decodes == 1);
    s_tmem[even + kUnsampled] ^= 0xFF;
    CHECK(Look() != nullptr && fake::decodes == 2);
    memset(s_tmem + even, 0, 8192);
    memset(g_gx.bp, 0, sizeof(g_gx.bp));
}

// #4 a second lookup in the frame takes the quick path: an unsampled byte changed meanwhile is
// not seen (a whole hash would see it and decode); the first lookup stored the sample
static void TestQuickPath()
{
    memset(g_gx.bp, 0, sizeof(g_gx.bp));
    s_frame++;
    const uint32_t at = 0x00430000;
    Fill(&fake::ram[at], 8192, 11);
    SetTex(at, 64, 32, TF_RGBA8);
    fake::decodes = 0;
    GfxTexture* t = Look();
    CHECK(t && fake::decodes == 1);
    const uint64_t key = (uint64_t)at | ((uint64_t)TF_RGBA8 << 32) | (64ull << 36) | (32ull << 47);
    CHECK(s_texCache.count(key) == 1 && s_texCache[key].sampleHash == SampleHash(&fake::ram[at], 8192));
    fake::ram[at + kUnsampled] ^= 0xFF;
    CHECK(Look() == t && fake::decodes == 1);
    CHECK(Look() == t && fake::decodes == 1);
    fake::ram[at + kUnsampled] ^= 0xFF;
    // a new frame, contents as decoded: the whole hash matches and the entry is reused (no
    // decode); that reuse counts as this frame's check, so after an unsampled byte changes a
    // second lookup in the frame takes the quick path (no whole hash, no decode)
    s_frame++;
    CHECK(Look() == t && fake::decodes == 1);
    fake::ram[at + kUnsampled] ^= 0xFF;
    CHECK(Look() == t && fake::decodes == 1);
    fake::ram[at + kUnsampled] ^= 0xFF;
    memset(g_gx.bp, 0, sizeof(g_gx.bp));
}

// #5 a C4 texture: a change in palette entries 8-15 (bytes 16-31) makes another entry
static void TestC4WholePalette()
{
    memset(g_gx.bp, 0, sizeof(g_gx.bp));
    s_frame++;
    const uint32_t at = 0x00440000, pal = 0x60;
    memset(&fake::ram[at], 0x21, 32);
    memset(s_tmem + pal * 512, 0, 32);
    SetTex(at, 8, 8, TF_C4);
    g_gx.bp[0x98] = pal;
    fake::decodes = 0;
    GfxTexture* a = Look();
    CHECK(a && fake::decodes == 1);
    s_tmem[pal * 512 + 30] = 0x5A;   // (entry 15)
    GfxTexture* b = Look();
    CHECK(b && b != a && fake::decodes == 2);
    s_tmem[pal * 512 + 30] = 0;
    CHECK(Look() == a && fake::decodes == 2);   // (the first palette again: its entry)
    memset(g_gx.bp, 0, sizeof(g_gx.bp));
}

// #6 a palette at TMEM 0x205 x 512 (TLUT address bit 9 set) is read from there, not from 5 x 512
static void TestTlutHighBits()
{
    memset(g_gx.bp, 0, sizeof(g_gx.bp));
    s_frame++;
    const uint32_t at = 0x00450000, hi = 0x205;
    memset(&fake::ram[at], 0x10, 32);
    memset(s_tmem + hi * 512, 0, 32);
    s_tmem[hi * 512] = 0x77;
    CHECK(s_tmem[5 * 512] != 0x77);   // (the low bits' palette differs)
    SetTex(at, 8, 8, TF_C4);
    g_gx.bp[0x98] = hi;
    GfxTexture* t = Look();
    CHECK(t && AsFake(t)->pixels[0] == (0x10 ^ 0x77));   // (the fake decoder xors the palette's first word)
    memset(s_tmem + hi * 512, 0, 32);
    memset(g_gx.bp, 0, sizeof(g_gx.bp));
}

// #7 C4 and C8: index data changed between two lookups of one frame: decoded again
static void TestPaletteIndexChange()
{
    const uint32_t fmts[] = { TF_C4, TF_C8 };
    uint32_t at = 0x00460000;
    for (uint32_t f : fmts)
    {
        memset(g_gx.bp, 0, sizeof(g_gx.bp));
        s_frame++;
        at += 0x1000;
        memset(&fake::ram[at], 0x30, 64);
        SetTex(at, 8, 8, f);
        g_gx.bp[0x98] = 0x61;
        fake::decodes = 0;
        CHECK(Look() != nullptr && fake::decodes == 1);
        fake::ram[at + 3] = 0x99;
        CHECK(Look() != nullptr && fake::decodes == 2);
    }
    memset(g_gx.bp, 0, sizeof(g_gx.bp));
}

// #8 16x4 mipmapped, max LOD 4: 16x4, 8x2, 4x1, 2x1, 1x1 (the chain stops when both sides are 1)
static void TestNonSquareMips()
{
    memset(g_gx.bp, 0, sizeof(g_gx.bp));
    s_frame++;
    const uint32_t at = 0x00470000;
    Fill(&fake::ram[at], 1024, 1);
    SetTex(at, 16, 4, TF_RGBA8, 1u << 5, 0x40u << 8);
    bool mips = false;
    GfxTexture* t = Look(0, nullptr, nullptr, &mips);
    CHECK(t && mips && AsFake(t)->levels == 5);
    memset(g_gx.bp, 0, sizeof(g_gx.bp));
}

// #9 the GX min filters 2-5 (near/lin mip near, near/lin mip lin) as mode 0 bits 5-7 holds them
// (1, 5, 2, 6: bits 5-6 not 0, bit 5 set or not) are mipmapped; near and linear (0, 4) are not
static void TestMinFilters()
{
    memset(g_gx.bp, 0, sizeof(g_gx.bp));
    const uint32_t at = 0x00470800;
    Fill(&fake::ram[at], 1024, 1);
    const uint32_t mipped[] = { 1, 5, 2, 6 }, plain[] = { 0, 4 };
    for (uint32_t m : mipped)
    {
        s_frame++;
        SetTex(at, 8, 8, TF_RGBA8, m << 5, 0x10u << 8);
        bool mips = false;
        Look(0, nullptr, nullptr, &mips);
        CHECK(mips);
    }
    for (uint32_t m : plain)
    {
        s_frame++;
        SetTex(at, 8, 8, TF_RGBA8, m << 5, 0x10u << 8);
        bool mips = true;
        Look(0, nullptr, nullptr, &mips);
        CHECK(!mips);
    }
    memset(g_gx.bp, 0, sizeof(g_gx.bp));
}

// #10 a preloaded 8x8 RGBA8 (four 64-byte blocks): block k is the even bank's bytes 32k..32k+31,
// then the odd bank's 32k..32k+31
static void TestPreloadedRGBA8Blocks()
{
    memset(g_gx.bp, 0, sizeof(g_gx.bp));
    s_frame++;
    const uint32_t even = 0x20000, odd = 0x30000;
    for (uint32_t i = 0; i < 128; i++)
    {
        s_tmem[even + i] = (uint8_t)i;
        s_tmem[odd + i] = (uint8_t)(0x80 + i);
    }
    SetTex(0x00480000, 8, 8, TF_RGBA8);
    g_gx.bp[0x8C] = (even / 32) | (1u << 21);
    g_gx.bp[0x90] = odd / 32;
    GfxTexture* t = Look();
    CHECK(t != nullptr);
    if (t)
    {
        const std::vector<uint8_t>& px = AsFake(t)->pixels;
        bool ok = px.size() >= 256;
        for (uint32_t k = 0; ok && k < 4; k++)
            for (uint32_t j = 0; j < 32; j++)
                ok = ok && px[k * 64 + j] == (uint8_t)(k * 32 + j) && px[k * 64 + 32 + j] == (uint8_t)(0x80 + k * 32 + j);
        CHECK(ok);
    }
    memset(s_tmem + even, 0, 128);
    memset(s_tmem + odd, 0, 128);
    memset(g_gx.bp, 0, sizeof(g_gx.bp));
}

// #11 a preloaded mipmapped 8x8 RGBA8 (levels 8x8, 4x4, 2x2): level 1 from the odd bank's start,
// level 2 from the even bank after the 256-byte top level (the even bank's fill has no 256-byte
// period, so a level 2 read from the bank's start shows)
static void TestPreloadedMips()
{
    memset(g_gx.bp, 0, sizeof(g_gx.bp));
    s_frame++;
    const uint32_t even = 0x40000, odd = 0x50000;
    for (uint32_t i = 0; i < 512; i++)
        s_tmem[even + i] = (uint8_t)(i * 5 + (i >> 8) * 0x6B + 1);
    Fill(s_tmem + odd, 512, 5);
    CHECK(memcmp(s_tmem + even, s_tmem + even + 256, 64) != 0);
    SetTex(0x00490000, 8, 8, TF_RGBA8, 1u << 5, 0x20u << 8);
    g_gx.bp[0x8C] = (even / 32) | (1u << 21);
    g_gx.bp[0x90] = odd / 32;
    fake::decodeSrc.clear();
    fake::recordDecodes = true;
    GfxTexture* t = Look();
    fake::recordDecodes = false;
    CHECK(t && t->levels == 3 && fake::decodeSrc.size() == 3);
    if (fake::decodeSrc.size() == 3)
    {
        CHECK(fake::decodeSrc[1] == std::vector<uint8_t>(s_tmem + odd, s_tmem + odd + 64));
        CHECK(fake::decodeSrc[2] == std::vector<uint8_t>(s_tmem + even + 256, s_tmem + even + 256 + 64));
    }
    fake::decodeSrc.clear();
    memset(s_tmem + even, 0, 512);
    memset(s_tmem + odd, 0, 512);
    memset(g_gx.bp, 0, sizeof(g_gx.bp));
}

// #12 an EFB copy entry without a texture (its sizes and hashes all matching) is not used: the
// RAM texture is decoded and the entry dropped
static void TestEfbCopyNeedsTexture()
{
    memset(g_gx.bp, 0, sizeof(g_gx.bp));
    s_frame++;
    const uint32_t at = 0x004A0000;
    memset(&fake::ram[at], 0x44, 64);
    TexEntry& e = s_efbCopies[at];
    e.w = e.h = 4;
    e.copySX = e.copySY = 1.0f;
    e.ramSize = 64;
    e.ramHash = Hash64(&fake::ram[at], 64);
    e.hashedFrame = s_frame;
    SetTex(at, 4, 4, TF_RGBA8);
    fake::decodes = 0;
    GfxTexture* t = Look();
    CHECK(t != nullptr && fake::decodes == 1 && s_efbCopies.count(at) == 0);
    memset(g_gx.bp, 0, sizeof(g_gx.bp));
}

// #13 while capturing, a palette texture's index data are hashed whole (the hash kept from the
// frame's earlier lookup is not used): its entry's hash is the full one after an unsampled change
static void TestCaptureHashesWhole()
{
    memset(g_gx.bp, 0, sizeof(g_gx.bp));
    s_frame++;
    const uint32_t at = 0x004B0000, pal = 0x62;
    Fill(&fake::ram[at], 8192, 13);
    Fill(s_tmem + pal * 512, 512, 9);
    SetTex(at, 128, 64, TF_C8);   // (8192 bytes)
    g_gx.bp[0x98] = pal;
    CHECK(Look() != nullptr);
    fake::ram[at + kUnsampled] ^= 0xFF;
    g_captureFrame = g_framesPresented + 1;
    CHECK(Capturing());
    CHECK(Look() != nullptr);
    g_captureFrame = 0;
    const uint64_t want = Hash64(s_tmem + pal * 512, 512, Hash64(&fake::ram[at], 8192));   // (TLUT format 0)
    bool found = false;
    for (auto& [k, e] : s_texCache)
        if ((uint32_t)k == at && e.tex && e.hash == want) found = true;
    CHECK(found);
    memset(s_tmem + pal * 512, 0, 512);
    memset(g_gx.bp, 0, sizeof(g_gx.bp));
}

// #14 quads with 1, 2 and 3 vertices after the last whole quad: the whole quad only
static void TestQuadLeftovers()
{
    for (uint32_t n : { 5u, 6u, 7u })
    {
        ResetBatch();
        Draw(0, n);
        CHECK(Idx() == std::vector<uint32_t>({ 0, 1, 2, 0, 2, 3 }));
    }
    ResetBatch();
}

// #15 a fog float with its sign bit (bit 19) set is negative
static void TestFogSign()
{
    memset(g_gx.bp, 0, sizeof(g_gx.bp));
    const uint32_t texW[8] = { 1, 1, 1, 1, 1, 1, 1, 1 }, texH[8] = { 1, 1, 1, 1, 1, 1, 1, 1 };
    g_gx.bp[0xEE] = 0x400 | (127u << 11) | (1u << 19);   // -1.5
    g_gx.bp[0xF1] = 128u << 11;                           // 2.0
    PSConstants c;
    FillPSConstants(c, texW, texH);
    CHECK(c.fogF[0] == -1.5f && c.fogF[1] == 2.0f);
    CHECK(FogFloat(0x400 | (127u << 11) | (1u << 19)) == -1.5f && FogFloat(1u << 19) == -0.0f && std::signbit(FogFloat(1u << 19)));
    memset(g_gx.bp, 0, sizeof(g_gx.bp));
}

// #16 R4 (and I4: the same format with intensity) copies take width x height / 2 bytes of RAM,
// 32 at least
static void TestCopyRamSize4()
{
    memset(g_gx.bp, 0, sizeof(g_gx.bp));
    const uint32_t dest = 0x004C0000;
    g_gx.bp[0x4B] = dest >> 5;
    g_gx.bp[0x4D] = 4;
    struct { uint32_t size, ram; } cases[] = { { 63 | (31u << 10), 1024 }, { 15 | (7u << 10), 64 }, { 7 | (3u << 10), 32 } };
    for (uint32_t ctl : { 0u, 1u << 15 })
        for (auto& cs : cases)
        {
            g_gx.bp[0x4A] = cs.size;
            g_gx.bp[0x52] = ctl;
            DoEFBCopy();
            CHECK(LastQuad().iparams[0] == 0 && s_efbCopies.count(dest) == 1 && s_efbCopies[dest].ramSize == cs.ram);
        }
    memset(g_gx.bp, 0, sizeof(g_gx.bp));
}

// #17 an intensity format without the auto-conversion bit (control bit 16): no conversion
static void TestIntensityNoAuto()
{
    memset(g_gx.bp, 0, sizeof(g_gx.bp));
    g_gx.bp[0x4A] = 63 | (31u << 10);
    g_gx.bp[0x4B] = 0x004C1000 >> 5;
    g_gx.bp[0x4D] = 4;
    g_gx.bp[0x52] = (1u << 3) | (1u << 4) | (1u << 15);
    DoEFBCopy();
    UtilCB cb = LastQuad();
    CHECK(cb.iparams[0] == 9 && cb.iparams[1] == 0);
    g_gx.bp[0x52] |= 1u << 16;
    DoEFBCopy();
    CHECK(LastQuad().iparams[1] == 1);
    g_gx.bp[0x52] = 1u << 16;   // (auto conversion alone: no intensity)
    DoEFBCopy();
    CHECK(LastQuad().iparams[1] == 0);
    memset(g_gx.bp, 0, sizeof(g_gx.bp));
}

// The EFB pixel the peek of native (10, 20) reads (the middle of its block at the internal scale)
static size_t PeekPixel()
{
    const uint32_t sc = (uint32_t)s_scale;
    return (size_t)((20 * sc + sc / 2) * s_efbColor->w + 10 * sc + sc / 2) * 4;
}
static const uint32_t kPeekAt = 0xC8000000u | (20u << 12) | (10u << 2);
static void SetPeekRed(uint8_t v) { AsFake(s_efbColor)->pixels[PeekPixel()] = v; }
static uint32_t PeekRed() { return (EFB_Read32(kPeekAt) >> 16) & 0xFF; }
static void PeekStart()
{
    s_peekPending[0] = s_peekPending[1] = false;
    s_readbackNextSlot = 0;
    s_peekIdle = 0;
    fake::readbackReady = true;
    fake::notReady.clear();
}

// #18 a peek readback not done at frame end N stays pending (not started again with a newer
// picture): the snapshot is still updated at N+1 (by the readback started at N), and the kept
// one is read in later with its own picture
static void TestPeekPending()
{
    memset(g_gx.bp, 0, sizeof(g_gx.bp));
    PeekStart();
    SetPeekRed(0x01);
    RefreshPeeks();                    // N-1: slot 0 started (red 1)
    SetPeekRed(0x02);
    fake::readbackReady = false;
    s_peekIdle = 0;
    RefreshPeeks();                    // N: slot 0 not done: kept; slot 1 started (red 2)
    CHECK(s_peekPending[0] && s_peekPending[1]);
    const uint32_t before = PeekRed();
    SetPeekRed(0x03);
    fake::readbackReady = true;
    RefreshPeeks();                    // N+1: slot 1 read; slot 0 still pending, not restarted
    CHECK(PeekRed() == 0x02 && before != 0x02);
    CHECK(s_peekPending[0] && !s_peekPending[1]);
    CHECK(static_cast<FakeReadback*>(s_peekStage[0][0])->data[PeekPixel()] == 0x01);
    SetPeekRed(0x04);
    RefreshPeeks();                    // N+2: slot 0 read: the picture it started with
    CHECK(PeekRed() == 0x01);
    CHECK(!s_peekPending[0] && s_peekPending[1]);

    // The slots alternate (as the previous build): a slot not done at N is tried again on its own
    // turn, at N+2; at N+1 only the other slot is tried. Slot 0 not done at N and ready at N+1,
    // slot 1 (started at N) not done at N+1: the snapshot is not updated at N+1, and slot 0's
    // picture arrives at N+2. (Lane, Dec 16: this was an XCHECK of the note's old wording "tried
    // again next frame"; the note is corrected, the check pins the actual rule.)
    PeekStart();
    SetPeekRed(0x11);
    RefreshPeeks();                    // N-1: slot 0 started (red 0x11)
    SetPeekRed(0x12);
    fake::notReady = { s_peekStage[0][0] };
    s_peekIdle = 0;
    RefreshPeeks();                    // N: slot 0 not done; slot 1 started (red 0x12)
    SetPeekRed(0x13);
    fake::notReady = { s_peekStage[1][0] };
    s_peekIdle = 0;
    RefreshPeeks();                    // N+1: slot 1's turn: not done; slot 0 not tried
    CHECK(PeekRed() != 0x11);
    CHECK(s_peekPending[0] && s_peekPending[1]);
    s_peekIdle = 0;
    RefreshPeeks();                    // N+2: slot 0's turn: read, the picture it started with
    CHECK(PeekRed() == 0x11);
    CHECK(!s_peekPending[0] && s_peekPending[1]);
    fake::notReady.clear();
    SetPeekRed(0);
    PeekStart();
    memset(g_gx.bp, 0, sizeof(g_gx.bp));
}

// #19 a NaN depth (either sign) peeks as 0
static void TestPeekNaN()
{
    memset(g_gx.bp, 0, sizeof(g_gx.bp));
    uint8_t* depth = AsFake(EFBDepthTex())->pixels.data() + PeekPixel();
    float saved;
    memcpy(&saved, depth, 4);
    for (float nan : { std::numeric_limits<float>::quiet_NaN(), -std::numeric_limits<float>::quiet_NaN() })
    {
        memcpy(depth, &nan, 4);
        PeekStart();
        RefreshPeeks();
        RefreshPeeks();
        CHECK(EFB_Read32(kPeekAt | (1u << 22)) == 0);
    }
    memcpy(depth, &saved, 4);
    PeekStart();
}

// #20 a short write of a cache file (fewer bytes than asked, the file closing fine) leaves the
// old file as it was; the temporary file is not renamed over it
static void TestShortCacheWrite()
{
    const std::filesystem::path p = ShaderCacheDir() / "short_write.bin";
    WriteCacheFile(p, { 1, 2, 3 });
    CHECK(ReadAll(p) == std::vector<uint8_t>({ 1, 2, 3 }));
    fake::shortWrites = 1;
    WriteCacheFile(p, { 9, 9, 9, 9 });
    CHECK(fake::shortWrites == 0);   // (the write went through the fake)
    CHECK(ReadAll(p) == std::vector<uint8_t>({ 1, 2, 3 }));
    WriteCacheFile(p, { 7, 7 });     // (a whole write afterwards still replaces it)
    CHECK(ReadAll(p) == std::vector<uint8_t>({ 7, 7 }));
}

// #21 the 32-bit BMP writer: 3x2, byte for byte (headers with 32 bits a pixel, no row padding,
// bottom row first, B G R A)
static void TestBmp32()
{
    uint32_t px[6];
    for (uint32_t i = 0; i < 6; i++) px[i] = (0x10u + i) | ((0x20u + i) << 8) | ((0x30u + i) << 16) | ((0x40u + i) << 24);
    const std::filesystem::path bmp32Path = Platform_UserDir() / "bmp32_test.bmp";
    SaveRGBA32BMP(bmp32Path, px, 3, 2);
    std::vector<uint8_t> f = ReadAll(bmp32Path);
    auto u32 = [&](size_t o) { return (uint32_t)f[o] | ((uint32_t)f[o + 1] << 8) | ((uint32_t)f[o + 2] << 16) | ((uint32_t)f[o + 3] << 24); };
    auto u16 = [&](size_t o) { return (uint32_t)f[o] | ((uint32_t)f[o + 1] << 8); };
    CHECK(f.size() == 54 + 24);
    if (f.size() == 54 + 24)
    {
        CHECK(f[0] == 'B' && f[1] == 'M' && u32(2) == 78 && u32(6) == 0 && u32(10) == 54);
        CHECK(u32(14) == 40 && u32(18) == 3 && u32(22) == 2 && u16(26) == 1 && u16(28) == 32 && u32(30) == 0);
        CHECK(u32(34) == 24 && u32(38) == 0 && u32(42) == 0 && u32(46) == 0 && u32(50) == 0);
        std::vector<uint8_t> want;
        for (int y : { 1, 0 })
            for (int x = 0; x < 3; x++)
            {
                const uint32_t p = px[y * 3 + x];
                want.push_back((uint8_t)(p >> 16));
                want.push_back((uint8_t)(p >> 8));
                want.push_back((uint8_t)p);
                want.push_back((uint8_t)(p >> 24));
            }
        CHECK(std::vector<uint8_t>(f.begin() + 54, f.end()) == want);
    }
}

int main()
{
    setvbuf(stdout, nullptr, _IONBF, 0);   // (a crash keeps what was printed)
    g_videoConfig.internalScale = 3;
    std::error_code ec;
    std::filesystem::remove_all(Platform_UserDir(), ec);   // (this test's own folders, made again for every run)
    std::filesystem::remove_all(Platform_ExeDir(), ec);
    std::filesystem::create_directories(Platform_UserDir(), ec);
    Renderer_Init();
    CHECK(s_ready && s_efbColor && s_scale == 3);
    struct { const char* name; void (*fn)(); } tests[] = {
        { "hash", TestHash },
        { "shader failure log", TestShaderFailureLog },
        { "cache files", TestCacheFiles },
        { "key lists", TestKeyLists },
        { "precompile", TestPrecompile },
        { "compile queue", TestCompileQueue },
        { "indices", TestIndices },
        { "batch flushes", TestBatchFlushes },
        { "shader keys", TestKeys },
        { "depth state", TestDepth },
        { "pixel constants", TestPSConstants },
        { "konst / TLUT writes", TestKonstWrites },
        { "GetTexture", TestGetTexture },
        { "EFB copies", TestEfbCopy },
        { "peeks", TestPeeks },
        { "BMP files", TestBmp },
        { "fix2 #1 1024-wide key, RAM copy invalidation", TestWideKey },
        { "fix2 #2 next frame: unsampled change decoded", TestNextFrameUnsampled },
        { "fix2 #3 preloaded: no in-frame quick path", TestPreloadedInFrame },
        { "fix2 #4 quick path in the frame", TestQuickPath },
        { "fix2 #5 C4: whole 32-byte palette", TestC4WholePalette },
        { "fix2 #6 TLUT offset high bits", TestTlutHighBits },
        { "fix2 #7 C4/C8 index change in the frame", TestPaletteIndexChange },
        { "fix2 #8 non-square mip chain to 1x1", TestNonSquareMips },
        { "fix2 #9 min filters 2-5 mipmapped", TestMinFilters },
        { "fix2 #10 preloaded RGBA8 blocks", TestPreloadedRGBA8Blocks },
        { "fix2 #11 preloaded mip levels", TestPreloadedMips },
        { "fix2 #12 EFB copy needs a texture", TestEfbCopyNeedsTexture },
        { "fix2 #13 capture: no index-hash cache", TestCaptureHashesWhole },
        { "fix2 #14 quads with vertices left over", TestQuadLeftovers },
        { "fix2 #15 fog float sign", TestFogSign },
        { "fix2 #16 R4/I4 copy RAM size", TestCopyRamSize4 },
        { "fix2 #17 intensity without auto conversion", TestIntensityNoAuto },
        { "fix2 #18 peek readback kept pending", TestPeekPending },
        { "fix2 #19 NaN depth peeks as 0", TestPeekNaN },
        { "fix2 #20 short cache write", TestShortCacheWrite },
        { "fix2 #21 32-bit BMP", TestBmp32 },
    };
    for (auto& t : tests)
    {
        const int before = g_fails;
        t.fn();
        printf("%s %s\n", g_fails == before ? "ok  " : "FAIL", t.name);
    }
    printf("%d checks, %d failed\n", g_checks, g_fails);
    if (g_xfails || g_xpasses) printf("expected to fail: %d failed, %d passed\n", g_xfails, g_xpasses);
    fflush(stdout);
    RemoveRunFolders();
    // (the compile workers are detached threads waiting for work: leave without unwinding them)
    std::_Exit(g_fails ? 1 : 0);
}
