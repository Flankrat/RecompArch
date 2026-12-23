/* SPDX-License-Identifier: GPL-3.0-or-later */
/* test_vita_kernel.py: what the graphics library knows about shaders, surfaces and textures, and what it writes down of a draw. The shaders are made up:
   a head and a list of parameters without any code. System functions as in vita_threads.c. */
typedef unsigned u32;
typedef unsigned short u16;
typedef unsigned char u8;
#define SYSTEM(n, name, ...) __attribute__((naked, target("arm"), noinline)) int name(__VA_ARGS__) { __asm__("svc #" #n "\n bx lr"); }
SYSTEM(0x100, sceKernelExitProcess)
SYSTEM(0x101, sceClibPrintf, const char*, ...)
SYSTEM(0x102, sceGxmInitialize)
SYSTEM(0x103, sceGxmTerminate)
SYSTEM(0x104, sceGxmCreateContext)
SYSTEM(0x105, sceGxmCreateRenderTarget)
SYSTEM(0x106, sceGxmBeginScene)
SYSTEM(0x107, sceGxmEndScene)
SYSTEM(0x108, sceGxmProgramCheck)
SYSTEM(0x109, sceGxmProgramGetType)
SYSTEM(0x10A, sceGxmProgramGetParameterCount)
SYSTEM(0x10B, sceGxmProgramGetParameter)
SYSTEM(0x10C, sceGxmProgramFindParameterByName)
SYSTEM(0x10D, sceGxmProgramFindParameterBySemantic)
SYSTEM(0x10E, sceGxmProgramParameterGetName)
SYSTEM(0x10F, sceGxmProgramParameterGetCategory)
SYSTEM(0x110, sceGxmProgramParameterGetType)
SYSTEM(0x111, sceGxmProgramParameterGetComponentCount)
SYSTEM(0x112, sceGxmProgramParameterGetArraySize)
SYSTEM(0x113, sceGxmProgramParameterGetResourceIndex)
SYSTEM(0x114, sceGxmProgramParameterGetIndex)
SYSTEM(0x115, sceGxmProgramGetDefaultUniformBufferSize)
SYSTEM(0x116, sceGxmSetUniformDataF)
SYSTEM(0x117, sceGxmShaderPatcherCreate)
SYSTEM(0x118, sceGxmShaderPatcherGetUserData)
SYSTEM(0x119, sceGxmShaderPatcherRegisterProgram)
SYSTEM(0x11A, sceGxmShaderPatcherUnregisterProgram)
SYSTEM(0x11B, sceGxmShaderPatcherGetProgramFromId)
SYSTEM(0x11C, sceGxmShaderPatcherCreateVertexProgram)
SYSTEM(0x11D, sceGxmShaderPatcherCreateFragmentProgram)
SYSTEM(0x11E, sceGxmShaderPatcherReleaseVertexProgram)
SYSTEM(0x11F, sceGxmShaderPatcherReleaseFragmentProgram)
SYSTEM(0x120, sceGxmShaderPatcherGetVertexProgramRefCount)
SYSTEM(0x121, sceGxmShaderPatcherDestroy)
SYSTEM(0x122, sceGxmTextureInitLinear)
SYSTEM(0x123, sceGxmTextureInitLinearStrided)
SYSTEM(0x124, sceGxmTextureInitSwizzled)
SYSTEM(0x125, sceGxmTextureGetWidth)
SYSTEM(0x126, sceGxmTextureGetHeight)
SYSTEM(0x127, sceGxmTextureGetFormat)
SYSTEM(0x128, sceGxmTextureGetData)
SYSTEM(0x129, sceGxmTextureSetMagFilter)
SYSTEM(0x12A, sceGxmTextureSetUAddrMode)
SYSTEM(0x12B, sceGxmTextureGetType)
SYSTEM(0x12C, sceGxmColorSurfaceInit)
SYSTEM(0x12D, sceGxmColorSurfaceGetData)
SYSTEM(0x12E, sceGxmDepthStencilSurfaceInit)
SYSTEM(0x12F, sceGxmDepthStencilSurfaceSetBackgroundDepth, void*, float)
SYSTEM(0x130, sceGxmDepthStencilSurfaceGetFormat)
SYSTEM(0x131, sceGxmDepthStencilSurfaceGetStrideInSamples)
SYSTEM(0x132, sceGxmSetVertexProgram)
SYSTEM(0x133, sceGxmSetFragmentProgram)
SYSTEM(0x134, sceGxmSetVertexStream)
SYSTEM(0x135, sceGxmSetFragmentTexture)
SYSTEM(0x136, sceGxmReserveVertexDefaultUniformBuffer)
SYSTEM(0x137, sceGxmSetFrontDepthFunc)
SYSTEM(0x138, sceGxmSetFrontDepthWriteEnable)
SYSTEM(0x139, sceGxmSetCullMode)
SYSTEM(0x13A, sceGxmSetViewport, u32, float, float, float, float, float, float)
SYSTEM(0x13B, sceGxmSetRegionClip)
SYSTEM(0x13C, sceGxmDraw)
SYSTEM(0x13D, sceGxmDrawInstanced)
SYSTEM(0x13E, sceGxmProgramGetSize)

#define FAR __attribute__((noinline)) static
struct parameter { int name; u8 kind, count, semantic, number; u32 elements, place; };
struct shader { u32 words[39]; struct parameter parameters[5]; char names[80]; };
static struct shader g_vertex, g_fragment;
static u32 g_host[0x800 / 4 + 2], g_rings[2][32], g_target, g_context;
static int g_names;
static void add(struct shader* s, const char* name, int category, int type, int components, int semantic, int number, u32 elements, u32 place)
{
    struct parameter* p = &s->parameters[s->words[9]++];
    p->name = (int)((char*)s->names + g_names - (char*)p);
    while ((s->names[g_names++] = *name++) != 0) {}
    p->kind = (u8)(category | type << 4);
    p->count = (u8)components;
    p->semantic = (u8)semantic;
    p->number = (u8)number;
    p->elements = elements;
    p->place = place;
}
static void head(struct shader* s, u32 flags, u32 uniforms)
{
    s->words[0] = 0x00505847;
    s->words[2] = sizeof *s;
    s->words[5] = flags;
    s->words[10] = (u32)((char*)s->parameters - (char*)&s->words[10]);
    s->words[25] = uniforms;
    g_names = 0;
}

FAR void shaders(void)
{
    head(&g_vertex, 0, 24);
    add(&g_vertex, "place", 0, 0, 3, 11, 0, 1, 0);
    add(&g_vertex, "paint", 0, 0, 4, 6, 1, 1, 4);
    add(&g_vertex, "turn", 1, 0, 4, 0, 0, 4, 0);
    add(&g_vertex, "light", 1, 1, 3, 0, 0, 2, 16);
    add(&g_vertex, "some", 1, 5, 1, 0, 0, 3, 20);
    head(&g_fragment, 1, 0);
    const u32 light = (u32)sceGxmProgramFindParameterByName(&g_vertex, "light"), paint = (u32)sceGxmProgramFindParameterBySemantic(&g_vertex, 6, 1);
    sceClibPrintf("shader %x %x %x, kinds %d %d, %d and %d, %d bytes, uniforms %d\n", sceGxmProgramCheck(&g_vertex), sceGxmProgramCheck(0), sceGxmProgramCheck(g_host), sceGxmProgramGetType(&g_vertex), sceGxmProgramGetType(&g_fragment),
                  sceGxmProgramGetParameterCount(&g_vertex), sceGxmProgramGetParameterCount(&g_fragment), sceGxmProgramGetSize(&g_vertex), sceGxmProgramGetDefaultUniformBufferSize(&g_vertex));
    sceClibPrintf("%s: %d %d %d %d %d %d, ", (const char*)sceGxmProgramParameterGetName(light), sceGxmProgramParameterGetCategory(light), sceGxmProgramParameterGetType(light), sceGxmProgramParameterGetComponentCount(light),
                  sceGxmProgramParameterGetArraySize(light), sceGxmProgramParameterGetResourceIndex(light), sceGxmProgramParameterGetIndex(&g_vertex, light));
    sceClibPrintf("%s, nobody %x %x %x\n", (const char*)sceGxmProgramParameterGetName(paint), sceGxmProgramFindParameterByName(&g_vertex, "ligh"), sceGxmProgramFindParameterBySemantic(&g_vertex, 6, 0),
                  sceGxmProgramGetParameter(&g_vertex, 5));
    u32 buffer[24];
    for (int i = 0; i < 24; i++) buffer[i] = 0xEEEEEEEE;
    const float values[6] = { 1.0f, -2.5f, 65519.0f, 65520.0f, 5.9604645e-8f, 0.1f }, whole[3] = { 3.9f, -1.0f, 70000.0f };
    sceGxmSetUniformDataF(buffer, light, 0, 6, values);
    sceGxmSetUniformDataF(buffer, sceGxmProgramFindParameterByName(&g_vertex, "some"), 0, 3, whole);
    sceGxmSetUniformDataF(buffer, sceGxmProgramFindParameterByName(&g_vertex, "turn"), 5, 2, values);
    /* an array of two halves each: every element begins at an eighth byte. And halves that are rounded, up and to the even one */
    u32 pair[4] = { 0xEEEEEEEE, 0xEEEEEEEE, 0xEEEEEEEE, 0xEEEEEEEE };
    const float two[4] = { 1.000732421875f, 1.00146484375f, 2.0f, 3.0f };
    add(&g_fragment, "pair", 1, 1, 2, 0, 0, 2, 0);
    sceGxmSetUniformDataF(pair, sceGxmProgramFindParameterByName(&g_fragment, "pair"), 0, 4, two);
    sceClibPrintf("pairs %x %x %x %x, ", pair[0], pair[1], pair[2], pair[3]);
    sceClibPrintf("halves %x %x %x %x, whole %x %x %x, ", buffer[16], buffer[17], buffer[18], buffer[19], buffer[20], buffer[21], buffer[22]);
    sceClibPrintf("inside %x %x %x %x, no uniform %x\n", buffer[4], buffer[5], buffer[6], buffer[7], sceGxmSetUniformDataF(buffer, paint, 0, 1, values));
}

FAR void surfaces(u32* color, u32* depth, u32* texture)
{
    u32 other[4];
    sceClibPrintf("color %x, narrow %x, odd %x, at %x; ", sceGxmColorSurfaceInit(color, 0, 0, 0, 0, 64, 32, 64, 0x60000000), sceGxmColorSurfaceInit(depth, 0, 0, 0, 0, 64, 32, 62, 0x60000000),
                  sceGxmColorSurfaceInit(depth, 0, 0, 0, 0, 64, 32, 65, 0x60000000), sceGxmColorSurfaceGetData(color));
    const int made = sceGxmDepthStencilSurfaceInit(depth, 0x01266000, 0x00011000, 64, 0x60010000, 0);
    sceGxmDepthStencilSurfaceSetBackgroundDepth(depth, 0.5f);
    sceClibPrintf("depth %x, %x every %d, first %x\n", made, sceGxmDepthStencilSurfaceGetFormat(depth), sceGxmDepthStencilSurfaceGetStrideInSamples(depth), depth[3]);
    const int linear = sceGxmTextureInitLinear(texture, 0x60020000, 0x0C001000, 100, 50, 1);
    sceGxmTextureSetMagFilter(texture, 1);
    sceGxmTextureSetUAddrMode(texture, 0);
    sceClibPrintf("texture %x %dx%d %x at %x kind %x, words %x %x %x %x\n", linear, sceGxmTextureGetWidth(texture), sceGxmTextureGetHeight(texture), sceGxmTextureGetFormat(texture), sceGxmTextureGetData(texture),
                  sceGxmTextureGetType(texture), texture[0], texture[1], texture[2], texture[3]);
    const int odd = sceGxmTextureInitSwizzled(other, 0x60020000, 0x0C000000, 100, 64, 1), swizzled = sceGxmTextureInitSwizzled(other, 0x60020000, 0x0C000000, 128, 64, 3);
    sceClibPrintf("swizzled %x %x %dx%d %x %x, ", odd, swizzled, sceGxmTextureGetWidth(other), sceGxmTextureGetHeight(other), other[0], other[1]);
    const int strided = sceGxmTextureInitLinearStrided(other, 0x60020000, 0x0C000000, 100, 50, 0x8204);
    sceClibPrintf("strided %x %x, large %x, crooked %x\n", strided, other[0], sceGxmTextureInitLinear(other, 0x60020000, 0, 4097, 1, 1), sceGxmTextureInitLinear(other, 0x60020002, 0, 4, 1, 1));
}

FAR void draw(const u32* color, const u32* depth, const u32* texture)
{
    static const u32 patcher_is[17] = { 0x1234 };
    static const u16 attributes[2][4] = { { 0, 0, 3 << 8 | 9, 0 }, { 0, 12, 4 << 8 | 4, 4 } }, stray[4] = { 1, 0, 3 << 8 | 9, 0 };
    static const u16 stream[2] = { 16, 0 };
    static const float corners[3][4] = { { 0, 1, 0, 0 }, { -1, -1, 0, 0 }, { 1, -1, 0, 0 } };
    static const u16 order[6] = { 0, 1, 2, 2, 1, 0 };
    static const u8 blend[4] = { 15, 0x11, 0x54, 0x54 };
    u32 patcher = 0, id = 0, id2 = 0, vertex = 0, again = 0, fragment = 0, count = 0;
    float* uniforms = 0;
    sceGxmShaderPatcherCreate(patcher_is, &patcher);
    const int first = sceGxmShaderPatcherRegisterProgram(patcher, &g_vertex, &id), second = sceGxmShaderPatcherRegisterProgram(patcher, &g_fragment, &id2), bad = sceGxmShaderPatcherRegisterProgram(patcher, g_host, &count);
    sceClibPrintf("patcher %x, programs %x %x %x, same %d, ", sceGxmShaderPatcherGetUserData(patcher), first, second, bad, sceGxmShaderPatcherGetProgramFromId(id) == (int)&g_vertex);
    const int made = sceGxmShaderPatcherCreateVertexProgram(patcher, id, attributes, 2, stream, 1, &vertex), twice = sceGxmShaderPatcherCreateVertexProgram(patcher, id, attributes, 2, stream, 1, &again);
    sceGxmShaderPatcherGetVertexProgramRefCount(patcher, vertex, &count);
    sceClibPrintf("vertex %x %x, once %d, %u uses, stray %x, fragment %x, wrong %x, in use %x\n", made, twice, vertex == again, count, sceGxmShaderPatcherCreateVertexProgram(patcher, id, stray, 1, stream, 1, &again),
                  sceGxmShaderPatcherCreateFragmentProgram(patcher, id2, 0, 0, blend, &g_vertex, &fragment), sceGxmShaderPatcherCreateFragmentProgram(patcher, id, 0, 0, 0, 0, &again), sceGxmShaderPatcherUnregisterProgram(patcher, id));
    const int early = sceGxmDraw(g_context, 0, 0, order, 3);
    sceGxmBeginScene(g_context, 0, g_target, 0, 0, 0, color, depth);
    const int without = sceGxmDraw(g_context, 0, 0, order, 3);
    sceGxmSetVertexProgram(g_context, vertex);
    sceGxmSetFragmentProgram(g_context, fragment);
    sceGxmSetVertexStream(g_context, 0, corners);
    sceGxmSetFragmentTexture(g_context, 0, texture);
    sceGxmReserveVertexDefaultUniformBuffer(g_context, &uniforms);
    for (int i = 0; i < 24; i++) uniforms[i] = 0;
    uniforms[0] = 1.0f;
    const u32 place = (u32)uniforms;
    const int right = sceGxmDraw(g_context, 0, 0, order, 3);
    /* the ring has room for one: the second comes where the first was, and the first draw keeps what it had */
    sceGxmReserveVertexDefaultUniformBuffer(g_context, &uniforms);
    uniforms[0] = 2.0f;
    sceGxmSetFrontDepthFunc(g_context, 0x01C00000);
    sceGxmSetFrontDepthWriteEnable(g_context, 0x00100000);
    sceGxmSetCullMode(g_context, 1);
    sceGxmSetViewport(g_context, 1.0f, 2.0f, 3.0f, 4.0f, 5.0f, 6.0f);
    sceGxmSetRegionClip(g_context, 0x80000000, 8, 4, 31, 15);
    sceClibPrintf("early %x, without %x, draw %x, again there %d, ", early, without, right, (u32)uniforms == place);
    sceClibPrintf("instances %x, shape %x, nowhere %x, ", sceGxmDrawInstanced(g_context, 0x0C000000, 7, order, 6, 3), sceGxmDraw(g_context, 0x18000000, 0, order, 3), sceGxmDraw(g_context, 0, 0, 0, 3));
    sceClibPrintf("end %x\n", sceGxmEndScene(g_context, 0, 0));
    sceGxmBeginScene(g_context, 0, g_target, 0, 0, 0, color, 0);
    sceGxmDraw(g_context, 0, 0x01000000, corners, 3);           /* what was set stays, and the view is whole again */
    sceGxmEndScene(g_context, 0, 0);
    const int released = sceGxmShaderPatcherReleaseVertexProgram(patcher, vertex), released2 = sceGxmShaderPatcherReleaseVertexProgram(patcher, vertex);
    sceClibPrintf("released %x %x, again %x, unregister %x, destroyed %x\n", released, released2, sceGxmShaderPatcherReleaseVertexProgram(patcher, vertex), sceGxmShaderPatcherUnregisterProgram(patcher, id),
                  sceGxmShaderPatcherDestroy(patcher));
}

int start(void)
{
    const u32 how[5] = { 0, 0, 0, 0, 0x100000 }, target_is[5] = { 0, 32u << 16 | 64, 1, 0, 0xFFFFFFFF };
    const u32 context_is[11] = { (u32)g_host, sizeof g_host, 0, 0, (u32)g_rings[0], sizeof g_rings[0], (u32)g_rings[1], sizeof g_rings[1], 0, 0, 0x04000000 };
    u32 color[12], depth[12], texture[4];
    shaders();
    surfaces(color, depth, texture);
    sceGxmInitialize(how);
    sceGxmCreateContext(context_is, &g_context);
    sceGxmCreateRenderTarget(target_is, &g_target);
    draw(color, depth, texture);
    sceClibPrintf("ended %x\n", sceGxmTerminate());
    sceKernelExitProcess(0);
    return 0;
}
