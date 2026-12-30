/* SPDX-License-Identifier: GPL-3.0-or-later */
/* test_vita_picture.py: draws what app0:g.txt says, a list of words in hex, and shows the memory it drew into. The two shaders are put together here by
   hand, word by word: a vertex program that moves its place from its attribute to the output, and fragment programs that move a color from the
   uniforms to the output. System functions as in vita_threads.c. */
typedef unsigned u32;
typedef unsigned short u16;
typedef unsigned char u8;
typedef unsigned long long u64;
#define SYSTEM(n, name, ...) __attribute__((naked, target("arm"), noinline)) int name(__VA_ARGS__) { __asm__("svc #" #n "\n bx lr"); }
SYSTEM(0x100, sceKernelExitProcess)
SYSTEM(0x101, sceClibPrintf, const char*, ...)
SYSTEM(0x102, sceKernelAllocMemBlock)
SYSTEM(0x103, sceKernelGetMemBlockBase)
SYSTEM(0x104, sceIoOpen, const char*, int, int)
SYSTEM(0x105, sceIoRead)
SYSTEM(0x106, sceDisplaySetFrameBuf)
SYSTEM(0x107, sceGxmInitialize)
SYSTEM(0x108, sceGxmTerminate)
SYSTEM(0x109, sceGxmCreateContext)
SYSTEM(0x10A, sceGxmCreateRenderTarget)
SYSTEM(0x10B, sceGxmBeginScene)
SYSTEM(0x10C, sceGxmEndScene)
SYSTEM(0x10D, sceGxmShaderPatcherCreate)
SYSTEM(0x10E, sceGxmShaderPatcherRegisterProgram)
SYSTEM(0x10F, sceGxmShaderPatcherCreateVertexProgram)
SYSTEM(0x110, sceGxmShaderPatcherCreateFragmentProgram)
SYSTEM(0x111, sceGxmSetVertexProgram)
SYSTEM(0x112, sceGxmSetFragmentProgram)
SYSTEM(0x113, sceGxmSetVertexStream)
SYSTEM(0x114, sceGxmReserveFragmentDefaultUniformBuffer)
SYSTEM(0x115, sceGxmSetFrontDepthFunc)
SYSTEM(0x116, sceGxmSetFrontDepthWriteEnable)
SYSTEM(0x117, sceGxmSetCullMode)
SYSTEM(0x118, sceGxmSetViewport, u32, float, float, float, float, float, float)
SYSTEM(0x119, sceGxmSetRegionClip)
SYSTEM(0x11A, sceGxmDrawInstanced)
SYSTEM(0x11B, sceGxmColorSurfaceInit)
SYSTEM(0x11C, sceGxmDepthStencilSurfaceInit)
SYSTEM(0x11D, sceGxmDepthStencilSurfaceSetBackgroundDepth, void*, float)
SYSTEM(0x11E, sceGxmShaderPatcherReleaseVertexProgram)
SYSTEM(0x11F, sceGxmShaderPatcherReleaseFragmentProgram)
SYSTEM(0x120, sceGxmTextureInitLinear)
SYSTEM(0x121, sceGxmTextureInitLinearStrided)
SYSTEM(0x122, sceGxmTextureInitSwizzled)
SYSTEM(0x123, sceGxmTextureSetUAddrMode)
SYSTEM(0x124, sceGxmTextureSetVAddrMode)
SYSTEM(0x125, sceGxmTextureSetMagFilter)
SYSTEM(0x126, sceGxmTextureSetMinFilter)
SYSTEM(0x127, sceGxmSetFragmentTexture)

#define FAR __attribute__((noinline)) static
static u32 block(const char* name, u32 size)
{
    u32 base = 0;
    sceKernelGetMemBlockBase(sceKernelAllocMemBlock(name, 0x0C20D060, size, 0), &base);
    return base;
}

/* ---- the shaders ---- */
struct shader { u32 words[39]; u16 container[4]; u32 sampler[4]; u64 code[4]; };
static struct shader g_vertex, g_fragment[8];
enum { TEMPORARY, OUTPUT, PRIMARY, SECONDARY };
/* A sampling (SMP) as OUR OWN shaders write it (runtime/vita/gpu/vita_shader.h: the stand-in layout; field places: Vita3K's instruction table): two float
   coordinates from secondary register s and s + 1, texture n's words in secondary registers 64 + 4n on, four floats into temporaries d to d + 3 */
static u64 sample(u32 d, u32 s, u32 n)
{
    return 0x1Cull << 59 | 1ull << 50 | 1ull << 42 | 1ull << 34 | 3ull << 30 | (u64)d << 21 | (u64)s << 14 | (u64)(64 + 4 * n) << 7;
}
/* The file names texture n by a sampler parameter (category 2, gxm.h; resource index n) */
static void names_texture(struct shader* s, u32 n)
{
    s->words[9] = 1;
    s->words[10] = (u32)((char*)s->sampler - (char*)&s->words[10]);
    s->sampler[1] = 2;
    s->sampler[3] = n;
}
/* A move of `turns` pairs of floats: to register 2 * d of one kind, from 2 * s of another. order: 0 to 3 this component for both, 4 each its own */
static u64 move(u32 to, u32 d, u32 from, u32 s, u32 order, u32 turns, u32 mask, u32 end)
{
    return 7ull << 59 | (u64)end << 50 | (u64)(turns - 1) << 44 | 5ull << 40 | (u64)order << 35 | (u64)to << 32 | (u64)from << 30 | (u64)mask << 24 | (u64)d << 18 | (u64)s << 6;
}
static const u64 kNothing = 0xF800014000000000ull;
static void head(struct shader* s, u32 flags, u32 count, u32 uniforms, u32 at)
{
    s->words[0] = 0x00505847;
    s->words[1] = 0x03500401;
    s->words[2] = sizeof *s;
    s->words[5] = flags;
    s->words[6] = uniforms ? 1u << 28 : 0;                              /* buffer 14, the default one, comes in registers */
    s->words[15] = count;
    s->words[16] = (u32)((char*)s->code - (char*)&s->words[16]);
    s->words[25] = uniforms;
    s->words[36] = uniforms ? 1 : 0;
    s->words[37] = (u32)((char*)s->container - (char*)&s->words[37]);
    s->container[0] = 14;
    s->container[2] = (u16)at;                                          /* from this secondary register on */
    s->container[3] = (u16)uniforms;
}
FAR void shaders(void)
{
    head(&g_vertex, 0, 1, 0, 0);
    g_vertex.code[0] = move(OUTPUT, 0, PRIMARY, 0, 4, 2, 3, 1);         /* both halves of the place at once */
    head(&g_fragment[0], 0x41, 3, 4, 0);
    g_fragment[0].code[0] = move(OUTPUT, 0, SECONDARY, 0, 4, 1, 3, 0);
    g_fragment[0].code[1] = kNothing;
    g_fragment[0].code[2] = move(OUTPUT, 1, SECONDARY, 1, 4, 1, 3, 1);
    /* green twice, then blue by way of a temporary register; the uniforms begin at the seventh register; behind the end there is something wrong */
    head(&g_fragment[1], 0x41, 4, 4, 6);
    g_fragment[1].code[0] = move(OUTPUT, 0, SECONDARY, 3, 1, 1, 3, 0);
    g_fragment[1].code[1] = move(TEMPORARY, 5, SECONDARY, 4, 4, 1, 3, 0);
    g_fragment[1].code[2] = move(OUTPUT, 1, TEMPORARY, 5, 4, 1, 3, 1);
    g_fragment[1].code[3] = ~0ull;
    /* not to be had: a color without its fourth component, and an instruction nobody knows */
    head(&g_fragment[2], 0x41, 2, 4, 0);
    g_fragment[2].code[0] = move(OUTPUT, 0, SECONDARY, 0, 4, 1, 3, 0);
    g_fragment[2].code[1] = move(OUTPUT, 1, SECONDARY, 1, 4, 1, 1, 1);
    head(&g_fragment[3], 0x41, 2, 4, 0);
    g_fragment[3].code[0] = 0x0123456789ABCDEFull;
    g_fragment[3].code[1] = move(OUTPUT, 0, SECONDARY, 0, 4, 2, 3, 1);
    /* moves that write only one half of their pair: red from the first uniform, then green from the fourth while red stays; blue and alpha from the third and fourth */
    head(&g_fragment[4], 0x41, 3, 4, 0);
    g_fragment[4].code[0] = move(OUTPUT, 0, SECONDARY, 0, 4, 1, 1, 0);
    g_fragment[4].code[1] = move(OUTPUT, 0, SECONDARY, 1, 4, 1, 2, 0);
    g_fragment[4].code[2] = move(OUTPUT, 1, SECONDARY, 1, 4, 1, 3, 1);
    /* a texel of texture 3 at the place the first two uniforms say, as the color */
    head(&g_fragment[5], 0x41, 2, 4, 0);
    names_texture(&g_fragment[5], 3);
    g_fragment[5].code[0] = sample(4, 0, 3);
    g_fragment[5].code[1] = move(OUTPUT, 0, TEMPORARY, 2, 4, 2, 3, 1);
    /* not to be had: it samples texture 0, but its file names only texture 3 */
    head(&g_fragment[6], 0x41, 2, 4, 0);
    names_texture(&g_fragment[6], 3);
    g_fragment[6].code[0] = sample(4, 0, 0);
    g_fragment[6].code[1] = move(OUTPUT, 0, TEMPORARY, 2, 4, 2, 3, 1);
    /* not to be had (the hands-on review's shader): uniforms from register 16 on, 0xFFFFFFF2 of them, so they reach into the textures' registers,
       though 16 + their count wraps round to 2 in 32 bits; it samples texture 3 at registers 16 and 17 */
    head(&g_fragment[7], 0x41, 2, 0xFFFFFFF2u, 16);
    names_texture(&g_fragment[7], 3);
    g_fragment[7].code[0] = sample(4, 16, 3);
    g_fragment[7].code[1] = move(OUTPUT, 0, TEMPORARY, 2, 4, 2, 3, 1);
}

/* ---- the list ---- */
static const char* g_text;
static u32 word(void)
{
    u32 v = 0;
    while (*g_text == ' ' || *g_text == '\n') g_text++;
    for (; *g_text > ' '; g_text++) v = v << 4 | (u32)(*g_text <= '9' ? *g_text - '0' : *g_text - 'a' + 10);
    return v;
}
static float number(void)
{
    union { u32 u; float f; } v = { word() };
    return v.f;
}
static u32 g_context, g_patcher, g_vertexId, g_fragmentId[8], g_texture[16][4], g_frame, g_room, g_samples, g_host[0x800 / 4], g_rings[2][64], g_color[12], g_depth[5];

FAR void draw(void)
{
    const u32 shape = word(), wide = word(), instances = word(), shader = word(), format = word(), offset = word(), stride = word(), first = word();
    const u32 blends = word(), blend = word();
    u32 vertex = 0, fragment = 0, *uniforms = 0;
    const u16 attribute[4] = { 0, (u16)offset, (u16)format, 0 }, stream[2] = { (u16)stride, 0 };
    sceGxmShaderPatcherCreateVertexProgram(g_patcher, g_vertexId, attribute, 1, stream, 1, &vertex);
    sceGxmShaderPatcherCreateFragmentProgram(g_patcher, g_fragmentId[shader], 0, g_samples, blends ? &blend : 0, &g_vertex, &fragment);
    sceGxmSetVertexProgram(g_context, vertex);
    sceGxmSetFragmentProgram(g_context, fragment);
    sceGxmReserveFragmentDefaultUniformBuffer(g_context, &uniforms);
    for (int i = 0; i < 4; i++)                     /* (no room for a shader's uniforms: they are read and dropped) */
    {
        const u32 w = word();
        if (uniforms) uniforms[i] = w;
    }
    u32* to = (u32*)g_room;
    const u32 words = word();
    for (u32 i = 0; i < words; i++) *to++ = word();
    sceGxmSetVertexStream(g_context, 0, g_room);
    const u32 count = word(), indices = (u32)to;
    for (u32 i = 0; i < count; i++)
        if (wide) *to++ = word();
        else ((u16*)to)[i] = (u16)word();
    g_room = (u32)(to + (wide ? 0 : (count + 1) / 2));
    const int result = sceGxmDrawInstanced(g_context, shape, wide << 24 | first, indices, count * instances, count);
    if (result) sceClibPrintf("draw %x\n", result);
}

int start(void)
{
    const u32 how[5] = { 0, 0, 0, 0, 0x100000 }, patcher_is[17] = { 0 };
    const u32 context_is[11] = { (u32)g_host, sizeof g_host, 0, 0, (u32)g_rings[0], sizeof g_rings[0], (u32)g_rings[1], sizeof g_rings[1], 0, 0, 0x04000000 };
    const u32 list = block("list", 0x400000);
    sceIoRead(sceIoOpen("app0:g.txt", 1, 0), list, 0x3FFFFF);
    g_text = (const char*)list;
    g_room = block("room", 0x400000);
    g_frame = block("frame", 0x400000);
    const u32 high = word();
    for (u32 i = 0, v = 1; i < 64 * high; i++, v = v * 1664525u + 1013904223u) ((u32*)g_frame)[i] = v ^ v >> 15;       /* something to draw over */
    sceGxmInitialize(how);
    sceGxmCreateContext(context_is, &g_context);
    sceGxmShaderPatcherCreate(patcher_is, &g_patcher);
    shaders();
    sceGxmShaderPatcherRegisterProgram(g_patcher, &g_vertex, &g_vertexId);
    for (int i = 0; i < 8; i++) sceGxmShaderPatcherRegisterProgram(g_patcher, &g_fragment[i], &g_fragmentId[i]);
    for (u32 what; (what = word()) != 0;)
        if (what == 1)          /* a scene: where, form, width, height, stride, whether there is depth, with what it begins, samples a pixel, words of the surface changed */
        {
            const u32 at = word(), form = word(), width = word(), height = word(), stride = word(), depth = word();
            const float begins = number();
            g_samples = word();
            const u32 target_is[5] = { 0, height << 16 | width, g_samples << 16 | 1, 0, 0xFFFFFFFF };
            u32 target = 0;
            sceGxmCreateRenderTarget(target_is, &target);
            sceGxmColorSurfaceInit(g_color, form, 0, g_samples != 0, 0, width, height, stride, g_frame + at);
            sceGxmDepthStencilSurfaceInit(g_depth, 0x00044000, 0, 64, g_host, 0);
            sceGxmDepthStencilSurfaceSetBackgroundDepth(g_depth, begins);
            for (u32 n = word(); n; n--)        /* words of the surface the program writes over itself, after its set-up was checked */
            {
                const u32 i = word();
                g_color[i % 12] = word();
            }
            const int result = sceGxmBeginScene(g_context, 0, target, 0, 0, 0, g_color, depth ? g_depth : 0);
            if (result) sceClibPrintf("scene %x\n", result);
        }
        else if (what == 2) draw();
        else if (what == 3) sceGxmEndScene(g_context, 0, 0);
        else if (what == 4) sceGxmSetFrontDepthFunc(g_context, word());
        else if (what == 5) sceGxmSetFrontDepthWriteEnable(g_context, word());
        else if (what == 6) sceGxmSetCullMode(g_context, word());
        else if (what == 7)
        {
            float v[6];
            for (int i = 0; i < 6; i++) v[i] = number();
            sceGxmSetViewport(g_context, v[0], v[1], v[2], v[3], v[4], v[5]);
        }
        else if (what == 8)
        {
            u32 v[5];
            for (int i = 0; i < 5; i++) v[i] = word();
            sceGxmSetRegionClip(g_context, v[0], v[1], v[2], v[3], v[4]);
        }
        else if (what == 9)     /* a texture: number, kind (0 swizzled, 3 linear, 6 strided), form, width, height, mipmaps or bytes a line, addressing u and v,
                                   filters, where its texels are (0: the words that follow), how many words follow, the words */
        {
            const u32 n = word() % 16, kind = word(), form = word(), width = word(), height = word(), last = word(), u = word(), v = word(), mag = word(), min = word();
            const u32 at = word(), words = word();
            u32* to = (u32*)g_room;
            for (u32 i = 0; i < words; i++) to[i] = word();
            g_room += 4 * words;
            const u32 data = at ? at : (u32)to;
            const int made = kind == 3 ? sceGxmTextureInitLinear(g_texture[n], data, form, width, height, last)
                           : kind == 6 ? sceGxmTextureInitLinearStrided(g_texture[n], data, form, width, height, last) : sceGxmTextureInitSwizzled(g_texture[n], data, form, width, height, last);
            if (made) sceClibPrintf("texture %x\n", made);
            sceGxmTextureSetUAddrMode(g_texture[n], u);
            sceGxmTextureSetVAddrMode(g_texture[n], v);
            sceGxmTextureSetMagFilter(g_texture[n], mag);
            if (kind != 6) sceGxmTextureSetMinFilter(g_texture[n], min);     /* (a strided texture has its line length there; its magnifying filter is both) */
            sceGxmSetFragmentTexture(g_context, n, g_texture[n]);
        }
    const u32 frame[6] = { sizeof frame, g_frame, 64, 0, 64, high };
    const int shown = sceDisplaySetFrameBuf(frame, 1);
    sceClibPrintf("shown %x\n", shown);
    sceKernelExitProcess(0);
    return 0;
}
