// SPDX-License-Identifier: GPL-3.0-or-later
// Our own versions of the small shaders of two libraries that most Vita homebrew draws with, written from their sources:
//   vita2d (MIT, Copyright (c) 2015 Sergi Granell):             libvita2d/shader/*.cg
//   SDL 2 and 3 (zlib licence, Copyright (C) 1997-2026 Sam Lantinga): src/render/vitagxm/shader_src/*.cg
// vita_known.cpp says which finished file is which of these. tools/vita/known_shaders.py makes known_shaders.inc from this file, once for each
// NAME below. What goes in and out is what vita_shader.h says.
//
// A matrix lies in the uniforms row by row: (vector times matrix) is the sum of its four rows, each times one component of the vector.
//
// One difference from SDL's sources: they write (x, y, 1, 0.5) into the matrix. With SDL's own matrix that puts everything at twice its place, three
// quarters of every picture off the screen, which is not what programs drawn with these files look like (Ball Hunter's bar and ball, for one). With
// (x, y, 1, 1) the matrix gives exactly the screen's places and a depth of 0, so that is what stands here. Depth is kept within what Vulkan takes, too.
#version 450
#ifdef VERTEX
layout(push_constant) uniform Place { vec4 scale, add; } place;     // from the console's place on the screen to Vulkan's
layout(std430, set = 0, binding = 0) readonly buffer Uniforms { vec4 row[]; } uniforms;
layout(location = 0) in vec4 aPosition;
layout(location = 1) in vec4 aSecond;
layout(location = 2) in vec4 aThird;
layout(location = 0) out vec4 vColor;
layout(location = 1) out vec2 vTexcoord;
vec4 Times(vec4 v) { return v.x * uniforms.row[0] + v.y * uniforms.row[1] + v.z * uniforms.row[2] + v.w * uniforms.row[3]; }
void main()
{
    vColor = vec4(0);
    vTexcoord = vec2(0);
    vec4 p;
#if defined(CLEAR_V)            // both: clear_v.cg
    p = vec4(aPosition.xy, 1, 1);
#elif defined(COLOR3_V)         // vita2d: color_v.cg
    p = Times(vec4(aPosition.xyz, 1));
    vColor = aSecond;
#elif defined(TEXTURE3_V)       // vita2d: texture_v.cg
    p = Times(vec4(aPosition.xyz, 1));
    vTexcoord = aSecond.xy;
#elif defined(COLOR2_V)         // SDL: color_v.cg
    p = Times(vec4(aPosition.xy, 1, 1));
    vColor = aSecond;
#elif defined(TEXTURE2_V)       // SDL: texture_v.cg
    p = Times(vec4(aPosition.xy, 1, 1));
    vTexcoord = aSecond.xy;
    vColor = aThird;
#endif
    vec3 at = p.xyz * place.scale.xyz + p.w * place.add.xyz;
    gl_Position = vec4(at.xy, clamp(at.z, 0, p.w), p.w);
    gl_PointSize = 1;
}
#else
layout(std430, set = 0, binding = 1) readonly buffer Uniforms { vec4 row[]; } uniforms;
layout(set = 1, binding = 0) uniform sampler2D tex;
layout(location = 0) in vec4 vColor;
layout(location = 1) in vec2 vTexcoord;
layout(location = 0) out vec4 color;
void main()
{
#if defined(BLACK_F)            // vita2d's first version: clear_f.cg
    color = vec4(0);
#elif defined(CLEAR_F)          // both: clear_f.cg
    color = uniforms.row[0];
#elif defined(COLOR_F)          // both: color_f.cg
    color = vColor;
#elif defined(TEXTURE_F)        // vita2d: texture_f.cg
    color = texture(tex, vTexcoord);
#elif defined(TINT_F)           // vita2d: texture_tint_f.cg
    color = texture(tex, vTexcoord) * uniforms.row[0];
#elif defined(TEXTURE_COLOR_F)  // SDL: texture_f.cg
    color = texture(tex, vTexcoord) * vColor;
#endif
}
#endif
