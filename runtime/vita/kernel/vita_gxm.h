// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// What the console's graphics library (GXM) keeps between calls, without the drawing itself: contexts, render targets, memory the graphics
// processor may use, scenes on their way, pictures on their way to the screen.
//
// Two workers besides the program:
//   the graphics processor  takes finished scenes in their order. A scene that has a sync object waits until the screen has let go of its buffer. Each
//                           takes it some time (SceneTime); the kernel's alarm (VitaKernel::At) tells when it is through. A program too far ahead waits (kMostScenes)
//   the display queue       takes pictures in their order. Each waits until its buffer is drawn, then a thread of the system's runs the program's
//                           own function for it, which gives the picture to the screen and waits for the beat
// A sync object is a line of numbered events (`given`) and how many of them have happened (`done`): "drawn" and "shown" take turns on it.
// (That model is Vita3K's, as modules/SceGxm/SceGxm.cpp uses it, 187b09e, GPL-2.0-or-later; the code is ours.)
// Go() lets both do whatever can be done. It is called whenever something was given or has happened, so the order depends on nothing but the program.
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <vector>

#include "vita_kernel.h"

namespace vita
{
struct VitaGraphics
{
    static constexpr uint32_t kNotifications = 512, kDriver = 0x40000, kHandles = 0x4000;       // our block: the program's notification words, callback data, handles
    // So many scenes may be on their way before sceGxmEndScene waits. The console's own number isn't known to us, but it has one: its buffers for commands are
    // finite. Without any, a program that gives scenes faster than they are drawn and waits for nothing gets further ahead of its picture for ever. 64 is
    // four pictures of 16 whole screens, and 16 are all that fit between two beats of the screen (SceneTime): a program that keeps up with whole
    // screens never meets it, and one that doesn't is at most four beats ahead
    static constexpr size_t kMostScenes = 64;

    struct Sync { uint64_t given = 0, done = 0, shown = 0; };       // shown: the last event of a display queue on it
    struct Notification { uint32_t address = 0, value = 0; };
    struct Target { uint16_t width = 0, height = 0; int block = -1; uint32_t samples = 0; };       // samples: SceGxmMultisampleMode (0 one a pixel, 1 two, 2 four)
    // How the program wants things drawn; what each number means is in VitaSDK's gxm.h. 0: vertex programs and front sides, 1: fragment programs and back sides
    struct State
    {
        uint32_t program[2] = {};                       // handles of what the shader patcher made
        uint32_t streams[16] = {}, textures[2][16][4] = {}, buffers[2][14] = {}, uniforms[2] = {};       // uniforms: the default uniform buffer
        uint32_t depthFunc[2] = {0x00C00000, 0x00C00000}, depthWrite[2] = {}, fragments[2] = {}, polygons[2] = {}, stencilRef[2] = {}, lineWidth[2] = {1, 1}, lastPixel[2] = {};
        struct Stencil { uint32_t func = 0x0E000000, fail = 0, depthFail = 0, pass = 0, compare = 0xFF, write = 0xFF; } stencil[2];
        int depthBias[2][2] = {};
        uint32_t twoSided = 0, cull = 0, viewportOff = 0, wBuffer = 0, wClampOn = 0;
        float wClamp = 1e-5f, viewport[6] = {};         // offset and scale of x, y and z
        uint32_t clip[5] = {};                          // mode, smallest x and y, largest x and y
    };
    struct Draw
    {
        State state;
        uint32_t shape = 0, indexFormat = 0, indices = 0, count = 0, instances = 1, firstVertex = 0;
        std::vector<uint32_t> uniforms[2];              // the default uniform buffers as they were: the program may write over them before the scene's turn
    };
    struct Program                                      // made by the shader patcher
    {
        bool fragment = false, maskOnly = false;
        uint32_t code = 0;                              // the shader's address (a GXP program)
        std::vector<uint32_t> attributes, streams;      // of a vertex program: SceGxmVertexAttribute (two words each) and SceGxmVertexStream
        uint32_t output = 0, samples = 0, blend = 0, vertexCode = 0;
        bool blends = false;
        int uses = 1;
        bool Same(const Program& o) const { return fragment == o.fragment && maskOnly == o.maskOnly && code == o.code && attributes == o.attributes && streams == o.streams && output == o.output && samples == o.samples && blend == o.blend && blends == o.blends && vertexCode == o.vertexCode; }
    };
    struct Patcher { uint32_t userData = 0; std::map<uint32_t, uint32_t> registered; std::map<uint32_t, Program> programs; };       // by handle
    struct Scene
    {
        std::vector<Draw> draws;
        uint32_t target = 0, sync = 0;
        uint64_t after = 0, mark = 0;                   // goes when so many events of its sync object have happened, and is this one itself
        bool color = false, depth = false;
        uint32_t colorSurface[12] = {}, depthSurface[5] = {};       // as they were at its beginning
        uint32_t xMost = 0, yMost = 0;
        uint64_t pixels = 0;                            // of its valid region; samples: a pixel, as its target has them (SceGxmMultisampleMode)
        uint32_t samples = 0;
        Notification vertex, fragment;
    };
    struct Working { uint32_t sync = 0; uint64_t mark = 0, until = 0; Notification vertex, fragment; };        // a scene until its time is over
    struct Context { bool inScene = false; Scene scene; State state; uint32_t ring[2] = {}, ringSize[2] = {}, ringUsed[2] = {}; };        // rings: for the default uniform buffers
    struct Shown { uint32_t before = 0, next = 0; uint64_t beforeAt = 0, nextAt = 0; uint32_t data = 0; };
    struct Mapped { uint32_t size = 0, attributes = 0, offset = 0; };

    std::function<void(const Scene&)> draw;             // the renderer. Null: scenes come and go without a picture

    bool on = false;
    uint32_t driver = 0;                                // address of our block
    std::map<uint32_t, uint32_t> freeHandles;           // (address -> unused)
    // A destroyed sync object's handle is given out again only when nothing on its way names it any more: else the old scene's or picture's events
    // would count on the new object (review of #148). held: how many pictures that wait for a place in the display queue name it
    std::map<uint32_t, uint32_t> released, held;        // (address -> unused; address -> count)
    uint32_t nextHandle = 0;
    std::map<uint32_t, Sync> syncs;                     // by the address the program knows them by, like the next two
    std::map<uint32_t, Target> targets;
    std::map<uint32_t, Context> contexts;
    std::map<uint32_t, Patcher> patchers;
    const Program* FindProgram(uint32_t handle) const;
    uint32_t NewHandle();                               // 0: no more
    std::map<uint32_t, Mapped> mapped[3];               // memory, code of vertex programs, code of fragment programs
    std::deque<Scene> scenes;
    std::deque<Working> working;
    uint64_t busyUntil = 0;                             // the graphics processor, with all it has begun
    bool Idle() const { return scenes.empty() && working.empty(); }
    uint64_t scenesDrawn = 0, picturesGiven = 0;

    int thread = 0, moment = 0;                         // of the display queue; what waiting threads look at
    uint32_t most = 0, dataSize = 0, slot = 0;
    std::deque<Shown> queue;
    bool showing = false;                               // the first one's function runs

    void Go(VitaKernel& k);
    void Finish(VitaKernel& k);
    uint64_t SceneTime(const Scene& s) const;
    bool Named(uint32_t sync) const;                    // does a scene, a picture or a waiting picture still name it?
    void GiveBack();                                    // released handles that nobody names any more go back to freeHandles
    void Happened(uint32_t sync, uint64_t event);
    bool Has(uint32_t sync, uint64_t event) const;
};
}   // namespace vita
