#version 450
// SPDX-License-Identifier: MIT (cores/xbox/LICENSE)
// The pixel uber shader: the NV2A's four texture stages, eight register-combiner stages and final
// combiner, read from the registers as data (as xboxrecomp's nv2a_combiner.c and rc_stage_fetch do
// on the processor, which this follows: MIT). Any combiner set-up draws at once, nothing to compile.
layout(constant_id = 0) const bool LINEAR_COLOUR = false; // colours linear on the screen, as xboxrecomp 0.18.0 draws them
layout(constant_id = 1) const bool ALPHA_TEST = true;     // false: no pixel is ever dropped here, so depth is tested first

layout(std140, set = 0, binding = 4) uniform Pixel {
    uvec4 icw[8];        // colour in, alpha in, colour out, alpha out, per stage
    vec4 c0[8], c1[8];   // the stages' two constants
    vec4 fc0, fc1;       // the final combiner's
    vec4 fogColour;
    uvec4 fin;           // final combiner words 0 and 1, control, stage program
    uvec4 alpha;         // test on, function, reference, -
    uvec4 clip;          // clip plane mode, combiners in use, stage 0 textured, -
    uvec4 border;        // per stage: 1 cube, 2 valid, 4 with mip levels
    uvec4 dots;          // dot-product stages: how colours are mapped, which stage they come from
    vec4 dotScale[4];    // what their results are multiplied by (texels to 0..1; part of an image)
} p;
layout(set = 1, binding = 0) uniform sampler2D tex2[4];
layout(set = 1, binding = 1) uniform samplerCube texC[4];

layout(location = 0) in vec4 iD0;
layout(location = 1) in vec4 iD1;
layout(location = 2) in vec4 iT[4];
layout(location = 6) in float iFog;
layout(location = 7) noperspective in vec4 iL0;
layout(location = 8) noperspective in vec4 iL1;
layout(location = 9) noperspective in float iLFog;
layout(location = 0) out vec4 oColour;

vec4 R[16];

float mapIn(float x, uint b)
{
    float q = max(x, 0.0);
    switch ((b >> 5) & 7u) {
    case 0u: return q;
    case 1u: return 1.0 - clamp(x, 0.0, 1.0);
    case 2u: return 2.0 * q - 1.0;
    case 3u: return -2.0 * q + 1.0;
    case 4u: return q - 0.5;
    case 5u: return -q + 0.5;
    case 6u: return x;
    }
    return -x;
}
vec3 rgb(uint b)
{
    vec4 r = R[b & 15u];
    vec3 v = (b & 16u) != 0u ? r.aaa : r.rgb;
    return vec3(mapIn(v.r, b), mapIn(v.g, b), mapIn(v.b, b));
}
float alp(uint b)
{
    vec4 r = R[b & 15u];
    return mapIn((b & 16u) != 0u ? r.a : r.b, b);
}
vec3 out3(vec3 x, uint m)
{
    switch (m) {
    case 0x08u: x = x - 0.5; break;
    case 0x10u: x = x * 2.0; break;
    case 0x18u: x = (x - 0.5) * 2.0; break;
    case 0x20u: x = x * 4.0; break;
    case 0x30u: x = x * 0.5; break;
    }
    return clamp(x, -1.0, 1.0);
}

vec4 sample2(int st, vec2 uv)
{
    // (texture() only where there are levels: elsewhere level 0, wherever the coordinate jumps)
    bool m = (p.border[st] & 4u) != 0u;
    switch (st) {
    case 0: return m ? texture(tex2[0], uv) : textureLod(tex2[0], uv, 0.0);
    case 1: return m ? texture(tex2[1], uv) : textureLod(tex2[1], uv, 0.0);
    case 2: return m ? texture(tex2[2], uv) : textureLod(tex2[2], uv, 0.0);
    }
    return m ? texture(tex2[3], uv) : textureLod(tex2[3], uv, 0.0);
}
vec4 sampleC(int st, vec3 v)
{
    bool m = (p.border[st] & 4u) != 0u;
    switch (st) {
    case 0: return m ? texture(texC[0], v) : textureLod(texC[0], v, 0.0);
    case 1: return m ? texture(texC[1], v) : textureLod(texC[1], v, 0.0);
    case 2: return m ? texture(texC[2], v) : textureLod(texC[2], v, 0.0);
    }
    return m ? texture(texC[3], v) : textureLod(texC[3], v, 0.0);
}

// What a dot-product stage multiplies with its coordinates (rc_stage_dot of the toolkit's patch 0027)
float dotOf(int st, vec4 c)
{
    uint from = st == 3 ? (p.dots.y >> 20) & 3u : st == 2 ? (p.dots.y >> 16) & 1u : 0u;
    uint map = st == 0 ? 0u : (p.dots.x >> ((st - 1) * 4)) & 15u;
    vec3 v = R[8u + from].rgb;
    if (map == 1u) v = (v * 255.0 - 128.0) / 127.0;
    else if (map == 2u) v = v * 2.0 - 1.0;
    return dot(c.xyz, v);
}
float lastDot;

vec4 stage(int st, vec4 c)
{
    uint mode = (p.fin.w >> (st * 5)) & 31u;
    bool cube = (p.border[st] & 1u) != 0u, valid = (p.border[st] & 2u) != 0u;
    switch (mode) {
    case 0u: return vec4(0, 0, 0, 1);
    case 1u: case 2u: return valid ? sample2(st, c.xy / (c.w != 0.0 ? c.w : 1.0)) : vec4(1);
    case 3u: return !valid ? vec4(1) : cube ? sampleC(st, c.xyz) : sample2(st, c.xy);
    case 4u: return clamp(c, 0.0, 1.0);
    case 17u: lastDot = dotOf(st, c); return vec4(0);
    case 9u: {
        vec2 at = vec2(lastDot, dotOf(st, c));
        lastDot = at.y;
        return valid ? sample2(st, at * p.dotScale[st].xy) : vec4(1);
    }
    case 5u:
        for (int j = 0; j < 4; j++) {
            bool ge = ((p.clip.x >> (st * 4 + j)) & 1u) != 0u;
            if (ge ? c[j] >= 0.0 : c[j] < 0.0) discard;
        }
    }
    return vec4(0);
}

void main()
{
    vec4 d0 = LINEAR_COLOUR ? iL0 : iD0, d1 = LINEAR_COLOUR ? iL1 : iD1;
    float fog = LINEAR_COLOUR ? iLFog : iFog;
    vec4 o;
    if (p.clip.y == 0u) { // before a game sets the combiners up: texture 0 times the colour
        o = d0;
        if (p.clip.z != 0u) o *= sample2(0, iT[0].xy);
    } else {
        uint n = min(p.fin.z & 0xFFu, 8u), flags = p.fin.z >> 8;
        for (int i = 0; i < 16; i++) R[i] = vec4(0);
        lastDot = 0.0;
        R[3] = vec4(p.fogColour.rgb, fog);
        R[4] = d0;
        R[5] = d1;
        for (int i = 0; i < 4; i++) R[8 + i] = stage(i, iT[i]);
        R[12].a = (p.fin.w & 31u) != 0u ? R[8].a : 1.0;
        for (uint s = 0u; s < n; s++) {
            uvec4 w = p.icw[s];
            uint fl = w.z >> 12, afl = w.w >> 12;
            R[1] = p.c0[(flags & 0x10u) != 0u ? s : 0u];
            R[2] = p.c1[(flags & 0x100u) != 0u ? s : 0u];
            bool cdSide = (flags & 1u) != 0u ? R[12].a >= 0.5 : (int(R[12].a * 255.0) & 1) != 0;
            vec3 A = rgb(w.x >> 24), B = rgb(w.x >> 16), C = rgb(w.x >> 8), D = rgb(w.x);
            float aA = alp(w.y >> 24), aB = alp(w.y >> 16), aC = alp(w.y >> 8), aD = alp(w.y);
            vec3 pab = (fl & 2u) != 0u ? vec3(dot(A, B)) : A * B;
            vec3 pcd = (fl & 1u) != 0u ? vec3(dot(C, D)) : C * D;
            vec3 sum = (fl & 4u) != 0u ? (cdSide ? pcd : pab) : pab + pcd;
            vec3 a3 = vec3(aA * aB, aC * aD, 0.0);
            a3.z = (afl & 4u) != 0u ? (cdSide ? a3.y : a3.x) : a3.x + a3.y;
            pab = out3(pab, fl & 0x38u); pcd = out3(pcd, fl & 0x38u); sum = out3(sum, fl & 0x38u);
            a3 = out3(a3, afl & 0x38u);
            uint t = (w.z >> 4) & 15u;
            if (t != 0u) { R[t].rgb = pab; if ((fl & 0x80u) != 0u) R[t].a = pab.b; }
            t = w.z & 15u;
            if (t != 0u) { R[t].rgb = pcd; if ((fl & 0x40u) != 0u) R[t].a = pcd.b; }
            t = (w.z >> 8) & 15u;
            if (t != 0u) R[t].rgb = sum;
            t = (w.w >> 4) & 15u; if (t != 0u) R[t].a = a3.x;
            t = w.w & 15u;        if (t != 0u) R[t].a = a3.y;
            t = (w.w >> 8) & 15u; if (t != 0u) R[t].a = a3.z;
        }
        if ((p.fin.x | p.fin.y) != 0u) {
            uint f0 = p.fin.x, f1 = p.fin.y;
            R[1] = p.fc0; R[2] = p.fc1;
            vec3 a = (f1 & 0x40u) != 0u ? 1.0 - R[5].rgb : R[5].rgb;
            vec3 b = (f1 & 0x20u) != 0u ? 1.0 - R[12].rgb : R[12].rgb;
            R[14] = vec4((f1 & 0x80u) != 0u ? clamp(a + b, 0.0, 1.0) : a + b, 0.0);
            R[15] = vec4(rgb(f1 >> 24) * rgb(f1 >> 16), 0.0);
            vec3 A = rgb(f0 >> 24);
            o.rgb = rgb(f0) + rgb(f0 >> 8) * (1.0 - A) + rgb(f0 >> 16) * A;
            o.a = alp(f1 >> 8);
        } else o = R[12];
    }
    o = clamp(o, 0.0, 1.0);
    if (ALPHA_TEST && p.alpha.x != 0u) {
        int v = int(o.a * 255.0 + 0.5), r = int(p.alpha.z & 0xFFu);
        bool keep = true;
        switch (p.alpha.y) {
        case 0x200u: keep = false; break;
        case 0x201u: keep = v < r; break;
        case 0x202u: keep = v == r; break;
        case 0x203u: keep = v <= r; break;
        case 0x204u: keep = v > r; break;
        case 0x205u: keep = v != r; break;
        case 0x206u: keep = v >= r; break;
        }
        if (!keep) discard;
    }
    oColour = o;
}
