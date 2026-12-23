// SPDX-License-Identifier: GPL-3.0-or-later
// Triangles: corners from the commands and from memory, both kinds of small programs, textures, depth, mixing, perspective.
// The test (tools/tests/test_ps3_system.py) works out every pixel a second time in another way.
#include "commands.h"

// The small programs, ours, compiled with PSL1GHT's free compiler for them (rsx-cgc, commit 44970be):
// out.position = position * c[1] + c[0] * position.w; the colour and the texture's place go through
static const u32 corner_program[] = {
    0x00001C6C, 0x0080000D, 0x81BFC083, 0x6041FFFC, 0x401F9C6C, 0x0100100D, 0x8106C0C3, 0x6021FF80,
    0x401F9C6C, 0x0040030D, 0x8106C083, 0x6041FF84, 0x401F9C6C, 0x0040080D, 0x8106C083, 0x6041FF9D,
};
// o = colour
static const u32 colour_program[] = { 0x3E010100, 0xC8011C9D, 0xC8000001, 0xC8003FE1 };
// o = texture(place) * colour
static const u32 picture_program[] = { 0x9E001700, 0xA8011C9C, 0xC8000001, 0xC8003FE1, 0x3E010200, 0xC8001C9D, 0xC8010001, 0xC8003FE1 };
// if (frac(t.x * 4) > 0.5 && t.y < 0.25) discard;  v = k;
// if (t.x > t.y) v.x = pow(t.x, 2); else v.xy = float2(sqrt(t.y), cos(t.x));
// v.z = dot(normalize(float3(t.x, t.y, 0.5)), float3(0, 0.6, 0.8));  o = v;    (k stands at word 48)
static const u32 busy_program[] = {
    0x82000100, 0x00011C9C, 0xC8002001, 0xC8003FE1, 0x08020100, 0x00021C9C, 0xC8000001, 0xC8000001, 0x00003F00, 0x00003E80, 0x00000000, 0x00000000,
    0x02001000, 0x00001C9C, 0xC8000001, 0xC8000001, 0x86020100, 0xC8011C9D, 0xC8000001, 0xC8003FE1, 0x02000D00, 0x00001C9C, 0x00020000, 0xC8000001,
    0x00003F00, 0x00003E80, 0x00000000, 0x00000000, 0x04000A00, 0xAA041C9C, 0xAA020000, 0xC8000001, 0x00003F00, 0x00003E80, 0x00000000, 0x00000000,
    0x117E4200, 0x00001C9C, 0xAA000000, 0xC8000001, 0x02000200, 0x00041C9C, 0x00040000, 0xC8000001, 0x14000100, 0xA8021C9D, 0xC8000001, 0xC8000001,
    0x00003E80, 0x00003F00, 0x00000000, 0x00003F80, 0x067E5200, 0xC8001FF5, 0xC8000001, 0xC8000001, 0x117E4D00, 0x00041C9C, 0xAA040000, 0xC8000001,
    0x02003B00, 0xAA043FE8, 0xAA040000, 0xC8000001, 0x04002200, 0x00041FE8, 0xC8000001, 0xC8000001, 0x10020500, 0x48041C9D, 0x48040001, 0xC8000001,
    0x0E023B00, 0x48041C9D, 0xFE040001, 0xC8000001, 0x08010500, 0x48041C9D, 0x48020001, 0xC8000001, 0x00000000, 0x999A3F19, 0xCCCD3F4C, 0x00000000,
};

enum { W = 320, H = 240, PITCH = W * 4, PICTURES = 0x100000, DEPTH = 0x1000000, PROGRAMS = 0x1100000, TEXTURE = 0x1200000, CORNERS = 0x1300000, SMALL = 0x1400000 };
static u32 local;
static u32 bits(float f)
{
    union { float f; u32 u; } v = { f };
    return v.u;
}
static void input(u32 n, float x, float y, float z, float w) { MANY(0, 0x1C00 + 16 * n, bits(x), bits(y), bits(z), bits(w)); }
static void begin_with(u32 kind) { one(0, 0x1808, kind); }
static void end(void) { one(0, 0x1808, 0); }
static void use(u32 offset, u32 registers) // a pixel program
{
    one(0, 0x8E4, offset | 1);
    one(0, 0x1D60, 0x440 | registers << 24);
}
static u32 keep(const u32* words, u32 count, u32 offset)
{
    for (u32 k = 0; k < count; k++) ((volatile u32*)(u64)(local + offset))[k] = words[k];
    return offset;
}
#define KEEP(words, offset) keep(words, sizeof words / 4, offset)
static void corner(float x, float y, float z, float w, float u, float v) // in pixels
{
    input(8, u, v, 0, 1);
    input(0, x * w, y * w, z * w, w);
}
static void box(float left, float top, float right, float bottom, float z) // as four corners
{
    begin_with(8);
    corner(left, top, z, 1, 0, 0);
    corner(right, top, z, 1, 1, 0);
    corner(right, bottom, z, 1, 1, 1);
    corner(left, bottom, z, 1, 0, 1);
    end();
}
static void texture(u32 offset, u32 format, u32 size, u32 pitch, u32 filter)
{
    MANY(0, 0x1A00, offset, 1 << 16 | 0x8000 | format << 8 | 2 << 4 | 8 | 1, 3 << 16 | 3 << 8 | 3, 1u << 31 | 12 << 15, 0xAAE4, filter << 24 | filter << 16, size << 16 | size, 0);
    one(0, 0x1840, 1 << 20 | pitch);
}

// Small fields of 20 x 20, each for one thing that can be set, each with a colour that is known
static float left, top;
static void field(u32 n) { left = (float)(10 + 30 * (n % 10)), top = (float)(10 + 30 * (n / 10)); }
static void fill(float red, float green, float blue, float alpha) { input(3, red, green, blue, alpha), box(left, top, left + 20, top + 20, 0); }
static void fields(u32 colour, u32 picture)
{
    use(colour, 2);
    field(0); // mixed by how solid it is
    fill(0.2f, 0.4f, 0.6f, 1);
    one(0, 0x310, 1);
    MANY(0, 0x314, 0x302 << 16 | 0x302, 0x303 << 16 | 0x303);
    fill(1, 0, 0, 0.4f);
    field(7); // two halves that meet exactly in the middle of pixels, added
    MANY(0, 0x314, 1 << 16 | 1, 1 << 16 | 1);
    input(3, 0.4f, 0.4f, 0.4f, 0);
    begin_with(5);
    corner(left, top, 0, 1, 0, 0), corner(left, top + 20, 0, 1, 0, 0), corner(left + 20, top + 20, 0, 1, 0, 0);
    corner(left, top, 0, 1, 0, 0), corner(left + 20, top + 20, 0, 1, 0, 0), corner(left + 20, top, 0, 1, 0, 0);
    end();
    one(0, 0x310, 0);
    field(1); // only green is written
    fill(0.2f, 0.4f, 0.6f, 1);
    one(0, 0x324, 0x100);
    fill(1, 1, 1, 1);
    one(0, 0x324, 0x01010101);
    field(2); // what isn't solid enough is left out
    MANY(0, 0x304, 1, 0x204, 128);
    fill(0, 1, 0, 1);
    fill(1, 0, 0, 0.4f);
    one(0, 0x304, 0);
    field(3); // blue marks the left half, yellow goes only where the mark is
    MANY(0, 0x348, 1, 255, 0x207, 1, 255, 0x1E00, 0x1E00, 0x1E01);
    input(3, 0, 0, 1, 1);
    box(left, top, left + 10, top + 20, 0);
    one(0, 0x350, 0x202);
    fill(1, 1, 0, 1);
    one(0, 0x348, 0);
    field(4); // in a strip every second triangle goes the other way round
    MANY(0, 0x1830, 0x405, 0x901);
    one(0, 0x183C, 1);
    input(3, 1, 0, 1, 1);
    begin_with(6);
    corner(left, top, 0, 1, 0, 0), corner(left, top + 20, 0, 1, 0, 0), corner(left + 20, top, 0, 1, 0, 0), corner(left + 20, top + 20, 0, 1, 0, 0);
    end();
    one(0, 0x183C, 0);
    field(5); // one colour for all of a triangle: its last corner's
    one(0, 0x368, 0x1D00);
    begin_with(5);
    for (u32 k = 0; k < 2; k++)
    {
        input(3, 1, 0, 0, 1), corner(left, top, 0, 1, 0, 0);
        input(3, 0, 1, 0, 1), k ? corner(left + 20, top + 20, 0, 1, 0, 0) : corner(left, top + 20, 0, 1, 0, 0);
        input(3, 0, 1, 1, 1), k ? corner(left + 20, top, 0, 1, 0, 0) : corner(left + 20, top + 20, 0, 1, 0, 0);
    }
    end();
    one(0, 0x368, 0x1D01);
    field(6); // two strips in one list, with a mark between them
    volatile float* f = (volatile float*)(u64)(local + CORNERS + 0x3000);
    for (u32 k = 0; k < 8; k++) *f++ = left + (float)(k / 4 * 12 + (k >> 1 & 1) * 8), *f++ = top + (float)((k & 1) * 20), *f++ = 0;
    __asm__ volatile("sync");
    input(3, 1, 1, 1, 1);
    one(0, 0x1FF0, 1);
    one(0, 0x1740, 12 << 8 | 3 << 4 | 2);
    one(0, 0x1680, CORNERS + 0x3000);
    MANY(0, 0x1DAC, 1, 77);
    begin_with(6);
    for (u32 k = 0; k < 9; k++) one(0, 0x1810, k < 4 ? k : k == 4 ? 77 : k - 1);
    end();
    one(0, 0x1DAC, 0);
    one(0, 0x1FF0, 0);
    use(picture, 2);
    input(3, 1, 1, 1, 1);
    volatile u32* const t = (volatile u32*)(u64)(local + TEXTURE + 0x4000);
    for (u32 k = 0; k < 256; k++) t[k] = 0xFD00FD00; // 1, 5, 5 and 5 bits
    for (u32 k = 0; k < 256; k += 2) t[1024 + k] = 0x00F81F00, t[1025 + k] = 0xAAAAAAAA; // blocks: red, blue, and two thirds red everywhere
    for (u32 k = 0; k < 24 * 32; k++) t[2048 + k] = k < 16 * 32 ? 0xFFFF0000 : 0xFF00FF00; // red, half as large green
    field(8); // red and blue change places
    texture(TEXTURE + 0x4000, 0x22, 16, 64, 1);
    one(0, 0x1A10, 0xAA6C);
    fill(1, 1, 1, 1);
    field(9);
    texture(TEXTURE + 0x5000, 0x26, 16, 32, 1);
    fill(1, 1, 1, 1);
    field(10); // shown half as large: the smaller version
    texture(TEXTURE + 0x6000, 0x25, 16, 128, 3);
    one(0, 0x1A04, 2 << 16 | 0x8000 | 0x25 << 8 | 2 << 4 | 8 | 1);
    box(left, top, left + 8, top + 8, 0);
    field(11); // the right corners lie behind the eye: a floor without end, and the scissor cuts the field out of it
    use(colour, 2);
    input(3, 1, 0.4f, 0, 1);
    MANY(0, 0x8C0, 20 << 16 | (u32)left, 20 << 16 | (u32)top);
    begin_with(8);
    corner(left, top - 10, 0, 1, 0, 0), corner(-left, top + 30, 0, -1, 0, 0), corner(-left, top - 10, 0, -1, 0, 0), corner(left, top + 30, 0, 1, 0, 0);
    end();
    // a target of 5, 6 and 5 bits
    MANY(0, 0x208, 1 << 8 | 2 << 5 | 3, 256, SMALL);
    MANY(0, 0x8C0, 16 << 16, 16 << 16);
    input(3, 1, 0.5f, 0.25f, 1);
    box(0, 0, 16, 16, 0);
}

static int test(int argc, char** argv)
{
    (void)argc;
    (void)argv;
    u32 io;
    call(348, 0x200000, 0x400, &io);
    gcm_init(&context, 0x20000, 0x100000, io);
    c = (Context*)(u64)context;
    struct { u32 local, main, local_size, main_size, a, b; } config;
    gcm_configuration(&config);
    local = config.local;
    const u32 colour = KEEP(colour_program, PROGRAMS), picture = KEEP(picture_program, PROGRAMS + 0x100), busy = KEEP(busy_program, PROGRAMS + 0x200);
    // a picture of 16 x 16, line by line and with the bits of x and y taking turns
    for (u32 y = 0; y < 16; y++)
        for (u32 x = 0; x < 16; x++)
        {
            const u32 v = 0xFF000000 | x * 17 << 16 | y * 17 << 8 | (x ^ y) * 17;
            u32 place = 0;
            for (u32 k = 0; k < 4; k++) place |= (x >> k & 1) << 2 * k | (y >> k & 1) << (2 * k + 1);
            ((volatile u32*)(u64)(local + TEXTURE))[y * 32 + x] = v;
            ((volatile u32*)(u64)(local + TEXTURE + 0x1000))[place] = v;
        }

    one(0, 0x1E9C, 0);
    many(0, 0xB80, sizeof corner_program / 4, corner_program);
    one(0, 0x1EA0, 0);
    one(0, 0x1FF4, 1 << 0 | 1 << 5 | 1 << 14);
    MANY(0, 0x1EFC, 0, bits(-1), bits(1), 0, 0, bits(2.0f / W), bits(-2.0f / H), bits(1), bits(1));
    MANY(0, 0xA20, bits(W / 2), bits(H / 2), bits(0.5f), 0, bits(W / 2), bits(-H / 2), bits(0.5f), 0);
    MANY(0, 0xA00, W << 16, H << 16);
    MANY(0, 0x394, bits(0), bits(1));
    one(0, 0xA68, 0);
    for (u32 n = 0; n < 5; n++) gcm_buffer(n, n * PICTURES, PITCH, W, H);

    for (u32 n = 0; n < 5; n++)
    {
        one(0, 0x194, 0xFEED0000);
        one(0, 0x198, 0xFEED0000);
        MANY(0, 0x208, 1 << 8 | 2 << 5 | 8, PITCH, n * PICTURES, DEPTH, 0, 64);
        one(0, 0x22C, PITCH);
        one(0, 0x220, 1);
        MANY(0, 0x200, W << 16, H << 16);
        MANY(0, 0x8C0, W << 16, H << 16);
        one(0, 0x1D90, 0xFF000000);
        one(0, 0x1D8C, 0xFFFFFF00);
        one(0, 0x1D94, 0xF3);
        input(3, 1, 1, 1, 1);
        if (n == 0) // colours; an edge that two triangles share; only the front seen
        {
            use(colour, 2);
            input(3, 1, 0.5f, 0.25f, 1);
            box(40, 30, 200, 110, 0);
            // red, green and blue at three corners
            begin_with(5);
            input(3, 1, 0, 0, 1), corner(20, 120, 0, 1, 0, 0);
            input(3, 0, 1, 0, 1), corner(20, 220, 0, 1, 0, 0);
            input(3, 0, 0, 1, 1), corner(120, 220, 0, 1, 0, 0);
            end();
            // added to what is there, as a fan around a point that isn't on the grid: a pixel drawn twice would be brighter
            one(0, 0x310, 1);
            MANY(0, 0x314, 1 << 16 | 1, 1 << 16 | 1);
            one(0, 0x320, 0x80068006);
            input(3, 0.4f, 0.4f, 0.4f, 0);
            begin_with(7);
            corner(210.3f, 170.6f, 0, 1, 0, 0);
            corner(150, 130, 0, 1, 0, 0), corner(181.4f, 130, 0, 1, 0, 0), corner(300, 130, 0, 1, 0, 0), corner(300, 230, 0, 1, 0, 0), corner(150, 230, 0, 1, 0, 0), corner(150, 130, 0, 1, 0, 0);
            end();
            one(0, 0x310, 0);
            input(3, 0, 0, 1, 1);
            MANY(0, 0x1830, 0x405, 0x901);
            one(0, 0x183C, 1);
            begin_with(5);
            corner(220, 20, 0, 1, 0, 0), corner(220, 60, 0, 1, 0, 0), corner(260, 60, 0, 1, 0, 0); // against the clock: seen
            corner(270, 20, 0, 1, 0, 0), corner(310, 60, 0, 1, 0, 0), corner(270, 60, 0, 1, 0, 0); // with it: not
            end();
            one(0, 0x183C, 0);
        }
        else if (n == 1) // textures: as they are, swizzled, eight times as large and smooth
        {
            use(picture, 2);
            texture(TEXTURE, 0x25, 16, 128, 1);
            box(10, 10, 26, 26, 0);
            texture(TEXTURE + 0x1000, 5, 16, 0, 1);
            box(40, 10, 72, 42, 0);
            texture(TEXTURE, 0x25, 16, 128, 2);
            box(100, 50, 228, 178, 0);
        }
        else if (n == 2) // depth, with corners from memory: places as floats, colours as bytes, a list of numbers
        {
            const float z[2][4] = { { -0.5f, 0.5f, 0.5f, -0.5f }, { 0, 0, 0, 0 } }, x[4] = { 40, 280, 280, 40 }, y[2][4] = { { 40, 40, 160, 160 }, { 80, 80, 200, 200 } };
            volatile float* f = (volatile float*)(u64)(local + CORNERS);
            volatile u32* b = (volatile u32*)(u64)(local + CORNERS + 0x1000);
            volatile u16* i = (volatile u16*)(u64)(local + CORNERS + 0x2000);
            for (u32 k = 0; k < 8; k++)
            {
                *f++ = x[k & 3], *f++ = y[k >> 2][k & 3], *f++ = z[k >> 2][k & 3];
                *b++ = k < 4 ? 0xFF4000FF : 0x00FF80FF;
            }
            for (u32 k = 0; k < 2; k++) i[6 * k] = (u16)(4 * k), i[6 * k + 1] = (u16)(4 * k + 1), i[6 * k + 2] = (u16)(4 * k + 2), i[6 * k + 3] = (u16)(4 * k), i[6 * k + 4] = (u16)(4 * k + 2), i[6 * k + 5] = (u16)(4 * k + 3);
            __asm__ volatile("sync");
            use(colour, 2);
            one(0, 0x1FF0, 1 << 0 | 1 << 3);
            one(0, 0x1740, 12 << 8 | 3 << 4 | 2);
            one(0, 0x1680, CORNERS);
            one(0, 0x1740 + 12, 4 << 8 | 4 << 4 | 4);
            one(0, 0x1680 + 12, CORNERS + 0x1000);
            MANY(0, 0x181C, CORNERS + 0x2000, 1 << 4);
            MANY(0, 0xA6C, 0x201, 1, 1); // nearer ones win and are remembered
            begin_with(5);
            one(0, 0x1824, 11 << 24);
            end();
            one(0, 0xA74, 0);
            one(0, 0x1FF0, 0);
        }
        else if (n == 4) fields(colour, picture);
        else // a program with everything in it, on a floor that goes away from us
        {
            use(busy, 3);
            begin_with(6);
            corner(20, 220, 0, 1, 0, 0);
            corner(300, 220, 0, 1, 1, 0);
            corner(80, 20, 0, 2, 0, 1); // twice as far away, and half as wide: a true parallelogram in space
            corner(220, 20, 0, 2, 1, 1);
            end();
        }
        gcm_reset_status();
        gcm_flip(context, n);
        flush();
        gcm_wait_flip(context);
        while (gcm_status()) call(141, 200);
        if (n != 2) continue;
        finish();
        const volatile u32* const depth = (const volatile u32*)(u64)(local + DEPTH);
        say_hex("depth on the left", depth[100 * W + 100]);
        say_hex("in the middle", depth[100 * W + 159]);
        say_hex("on the right", depth[100 * W + 200]);
        say_hex("beside", depth[100 * W + 20]);
    }
    finish();
    say_hex("16 bits", *(const volatile u32*)(u64)(local + SMALL + 5 * 256 + 4));
    return 0;
}
