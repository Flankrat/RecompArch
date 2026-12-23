#version 450
// SPDX-License-Identifier: MIT (cores/xbox/LICENSE)
// The vertex uber shader: runs the vertex program a game uploaded to the NV2A, whatever it is, by
// reading the program's instructions as data (as xboxrecomp's nv2a_vsh_interp.c does on the
// processor, which this follows rule by rule: MIT). So a program never seen before draws at once,
// with nothing to compile. It also reads the game's vertices itself, in their own formats.

layout(std430, set = 0, binding = 0) readonly buffer Vertices { uint bytes_[]; };
layout(std140, set = 0, binding = 1) uniform Program { uvec4 prog[136]; };
layout(std140, set = 0, binding = 2) uniform Constants { vec4 c_[192]; };
layout(std140, set = 0, binding = 3) uniform Draw {
    uvec4 attr[16];      // byte offset of vertex 0, type, components (0: not an array), stride
    vec4 current[16];    // an attribute's current value, for those with no array
    vec4 target;         // width, height of the image drawn into; the anti-aliasing scale x, y
    vec4 depth;          // 1 / depth range; near plane z; size of a point; -
    uvec4 mode;          // 0: run the program, 1: vertices transformed already; start slot
    vec4 fog;            // param 0, param 1
    uvec4 fogMode;       // enabled, mode
    vec4 texScale[4];    // what a coordinate is multiplied by (texels to 0..1; part of an image)
} d;

layout(location = 0) out vec4 oD0;
layout(location = 1) out vec4 oD1;
layout(location = 2) out vec4 oT0;
layout(location = 3) out vec4 oT1;
layout(location = 4) out vec4 oT2;
layout(location = 5) out vec4 oT3;
layout(location = 6) out float oFog;
layout(location = 7) noperspective out vec4 oL0; // the same colours and fog, linear on the screen
layout(location = 8) noperspective out vec4 oL1;
layout(location = 9) noperspective out float oLFog;
out gl_PerVertex { vec4 gl_Position; float gl_PointSize; float gl_ClipDistance[1]; };

uint word(uint at) { return bytes_[at >> 2]; }
int short_(uint at) { return bitfieldExtract(int(bytes_[at >> 2]), int(at & 2u) * 8, 16); }

vec4 fetch(uint i)
{
    uvec4 a = d.attr[i];
    if (a.z == 0u) return d.current[i];
    uint at = a.x + uint(gl_VertexIndex) * a.w;
    vec4 v = vec4(0, 0, 0, 1);
    switch (a.y) {
    case 0u: { // D3DCOLOR
        vec4 t = unpackUnorm4x8(word(at));
        return t.zyxw;
    }
    case 2u:
        for (uint k = 0u; k < min(a.z, 4u); k++) v[k] = uintBitsToFloat(word(at + 4u * k));
        return v;
    case 4u: {
        vec4 t = unpackUnorm4x8(word(at));
        for (uint k = 0u; k < min(a.z, 4u); k++) v[k] = t[k];
        return v;
    }
    case 1u:
        for (uint k = 0u; k < min(a.z, 4u); k++) v[k] = float(short_(at + 2u * k)) / 32767.0;
        return v;
    case 5u:
        for (uint k = 0u; k < min(a.z, 4u); k++) v[k] = float(short_(at + 2u * k));
        return v;
    case 6u: {
        int w = int(word(at));
        return vec4(float(bitfieldExtract(w, 0, 11)) / 1023.0, float(bitfieldExtract(w, 11, 11)) / 1023.0,
                    float(bitfieldExtract(w, 22, 10)) / 511.0, 1);
    }
    }
    return v;
}

vec4 R[13]; // R0..R11, then oPos
vec4 V[16];
int a0;

vec4 swz(vec4 s, uint w) { return vec4(s[(w >> 6) & 3u], s[(w >> 4) & 3u], s[(w >> 2) & 3u], s[w & 3u]); }

vec4 source(uint mux, uint reg, uint sw, bool neg, uvec4 ins)
{
    vec4 s;
    if (mux == 1u) s = R[reg <= 12u ? reg : 0u];
    else if (mux == 2u) s = V[bitfieldExtract(ins.y, 9, 4)];
    else {
        int ci = int(bitfieldExtract(ins.y, 13, 8));
        if ((ins.w & 2u) != 0u) ci += a0;
        s = c_[ci < 0 || ci >= 192 ? 0 : ci];
    }
    s = swz(s, sw);
    return neg ? -s : s;
}

vec4 masked(vec4 old, vec4 v, uint m) { return mix(old, v, bvec4((m & 8u) != 0u, (m & 4u) != 0u, (m & 2u) != 0u, (m & 1u) != 0u)); }

// (the reference multiplies plainly, so does this)
vec4 mac(uint op, vec4 a, vec4 b, vec4 c)
{
    switch (op) {
    case 1u: return a;
    case 2u: return a * b;
    case 3u: return a + c;
    case 4u: return a * b + c;
    case 5u: return vec4(dot(a.xyz, b.xyz));
    case 6u: return vec4(dot(a.xyz, b.xyz) + b.w);
    case 7u: return vec4(dot(a, b));
    case 8u: return vec4(1.0, a.y * b.y, a.z, b.w);
    case 9u: return min(a, b);
    case 10u: return max(a, b);
    case 11u: return vec4(lessThan(a, b));
    case 12u: return vec4(greaterThanEqual(a, b));
    case 13u: a0 = int(floor(a.x + 0.001)); return a;
    }
    return a;
}

vec4 ilu(uint op, vec4 c)
{
    float x = c.x;
    switch (op) {
    case 1u: return c;
    case 2u: return vec4(x == 0.0 ? uintBitsToFloat(0x7F800000u) : 1.0 / x);
    case 3u: {
        float f = x == 0.0 ? ((floatBitsToUint(x) >> 31) != 0u ? -1.884467e19 : 1.884467e19) : 1.0 / x;
        float s = f < 0.0 ? -1.0 : 1.0;
        return vec4(s * clamp(abs(f), 5.42101e-20, 1.884467e19));
    }
    case 4u: return vec4(x == 0.0 ? uintBitsToFloat(0x7F800000u) : inversesqrt(abs(x)));
    case 5u: return vec4(exp2(floor(x)), x - floor(x), exp2(x), 1.0);
    case 6u: {
        float ax = abs(x);
        if (ax == 0.0) return vec4(uintBitsToFloat(0xFF800000u), 1.0, uintBitsToFloat(0xFF800000u), 1.0);
        float e = floor(log2(ax));
        return vec4(e, ax / exp2(e), log2(ax), 1.0);
    }
    case 7u: {
        float p = clamp(c.w, -127.9961, 127.9961);
        return vec4(1.0, max(c.x, 0.0), c.x > 0.0 ? (c.y > 0.0 ? pow(c.y, p) : (p == 0.0 ? 1.0 : 0.0)) : 0.0, 1.0);
    }
    }
    return c;
}

float fogFactor(float x)
{
    float f;
    if (d.fogMode.x == 0u) return 1.0;
    uint m = d.fogMode.y;
    if (isinf(x)) return m == 0x801u || m == 0x802u || m == 0x803u ? 0.0 : 1.0;
    if (m == 0x800u || m == 0x802u) f = d.fog.x + exp2(x * d.fog.y * 16.0) - 1.5;
    else if (m == 0x801u || m == 0x803u) f = d.fog.x + exp2(-x * x * d.fog.y * d.fog.y * 32.0) - 1.5;
    else f = d.fog.x + x * d.fog.y - 1.0;
    if (m == 0x802u || m == 0x803u || m == 0x804u) f = abs(f);
    return isnan(f) ? 1.0 : clamp(f, 0.0, 1.0);
}

vec4 vtx(uint k) // a transformed vertex's k-th vector (Nv2aVshOutput: position, two colours, fog, four coordinates)
{
    uint at = d.attr[0].x + uint(gl_VertexIndex) * 128u + 16u * k;
    return vec4(uintBitsToFloat(word(at)), uintBitsToFloat(word(at + 4u)), uintBitsToFloat(word(at + 8u)), uintBitsToFloat(word(at + 12u)));
}

void main()
{
    vec4 pos, d0, d1, fog, t[4];
    if (d.mode.x == 1u) {
        pos = vtx(0u); d0 = vtx(1u); d1 = vtx(2u); fog = vtx(3u);
        for (uint k = 0u; k < 4u; k++) t[k] = vtx(4u + k);
    } else {
        vec4 O[13];
        for (uint i = 0u; i < 13u; i++) { R[i] = vec4(0); O[i] = vec4(0); }
        O[3].w = O[4].w = O[9].w = O[10].w = O[11].w = O[12].w = 1.0;
        for (uint i = 0u; i < 16u; i++) V[i] = fetch(i);
        a0 = 0;
        for (uint s = d.mode.y; s < 136u; s++) {
            uvec4 n = prog[s];
            uint mop = bitfieldExtract(n.y, 21, 4), iop = bitfieldExtract(n.y, 25, 3);
            vec4 a = source(bitfieldExtract(n.z, 26, 2), bitfieldExtract(n.z, 28, 4), bitfieldExtract(n.y, 0, 8), (n.y & 0x100u) != 0u, n);
            vec4 b = source(bitfieldExtract(n.z, 11, 2), bitfieldExtract(n.z, 13, 4), bitfieldExtract(n.z, 17, 8), (n.z & 0x2000000u) != 0u, n);
            vec4 c = source(bitfieldExtract(n.w, 28, 2), (bitfieldExtract(n.z, 0, 2) << 2) | bitfieldExtract(n.w, 30, 2),
                            bitfieldExtract(n.z, 2, 8), (n.z & 0x400u) != 0u, n);
            vec4 m = mop != 0u ? mac(mop, a, b, c) : vec4(0);
            vec4 l = iop != 0u ? ilu(iop, c) : vec4(0);
            uint td = bitfieldExtract(n.w, 20, 4), id = mop != 0u ? 1u : td;
            if (mop != 0u && mop != 13u && td <= 12u) R[td] = masked(R[td], m, bitfieldExtract(n.w, 24, 4));
            if (iop != 0u && id <= 12u) R[id] = masked(R[id], l, bitfieldExtract(n.w, 16, 4));
            uint om = bitfieldExtract(n.w, 12, 4), oa = bitfieldExtract(n.w, 3, 8);
            if (om != 0u && (n.w & 0x800u) != 0u) {
                vec4 r = (n.w & 4u) != 0u ? l : m;
                if (oa == 0u) R[12] = masked(R[12], r, om);
                else if (oa < 13u) O[oa] = masked(O[oa], r, om);
            }
            if ((n.w & 1u) != 0u) break;
        }
        pos = R[12];
        d0 = clamp(O[3], 0.0, 1.0); d1 = clamp(O[4], 0.0, 1.0); fog = O[5];
        for (uint k = 0u; k < 4u; k++) t[k] = O[9u + k];
        if ((pos.w == 0.0 || isinf(pos.w)) && (floatBitsToUint(pos.w) >> 31) == 0u) pos.w = 1.0;
        pos.xy *= d.target.zw;
    }
    // The program ended in pixels, already divided by w: back to clip space, so the graphics card
    // clips and interpolates it itself
    float w = pos.w;
    // The NV2A keeps sixteenths of a pixel. D3D counts on it: it adds 0.53125 to every position, which
    // then is 0.5, a pixel's middle; without this the first row and column of a full-screen quad are missed
    pos.xy = floor(pos.xy * 16.0) / 16.0;
    gl_Position = vec4((pos.x / d.target.x * 2.0 - 1.0) * w, (pos.y / d.target.y * 2.0 - 1.0) * w, pos.z * d.depth.x * w, w);
    gl_PointSize = d.depth.z;
    gl_ClipDistance[0] = (pos.z - d.depth.y) * d.depth.x * w;
    oD0 = d0; oD1 = d1; oFog = fogFactor(fog.x);
    oL0 = d0; oL1 = d1; oLFog = oFog;
    oT0 = t[0] * d.texScale[0]; oT1 = t[1] * d.texScale[1]; oT2 = t[2] * d.texScale[2]; oT3 = t[3] * d.texScale[3];
}
