// SPDX-License-Identifier: GPL-3.0-or-later
// The OpenGL backend of gfx.h (RECOMP_GFX=opengl: Linux, for machines without Vulkan), with
// the context (video.h's Video_Init) and presentation. As Dolphin's VideoBackends/OGL, the
// renderer's draws go straight to an OpenGL 4.5 core context. With native shaders on
// (shader_language.h), the generated shaders are GLSL the driver compiles, as Dolphin's; otherwise
// they are the same HLSL as every other backend:
//   - HLSL -> DXBC with vkd3d-shader (the shader cache's files are D3D11's and Vulkan's), then
//     DXBC -> SPIR-V for OpenGL (vkd3d-shader's OpenGL 4.5 environment), loaded with
//     glShaderBinary + glSpecializeShader (GL 4.6, or ARB_gl_spirv on 4.5: Mesa's drivers,
//     NVIDIA's and AMD's have it). Each shader is a separable program; a program pipeline
//     puts the vertex and pixel shader of a draw together, so no pairs are linked.
//   - OpenGL has no separate samplers in shaders: every texture a shader reads is a combined
//     texture + sampler (vkd3d-shader's combined samplers), each on a texture unit of its own
//     (pixel shaders' from 0, the vertex shaders' XF memory buffer at 16); a sampler object
//     on that unit gives the draw's GfxSampler.
//   - D3D's conventions kept with glClipControl(GL_UPPER_LEFT, GL_ZERO_TO_ONE): depth 0..1 and
//     the first row of a texture at the top, so viewports, scissors, texture coordinates and
//     read backs are D3D's as they are; only the window's own framebuffer has its first row at
//     the bottom, so presenting flips the picture (glBlitFramebuffer). Depth is clamped
//     instead of clipped (GL_DEPTH_CLAMP), as D3D11 with DepthClipEnable = FALSE.
//   - One context, current on one thread at a time: the GPU thread draws, but the renderer
//     starts on the game thread and a few things (Render_PresentRamXFB) use the device from the
//     CPU thread while the GPU thread waits. A thread that wants it asks, and the thread that
//     has it lets it go when it is idle (Gfx_ThreadDone). Shader worker threads never touch
//     OpenGL: their shaders are made into programs on the first draw.
//   - Vertices, indices and constants go into one streaming buffer, written at increasing
//     offsets: mapped for good and used as a ring with a fence per part, so the CPU waits only
//     if it laps the GPU (Reserve), else orphaned (glNamedBufferData) when full.
// Bindings: uniform blocks 0 (vertex b0) and 1 (pixel b0); texture units as above.
#include "gfx.h"
#include "native_shader.h"
#include "shader_language.h"
#include "shadergen.h"
#include "vertex_loader.h"
#include "video.h"
#include "vkd3d_util.h"
#include "../log.h"
#include "../platform/platform.h"
#include "../platform/embed.h"
#include "../platform/window.h"
#include "../ui/overlay.h"

#define GL_GLEXT_PROTOTYPES 1   // (the prototypes give each function's type to decltype; none is linked)
#include <SDL3/SDL_opengl.h>
#ifdef RECOMP_HAS_OVERLAY
#include <imgui.h>
#include <imgui_impl_opengl3.h>   // (its own loader: the context's functions, not glb's)
#endif

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <deque>
#include <future>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <map>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <vector>

extern std::string g_gpuDescription;   // for crash reports (crash_report.cpp)

namespace gfx_gl
{

namespace glb
{
// ------------------------------------------------------------ OpenGL functions (loaded at run time)
// Pointers named glb_<function>, and every function's name defined to its pointer, so the code
// here calls them as usual; the prototypes of SDL_opengl.h only give their types (decltype),
// nothing links them.
#define GLB_FUNCS(X)                                                                                                     \
    X(glGetError) X(glGetIntegerv) X(glGetString) X(glGetStringi) X(glEnable) X(glDisable) X(glFlush) X(glFinish)       \
    X(glViewportIndexedf) X(glScissor) X(glDepthRangef) X(glClipControl) X(glFrontFace) X(glCullFace) X(glDepthFunc)    \
    X(glDepthMask) X(glColorMask) X(glBlendFuncSeparate) X(glBlendEquationSeparate) X(glLogicOp) X(glPixelStorei)      \
    X(glClearColor) X(glClear) X(glCreateTextures) X(glTextureStorage2D) X(glTextureSubImage2D)                        \
    X(glTextureStorage3D) X(glTextureSubImage3D) X(glCompressedTextureSubImage3D)                                      \
    X(glTextureStorage2DMultisample) X(glMinSampleShading)                                                             \
    X(glCompressedTextureSubImage2D) X(glGenerateTextureMipmap) X(glTextureParameteri) X(glBindTextureUnit)            \
    X(glDeleteTextures) X(glTextureBuffer) X(glCreateSamplers) X(glSamplerParameteri) X(glSamplerParameterf)           \
    X(glBindSampler) X(glCreateBuffers) X(glNamedBufferData) X(glNamedBufferSubData) X(glMapNamedBufferRange)           \
    X(glUnmapNamedBuffer) X(glDeleteBuffers) X(glBindBuffer) X(glBindBufferRange) X(glCreateFramebuffers)              \
    X(glNamedFramebufferTexture) X(glNamedFramebufferDrawBuffer) X(glNamedFramebufferReadBuffer)                       \
    X(glCheckNamedFramebufferStatus) X(glBindFramebuffer) X(glBlitNamedFramebuffer) X(glDeleteFramebuffers)            \
    X(glCreateVertexArrays) X(glBindVertexArray) X(glEnableVertexArrayAttrib) X(glDisableVertexArrayAttrib)            \
    X(glVertexArrayAttribFormat) X(glVertexArrayAttribIFormat) X(glVertexArrayAttribBinding)                           \
    X(glVertexArrayVertexBuffer) X(glVertexArrayElementBuffer) X(glCreateShader) X(glShaderSource) X(glCompileShader) X(glShaderBinary) X(glGetShaderiv)    \
    X(glGetShaderInfoLog) X(glDeleteShader) X(glCreateProgram) X(glProgramParameteri) X(glAttachShader)                \
    X(glDetachShader) X(glLinkProgram) X(glGetProgramiv) X(glGetProgramInfoLog) X(glDeleteProgram)                     \
    X(glCreateProgramPipelines) X(glBindProgramPipeline) X(glUseProgramStages) X(glDrawElements) X(glDrawArrays)       \
    X(glGetTextureImage) X(glGetTextureSubImage) X(glCopyImageSubData) X(glClearTexImage) X(glFenceSync)               \
    X(glClientWaitSync) X(glDeleteSync) X(glDebugMessageCallback) X(glCreateQueries) X(glBeginQuery) X(glEndQuery)      \
    X(glGetQueryObjectui64v) X(glGetQueryObjectuiv) X(glDeleteQueries) X(glNamedBufferStorage)
#define GLB_DECLARE(f) decltype(&::f) glb_##f = nullptr;
GLB_FUNCS(GLB_DECLARE)
#undef GLB_DECLARE
// GL 4.6's glSpecializeShader, or ARB_gl_spirv's glSpecializeShaderARB (the same function)
decltype(&::glSpecializeShader) glb_glSpecializeShader = nullptr;
// from here on each name is our pointer (glb_<name>; a #define per function, made from the list)
#define glGetError glb_glGetError
#define glGetIntegerv glb_glGetIntegerv
#define glGetString glb_glGetString
#define glGetStringi glb_glGetStringi
#define glEnable glb_glEnable
#define glDisable glb_glDisable
#define glFlush glb_glFlush
#define glFinish glb_glFinish
#define glViewportIndexedf glb_glViewportIndexedf
#define glScissor glb_glScissor
#define glDepthRangef glb_glDepthRangef
#define glClipControl glb_glClipControl
#define glFrontFace glb_glFrontFace
#define glCullFace glb_glCullFace
#define glDepthFunc glb_glDepthFunc
#define glDepthMask glb_glDepthMask
#define glColorMask glb_glColorMask
#define glBlendFuncSeparate glb_glBlendFuncSeparate
#define glBlendEquationSeparate glb_glBlendEquationSeparate
#define glLogicOp glb_glLogicOp
#define glPixelStorei glb_glPixelStorei
#define glClearColor glb_glClearColor
#define glClear glb_glClear
#define glCreateTextures glb_glCreateTextures
#define glTextureStorage2D glb_glTextureStorage2D
#define glTextureStorage2DMultisample glb_glTextureStorage2DMultisample
#define glMinSampleShading glb_glMinSampleShading
#define glTextureSubImage2D glb_glTextureSubImage2D
#define glTextureStorage3D glb_glTextureStorage3D
#define glTextureSubImage3D glb_glTextureSubImage3D
#define glCompressedTextureSubImage3D glb_glCompressedTextureSubImage3D
#define glCompressedTextureSubImage2D glb_glCompressedTextureSubImage2D
#define glGenerateTextureMipmap glb_glGenerateTextureMipmap
#define glTextureParameteri glb_glTextureParameteri
#define glBindTextureUnit glb_glBindTextureUnit
#define glDeleteTextures glb_glDeleteTextures
#define glTextureBuffer glb_glTextureBuffer
#define glCreateSamplers glb_glCreateSamplers
#define glSamplerParameteri glb_glSamplerParameteri
#define glSamplerParameterf glb_glSamplerParameterf
#define glBindSampler glb_glBindSampler
#define glCreateBuffers glb_glCreateBuffers
#define glNamedBufferData glb_glNamedBufferData
#define glNamedBufferSubData glb_glNamedBufferSubData
#define glNamedBufferStorage glb_glNamedBufferStorage
#define glMapNamedBufferRange glb_glMapNamedBufferRange
#define glUnmapNamedBuffer glb_glUnmapNamedBuffer
#define glDeleteBuffers glb_glDeleteBuffers
#define glBindBuffer glb_glBindBuffer
#define glBindBufferRange glb_glBindBufferRange
#define glCreateFramebuffers glb_glCreateFramebuffers
#define glNamedFramebufferTexture glb_glNamedFramebufferTexture
#define glNamedFramebufferDrawBuffer glb_glNamedFramebufferDrawBuffer
#define glNamedFramebufferReadBuffer glb_glNamedFramebufferReadBuffer
#define glCheckNamedFramebufferStatus glb_glCheckNamedFramebufferStatus
#define glBindFramebuffer glb_glBindFramebuffer
#define glBlitNamedFramebuffer glb_glBlitNamedFramebuffer
#define glDeleteFramebuffers glb_glDeleteFramebuffers
#define glCreateVertexArrays glb_glCreateVertexArrays
#define glBindVertexArray glb_glBindVertexArray
#define glEnableVertexArrayAttrib glb_glEnableVertexArrayAttrib
#define glDisableVertexArrayAttrib glb_glDisableVertexArrayAttrib
#define glVertexArrayAttribFormat glb_glVertexArrayAttribFormat
#define glVertexArrayAttribIFormat glb_glVertexArrayAttribIFormat
#define glVertexArrayAttribBinding glb_glVertexArrayAttribBinding
#define glVertexArrayVertexBuffer glb_glVertexArrayVertexBuffer
#define glVertexArrayElementBuffer glb_glVertexArrayElementBuffer
#define glCreateShader glb_glCreateShader
#define glShaderSource glb_glShaderSource
#define glCompileShader glb_glCompileShader
#define glShaderBinary glb_glShaderBinary
#define glGetShaderiv glb_glGetShaderiv
#define glGetShaderInfoLog glb_glGetShaderInfoLog
#define glDeleteShader glb_glDeleteShader
#define glCreateProgram glb_glCreateProgram
#define glProgramParameteri glb_glProgramParameteri
#define glAttachShader glb_glAttachShader
#define glDetachShader glb_glDetachShader
#define glLinkProgram glb_glLinkProgram
#define glGetProgramiv glb_glGetProgramiv
#define glGetProgramInfoLog glb_glGetProgramInfoLog
#define glDeleteProgram glb_glDeleteProgram
#define glCreateProgramPipelines glb_glCreateProgramPipelines
#define glBindProgramPipeline glb_glBindProgramPipeline
#define glUseProgramStages glb_glUseProgramStages
#define glDrawElements glb_glDrawElements
#define glCreateQueries glb_glCreateQueries
#define glBeginQuery glb_glBeginQuery
#define glEndQuery glb_glEndQuery
#define glGetQueryObjectui64v glb_glGetQueryObjectui64v
#define glGetQueryObjectuiv glb_glGetQueryObjectuiv
#define glDeleteQueries glb_glDeleteQueries
#define glDrawArrays glb_glDrawArrays
#define glGetTextureImage glb_glGetTextureImage
#define glGetTextureSubImage glb_glGetTextureSubImage
#define glCopyImageSubData glb_glCopyImageSubData
#define glClearTexImage glb_glClearTexImage
#define glFenceSync glb_glFenceSync
#define glClientWaitSync glb_glClientWaitSync
#define glDeleteSync glb_glDeleteSync
#define glDebugMessageCallback glb_glDebugMessageCallback
#define glSpecializeShader glb_glSpecializeShader

constexpr GLuint kVertexUnitBase = 16;      // vertex shaders' texture units (the XF memory)
constexpr GLsizeiptr kStreamSize = 32u << 20;

GfxCaps s_caps;
void* s_context = nullptr;
GLint s_uboAlign = 256;
bool s_debug = false;   // RECOMP_GL_DEBUG: driver messages in the log

// ------------------------------------------------------------ who has the context
// (one thread at a time: see the top of the file)
std::mutex s_ctxLock;
std::thread::id s_owner;                  // the thread it is current on (none: id())
std::atomic<bool> s_wanted{ false };      // another thread waits for it
thread_local bool t_current = false;

void Release()
{
    glFlush();   // (what this thread drew reaches the GPU before another thread's commands)
    Window_GLMakeCurrent(nullptr);
    std::lock_guard lk(s_ctxLock);
    s_owner = std::thread::id();
    t_current = false;
    s_wanted = false;
}

// Makes the context current on this thread, waiting for the thread that has it to let go
void Acquire()
{
    for (;;)
    {
        {
            std::lock_guard lk(s_ctxLock);
            if (s_owner == std::thread::id())
            {
                s_owner = std::this_thread::get_id();
                break;
            }
            s_wanted = true;
        }
        std::this_thread::sleep_for(std::chrono::microseconds(100));
    }
    Window_GLMakeCurrent(s_context);
    t_current = true;
}

inline void Current()
{
    if (!t_current) Acquire();
}

// ------------------------------------------------------------ objects to delete
// (a texture's last reference can go on any thread: its names are deleted on the next call
// that has the context)
std::mutex s_deadLock;
std::vector<GLuint> s_deadTextures, s_deadBuffers;
void DeleteFramebuffersOf(GLuint tex);

void DeleteDead()
{
    std::vector<GLuint> tex, buf;
    {
        std::lock_guard lk(s_deadLock);
        tex.swap(s_deadTextures);
        buf.swap(s_deadBuffers);
    }
    for (GLuint t : tex) DeleteFramebuffersOf(t);
    if (!tex.empty()) glDeleteTextures((GLsizei)tex.size(), tex.data());
    if (!buf.empty()) glDeleteBuffers((GLsizei)buf.size(), buf.data());
}

// ------------------------------------------------------------ textures
struct GLTex : GfxTexture
{
    GLuint name = 0;
    ~GLTex() override
    {
        std::lock_guard lk(s_deadLock);
        if (name) s_deadTextures.push_back(name);
    }
};
inline GLTex* G(GfxTexture* t) { return static_cast<GLTex*>(t); }

bool IsBC(GfxFormat f) { return f >= GfxFormat::BC1; }

GLenum InternalFormat(GfxFormat f)
{
    switch (f)
    {
    case GfxFormat::RGBA8: return GL_RGBA8;
    case GfxFormat::Depth32: return GL_DEPTH_COMPONENT32F;
    case GfxFormat::R32F: return GL_R32F;
    case GfxFormat::BC1: return GL_COMPRESSED_RGBA_S3TC_DXT1_EXT;
    case GfxFormat::BC2: return GL_COMPRESSED_RGBA_S3TC_DXT3_EXT;
    case GfxFormat::BC3: return GL_COMPRESSED_RGBA_S3TC_DXT5_EXT;
    case GfxFormat::BC7: return GL_COMPRESSED_RGBA_BPTC_UNORM;
    }
    return GL_RGBA8;
}

// the format and type of a level's pixels as we give or take them (uncompressed formats)
void PixelFormat(GfxFormat f, GLenum& format, GLenum& type)
{
    format = f == GfxFormat::Depth32 ? GL_DEPTH_COMPONENT : f == GfxFormat::R32F ? GL_RED : GL_RGBA;
    type = f == GfxFormat::RGBA8 ? GL_UNSIGNED_BYTE : GL_FLOAT;
}

// a level's size in bytes (BC: whole 4x4 blocks)
size_t LevelBytes(GfxFormat f, uint32_t w, uint32_t h)
{
    if (IsBC(f)) return (size_t)((w + 3) / 4) * ((h + 3) / 4) * (f == GfxFormat::BC1 ? 8 : 16);
    return (size_t)w * h * 4;
}

void UploadLevel(GLTex* t, uint32_t level, const void* data, uint32_t rowPixels)
{
    uint32_t w = std::max(1u, t->w >> level), h = std::max(1u, t->h >> level);
    if (IsBC(t->format))
    {
        glCompressedTextureSubImage2D(t->name, (GLint)level, 0, 0, (GLsizei)w, (GLsizei)h, InternalFormat(t->format),
                                      (GLsizei)LevelBytes(t->format, w, h), data);
        return;
    }
    GLenum format, type;
    PixelFormat(t->format, format, type);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
    glPixelStorei(GL_UNPACK_ROW_LENGTH, (GLint)rowPixels);
    glTextureSubImage2D(t->name, (GLint)level, 0, 0, (GLsizei)w, (GLsizei)h, format, type, data);
    glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
}

// ------------------------------------------------------------ framebuffers (one per target pair)
std::map<std::pair<GLuint, GLuint>, GLuint> s_fbos;

GLuint Framebuffer(GLuint color, GLuint depth)
{
    auto key = std::make_pair(color, depth);
    if (auto it = s_fbos.find(key); it != s_fbos.end()) return it->second;
    GLuint fbo = 0;
    glCreateFramebuffers(1, &fbo);
    if (color) glNamedFramebufferTexture(fbo, GL_COLOR_ATTACHMENT0, color, 0);
    if (depth) glNamedFramebufferTexture(fbo, GL_DEPTH_ATTACHMENT, depth, 0);
    glNamedFramebufferDrawBuffer(fbo, color ? GL_COLOR_ATTACHMENT0 : GL_NONE);
    glNamedFramebufferReadBuffer(fbo, color ? GL_COLOR_ATTACHMENT0 : GL_NONE);
    GLenum status = glCheckNamedFramebufferStatus(fbo, GL_DRAW_FRAMEBUFFER);
    if (status != GL_FRAMEBUFFER_COMPLETE) LOG_ERROR("OpenGL: framebuffer incomplete ({:x})", status);
    s_fbos[key] = fbo;
    return fbo;
}

void DeleteFramebuffersOf(GLuint tex)
{
    for (auto it = s_fbos.begin(); it != s_fbos.end();)
    {
        if (it->first.first == tex || it->first.second == tex)
        {
            glDeleteFramebuffers(1, &it->second);
            it = s_fbos.erase(it);
        }
        else
            ++it;
    }
}

// ------------------------------------------------------------ shaders
// One texture a shader reads, as vkd3d-shader combined it with a sampler
struct Combined
{
    uint32_t resource, sampler;   // registers (sampler: VKD3D_SHADER_DUMMY_SAMPLER_INDEX for loads)
    GLuint unit;
};

struct VertexAttr
{
    GLuint location;
    GLint size;
    GLenum type;
    GLboolean normalized, integer;
    GLuint element;   // the vertex element it reads (gfx.h GfxVtx_*): where depends on the draw's mask
};

struct GLShader
{
    GfxStage stage;
    std::vector<uint8_t> spirv;       // until made into a program (GPU thread or a shader worker)...
    std::string glsl;                 // ...or, for a native shader, its text (native_shader.h)
    GLuint program = 0;
    bool failed = false;
    // who makes the program (ProgramState, below): program and failed are final once it is Done
    std::atomic<int> state{ 0 };
    std::atomic<bool> urgent{ false };   // in the urgent queue already (QueueProgram: once only)
    std::vector<Combined> textures;
    std::vector<VertexAttr> attrs;    // vertex shaders: what they read of HostVertex
};

// A vertex element's format (its location in the shader still to be set), and the element an input
// semantic reads
VertexAttr AttrOfElement(uint32_t e)
{
    VertexAttr a;
    if (e < 4) a = { 0, 3, GL_FLOAT, GL_FALSE, GL_FALSE, (GLuint)e };
    else if (e < 6) a = { 0, 4, GL_UNSIGNED_BYTE, GL_TRUE, GL_FALSE, (GLuint)e };
    else if (e < 14) a = { 0, 2, GL_FLOAT, GL_FALSE, GL_FALSE, (GLuint)e };
    else a = { 0, 3, GL_UNSIGNED_INT, GL_FALSE, GL_TRUE, (GLuint)e };
    return a;
}
bool HostVertexElement(const char* name, unsigned index, VertexAttr& a)
{
    int e = Gfx_VertexElement(name, index);
    if (e < 0) return false;
    a = AttrOfElement((uint32_t)e);
    return true;
}

// RECOMP_GL_CACHE_NONCE=1 (measurements only): every shader of this run is new to the driver's own
// disk cache (NVIDIA's GLCache, Mesa's shader cache), so the time taken is a first start's. A
// number unique to the run goes into each shader: a comment at the end of GLSL text, an
// OpSourceExtension in SPIR-V (a debug instruction: it changes nothing the shader does).
uint32_t CacheNonce()
{
    static const uint32_t nonce = []() -> uint32_t {
        const char* v = std::getenv("RECOMP_GL_CACHE_NONCE");
        if (!v || !*v || *v == '0') return 0;
        uint64_t t = (uint64_t)std::chrono::steady_clock::now().time_since_epoch().count();
        return (uint32_t)(t ^ (t >> 32)) | 1u;   // (never 0: 0 means off)
    }();
    return nonce;
}

// The SPIR-V module with "nonce<N>" as an OpSourceExtension, placed where the debug instructions
// start: after the capabilities, extensions, imports, memory model, entry points and execution modes
std::vector<uint32_t> SpirvWithNonce(const std::vector<uint8_t>& code, uint32_t nonce)
{
    std::vector<uint32_t> w(code.size() / 4);
    std::memcpy(w.data(), code.data(), w.size() * 4);
    size_t at = 5;   // (after the five header words)
    while (at < w.size())
    {
        uint32_t op = w[at] & 0xffff, count = w[at] >> 16;
        bool before = op == 17 || op == 10 || op == 11 || op == 14 || op == 15 || op == 16 || op == 331;
        if (!before || count == 0) break;
        at += count;
    }
    char text[16] = {};   // (a nul-terminated string padded to whole words: 15 bytes at most here)
    std::snprintf(text, sizeof(text), "nonce%08x", nonce);
    size_t words = std::strlen(text) / 4 + 1;
    std::vector<uint32_t> ins(1 + words, 0);
    ins[0] = (uint32_t)((1 + words) << 16) | 4u;   // OpSourceExtension
    std::memcpy(&ins[1], text, std::strlen(text));
    w.insert(w.begin() + (ptrdiff_t)std::min(at, w.size()), ins.begin(), ins.end());
    return w;
}

thread_local bool t_shaderWorker = false;   // a thread of the shader workers below

// Makes the program, on the thread with the context (the first draw with the shader) or on a shader
// worker with a shared one; only by the thread that claimed it (Claim, below)
bool BuildProgram(GLShader* sh)
{
    if (sh->program) return true;
    if (sh->failed) return false;
    // (timed: the driver's compile and link, which a draw waits for on this thread)
    const auto t0 = std::chrono::steady_clock::now();
    GLuint s = glCreateShader(sh->stage == GfxStage::Vertex ? GL_VERTEX_SHADER : GL_FRAGMENT_SHADER);
    const bool native = !sh->glsl.empty();
    const uint32_t nonce = CacheNonce();
    if (native)
    {
        if (nonce) sh->glsl += "\n// nonce" + std::to_string(nonce) + "\n";
        const GLchar* text = sh->glsl.data();
        const GLint length = (GLint)sh->glsl.size();
        glShaderSource(s, 1, &text, &length);
        glCompileShader(s);
    }
    else if (nonce)
    {
        std::vector<uint32_t> w = SpirvWithNonce(sh->spirv, nonce);
        glShaderBinary(1, &s, GL_SHADER_BINARY_FORMAT_SPIR_V, w.data(), (GLsizei)(w.size() * 4));
        glSpecializeShader(s, "main", 0, nullptr, nullptr);
    }
    else
    {
        glShaderBinary(1, &s, GL_SHADER_BINARY_FORMAT_SPIR_V, sh->spirv.data(), (GLsizei)sh->spirv.size());
        glSpecializeShader(s, "main", 0, nullptr, nullptr);
    }
    GLint ok = 0;
    glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
    if (!ok)
    {
        char log[1024] = {};
        glGetShaderInfoLog(s, sizeof(log), nullptr, log);
        static std::atomic<int> n{ 0 };   // (workers too: atomic)
        // (as string_view: libc++, Android's, would write the whole char array, NULs and all)
        if (n++ < 20) LOG_ERROR("OpenGL: a {} shader was refused: {}", native ? "GLSL" : "SPIR-V", std::string_view(log));
        glDeleteShader(s);
        sh->failed = true;
        return false;
    }
    GLuint p = glCreateProgram();
    glProgramParameteri(p, GL_PROGRAM_SEPARABLE, GL_TRUE);
    glAttachShader(p, s);
    glLinkProgram(p);
    glDetachShader(p, s);
    glDeleteShader(s);
    glGetProgramiv(p, GL_LINK_STATUS, &ok);
    if (!ok)
    {
        char log[1024] = {};
        glGetProgramInfoLog(p, sizeof(log), nullptr, log);
        static std::atomic<int> n{ 0 };   // (workers too: atomic)
        if (n++ < 20) LOG_ERROR("OpenGL: a shader program didn't link: {}", std::string_view(log));
        glDeleteProgram(p);
        sh->failed = true;
        return false;
    }
    sh->program = p;
    // (into the log, as Vulkan's "new pipeline made": the driver's part of a new effect's hitch;
    // capped, so Android-sized logs keep their summaries)
    const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    static std::atomic<int> logged{ 0 };
    if (logged++ < 2000)
        LOG_INFO("OpenGL: {} {} shader made in {:.2f} ms ({})", native ? "GLSL" : "SPIR-V", sh->stage == GfxStage::Vertex ? "vertex" : "pixel", ms,
                 t_shaderWorker ? "a worker" : "drawing thread");
    sh->spirv.clear();
    sh->spirv.shrink_to_fit();
    sh->glsl.clear();
    sh->glsl.shrink_to_fit();
    return true;
}

// ------------------------------------------------------------ programs made off the drawing thread
// As Dolphin's SharedContextAsyncShaderCompiler (VideoBackends/OGL/ProgramShaderCache.cpp): worker
// threads, each with a context that shares the main one's objects (Window_GLCreateSharedContext),
// compile and link the programs, so the drawing thread doesn't wait for the driver. A shader is
// queued when it is made (Gfx_CreateShader), and again at the front when a draw wants it
// (Gfx_PipelineReady). Each program is made once, by whichever thread claims it first: a worker,
// or the drawing thread if a draw needs it before any worker started it (that is quicker than
// waiting); a draw that needs one a worker is making waits for that worker.
// On by default with native shaders (GLSL takes the driver about twice SPIR-V's time, DESIGN.md);
// RECOMP_GL_COMPILE_THREADS=N sets the number of workers for both paths (0: off, as before).
enum ProgramState : int
{
    kIdle = 0,       // nobody has asked for it
    kQueued = 1,     // in a worker queue
    kBuilding = 2,   // claimed: being made
    kDone = 3,       // made, or failed (program 0)
};
std::mutex s_buildLock;                        // the queues; Done is set under it (s_doneCv)
std::condition_variable s_buildCv, s_doneCv;   // work for the workers; a program done
// a draw waits for these / made as they come / ubershaders' stand-ins (GfxReady::Later). A shader
// can be in two (wanted by a draw after it was queued): whoever comes second finds it claimed.
std::deque<GLShader*> s_buildUrgent, s_buildNormal, s_buildLater;
std::atomic<int> s_buildWorkers{ 0 };   // workers running (set in Gfx_Init, before any draw)

// Takes the job of making sh's program; false: another thread has it, or it is done
bool Claim(GLShader* sh)
{
    int s = sh->state.load();
    while (s == kIdle || s == kQueued)
        if (sh->state.compare_exchange_weak(s, kBuilding)) return true;
    return false;
}

void FinishProgram(GLShader* sh)
{
    {
        std::lock_guard lk(s_buildLock);
        sh->state.store(kDone, std::memory_order_release);
    }
    s_doneCv.notify_all();
}

void WaitProgram(GLShader* sh)
{
    std::unique_lock lk(s_buildLock);
    s_doneCv.wait(lk, [sh] { return sh->state.load(std::memory_order_acquire) == kDone; });
}

// Into a worker queue (urgent: a draw wants it, at the front); nothing if it is claimed or done
enum class BuildTier { Urgent, Normal, Later };
void QueueProgram(GLShader* sh, BuildTier tier)
{
    if (!s_buildWorkers || !sh) return;
    int s = kIdle;
    // (a queued one goes into the urgent queue as well when a draw wants it, but once only: hybrid
    // mode asks again at every draw of an effect still waiting, thousands of times)
    const bool fresh = sh->state.compare_exchange_strong(s, kQueued);
    if (!fresh && !(s == kQueued && tier == BuildTier::Urgent)) return;
    if (tier == BuildTier::Urgent && sh->urgent.exchange(true)) return;
    {
        std::lock_guard lk(s_buildLock);
        if (tier == BuildTier::Urgent) s_buildUrgent.push_back(sh);
        else (tier == BuildTier::Normal ? s_buildNormal : s_buildLater).push_back(sh);
    }
    s_buildCv.notify_one();
}

// The program for a draw, on the drawing thread: made here if no worker has started it, waited for
// if one has. false: there is none (refused by the driver)
bool EnsureProgram(GLShader* sh)
{
    if (sh->state.load(std::memory_order_acquire) != kDone)
    {
        if (Claim(sh))
        {
            BuildProgram(sh);
            FinishProgram(sh);
        }
        else
            WaitProgram(sh);
    }
    return sh->program != 0;
}

void ShaderWorker(void* shared, std::promise<bool>* started)
{
    Thread_SetPriority(ThreadPriority::BelowNormal);
    t_shaderWorker = true;
    const bool ok = Window_GLMakeSharedCurrent(shared);
    started->set_value(ok);   // (started is gone after this)
    if (!ok) return;
    for (;;)
    {
        GLShader* sh;
        {
            std::unique_lock lk(s_buildLock);
            s_buildCv.wait(lk, [] { return !s_buildUrgent.empty() || !s_buildNormal.empty() || !s_buildLater.empty(); });
            std::deque<GLShader*>& q = !s_buildUrgent.empty() ? s_buildUrgent : !s_buildNormal.empty() ? s_buildNormal : s_buildLater;
            sh = q.front();
            q.pop_front();
        }
        if (!Claim(sh)) continue;
        BuildProgram(sh);
        // (Dolphin: finished before another context uses it; some drivers lock up otherwise, and
        // OpenGL makes an object's changes in one context safe to use in another only once complete)
        glFinish();
        FinishProgram(sh);
    }
}

// On the thread with the main context current (Gfx_Init): the shared contexts made there, and
// a worker started for each. The workers are detached and never end (as Vulkan's pipeline
// workers): the program leaves with _exit today. A plain return from main or exit() would run the
// static destructors, and destroying s_buildCv while workers wait on it hangs on glibc; stop them
// first if that ever changes.
void StartShaderWorkers()
{
    static bool once = false;   // (their contexts live as long as the program)
    if (once) return;
    once = true;
    int n = NativeShadersWanted() ? 2 : 0;
    if (const char* v = std::getenv("RECOMP_GL_COMPILE_THREADS"); v && *v) n = std::clamp(std::atoi(v), 0, 8);
    for (int i = 0; i < n; i++)
    {
        void* shared = Window_GLCreateSharedContext();
        if (!shared) break;
        std::promise<bool> started;
        std::future<bool> ok = started.get_future();
        std::thread(ShaderWorker, shared, &started).detach();
        if (ok.get()) s_buildWorkers++;
    }
    if (n) LOG_INFO("OpenGL: {} of {} shader worker threads with shared contexts", s_buildWorkers.load(), n);
}

// ------------------------------------------------------------ drawing state
GLuint s_vao = 0, s_pipeline = 0;
GLuint s_stream = 0;              // vertices, indices, constants
GLintptr s_streamPos = 0;
// The stream buffer mapped for good (persistent and coherent: our writes reach the GPU with no
// call), or null if the driver wouldn't map it (then it is written with glNamedBufferSubData).
// It is used as a ring in kStreamSegments parts, each with a fence placed once the draws
// reading it are all sent; a part is written again only after its fence (Reserve)
uint8_t* s_streamMap = nullptr;
constexpr int kStreamSegments = 16;
GLsync s_segFence[kStreamSegments] = {};
int s_streamSeg = 0;       // the first part not fenced yet this round
int s_streamEntered = -1;  // the last part made free to write this round (its fence waited for)
GLuint s_xfBuf = 0, s_xfTex = 0;  // the XF memory (a texture buffer)
float s_xf[kXfPackedWords];
bool s_xfDirty = true;
GLTex* s_dummy = nullptr;         // white 1x1, for unbound texture slots
std::unordered_map<uint64_t, GLuint> s_samplers;

GLTex* s_color = nullptr;
GLTex* s_depth = nullptr;
bool s_targetDirty = true;
float s_viewport[4] = { 0, 0, 1, 1 };
int s_scissor[4] = { 0, 0, 1, 1 };
bool s_viewportDirty = true, s_scissorDirty = true;

// what is set in OpenGL (to skip calls that change nothing)
struct Applied
{
    GLShader* vs = nullptr;
    GLShader* ps = nullptr;
    GfxBlend blend;
    GfxDepth depth;
    GfxCull cull = GfxCull::None;
    uint32_t vertexMask = 0;
    bool valid = false;   // (nothing known: everything is set again)
};
Applied s_applied;

template <typename T>
uint64_t HashOf(const T& v, uint64_t h = 0xcbf29ce484222325ull)
{
    const uint8_t* p = (const uint8_t*)&v;
    for (size_t i = 0; i < sizeof(T); i++) h = (h ^ p[i]) * 0x100000001B3ull;
    return h;
}

GLuint GetSampler(const GfxSampler& g)
{
    uint64_t key = HashOf(g);
    if (auto it = s_samplers.find(key); it != s_samplers.end()) return it->second;
    static const GLenum addr[3] = { GL_CLAMP_TO_EDGE, GL_REPEAT, GL_MIRRORED_REPEAT };
    GLuint s = 0;
    glCreateSamplers(1, &s);
    glSamplerParameteri(s, GL_TEXTURE_MAG_FILTER, g.magLinear ? GL_LINEAR : GL_NEAREST);
    glSamplerParameteri(s, GL_TEXTURE_MIN_FILTER, g.minLinear ? (g.mipLinear ? GL_LINEAR_MIPMAP_LINEAR : GL_LINEAR_MIPMAP_NEAREST)
                                                              : (g.mipLinear ? GL_NEAREST_MIPMAP_LINEAR : GL_NEAREST_MIPMAP_NEAREST));
    glSamplerParameteri(s, GL_TEXTURE_WRAP_S, addr[(int)g.u]);
    glSamplerParameteri(s, GL_TEXTURE_WRAP_T, addr[(int)g.v]);
    glSamplerParameterf(s, GL_TEXTURE_LOD_BIAS, g.lodBias);
    glSamplerParameterf(s, GL_TEXTURE_MIN_LOD, g.minLod);
    glSamplerParameterf(s, GL_TEXTURE_MAX_LOD, g.maxLod);
    if (g.anisotropy > 1 && g.minLinear && g.magLinear)
        glSamplerParameterf(s, GL_TEXTURE_MAX_ANISOTROPY, (float)std::min<int>(16, g.anisotropy));   // (GL 4.6 / ARB_texture_filter_anisotropic)
    while (glGetError() != GL_NO_ERROR) {}   // (a driver without anisotropic filtering: ignored)
    s_samplers[key] = s;
    return s;
}

GLenum ToGL(GfxBlendFactor f)
{
    switch (f)
    {
    case GfxBlendFactor::Zero: return GL_ZERO;
    case GfxBlendFactor::One: return GL_ONE;
    case GfxBlendFactor::SrcColor: return GL_SRC_COLOR;
    case GfxBlendFactor::InvSrcColor: return GL_ONE_MINUS_SRC_COLOR;
    case GfxBlendFactor::SrcAlpha: return GL_SRC_ALPHA;
    case GfxBlendFactor::InvSrcAlpha: return GL_ONE_MINUS_SRC_ALPHA;
    case GfxBlendFactor::DstColor: return GL_DST_COLOR;
    case GfxBlendFactor::InvDstColor: return GL_ONE_MINUS_DST_COLOR;
    case GfxBlendFactor::DstAlpha: return GL_DST_ALPHA;
    case GfxBlendFactor::InvDstAlpha: return GL_ONE_MINUS_DST_ALPHA;
    case GfxBlendFactor::Src1Alpha: return GL_SRC1_ALPHA;   // (dual-source blending: core since 3.3)
    case GfxBlendFactor::InvSrc1Alpha: return GL_ONE_MINUS_SRC1_ALPHA;
    }
    return GL_ONE;
}

// The ring part a stream buffer offset is in (s_streamMap)
int StreamSegment(GLintptr at) { return (int)(at / (kStreamSize / kStreamSegments)); }

// Parts written this round before `upTo` get their fences: every draw reading them is sent
void FenceSegments(int upTo)
{
    for (; s_streamSeg < upTo; s_streamSeg++)
    {
        // (a part not written this round still has last round's: the new one comes after it)
        if (s_segFence[s_streamSeg]) glDeleteSync(s_segFence[s_streamSeg]);
        s_segFence[s_streamSeg] = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
    }
}

// Parts up to `to` free to write: the GPU is done with the draws that read them last round
void EnterSegments(int to)
{
    for (; s_streamEntered < to; )
    {
        GLsync& f = s_segFence[++s_streamEntered];
        if (!f) continue;
        // (1 s at a time; the flush bit sends the fence first, should it still be queued)
        while (true)
        {
            GLenum st = glClientWaitSync(f, GL_SYNC_FLUSH_COMMANDS_BIT, 1000000000ull);
            if (st != GL_TIMEOUT_EXPIRED) break;
        }
        glDeleteSync(f);
        f = nullptr;
    }
}

// Room for n bytes in the streaming buffer, made before a draw puts anything there, never in
// the middle of a draw, whose earlier pieces are bound by offset.
// Mapped (s_streamMap): a ring. The parts behind this draw get their fences, and the parts it
// will write wait for theirs from the last round; at the end, back to the start. Written with
// glNamedBufferSubData into a buffer the GPU may still be reading, a driver can wait for
// those draws first: Mesa's llvmpipe did, about half a millisecond for each of a frame's ~180
// batches (Melee's menu at 7 fps in OpenGL, 76 in Vulkan on the same CPU). Dolphin's OpenGL
// StreamBuffer (BufferStorage) works the same way: persistent mapping, fences per part.
// Not mapped: a full buffer is orphaned (glNamedBufferData: new storage; draws sent keep the old)
void Reserve(GLsizeiptr n)
{
    n += 4 * 256;   // (alignment of each piece)
    if (!s_streamMap)
    {
        if (s_streamPos + n <= kStreamSize) return;
        glNamedBufferData(s_stream, kStreamSize, nullptr, GL_STREAM_DRAW);
        s_streamPos = 0;
        return;
    }
    if (s_streamPos + n > kStreamSize)
    {
        FenceSegments(kStreamSegments);   // (this round's parts, all of them)
        s_streamPos = 0;
        s_streamSeg = 0;
        s_streamEntered = -1;
    }
    FenceSegments(StreamSegment(s_streamPos));             // the parts before this draw's first
    EnterSegments(StreamSegment(s_streamPos + n - 1));     // and the ones it will write: free
}

// n bytes into the streaming buffer (room made by Reserve); returns their offset
GLintptr Stream(const void* data, GLsizeiptr n, GLintptr align)
{
    GLintptr at = (s_streamPos + align - 1) / align * align;
    if (s_streamMap) memcpy(s_streamMap + at, data, (size_t)n);   // (coherent: nothing more to do)
    else glNamedBufferSubData(s_stream, at, n, data);
    s_streamPos = at + n;
    return at;
}

// A constant block's size in the streaming buffer: at least 256 bytes (a block may be
// declared larger than what is given; reads past the bound range are undefined)
uint32_t ConstantBytes(uint32_t size) { return std::max<uint32_t>(256, (size + 15) & ~15u); }

void BindConstants(GLuint binding, const void* data, uint32_t size)
{
    static std::vector<uint8_t> buf;
    uint32_t n = ConstantBytes(size);
    buf.assign(n, 0);
    if (data && size) memcpy(buf.data(), data, size);
    GLintptr at = Stream(buf.data(), n, s_uboAlign);
    glBindBufferRange(GL_UNIFORM_BUFFER, binding, s_stream, at, n);
}

void ApplyTarget()
{
    if (!s_targetDirty) return;
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, Framebuffer(s_color ? s_color->name : 0, s_depth ? s_depth->name : 0));
    // SSAA: each sample shaded, its inputs at its position (gfx.h g_gfxSampleShading)
    static bool sampleShading = false;
    bool want = g_gfxSampleShading && ((s_color && s_color->samples > 1) || (s_depth && s_depth->samples > 1));
    if (want != sampleShading)
    {
        if (want)
        {
            glEnable(GL_SAMPLE_SHADING);
            glMinSampleShading(1.0f);
        }
        else glDisable(GL_SAMPLE_SHADING);
        sampleShading = want;
    }
    s_targetDirty = false;
}

// Everything a draw needs but its vertices; false: it can't be drawn (no program)
bool BindDrawState(const GfxDraw& d, bool quad)
{
    auto* vs = (GLShader*)d.vs;
    auto* ps = (GLShader*)d.ps;
    if (!EnsureProgram(vs) || !EnsureProgram(ps)) return false;
    ApplyTarget();
    if (s_viewportDirty)
    {
        glViewportIndexedf(0, s_viewport[0], s_viewport[1], s_viewport[2], s_viewport[3]);
        s_viewportDirty = false;
    }
    // the depth range and clamping (GfxDraw::depthMin / depthMax, GfxDepth::clip)
    static float range[2] = { 0.0f, 1.0f };
    if (range[0] != d.depthMin || range[1] != d.depthMax)
    {
        range[0] = d.depthMin;
        range[1] = d.depthMax;
        glDepthRangef(d.depthMin, d.depthMax);
    }
    static int clamped = 1;
    if (clamped != (d.depth.clip ? 0 : 1))
    {
        clamped = d.depth.clip ? 0 : 1;
        if (clamped) glEnable(GL_DEPTH_CLAMP);
        else glDisable(GL_DEPTH_CLAMP);
    }
    // GX's depth clipping: the vertex shader's two clip distances (GfxDraw::clipDistances)
    static uint8_t clipping = 0;
    if (clipping != d.clipDistances)
    {
        clipping = d.clipDistances;
        if (clipping) { glEnable(GL_CLIP_DISTANCE0); glEnable(GL_CLIP_DISTANCE1); }
        else { glDisable(GL_CLIP_DISTANCE0); glDisable(GL_CLIP_DISTANCE1); }
    }
    if (s_scissorDirty)
    {
        glScissor(s_scissor[0], s_scissor[1], std::max(0, s_scissor[2] - s_scissor[0]), std::max(0, s_scissor[3] - s_scissor[1]));
        s_scissorDirty = false;
    }
    Applied& a = s_applied;
    if (!a.valid || a.vs != vs || a.vertexMask != d.vertexMask)
    {
        glUseProgramStages(s_pipeline, GL_VERTEX_SHADER_BIT, vs->program);
        // the vertex inputs it reads (none for the utility quad: SV_VertexID)
        static std::vector<GLuint> enabled;
        for (GLuint loc : enabled) glDisableVertexArrayAttrib(s_vao, loc);
        enabled.clear();
        for (const VertexAttr& at : vs->attrs)
        {
            if (!(d.vertexMask & (1u << at.element))) continue;   // (not in the vertex: Vulkan's CreatePipeline logs it)
            GLuint offset = Gfx_VertexOffset(d.vertexMask, at.element);
            if (at.integer) glVertexArrayAttribIFormat(s_vao, at.location, at.size, at.type, offset);
            else glVertexArrayAttribFormat(s_vao, at.location, at.size, at.type, at.normalized, offset);
            glVertexArrayAttribBinding(s_vao, at.location, 0);
            glEnableVertexArrayAttrib(s_vao, at.location);
            enabled.push_back(at.location);
        }
        a.vs = vs;
        a.vertexMask = d.vertexMask;
    }
    if (!a.valid || a.ps != ps)
    {
        glUseProgramStages(s_pipeline, GL_FRAGMENT_SHADER_BIT, ps->program);
        a.ps = ps;
    }
    const GfxBlend& b = d.blend;
    bool logic = b.logicEnable && s_caps.logicOp;
    if (!a.valid || memcmp(&a.blend, &b, sizeof(b)) != 0)
    {
        if (logic)
        {
            glDisable(GL_BLEND);
            glEnable(GL_COLOR_LOGIC_OP);
            glLogicOp(GL_CLEAR + (b.logicOp & 15));   // (GX's order is OpenGL's: clear .. set)
        }
        else
        {
            glDisable(GL_COLOR_LOGIC_OP);
            if (b.enable)
            {
                glEnable(GL_BLEND);
                glBlendFuncSeparate(ToGL(b.srcColor), ToGL(b.dstColor), ToGL(b.srcAlpha), ToGL(b.dstAlpha));
                glBlendEquationSeparate(b.colorOp == GfxBlendOp::RevSubtract ? GL_FUNC_REVERSE_SUBTRACT : GL_FUNC_ADD,
                                        b.alphaOp == GfxBlendOp::RevSubtract ? GL_FUNC_REVERSE_SUBTRACT : GL_FUNC_ADD);
            }
            else
                glDisable(GL_BLEND);
        }
        glColorMask((b.writeMask & GfxWrite_R) != 0, (b.writeMask & GfxWrite_G) != 0, (b.writeMask & GfxWrite_B) != 0,
                    (b.writeMask & GfxWrite_A) != 0);
        a.blend = b;
    }
    if (!a.valid || memcmp(&a.depth, &d.depth, sizeof(d.depth)) != 0)
    {
        // (a depth test with writes off is how GX's "no depth" draws come; without a depth
        // target the test is off, as Vulkan's pipeline makes it)
        if (d.depth.test) glEnable(GL_DEPTH_TEST);
        else glDisable(GL_DEPTH_TEST);
        glDepthFunc(GL_NEVER + (d.depth.func & 7));   // (GX's order is OpenGL's: never .. always)
        glDepthMask(d.depth.write ? GL_TRUE : GL_FALSE);
        a.depth = d.depth;
    }
    if (!a.valid || a.cull != d.cull)
    {
        if (d.cull == GfxCull::None) glDisable(GL_CULL_FACE);
        else
        {
            glEnable(GL_CULL_FACE);
            glCullFace(d.cull == GfxCull::Back ? GL_BACK : GL_FRONT);
        }
        a.cull = d.cull;
    }
    a.valid = true;
    // constants (the utility quad's go to both stages)
    BindConstants(0, d.vsConstants, d.vsConstantsSize);
    if (quad) BindConstants(1, d.vsConstants, d.vsConstantsSize);
    else BindConstants(1, d.psConstants, d.psConstantsSize);
    // the XF memory
    if (s_xfDirty)
    {
        glNamedBufferData(s_xfBuf, sizeof(s_xf), s_xf, GL_STREAM_DRAW);
        s_xfDirty = false;
    }
    for (const Combined& c : vs->textures)
    {
        glBindTextureUnit(c.unit, s_xfTex);
        glBindSampler(c.unit, 0);
    }
    // the pixel shader's textures, each with its sampler
    for (const Combined& c : ps->textures)
    {
        if (c.resource == 8)   // t8: the XF memory (per-pixel lighting)
        {
            glBindTextureUnit(c.unit, s_xfTex);
            glBindSampler(c.unit, 0);
            continue;
        }
        GfxTexture* t = c.resource < d.numTextures && c.resource < 8 ? d.textures[c.resource] : nullptr;
        glBindTextureUnit(c.unit, t ? G(t)->name : s_dummy->name);
        glBindSampler(c.unit, c.sampler < 8 ? GetSampler(d.samplers[c.sampler]) : 0);
    }
    return true;
}

void APIENTRY DebugMessage(GLenum, GLenum type, GLuint, GLenum severity, GLsizei, const GLchar* message, const void*)
{
    static std::atomic<int> n{ 0 };
    if (severity == GL_DEBUG_SEVERITY_NOTIFICATION || n++ > 200) return;
    if (type == GL_DEBUG_TYPE_ERROR) LOG_ERROR("OpenGL: {}", message);
    else LOG_INFO("OpenGL: {}", message);
}

bool HasExtension(const char* name)
{
    GLint n = 0;
    glGetIntegerv(GL_NUM_EXTENSIONS, &n);
    for (GLint i = 0; i < n; i++)
        if (!strcmp((const char*)glGetStringi(GL_EXTENSIONS, (GLuint)i), name)) return true;
    return false;
}

bool CreateContext()
{
    s_context = Window_GLCreateContext();
    if (!s_context) return false;
    t_current = true;
    s_owner = std::this_thread::get_id();
    bool missing = false;
#define GLB_LOAD(f)                                                                                                      \
    glb_##f = (decltype(glb_##f))Window_GLGetProcAddress(#f);                                                           \
    if (!glb_##f && strcmp(#f, "glDebugMessageCallback") != 0)                                                                \
    {                                                                                                                   \
        LOG_ERROR("OpenGL: the driver has no {}", #f);                                                                  \
        missing = true;                                                                                                 \
    }
    GLB_FUNCS(GLB_LOAD)
#undef GLB_LOAD
    glb_glSpecializeShader = (decltype(glb_glSpecializeShader))Window_GLGetProcAddress("glSpecializeShader");
    if (!glb_glSpecializeShader)
        glb_glSpecializeShader = (decltype(glb_glSpecializeShader))Window_GLGetProcAddress("glSpecializeShaderARB");
    const char* renderer = (const char*)glGetString(GL_RENDERER);
    const char* version = (const char*)glGetString(GL_VERSION);
    LOG_INFO("OpenGL: {} ({}), version {}", renderer ? renderer : "?", (const char*)glGetString(GL_VENDOR), version ? version : "?");
    g_gpuDescription = std::string(renderer ? renderer : "?") + " (OpenGL " + (version ? version : "?") + ")";
    GLint major = 0, minor = 0;
    glGetIntegerv(GL_MAJOR_VERSION, &major);
    glGetIntegerv(GL_MINOR_VERSION, &minor);
    bool spirv = major > 4 || (major == 4 && minor >= 6) || HasExtension("GL_ARB_gl_spirv");
    if (missing || major < 4 || (major == 4 && minor < 5) || !spirv || !glSpecializeShader)
    {
        LOG_ERROR("OpenGL: this renderer needs OpenGL 4.5 with SPIR-V shaders (4.6, or ARB_gl_spirv); the driver has {}.{}{}",
                  major, minor, spirv ? "" : " without SPIR-V");
        return false;
    }
    s_caps.logicOp = true;
    s_caps.bcTextures = HasExtension("GL_EXT_texture_compression_s3tc");
    s_caps.nativeShaders = ShaderLanguage::GlslOpenGL;
    s_caps.nativeCodeIsText = true;
    s_caps.clipDistance = true;   // (gl_ClipDistance: core since 3.0, at least 8 of them)
    // ARM's own Mali driver (GL_VENDOR "ARM", as Dolphin's DriverDetails detection: Mesa's
    // Panfrost on a Mali reports another vendor and doesn't have the bug): its shader compiler's
    // broken vector AND (GfxCaps::brokenVectorBitwiseAnd, Dolphin's BUG_BROKEN_VECTOR_BITWISE_AND)
    {
        const char* vendor = (const char*)glGetString(GL_VENDOR);
        s_caps.brokenVectorBitwiseAnd = vendor && !strcmp(vendor, "ARM");
    }
    // anti-aliasing: multisampled colour and depth textures (and per-sample shading, core since 4.0)
    {
        GLint mc = 1, md = 1;
        glGetIntegerv(GL_MAX_COLOR_TEXTURE_SAMPLES, &mc);
        glGetIntegerv(GL_MAX_DEPTH_TEXTURE_SAMPLES, &md);
        GLint n = std::min(mc, md);
        s_caps.maxSamples = n >= 8 ? 8 : n >= 4 ? 4 : n >= 2 ? 2 : 1;
        s_caps.sampleShading = s_caps.pipelineSampleShading = true;
    }
    glGetIntegerv(GL_UNIFORM_BUFFER_OFFSET_ALIGNMENT, &s_uboAlign);
    s_uboAlign = std::max<GLint>(16, s_uboAlign);
    s_debug = getenv("RECOMP_GL_DEBUG") != nullptr;
    if (s_debug && glDebugMessageCallback)
    {
        glEnable(GL_DEBUG_OUTPUT);
        glEnable(GL_DEBUG_OUTPUT_SYNCHRONOUS);
        glDebugMessageCallback(DebugMessage, nullptr);
    }
    // D3D's conventions (the top of the file)
    glClipControl(GL_UPPER_LEFT, GL_ZERO_TO_ONE);
    glEnable(GL_DEPTH_CLAMP);
    glEnable(GL_SCISSOR_TEST);
    glDepthRangef(0.0f, 1.0f);
    // GX front faces are clockwise on screen, and so are OpenGL's here: glClipControl's
    // UPPER_LEFT origin puts window y down the screen as D3D11's and Vulkan's, and OpenGL works
    // out a triangle's facing from those window coordinates, so it is GL_CW as D3D11's
    // FrontCounterClockwise = FALSE and Vulkan's VK_FRONT_FACE_CLOCKWISE. (With OpenGL's default
    // GL_CCW, every culled draw lost its front faces: Melee's menus came out black but for a
    // few unculled text draws. Checked frame by frame against D3D11 on a FIFO recording.)
    glFrontFace(GL_CW);
    Window_GLSetSwapInterval(g_videoConfig.vsync ? 1 : 0);
    return true;
}

// ------------------------------------------------------------ the window
bool s_swapVsync = false;

// ------------------------------------------------------------ the in-game overlay (ui/overlay.h)
// ImGui's OpenGL 3 renderer, drawn into the bound framebuffer after the picture: Dolphin draws
// its on-screen display with ImGui on its OpenGL backend too. It saves and puts back the GL
// state it changes. It reads glClipControl's origin (UPPER_LEFT here, the top of the file) and
// turns its projection so the window shows it upright; into one of the hub's textures, whose
// first row is the top (Direct3D's), that comes out upside down, so there the draw data is
// mirrored first (flip).
#ifdef RECOMP_HAS_OVERLAY
void DrawOverlay(int w, int h, bool flip)
{
    if (!Overlay_Ready() || w <= 0 || h <= 0) return;
    ImDrawData* dd = Overlay_Frame((float)w, (float)h, ImGui_ImplOpenGL3_NewFrame);
    if (!dd) return;
    if (flip)
    {
        const float sum = 2 * dd->DisplayPos.y + dd->DisplaySize.y;   // (y -> top + bottom - y)
        for (ImDrawList* list : dd->CmdLists)
        {
            for (ImDrawVert& v : list->VtxBuffer) v.pos.y = sum - v.pos.y;
            for (ImDrawCmd& c : list->CmdBuffer)
            {
                float y0 = c.ClipRect.y, y1 = c.ClipRect.w;
                c.ClipRect.y = sum - y1;
                c.ClipRect.w = sum - y0;
            }
        }
    }
    ImGui_ImplOpenGL3_RenderDrawData(dd);
}
#else
void DrawOverlay(int, int, bool) {}
#endif

#ifdef _WIN32
// ------------------------------------------------------------ drawing inside the hub's window
// The hub's shared Direct3D 11 textures (platform/embed.h), reached through WGL_NV_DX_interop2
// (NVIDIA, AMD and Intel drivers have it; GL_EXT_memory_object_win32, which needs the texture's
// allocation size that D3D11 doesn't tell, Intel's OpenGL lacks). The interop refuses shared,
// keyed-mutex textures ("cannot register": ERROR_OPEN_FAILED on NVIDIA), so OpenGL draws into a
// plain texture of platform/embed's own D3D11 device, registered once per size, and that device
// copies it into the shared texture under the hub's keyed mutex (Embed_CopyInterop), as tools
// that hand OpenGL frames to D3D11 (Spout) do. Each frame: lock it for OpenGL, blit the
// picture in, unlock (D3D11's work after waits for OpenGL's), copy. No buffer swaps then.
// The extension's functions and constant, loaded here (wglext.h isn't in the Windows SDK)
using PFN_DXOpenDevice = HANDLE(WINAPI*)(void*);
using PFN_DXCloseDevice = BOOL(WINAPI*)(HANDLE);
using PFN_DXRegisterObject = HANDLE(WINAPI*)(HANDLE, void*, GLuint, GLenum, GLenum);
using PFN_DXUnregisterObject = BOOL(WINAPI*)(HANDLE, HANDLE);
using PFN_DXLockObjects = BOOL(WINAPI*)(HANDLE, GLint, HANDLE*);
constexpr GLenum kAccessWriteDiscard = 0x0002;   // WGL_ACCESS_WRITE_DISCARD_NV
PFN_DXOpenDevice wglDXOpenDeviceNV_ = nullptr;
PFN_DXCloseDevice wglDXCloseDeviceNV_ = nullptr;
PFN_DXRegisterObject wglDXRegisterObjectNV_ = nullptr;
PFN_DXUnregisterObject wglDXUnregisterObjectNV_ = nullptr;
PFN_DXLockObjects wglDXLockObjectsNV_ = nullptr;
PFN_DXLockObjects wglDXUnlockObjectsNV_ = nullptr;
bool s_hub = false;          // the frames go to the hub's shared textures (PresentToHub)
HANDLE s_dxDevice = nullptr; // the D3D11 device opened for interop (wglDXOpenDeviceNV)
struct HubTexture
{
    GLuint tex = 0, fbo = 0;
    HANDLE object = nullptr;   // the registration (wglDXRegisterObjectNV)
};
HubTexture s_hubTex;            // the own device's plain texture (Embed_InteropTexture)
uint32_t s_hubGeneration = 0;   // the textures' generation it was registered for (0: none)

// Whether the driver has WGL_NV_DX_interop2's functions. (That OpenGL runs on the hub's GPU
// is known when the D3D11 device opens for interop, which fails on another one: then the game
// plays in its own window.) After CreateContext.
bool HubUsable()
{
#define GLB_HUB(f, t) f##_ = (t)Window_GLGetProcAddress(#f);
    GLB_HUB(wglDXOpenDeviceNV, PFN_DXOpenDevice)
    GLB_HUB(wglDXCloseDeviceNV, PFN_DXCloseDevice)
    GLB_HUB(wglDXRegisterObjectNV, PFN_DXRegisterObject)
    GLB_HUB(wglDXUnregisterObjectNV, PFN_DXUnregisterObject)
    GLB_HUB(wglDXLockObjectsNV, PFN_DXLockObjects)
    GLB_HUB(wglDXUnlockObjectsNV, PFN_DXLockObjects)
#undef GLB_HUB
    return wglDXOpenDeviceNV_ && wglDXCloseDeviceNV_ && wglDXRegisterObjectNV_ && wglDXUnregisterObjectNV_ &&
           wglDXLockObjectsNV_ && wglDXUnlockObjectsNV_;
}

void DestroyHubTextures()
{
    HubTexture& h = s_hubTex;
    if (h.object) wglDXUnregisterObjectNV_(s_dxDevice, h.object);
    if (h.fbo) glDeleteFramebuffers(1, &h.fbo);
    if (h.tex) glDeleteTextures(1, &h.tex);
    h = HubTexture{};
    s_hubGeneration = 0;
}

bool RegisterHubTextures()
{
    DestroyHubTextures();
    if (!s_dxDevice)
    {
        s_dxDevice = wglDXOpenDeviceNV_(Embed_OwnDevice());
        if (!s_dxDevice)
        {
            LOG_WARN("OpenGL: wglDXOpenDeviceNV failed ({}): OpenGL may run on another GPU than the hub", GetLastError());
            return false;
        }
    }
    HubTexture& t = s_hubTex;
    glCreateTextures(GL_TEXTURE_2D, 1, &t.tex);
    void* interop = Embed_InteropTexture();
    t.object = interop ? wglDXRegisterObjectNV_(s_dxDevice, interop, t.tex, GL_TEXTURE_2D, kAccessWriteDiscard) : nullptr;
    if (!t.object)
    {
        LOG_WARN("OpenGL: cannot register the texture for the hub for interop ({})", GetLastError());
        DestroyHubTextures();
        return false;
    }
    glCreateFramebuffers(1, &t.fbo);
    // (the texture is OpenGL's only while locked: the framebuffer is checked so)
    bool complete = false;
    if (wglDXLockObjectsNV_(s_dxDevice, 1, &t.object))
    {
        glNamedFramebufferTexture(t.fbo, GL_COLOR_ATTACHMENT0, t.tex, 0);
        complete = glCheckNamedFramebufferStatus(t.fbo, GL_DRAW_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
        wglDXUnlockObjectsNV_(s_dxDevice, 1, &t.object);
    }
    if (!complete)
    {
        LOG_WARN("OpenGL: the texture for the hub can't be drawn into");
        DestroyHubTextures();
        return false;
    }
    s_hubGeneration = Embed_TexturesGeneration();
    LOG_INFO("OpenGL: drawing into the hub's window ({}x{} shared textures, WGL_NV_DX_interop2)", Embed_TexturesWidth(),
             Embed_TexturesHeight());
    return true;
}

// The picture into the texture the hub isn't reading (true), or false: the textures couldn't
// be made or registered, and the game now plays in a window of its own
bool PresentToHub(GfxTexture* tex, float u0, float v0, float u1, float v1, int scale)
{
    if (Window_TakeResized() || !s_hubGeneration)
    {
        int cw, ch;
        Window_ClientSize(cw, ch);
        glFinish();   // (the old ones aren't drawn into any more)
        DestroyHubTextures();
        if (!Embed_MakeTextures(nullptr, (uint32_t)std::max(1, cw), (uint32_t)std::max(1, ch)) || !RegisterHubTextures())
        {
            DestroyHubTextures();
            Embed_ReleaseTextures();
            if (s_dxDevice) wglDXCloseDeviceNV_(s_dxDevice);
            s_dxDevice = nullptr;
            s_hub = false;
            Embed_Leave();
            return false;
        }
    }
    HubTexture& h = s_hubTex;
    if (!wglDXLockObjectsNV_(s_dxDevice, 1, &h.object))
    {
        static int failed = 0;
        if (failed++ < 5) LOG_WARN("OpenGL: wglDXLockObjectsNV failed ({}); frame skipped", GetLastError());
        return true;
    }
    GLint w = (GLint)Embed_TexturesWidth(), hgt = (GLint)Embed_TexturesHeight();
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, h.fbo);
    glDisable(GL_SCISSOR_TEST);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glClearColor(0, 0, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    if (tex)
    {
        // (not flipped: the texture's first row is its top, as Direct3D's)
        GLTex* t = G(tex);
        int texW = (int)(t->w * (u1 - u0)), texH = (int)(t->h * (v1 - v0));
        VideoRect place = Video_PlacePicture(texW, texH, scale, u0, v0, u1, v1, (float)w, (float)hgt);
        GLint dx0 = (GLint)std::lround(place.x), dx1 = (GLint)std::lround(place.x + place.w);
        GLint dy0 = (GLint)std::lround(place.y), dy1 = (GLint)std::lround(place.y + place.h);
        if (dx1 > dx0 && dy1 > dy0)
            glBlitNamedFramebuffer(Framebuffer(t->name, 0), h.fbo, (GLint)std::lround(u0 * t->w), (GLint)std::lround(v0 * t->h),
                                   (GLint)std::lround(u1 * t->w), (GLint)std::lround(v1 * t->h), dx0, dy0, dx1, dy1,
                                   GL_COLOR_BUFFER_BIT, GL_LINEAR);
    }
    DrawOverlay(w, hgt, true);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, 0);
    // (unlocking hands the texture back to D3D11 after OpenGL's work on it)
    wglDXUnlockObjectsNV_(s_dxDevice, 1, &h.object);
    // into the shared texture the hub isn't reading, under its lock (a short wait at most, while
    // the hub copies; it holds a texture only for that copy. Not shown this time if it doesn't
    // come: the game doesn't wait for a stuck hub)
    int index = Embed_NextTexture();
    if (!Embed_CopyInterop(index, 100))
    {
        static int skipped = 0;
        if (skipped++ < 5) LOG_WARN("embed: shared texture {} not free; frame skipped", index);
        return true;
    }
    Embed_Publish(index, g_videoConfig.vsync);
    return true;
}
#endif
}   // namespace glb

// ------------------------------------------------------------ gfx.h
const GfxCaps& Gfx_Caps() { return glb::s_caps; }

// No pipeline objects: a pipeline here is its two programs. With shader workers (above) it is
// ready when both are made; if they aren't, they are queued for the workers (a draw's at the
// front) and the renderer draws with the ubershaders meanwhile. Without: ready (the draw makes
// them, as before).
bool Gfx_PipelineReady(const GfxPipelineDesc& d, GfxReady how)
{
    using namespace glb;
    if (!s_buildWorkers) return true;
    auto* vs = (GLShader*)d.vs;
    auto* ps = (GLShader*)d.ps;
    if (!vs || !ps) return false;
    const bool vsDone = vs->state.load(std::memory_order_acquire) == kDone;
    const bool psDone = ps->state.load(std::memory_order_acquire) == kDone;
    if (vsDone && psDone) return true;   // (a refused one too: the draw then leaves itself out)
    if (how != GfxReady::Peek)
    {
        const BuildTier tier = how == GfxReady::Later ? BuildTier::Later : BuildTier::Urgent;
        if (!vsDone) QueueProgram(vs, tier);
        if (!psDone) QueueProgram(ps, tier);
    }
    return false;
}
// The pipelines a game used before (renderer.cpp, two threads at start): their programs made by
// the workers, this thread waiting. No workers: nothing (the first draw makes them).
bool Gfx_PrecompilePipeline(const GfxPipelineDesc& d)
{
    using namespace glb;
    if (!s_buildWorkers || !d.vs || !d.ps) return false;
    auto* vs = (GLShader*)d.vs;
    auto* ps = (GLShader*)d.ps;
    QueueProgram(vs, BuildTier::Normal);
    QueueProgram(ps, BuildTier::Normal);
    WaitProgram(vs);
    WaitProgram(ps);
    return vs->program && ps->program;
}
// (glFlush: the commands so far go to the GPU without waiting; Dolphin's OGL backend does the same)
void Gfx_Kick()
{
    using namespace glb;
    if (t_current) glFlush();
}

// Occlusion counts: GL_SAMPLES_PASSED queries (Gfx_DrawIndexed begins and ends one around a draw)
struct GLQuery : GfxQuery
{
    GLuint id = 0;
};

GfxQuery* Gfx_CreateQuery()
{
    using namespace glb;
    Current();
    GLuint id = 0;
    glCreateQueries(GL_SAMPLES_PASSED, 1, &id);
    if (!id) return nullptr;
    auto* q = new GLQuery;
    q->id = id;
    return q;
}

bool Gfx_QueryResult(GfxQuery* gq, uint64_t& samples, bool wait)
{
    using namespace glb;
    Current();
    auto* q = static_cast<GLQuery*>(gq);
    if (!wait)
    {
        GLuint ready = 0;
        glGetQueryObjectuiv(q->id, GL_QUERY_RESULT_AVAILABLE, &ready);
        if (!ready) return false;
    }
    GLuint64 n = 0;
    glGetQueryObjectui64v(q->id, GL_QUERY_RESULT, &n);   // (GL_QUERY_RESULT waits, flushing first)
    samples = n;
    return true;
}

void Gfx_ReleaseQuery(GfxQuery* gq)
{
    using namespace glb;
    Current();
    auto* q = static_cast<GLQuery*>(gq);
    glDeleteQueries(1, &q->id);
    delete q;
}

void Gfx_ThreadDone(bool onlyIfWanted)
{
    using namespace glb;
    if (!t_current || (onlyIfWanted && !s_wanted.load())) return;
    Release();
}

void Gfx_Release(GfxTexture* t)
{
    if (t && t->refs.fetch_sub(1, std::memory_order_acq_rel) == 1) delete t;
}

GfxTexture* Gfx_CreateTexture(uint32_t w, uint32_t h, uint32_t levels, GfxFormat format, uint32_t flags, const void* const* levelData)
{
    using namespace glb;
    Current();
    DeleteDead();
    if (IsBC(format) && !s_caps.bcTextures) return nullptr;
    auto* t = new GLTex();
    t->w = w;
    t->h = h;
    t->format = format;
    t->flags = flags;
    bool genMips = flags & GfxTex_GenerateMips;
    if (genMips)
    {
        levels = 1;
        for (uint32_t m = std::max(w, h); m > 1; m /= 2) levels++;
    }
    t->levels = levels;
    glCreateTextures(GL_TEXTURE_2D, 1, &t->name);
    glTextureStorage2D(t->name, (GLsizei)levels, InternalFormat(format), (GLsizei)w, (GLsizei)h);
    glTextureParameteri(t->name, GL_TEXTURE_MAX_LEVEL, (GLint)levels - 1);
    if (levelData)
    {
        uint32_t n = genMips ? 1 : levels;
        for (uint32_t l = 0; l < n; l++)
            if (levelData[l]) UploadLevel(t, l, levelData[l], std::max(1u, w >> l));
        if (genMips) glGenerateTextureMipmap(t->name);
    }
    return t;
}

// A cube map or 2D array (graphics mods' material textures; Dolphin's OGLTexture with
// Texture_CubeMap / Texture_2DArray). A cube map's storage is 2D (its faces are the layers of
// glTextureSubImage3D); an array's is 3D. glBindTextureUnit binds either by name, so drawing
// needs nothing more; the program's samplerCube / sampler2DArray (TextureCube / Texture2DArray
// in the HLSL vkd3d-shader turned into SPIR-V) is what reads it as that kind.
GfxTexture* Gfx_CreateLayered(uint32_t w, uint32_t h, uint32_t levels, uint32_t layers, GfxFormat format, uint32_t flags,
                              const void* const* levelData)
{
    using namespace glb;
    Current();
    DeleteDead();
    const bool cube = flags & GfxTex_CubeMap;
    if ((IsBC(format) && !s_caps.bcTextures) || (cube && layers != 6)) return nullptr;
    auto* t = new GLTex();
    t->w = w;
    t->h = h;
    t->levels = levels;
    t->layers = layers;
    t->format = format;
    t->flags = flags & (GfxTex_CubeMap | GfxTex_Array);
    glCreateTextures(cube ? GL_TEXTURE_CUBE_MAP : GL_TEXTURE_2D_ARRAY, 1, &t->name);
    if (cube)
        glTextureStorage2D(t->name, (GLsizei)levels, InternalFormat(format), (GLsizei)w, (GLsizei)h);
    else
        glTextureStorage3D(t->name, (GLsizei)levels, InternalFormat(format), (GLsizei)w, (GLsizei)h, (GLsizei)layers);
    glTextureParameteri(t->name, GL_TEXTURE_MAX_LEVEL, (GLint)levels - 1);
    GLenum pf, type;
    PixelFormat(format, pf, type);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
    for (uint32_t a = 0; a < layers; a++)
        for (uint32_t l = 0; l < levels; l++)
        {
            const void* data = levelData[a * levels + l];
            if (!data) continue;
            uint32_t lw = std::max(1u, w >> l), lh = std::max(1u, h >> l);
            // (layer a is the z offset: a cube map's face, an array's slice)
            if (IsBC(format))
                glCompressedTextureSubImage3D(t->name, (GLint)l, 0, 0, (GLint)a, (GLsizei)lw, (GLsizei)lh, 1, InternalFormat(format),
                                              (GLsizei)LevelBytes(format, lw, lh), data);
            else
                glTextureSubImage3D(t->name, (GLint)l, 0, 0, (GLint)a, (GLsizei)lw, (GLsizei)lh, 1, pf, type, data);
        }
    return t;
}

void Gfx_UpdateTexture(GfxTexture* tex, const void* data, uint32_t pitch)
{
    using namespace glb;
    Current();
    GLTex* t = G(tex);
    UploadLevel(t, 0, data, IsBC(t->format) ? t->w : pitch / 4);
}

void Gfx_UploadLevels(GfxTexture* tex, const void* const* levelData, uint32_t levels)
{
    using namespace glb;
    Current();
    GLTex* t = G(tex);
    for (uint32_t l = 0; l < std::min(levels, t->levels); l++)
        if (levelData[l]) UploadLevel(t, l, levelData[l], std::max(1u, t->w >> l));
}

void Gfx_CopyTexture(GfxTexture* dst, uint32_t dx, uint32_t dy, GfxTexture* src, uint32_t sx, uint32_t sy, uint32_t w, uint32_t h)
{
    using namespace glb;
    Current();
    GLenum st = src->samples > 1 ? GL_TEXTURE_2D_MULTISAMPLE : GL_TEXTURE_2D;
    GLenum dt = dst->samples > 1 ? GL_TEXTURE_2D_MULTISAMPLE : GL_TEXTURE_2D;
    glCopyImageSubData(G(src)->name, st, 0, (GLint)sx, (GLint)sy, 0, G(dst)->name, dt, 0, (GLint)dx,
                       (GLint)dy, 0, (GLsizei)w, (GLsizei)h, 1);
}

GfxTexture* Gfx_CreateMultisampled(uint32_t w, uint32_t h, GfxFormat format, uint32_t flags, uint32_t samples)
{
    using namespace glb;
    Current();
    DeleteDead();
    auto* t = new GLTex();
    t->w = w;
    t->h = h;
    t->format = format;
    t->flags = flags;
    t->samples = samples;
    glCreateTextures(GL_TEXTURE_2D_MULTISAMPLE, 1, &t->name);
    // (fixed sample locations: the same pattern in every pixel, as Dolphin's)
    glTextureStorage2DMultisample(t->name, (GLsizei)samples, InternalFormat(format), (GLsizei)w, (GLsizei)h, GL_TRUE);
    return t;
}

void Gfx_ResolveTexture(GfxTexture* dst, GfxTexture* src)
{
    // (the samples averaged by a blit between the two textures' framebuffers, as Dolphin's
    // OGLTexture::ResolveFromTexture)
    using namespace glb;
    Current();
    glBlitNamedFramebuffer(Framebuffer(G(src)->name, 0), Framebuffer(G(dst)->name, 0), 0, 0, (GLint)src->w, (GLint)src->h, 0, 0,
                           (GLint)dst->w, (GLint)dst->h, GL_COLOR_BUFFER_BIT, GL_NEAREST);
}

void Gfx_ClearColor(GfxTexture* t, const float rgba[4])
{
    using namespace glb;
    Current();
    glClearTexImage(G(t)->name, 0, GL_RGBA, GL_FLOAT, rgba);
}

void Gfx_ClearDepth(GfxTexture* t, float depth)
{
    using namespace glb;
    Current();
    glClearTexImage(G(t)->name, 0, GL_DEPTH_COMPONENT, GL_FLOAT, &depth);
}

bool Gfx_ReadTexture(GfxTexture* tex, std::vector<uint8_t>& out, uint32_t& pitch)
{
    using namespace glb;
    Current();
    GLTex* t = G(tex);
    if (IsBC(t->format)) return false;
    pitch = t->w * 4;
    out.resize((size_t)pitch * t->h);
    GLenum format, type;
    PixelFormat(t->format, format, type);
    glPixelStorei(GL_PACK_ALIGNMENT, 4);
    glGetTextureImage(t->name, 0, format, type, (GLsizei)out.size(), out.data());
    return true;
}

// An asynchronous read back: into a pixel buffer, with a fence to know when it is there
struct Readback : ::GfxReadback
{
    GLuint buf = 0;
    uint32_t w = 0, h = 0;
    GLsync fence = nullptr;
    bool mapped = false;
};

GfxReadback* Gfx_CreateReadback(GfxFormat, uint32_t w, uint32_t h)
{
    using namespace glb;
    Current();
    auto* r = new Readback();
    r->w = w;
    r->h = h;
    glCreateBuffers(1, &r->buf);
    glNamedBufferData(r->buf, (GLsizeiptr)w * h * 4, nullptr, GL_STREAM_READ);
    return r;
}

void Gfx_StartReadback(GfxReadback* rb, GfxTexture* src)
{
    auto* r = static_cast<Readback*>(rb);
    using namespace glb;
    Current();
    GLTex* t = G(src);
    GLenum format, type;
    PixelFormat(t->format, format, type);
    if (r->fence) glDeleteSync(r->fence);
    glBindBuffer(GL_PIXEL_PACK_BUFFER, r->buf);
    glPixelStorei(GL_PACK_ALIGNMENT, 4);
    glPixelStorei(GL_PACK_ROW_LENGTH, (GLint)r->w);
    glGetTextureSubImage(t->name, 0, 0, 0, 0, (GLsizei)std::min(r->w, t->w), (GLsizei)std::min(r->h, t->h), 1, format, type,
                         (GLsizei)(r->w * r->h * 4), nullptr);
    glPixelStorei(GL_PACK_ROW_LENGTH, 0);
    glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
    r->fence = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
    glFlush();   // (so the fence is reached without waiting for more commands)
}

bool Gfx_MapReadback(GfxReadback* rb, const uint8_t*& data, uint32_t& pitch, bool wait)
{
    auto* r = static_cast<Readback*>(rb);
    using namespace glb;
    Current();
    if (!r->fence) return false;
    GLenum st = glClientWaitSync(r->fence, wait ? GL_SYNC_FLUSH_COMMANDS_BIT : 0, wait ? 1000000000ull : 0);   // (wait: up to 1 s)
    if (st != GL_ALREADY_SIGNALED && st != GL_CONDITION_SATISFIED) return false;
    data = (const uint8_t*)glMapNamedBufferRange(r->buf, 0, (GLsizeiptr)r->w * r->h * 4, GL_MAP_READ_BIT);
    if (!data) return false;
    r->mapped = true;
    pitch = r->w * 4;
    return true;
}

void Gfx_UnmapReadback(GfxReadback* rb)
{
    auto* r = static_cast<Readback*>(rb);
    using namespace glb;
    Current();
    if (r->mapped) glUnmapNamedBuffer(r->buf);
    r->mapped = false;
}

void Gfx_ReleaseReadback(GfxReadback* rb)
{
    auto* r = static_cast<Readback*>(rb);
    using namespace glb;
    Current();
    if (r->mapped) glUnmapNamedBuffer(r->buf);
    if (r->fence) glDeleteSync(r->fence);
    glDeleteBuffers(1, &r->buf);   // (the driver keeps it until a pending copy is done)
    delete r;
}

// ------------------------------------------------------------ shaders: HLSL -> DXBC -> SPIR-V
// The same DXBC as D3D11 and Vulkan: the shader cache's files are shared between them
// (native shaders aren't cached: GfxCaps::nativeCodeIsText)
const char* Gfx_ShaderTag(GfxStage stage)
{
    if (ShaderIsGlsl()) return stage == GfxStage::Vertex ? "glsl_vs" : "glsl_ps";
    return stage == GfxStage::Vertex ? "vs_5_0" : "ps_5_0";
}

bool Gfx_CompileShader(GfxStage stage, const std::string& source, const char* entry, std::vector<uint8_t>& code, std::string& error)
{
    if (Native_IsGlsl(source)) return Native_CompileGlsl(stage, source, false, code, error);
    return Vkd3d_CompileHLSL(stage, source, entry, code, error);
}

bool Gfx_ShaderCodeValid(GfxStage, const std::vector<uint8_t>& code) { return Native_IsCode(code) ? Native_CodeValid(code) : Vkd3d_DXBCValid(code); }

// DXBC -> SPIR-V for OpenGL (no OpenGL calls: worker threads make shaders too)
GfxShader* CreateShaderObject(GfxStage stage, std::vector<uint8_t>& code)
{
    using namespace glb;
    auto* sh = new GLShader();
    sh->stage = stage;
    if (Native_IsCode(code))   // (native_shader.h: the text; its bindings are shader_language.cpp's)
    {
        const NativeShaderHeader& header = Native_Header(code);
        const NativeShaderInterface& shape = header.shaderInterface;
        sh->glsl.assign((const char*)Native_Payload(code), header.payloadBytes);
        for (uint32_t element = 0; element < GfxVtx_Elements; element++)
        {
            if (!(shape.vertexInputs & (1u << element))) continue;
            VertexAttr a = AttrOfElement(element);
            a.location = element;
            sh->attrs.push_back(a);
        }
        for (uint32_t i = 0; i < 8; i++)
            if (shape.textures & (1u << i)) sh->textures.push_back({ i, i == 1 && (shape.textures & kNativeTexture1UsesSampler0) ? 0 : i, i });
        // the XF memory: t0 of a vertex shader, t8 of a pixel shader; no sampler
        if (shape.readsXf) sh->textures.push_back(stage == GfxStage::Vertex ? Combined{ 0, ~0u, kVertexUnitBase } : Combined{ 8, ~0u, 8 });
        return (GfxShader*)sh;
    }
    vkd3d_shader_code dxbc{ code.data(), code.size() };
    vkd3d_shader_visibility vis = stage == GfxStage::Vertex ? VKD3D_SHADER_VISIBILITY_VERTEX : VKD3D_SHADER_VISIBILITY_PIXEL;
    vkd3d_shader_compile_option options[] = { { VKD3D_SHADER_COMPILE_OPTION_API_VERSION, VKD3D_SHADER_API_VERSION_1_19 } };
    // which textures it reads with which samplers (each pair a combined sampler of its own)
    {
        vkd3d_shader_scan_combined_resource_sampler_info combined{};
        combined.type = VKD3D_SHADER_STRUCTURE_TYPE_SCAN_COMBINED_RESOURCE_SAMPLER_INFO;
        vkd3d_shader_compile_info info{};
        info.type = VKD3D_SHADER_STRUCTURE_TYPE_COMPILE_INFO;
        info.next = &combined;
        info.source = dxbc;
        info.source_type = VKD3D_SHADER_SOURCE_DXBC_TPF;
        info.options = options;
        info.option_count = 1;
        info.log_level = VKD3D_SHADER_LOG_NONE;
        char* messages = nullptr;
        int ret = vkd3d_shader_scan(&info, &messages);
        vkd3d_shader_free_messages(messages);
        if (ret < 0)
        {
            LOG_ERROR("OpenGL: cannot read the shader's textures ({})", ret);
            delete sh;
            return nullptr;
        }
        GLuint unit = stage == GfxStage::Vertex ? kVertexUnitBase : 0;
        for (unsigned i = 0; i < combined.combined_sampler_count; i++)
        {
            const auto& c = combined.combined_samplers[i];
            sh->textures.push_back({ c.resource_index, c.sampler_index, unit++ });
        }
        vkd3d_shader_free_scan_combined_resource_sampler_info(&combined);
    }
    // vertex shaders: which HostVertex element each input register (= SPIR-V location) reads
    if (stage == GfxStage::Vertex)
    {
        vkd3d_shader_signature sig{};
        char* messages = nullptr;
        if (vkd3d_shader_parse_input_signature(&dxbc, &sig, &messages) >= 0)
        {
            for (unsigned i = 0; i < sig.element_count; i++)
            {
                const vkd3d_shader_signature_element& e = sig.elements[i];
                if (e.sysval_semantic != VKD3D_SHADER_SV_NONE) continue;   // SV_VertexID
                VertexAttr a;
                if (!HostVertexElement(e.semantic_name, e.semantic_index, a))
                {
                    LOG_ERROR("OpenGL: vertex input {}{} isn't in HostVertex", e.semantic_name, e.semantic_index);
                    continue;
                }
                a.location = e.register_index;
                sh->attrs.push_back(a);
            }
            vkd3d_shader_free_shader_signature(&sig);
        }
        vkd3d_shader_free_messages(messages);
    }
    // the bindings: b0 on uniform block 0 (vertex) or 1 (pixel), the textures on their units
    vkd3d_shader_resource_binding cbv{};
    cbv.type = VKD3D_SHADER_DESCRIPTOR_TYPE_CBV;
    cbv.register_index = 0;
    cbv.shader_visibility = vis;
    cbv.flags = VKD3D_SHADER_BINDING_FLAG_BUFFER;
    cbv.binding = { 0, stage == GfxStage::Vertex ? 0u : 1u, 1 };
    std::vector<vkd3d_shader_combined_resource_sampler> samplers;
    for (const Combined& c : sh->textures)
    {
        vkd3d_shader_combined_resource_sampler s{};
        s.resource_index = c.resource;
        s.sampler_index = c.sampler;
        s.shader_visibility = vis;
        // (the vertex shaders' texture is the XF memory, a buffer; the pixel shaders' are images,
        // but for t8, the XF memory for per-pixel lighting)
        s.flags = stage == GfxStage::Vertex || c.resource == 8 ? VKD3D_SHADER_BINDING_FLAG_BUFFER : VKD3D_SHADER_BINDING_FLAG_IMAGE;
        s.binding = { 0, c.unit, 1 };
        samplers.push_back(s);
    }
    vkd3d_shader_spirv_target_info target{};
    target.type = VKD3D_SHADER_STRUCTURE_TYPE_SPIRV_TARGET_INFO;
    target.environment = VKD3D_SHADER_SPIRV_ENVIRONMENT_OPENGL_4_5;
    target.dual_source_blending = stage == GfxStage::Pixel;   // SV_Target1: the second blend source
    vkd3d_shader_interface_info iface{};
    iface.type = VKD3D_SHADER_STRUCTURE_TYPE_INTERFACE_INFO;
    iface.next = &target;
    iface.bindings = &cbv;
    iface.binding_count = 1;
    iface.combined_samplers = samplers.data();
    iface.combined_sampler_count = (unsigned)samplers.size();
    vkd3d_shader_compile_info info{};
    info.type = VKD3D_SHADER_STRUCTURE_TYPE_COMPILE_INFO;
    info.next = &iface;
    info.source = dxbc;
    info.source_type = VKD3D_SHADER_SOURCE_DXBC_TPF;
    info.target_type = VKD3D_SHADER_TARGET_SPIRV_BINARY;
    info.options = options;
    info.option_count = 1;
    info.log_level = VKD3D_SHADER_LOG_WARNING;
    vkd3d_shader_code spirv{};
    char* messages = nullptr;
    int ret = vkd3d_shader_compile(&info, &spirv, &messages);
    if (ret < 0)
    {
        static std::atomic<int> n{ 0 };
        if (n++ < 20) LOG_ERROR("OpenGL: DXBC -> SPIR-V failed ({}): {}", ret, messages ? messages : "");
        vkd3d_shader_free_messages(messages);
        delete sh;
        return nullptr;
    }
    vkd3d_shader_free_messages(messages);
    sh->spirv.assign((const uint8_t*)spirv.code, (const uint8_t*)spirv.code + spirv.size);
    vkd3d_shader_free_shader_code(&spirv);
    return (GfxShader*)sh;
}

// The shader, and its program queued for the shader workers at once (if there are any), so it is
// usually made before the first draw that needs it
GfxShader* Gfx_CreateShader(GfxStage stage, std::vector<uint8_t>& code)
{
    GfxShader* sh = CreateShaderObject(stage, code);
    glb::QueueProgram((glb::GLShader*)sh, glb::BuildTier::Normal);
    return sh;
}

// ------------------------------------------------------------ drawing
void Gfx_SetRenderTarget(GfxTexture* color, GfxTexture* depth)
{
    using namespace glb;
    GLTex* c = color ? G(color) : nullptr;
    GLTex* z = depth ? G(depth) : nullptr;
    if (c == s_color && z == s_depth) return;
    s_color = c;
    s_depth = z;
    s_targetDirty = true;
}

void Gfx_SetViewport(float x, float y, float w, float h)
{
    using namespace glb;
    float v[4] = { x, y, w, h };
    if (memcmp(v, s_viewport, sizeof(v)) == 0) return;
    memcpy(s_viewport, v, sizeof(v));
    s_viewportDirty = true;
}

void Gfx_SetScissor(int x0, int y0, int x1, int y1)
{
    using namespace glb;
    int r[4] = { std::max(0, x0), std::max(0, y0), x1, y1 };
    if (memcmp(r, s_scissor, sizeof(r)) == 0) return;
    memcpy(s_scissor, r, sizeof(r));
    s_scissorDirty = true;
}

void Gfx_SetXFMemory(const void* xf, uint32_t bytes)
{
    using namespace glb;
    memcpy(s_xf, xf, std::min<size_t>(bytes, sizeof(s_xf)));
    s_xfDirty = true;
}

static void DrawIndexedNow(const GfxDraw& d, const void* vertices, uint32_t vbytes, uint32_t stride, const uint32_t* indices,
                           uint32_t count)
{
    using namespace glb;
    if (!d.vs || !d.ps || (!s_color && !s_depth) || !count) return;
    Reserve((GLsizeiptr)vbytes + (GLsizeiptr)count * 4 + ConstantBytes(d.vsConstantsSize) + ConstantBytes(d.psConstantsSize));
    if (!BindDrawState(d, false)) return;
    GLintptr vat = Stream(vertices, vbytes, 16);
    GLintptr iat = Stream(indices, (GLsizeiptr)count * 4, 4);
    glVertexArrayVertexBuffer(s_vao, 0, s_stream, vat, (GLsizei)stride);
    glDrawElements(d.topology == GfxTopology::Lines ? GL_LINES : d.topology == GfxTopology::Points ? GL_POINTS : GL_TRIANGLES,
                   (GLsizei)count, GL_UNSIGNED_INT, (const void*)iat);
}

void Gfx_DrawIndexed(const GfxDraw& d, const void* vertices, uint32_t vbytes, uint32_t stride, const uint32_t* indices, uint32_t count)
{
    using namespace glb;
    Current();
    // counted: a GL_SAMPLES_PASSED query around the draw (Dolphin's OGL PerfQuery), begun and
    // ended even when nothing is drawn, so its result (0) always comes
    const GLuint q = d.query ? static_cast<GLQuery*>(d.query)->id : 0;
    if (q) glBeginQuery(GL_SAMPLES_PASSED, q);
    DrawIndexedNow(d, vertices, vbytes, stride, indices, count);
    if (q) glEndQuery(GL_SAMPLES_PASSED);
}

void Gfx_DrawQuad(const GfxDraw& d)
{
    using namespace glb;
    if (!d.vs || !d.ps || (!s_color && !s_depth)) return;
    Current();
    Reserve(2 * (GLsizeiptr)ConstantBytes(d.vsConstantsSize));
    if (!BindDrawState(d, true)) return;
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
}

void Gfx_Present(GfxTexture* tex, float u0, float v0, float u1, float v1, int scale)
{
    using namespace glb;
    Current();
    DeleteDead();
#ifdef _WIN32
    if (s_hub && PresentToHub(tex, u0, v0, u1, v1, scale))
    {
        glEnable(GL_SCISSOR_TEST);
        s_color = s_depth = nullptr;
        s_targetDirty = true;
        s_applied.valid = false;
        return;
    }
#endif
    int winW = 0, winH = 0;
    Window_ClientSize(winW, winH);
    if (s_swapVsync != g_videoConfig.vsync)
    {
        s_swapVsync = g_videoConfig.vsync;
        Window_GLSetSwapInterval(s_swapVsync ? 1 : 0);
    }
    // the window's framebuffer: black, then the picture in its place (flipped: its first row
    // is at the bottom)
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, 0);
    glDisable(GL_SCISSOR_TEST);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glClearColor(0, 0, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    if (tex && winW > 0 && winH > 0)
    {
        GLTex* t = G(tex);
        int texW = (int)(t->w * (u1 - u0)), texH = (int)(t->h * (v1 - v0));
        VideoRect place = Video_PlacePicture(texW, texH, scale, u0, v0, u1, v1, (float)winW, (float)winH);
        GLint dx0 = (GLint)std::lround(place.x), dx1 = (GLint)std::lround(place.x + place.w);
        GLint dyTop = winH - (GLint)std::lround(place.y), dyBottom = winH - (GLint)std::lround(place.y + place.h);
        if (dx1 > dx0 && dyTop > dyBottom)
            glBlitNamedFramebuffer(Framebuffer(t->name, 0), 0, (GLint)std::lround(u0 * t->w), (GLint)std::lround(v0 * t->h),
                                   (GLint)std::lround(u1 * t->w), (GLint)std::lround(v1 * t->h), dx0, dyTop, dx1, dyBottom,
                                   GL_COLOR_BUFFER_BIT, GL_LINEAR);
    }
    DrawOverlay(winW, winH, false);
    Window_GLSwap();
    glEnable(GL_SCISSOR_TEST);
    // (the next draws set their target and state again, as after the other backends' present)
    s_color = s_depth = nullptr;
    s_targetDirty = true;
    s_applied.valid = false;
}

bool Video_Init()
{
    using namespace glb;
    Platform_LogHost();
    Window_UseOpenGL();
    const bool windowCreated =
        Window_Create(g_videoConfig.windowWidth, g_videoConfig.windowHeight, g_videoConfig.fullscreen);
    if (!windowCreated) return false;
    if (!CreateContext()) return false;
#ifdef RECOMP_HAS_OVERLAY
    // in-game notices (ui/overlay.h): ImGui's OpenGL renderer, GLSL 4.10 core (this context
    // is current here; its objects are made at the first frame, on the drawing thread)
    if (Overlay_Begin(Window_Handle()) && ImGui_ImplOpenGL3_Init("#version 410 core")) Overlay_SetReady();
#endif
#ifdef _WIN32
    // inside the hub's window: its shared textures, no buffer swaps (PresentToHub); a driver
    // that can't take them plays in a window of its own
    if (Embed_Active())
    {
        // (test aid RECOMP_EMBED_OWN_WINDOW=1: as a driver that can't, the game's own window instead)
        const char* own = getenv("RECOMP_EMBED_OWN_WINDOW");
        s_hub = !(own && *own == '1') && HubUsable();
        if (!s_hub)
        {
            LOG_INFO("OpenGL: this driver can't draw into the hub's shared textures (no WGL_NV_DX_interop2)");
            Embed_Leave();
        }
    }
#endif
    return true;
}

bool Gfx_Init()
{
    using namespace glb;
    Current();
    glCreateVertexArrays(1, &s_vao);
    glBindVertexArray(s_vao);
    glCreateBuffers(1, &s_stream);
    // the stream buffer mapped once for good (Reserve); if the driver won't, written as before
    const GLbitfield mapFlags = GL_MAP_WRITE_BIT | GL_MAP_PERSISTENT_BIT | GL_MAP_COHERENT_BIT;
    glNamedBufferStorage(s_stream, kStreamSize, nullptr, mapFlags);
    if (glGetError() == GL_NO_ERROR)
        s_streamMap = (uint8_t*)glMapNamedBufferRange(s_stream, 0, kStreamSize, mapFlags);
    if (!s_streamMap)
    {
        LOG_WARN("OpenGL: the stream buffer can't stay mapped: written with glNamedBufferSubData");
        glDeleteBuffers(1, &s_stream);   // (storage made with glNamedBufferStorage is immutable)
        glCreateBuffers(1, &s_stream);
        glNamedBufferData(s_stream, kStreamSize, nullptr, GL_STREAM_DRAW);
        glGetError();
    }
    glVertexArrayElementBuffer(s_vao, s_stream);
    glCreateProgramPipelines(1, &s_pipeline);
    glBindProgramPipeline(s_pipeline);
    // XF memory: zeros until the game sets it
    memset(s_xf, 0, sizeof(s_xf));
    glCreateBuffers(1, &s_xfBuf);
    glNamedBufferData(s_xfBuf, sizeof(s_xf), s_xf, GL_STREAM_DRAW);
    glCreateTextures(GL_TEXTURE_BUFFER, 1, &s_xfTex);
    glTextureBuffer(s_xfTex, GL_R32F, s_xfBuf);
    s_xfDirty = false;
    // a white 1x1 texture for unused slots
    uint32_t white = 0xFFFFFFFF;
    const void* lv[1] = { &white };
    s_dummy = G(gfx_gl::Gfx_CreateTexture(1, 1, 1, GfxFormat::RGBA8, 0, lv));
    GLenum err = glGetError();
    if (err != GL_NO_ERROR) LOG_WARN("OpenGL: error {:x} while starting", err);
    // the programs' worker threads (this thread has the main context current)
    StartShaderWorkers();
    return s_dummy != nullptr;
}

// Whether this computer can draw with OpenGL (gfx.h's GfxBackend::probe): the version and
// SPIR-V shaders CreateContext asks for, from a context of its own (Window_GLProbe)
bool Probe(std::string& why)
{
    // (without native shaders they go through vkd3d-shader: Windows loads it, gx/vkd3d_util.h)
    if (!NativeShadersWanted() && !Vkd3d_Load(why)) return false;
    GLProbe p = Window_GLProbe();
    std::string version = std::to_string(p.major) + "." + std::to_string(p.minor);
    if (!p.context) why = "no OpenGL 4.5 core context";
    else if (p.major < 4 || (p.major == 4 && p.minor < 5)) why = p.renderer + ": OpenGL " + version + ", 4.5 is needed";
    else if (!p.spirv) why = p.renderer + ": OpenGL " + version + " without SPIR-V shaders (4.6 or ARB_gl_spirv)";
    else
    {
        why = p.renderer + ", OpenGL " + version;
        return true;
    }
    return false;
}

}   // namespace gfx_gl

GFX_BACKEND_TABLE(gfx_gl, "opengl", "OpenGL", gfx_gl::Probe);
