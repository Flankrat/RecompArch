/* SPDX-License-Identifier: MIT (cores/xbox/LICENSE) */
/* The software renderer fills triangles with nv2a_fill.h, eight pixels at a time (toolkit patch 0060). It has to
 * draw what the toolkit's plain loop (xf_rows) draws, bit for bit: this draws random triangles with random states
 * both ways (and with AVX2, where the processor has it) and compares the picture, the depth and stencil planes and
 * the counts. No game, no files, no window.
 *
 *   recomparch_xbox_fill_check [states] [seed] [--bilinear]    (default 20000 states; exit 1 when anything differs)
 *     --bilinear: with the player's texture filter setting on Bilinear
 *
 * Behind the picture's and the depth buffer's last byte lies memory that can't be touched: a loop that goes past the
 * end of a row ends the program. */
#include "nv2a_pb_exec.c"
#if !defined(_WIN32)
#include <sys/mman.h>
#endif

#define RAM_BYTES (8u << 20)
static uint8_t *s_ram;
ptrdiff_t xbox_GetMemoryOffset(void) { return (ptrdiff_t)s_ram; }
uint32_t g_xbox_image_lo, g_xbox_image_hi, g_xbox_stack_base, g_xbox_stack_size;
uint32_t xbox_ContiguousAllocatedBytes(void) { return 0; }
void xbox_FramebufferWindowSet(uint32_t va, uint32_t pitch) { (void)va; (void)pitch; }
void xbox_FramebufferWindowSetAA(uint32_t sy) { (void)sy; }
void xbox_FramebufferWindowStart(void) {}
void xbox_FramebufferWindowFrameStats(uint32_t draws) { (void)draws; }
void xbox_FramebufferWindowPresent(uint32_t va, uint32_t pitch) { (void)va; (void)pitch; }
uint32_t xbox_Nv2aFenceWordVa(void) { return 0; }
int nv2a_pb_dma_walk(void) { return 0; }
void xbox_Nv2aFrameCounterFlip(void) {}
int nv2a_pb_scan_in_call(void) { return 0; }
uint32_t xbox_VblankCount(void) { return 0; }
uint32_t xbox_Nv2aFrameCountersOwned(void) { return 0; }
volatile uint32_t *xbox_Nv2aRegPtr(uint32_t offset) { (void)offset; return NULL; }
uint64_t xbox_HostNowNs(void) { return 0; }

#ifndef NV_FILL_VECTORS
int main(void) { printf("this build has no vector fill\n"); return 0; }
#else

static uint32_t s_rnd;
static uint32_t rnd(void)
{
    s_rnd ^= s_rnd << 13; s_rnd ^= s_rnd >> 17; s_rnd ^= s_rnd << 5;
    return s_rnd;
}
static uint32_t below(uint32_t n) { return (rnd() >> 4) % n; }
static float real(float lo, float hi) { return lo + (hi - lo) * ((float)(rnd() >> 8) / 16777216.0f); }
#define PICK(...) pick((const uint32_t[]){__VA_ARGS__}, sizeof((const uint32_t[]){__VA_ARGS__}) / 4)
static uint32_t pick(const uint32_t *a, size_t n) { return a[below((uint32_t)n)]; }

#define W 160
#define H 96
#define SURFACE 0x10000u
#define TEXTURES 0x100000u

static void random_texture(Texture *t, int stage)
{
    static const uint8_t linear[] = {0x12, 0x1E, 0x3F, 0x40, 0x41, 0x10, 0x1C, 0x11, 0x1D, 0x13, 0x1F, 0x24, 0x25};
    static const uint8_t swizzled[] = {0x06, 0x07, 0x02, 0x03, 0x04, 0x05, 0x00, 0x19, 0x0B, 0x3A, 0x3B, 0x3C, 0x0C, 0x0E, 0x0F, 0x0C, 0x0F};
    memset(t, 0, sizeof *t);
    t->valid = below(20) != 0;
    if (below(3) == 0) {
        t->color = linear[below(sizeof linear)];
        t->width = 1 + below(100); t->height = 1 + below(100);
        t->pitch = (t->width * 4 + 63) & ~63u;
    } else {
        t->color = below(40) ? swizzled[below(sizeof swizzled)] : 0x33;
        t->width = 1u << below(8); t->height = 1u << below(8);
        if (d3d8_format_dxt_block_bytes(t->color)) { if (t->width < 4) t->width = 4; if (t->height < 4) t->height = 4; }
        t->pitch = t->width * 4;
    }
    t->offset = TEXTURES + (uint32_t)stage * 0x100000u + below(64) * 128;
    t->addr_u = 1 + below(5); t->addr_v = 1 + below(5);
    t->border_color = below(4) == 0;
    t->border = rnd();
    t->palette = below(10) ? 0x500000u : 0;
    t->levels = 1 + below(3);
    t->cube = below(6) == 0 && t->width == t->height;
    t->filter = below(2) << 24 << below(2) | (1 + below(6)) << 16;
}

static uint32_t input_word(void)
{
    uint32_t w = 0;
    int k;
    for (k = 0; k < 4; k++) {
        uint32_t reg = PICK(0, 0, 0, 1, 2, 3, 4, 4, 5, 8, 8, 9, 10, 11, 12, 12, 13, 6);
        w = w << 8 | reg | below(2) << 4 | (below(2) ? below(2) : below(8)) << 5;
    }
    return w;
}

static uint32_t output_word(int rgb)
{
    uint32_t w = below(2) ? PICK(0x0C00, 0x0C00, 0x00C0, 0x0D00, 0x000C) :
                 PICK(0, 4, 5, 8, 9, 12, 13) | PICK(0, 4, 5, 8, 9, 12, 13) << 4 | PICK(0, 0, 4, 12, 13, 1, 6) << 8;
    w |= PICK(0, 0, 0, 1, 2, 3, 4, 6, 7) << 15;
    if (below(5) == 0) w |= 1u << 14;           /* mux */
    if (rgb) w |= below(4) ? 0 : below(16) << 12 | below(4) << 18;
    return w;
}

static void random_state(void)
{
    Nv2aCombiner *rc = &s_gpu.rc;
    uint32_t k, bpp;
    static const uint32_t factors[] = {0, 1, 0x300, 0x301, 0x302, 0x303, 0x304, 0x305, 0x306, 0x307, 0x308, 0x8001, 0x8002, 0x8003, 0x8004, 0x9999};

    memset(&s_gpu, 0, sizeof s_gpu);
    s_gpu.aa_sx = s_gpu.aa_sy = 1.0f;
    bpp = below(3) ? 4 : 2;
    s_gpu.format = (bpp == 4 ? 8u : 1 + below(3)) | (below(4) ? 2u : 1u) << 4;
    if (below(5) == 0) s_gpu.format |= 2u << 8 | (5 + below(3)) << 16 | (5 + below(2)) << 24;
    else s_gpu.format |= 1u << 8;
    s_gpu.pitch = W * bpp;
    s_gpu.color_offset = SURFACE;
    s_gpu.clip_x = below(3) ? 0 : below(20); s_gpu.clip_y = below(3) ? 0 : below(20);
    s_gpu.clip_w = W - s_gpu.clip_x - below(9); s_gpu.clip_h = H - s_gpu.clip_y - below(9);
    s_gpu.zeta_offset = 0x700000;
    s_gpu.depth_test = below(3) != 0; s_gpu.depth_func = 0x200 + below(8); s_gpu.depth_mask = below(3) != 0;
    if (below(2)) s_gpu.depth_func = 0x203;
    s_gpu.color_mask = below(5) ? 0x01010101u : (rnd() & 0x01010101u);
    s_gpu.alpha_test = below(3) == 0; s_gpu.alpha_func = 0x200 + below(8); s_gpu.alpha_ref = below(256);
    s_gpu.blend_enable = below(2);
    s_gpu.blend_sfactor = below(3) ? 0x302 : factors[below(16)];
    s_gpu.blend_dfactor = below(3) ? 0x303 : factors[below(16)];
    s_gpu.blend_equation = below(3) ? 0x8006 : PICK(0x800A, 0x800B, 0x8007, 0x8008);
    s_gpu.blend_color = rnd();
    s_gpu.zpass_enable = below(2);
    s_gpu.fog_enable = below(2); s_gpu.fog_mode = PICK(0x2601, 0x800, 0x801, 0x802, 0x804);
    s_gpu.fog_param[0] = real(0.0f, 2.0f); s_gpu.fog_param[1] = real(-1.0f, 1.0f);
    s_gpu.fog_color = rnd();
    s_gpu.clip_plane_mode = rnd();
    s_gpu.rc_seen = 1;
    rc->control = (below(4) ? 1 + below(3) : below(10)) | (rnd() & 0x11100);
    for (k = 0; k < 8; k++) {
        rc->color_icw[k] = input_word(); rc->alpha_icw[k] = input_word();
        rc->color_ocw[k] = output_word(1); rc->alpha_ocw[k] = output_word(0);
        rc->factor0[k] = rnd(); rc->factor1[k] = rnd();
    }
    if (below(4)) {
        uint32_t g = PICK(12, 12, 13, 8, 4, 14, 15) | 0x10;
        rc->final0 = input_word();
        rc->final1 = (input_word() & 0xFFFF0000u) | g << 8 | (rnd() & 0xE0);
        if (below(3) == 0) rc->final0 = PICK(0x130C0300, 0x0000000C, 0x130E0300, 0x0F0C0000);
    }
    rc->final_c0 = rnd(); rc->final_c1 = rnd();
    for (k = 0; k < 4; k++) {
        rc->stage_program |= (below(3) ? k < 2 : PICK(0, 1, 2, 3, 3, 4, 5, 9, 17, 6)) << (5 * k);
        random_texture(&s_gpu.texs[k], (int)k);
    }
    nv2a_console_fixes = below(3) != 0;
    s_reg[0x1E74 / 4] = rnd(); s_reg[0x1E78 / 4] = rnd();
    s_reg[0x032C / 4] = below(4) == 0;
    s_reg[0x0360 / 4] = below(2) ? 0xFF : below(256); s_reg[0x0364 / 4] = 0x200 + below(8);
    s_reg[0x0368 / 4] = below(256); s_reg[0x036C / 4] = below(2) ? 0xFF : below(256);
    for (k = 0; k < 3; k++) s_reg[(0x0370 + 4 * k) / 4] = PICK(0, 0x1E00, 0x1E01, 0x1E02, 0x1E03, 0x150A, 0x8507, 0x8508);
    s_reg[0x0308 / 4] = 0;                      /* no culling */
    surface_swizzle_update();
}

static void random_vertex(Nv2aVshOutput *v, int kind, int wild)
{
    int k, s;
    v->pos[0] = kind == 0 ? real(-20.0f, W + 20.0f) : kind == 1 ? (float)below(W) : kind == 2 ? real(-5000.0f, 5000.0f)
              : kind == 3 ? 40.0f + real(-1.0f, 1.0f) : real(-3e6f, 3e6f);
    v->pos[1] = kind == 0 ? real(-20.0f, H + 20.0f) : kind == 1 ? (float)below(H) : kind == 2 ? real(-5000.0f, 5000.0f)
              : kind == 3 ? 40.0f + real(-1.0f, 1.0f) : real(-3e6f, 3e6f);
    v->pos[2] = below(4) ? real(0.0f, 16777215.0f) : 8388608.0f;
    v->pos[3] = below(3) ? real(0.01f, 500.0f) : 1.0f;
    for (k = 0; k < 4; k++) { v->d0[k] = real(0.0f, 1.0f); v->d1[k] = below(3) ? real(0.0f, 1.0f) : 0.0f; v->fog[k] = real(-1.0f, 3.0f); }
    for (s = 0; s < 4; s++) {
        float span = below(3) ? 2.0f : 300.0f;
        for (k = 0; k < 4; k++) v->tex[s][k] = real(-span, span);
        if (below(3)) v->tex[s][3] = 1.0f;
        if (wild && below(3) == 0) {            /* a matrix gone wrong: coordinates that are no numbers */
            static const float odd[] = {INFINITY, -INFINITY, NAN, 3e38f, -3e38f, 1e10f, 0.0f};
            v->tex[s][below(4)] = odd[below(7)];
        }
    }
}

typedef struct { uint8_t *surface; float *z; uint8_t *st; uint64_t pixels, fail; uint32_t zpass; } Result;
#define SURFACE_BYTES (W * H * 4u + 65536u)

/* `bytes` of zeroes that end where memory that can't be touched begins; bytes: whole pages of 64 KB */
static uint8_t *guarded(size_t bytes)
{
#if defined(_WIN32)
    uint8_t *p = (uint8_t *)VirtualAlloc(NULL, bytes + 65536, MEM_RESERVE, PAGE_NOACCESS);
    return p ? (uint8_t *)VirtualAlloc(p, bytes, MEM_COMMIT, PAGE_READWRITE) : NULL;
#else
    uint8_t *p = (uint8_t *)mmap(NULL, bytes + 65536, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    return p != MAP_FAILED && !mprotect(p, bytes, PROT_READ | PROT_WRITE) ? p : NULL;
#endif
}

static void draw(const Nv2aVshOutput *v, int tris, FillRows *rows, const uint8_t *before, const float *zb, const uint8_t *sb, Result *r)
{
    int i;
    float *z = zbuf_current(1);
    uint8_t *s = sbuf_current(1);
    memcpy(s_ram + SURFACE - 4096, before, SURFACE_BYTES);
    memcpy(z, zb, sizeof(float) * NV_ZBUF_W * (H + 1));
    if (s) memcpy(s, sb, (size_t)NV_ZBUF_W * (H + 1));
    s_gpu.xf_pixels = s_gpu.xf_depth_fail = 0; s_gpu.zpass_count = 0;
    s_fill_plain = !rows;                       /* NULL: xf_rows */
    s_fill_rows = rows;
    for (i = 0; i < tris; i++)
        raster_xf_triangle(&v[3 * i], &v[3 * i + 1], &v[3 * i + 2]);
    xf_queue_flush();
    memcpy(r->surface, s_ram + SURFACE - 4096, SURFACE_BYTES);
    memcpy(r->z, z, sizeof(float) * NV_ZBUF_W * (H + 1));
    if (s) memcpy(r->st, s, (size_t)NV_ZBUF_W * (H + 1));
    r->pixels = s_gpu.xf_pixels; r->fail = s_gpu.xf_depth_fail; r->zpass = s_gpu.zpass_count;
}

/* Triangles over the right edge and the last rows of a surface as wide as the depth buffer, both ending at memory that
 * can't be touched. */
#define LAST_Y (NV_ZBUF_H - 24)
static int row_ends(Nv2aVshOutput *v, FillRows *const ways[2])
{
    const size_t surface = (size_t)NV_ZBUF_W * NV_ZBUF_H * 4, ram = 8u << 20;
    uint8_t *was_ram = s_ram, *mine = guarded(ram), *first = malloc(surface);
    float *z = (float *)guarded(surface), *first_z = malloc(surface);
    uint8_t *st = guarded((size_t)NV_ZBUF_W * NV_ZBUF_H);
    int n, k, w, ok = 1;

    if (!mine || !z || !st || !first || !first_z) { printf("no memory for the row ends\n"); return 0; }
    memcpy(mine + 65536, was_ram + TEXTURES, 1u << 20);
    s_ram = mine;
    for (n = 0; n < 300 && ok; n++) {
        const int tris = 1 + (int)below(3);
        random_state();
        for (k = 0; k < 4; k++) {
            s_gpu.texs[k].offset = 65536; s_gpu.texs[k].width = s_gpu.texs[k].height = 16;
            s_gpu.texs[k].pitch = 64; s_gpu.texs[k].palette = 65536;
        }
        s_gpu.format = 8u | 2u << 4 | 1u << 8;
        s_gpu.pitch = NV_ZBUF_W * 4;
        s_gpu.color_offset = (uint32_t)(ram - surface);
        s_gpu.clip_x = 0; s_gpu.clip_w = NV_ZBUF_W; s_gpu.clip_y = LAST_Y; s_gpu.clip_h = NV_ZBUF_H - LAST_Y;
        s_gpu.color_mask = 0x01010101u;
        s_gpu.depth_mask = s_gpu.depth_test = 1;
        s_gpu.zeta_offset = 0x7F0000;
        s_zbufs[0].offset = s_gpu.zeta_offset; s_zbufs[0].z = z; s_zbufs[0].s = st;
        surface_swizzle_update();
        for (k = 0; k < 3 * tris; k++) {
            random_vertex(&v[k], 0, 0);
            v[k].pos[0] = real(NV_ZBUF_W - 40.0f, NV_ZBUF_W + 12.0f);
            v[k].pos[1] = real(LAST_Y - 4.0f, NV_ZBUF_H + 8.0f);
        }
        for (w = -1; w < 2; w++) {
            if (w >= 0 && !ways[w])
                continue;
            memset(mine + s_gpu.color_offset, 0x40, surface);
            for (k = LAST_Y * NV_ZBUF_W; k < NV_ZBUF_W * NV_ZBUF_H; k++) z[k] = (k & 7) ? 16777215.0f : 8388608.0f;
            memset(st, 0, (size_t)NV_ZBUF_W * NV_ZBUF_H);
            s_fill_plain = w < 0;
            if (w >= 0) s_fill_rows = ways[w];
            for (k = 0; k < tris; k++)
                raster_xf_triangle(&v[3 * k], &v[3 * k + 1], &v[3 * k + 2]);
            xf_queue_flush();
            if (w < 0) {
                memcpy(first, mine + s_gpu.color_offset, surface);
                memcpy(first_z, z, surface);
            } else if (memcmp(first, mine + s_gpu.color_offset, surface) || memcmp(first_z, z, surface)) {
                printf("row ends: round %d differs\n", n);
                ok = 0;
            }
        }
    }
    memset(s_zbufs, 0, sizeof s_zbufs);
    s_ram = was_ram;
    free(first); free(first_z);
    return ok;
}

/* Numbers that no whole number can hold have one answer, on every machine and one at a time as well as by eights
 * (nv2a_whole.h); and a texture coordinate far off the image reads the edge it is beyond, where the title asked for that */
static uint32_t odd_numbers(void)
{
    static const float f[] = {NAN, INFINITY, -INFINITY, 3e38f, 2147483648.0f, 2147483520.0f, -2147483648.0f, -3e38f, 1e10f, -1e10f, 254.9f, -0.9f};
    static const int32_t whole[] = {INT32_MIN, INT32_MIN, INT32_MIN, INT32_MIN, INT32_MIN, 2147483520, INT32_MIN, INT32_MIN, INT32_MIN, INT32_MIN, 254, 0};
    static const int32_t texel[] = {INT32_MIN, 1 << 30, -(1 << 30), 1 << 30, 1 << 30, 1 << 30, -(1 << 30), -(1 << 30), 1 << 30, -(1 << 30), 254, 0};
    static const uint32_t byte[] = {0, 255, 0, 255, 255, 255, 0, 0, 255, 0, 255, 0};
    static const float far_off[] = {1e6f, 1e12f, 3e38f, INFINITY};
    uint32_t i, k, bad = 0;
    Texture *t = &s_gpu.texs[0];
    for (i = 0; i < sizeof f / sizeof f[0]; i++) {
        volatile float x = f[i];
        I8 a = toi(f8(x)), b = texel8(f8(x));
        if (nv2a_whole(x) != whole[i] || a[0] != whole[i] || a[7] != whole[i]) { printf("%g as a whole number: %d, by eights %d\n", x, nv2a_whole(x), a[0]); bad++; }
        if (nv2a_texel(x) != texel[i] || b[0] != texel[i] || b[7] != texel[i]) { printf("%g as a texel: %d, by eights %d\n", x, nv2a_texel(x), b[0]); bad++; }
        if (nv2a_byte(x) != byte[i]) { printf("%g as a colour byte: %u\n", x, nv2a_byte(x)); bad++; }
    }
    memset(t, 0, sizeof *t);
    t->valid = 1; t->offset = 65536; t->width = t->height = 16; t->pitch = 64; t->color = 0x12; t->levels = 1;
    t->addr_u = t->addr_v = 3;                      /* (clamp to the edge) */
    for (i = 0; i < 16 * 16; i++) { uint32_t c = 0xFF000000u | (i & 15) << 4 | (i >> 4) << 12; memcpy(s_ram + 65536 + i * 4, &c, 4); }
    for (i = 0; i < sizeof far_off / sizeof far_off[0]; i++) for (k = 0; k < 2; k++) {
        float at = k ? -far_off[i] : far_off[i], out[4];
        const float want = k ? 0.0f : 240.0f / 255.0f;
        rc_tent(t, 0, at, at, out);
        if (!(fabsf(out[1] - want) < 0.001f && fabsf(out[2] - want) < 0.001f)) { printf("texel %g reads green %g blue %g, wanted %g\n", at, out[1], out[2], want); bad++; }
    }
    memset(t, 0, sizeof *t);
    return bad;
}

int main(int argc, char **argv)
{
    uint32_t states = argc > 1 ? (uint32_t)strtoul(argv[1], NULL, 0) : 20000, i, k, w, bad = 0;
    int threads;
    uint32_t seed = argc > 2 ? (uint32_t)strtoul(argv[2], NULL, 0) : 1;
    uint64_t pixels = 0, drew = 0;
    uint8_t *before = malloc(SURFACE_BYTES), *sb = malloc((size_t)NV_ZBUF_W * (H + 1));
    float *zb = malloc(sizeof(float) * NV_ZBUF_W * (H + 1));
    Result r[2];
    FillRows *ways[2] = {fill_rows, NULL};
    static const char *const name[2] = {"eight at a time", "with AVX2"};
    static Nv2aVshOutput v[3 * 8];

    for (i = 0; i < 256; i++) {
        F8 c = channel(u8(i << 8), 8);
        if (c[0] != (float)i / 255.0f || c[7] != (float)i / 255.0f) { printf("colour byte %u isn't %u/255\n", i, i); bad++; }
    }
    for (i = 0; i < 2; i++) {
        r[i].surface = malloc(SURFACE_BYTES); r[i].z = malloc(sizeof(float) * NV_ZBUF_W * (H + 1));
        r[i].st = calloc((size_t)NV_ZBUF_W, H + 1);
    }
    if (argc > 3 && !strcmp(argv[3], "--bilinear")) {
#if defined(_WIN32)
        _putenv_s("RECOMP_TEX_BILINEAR", "1");
#else
        setenv("RECOMP_TEX_BILINEAR", "1", 1);
#endif
    }
    s_ram = guarded(RAM_BYTES);
    if (!s_ram) { printf("no memory\n"); return 1; }
    threads = raster_pool_size();
    s_rnd = seed * 2654435761u | 1;
    for (i = TEXTURES; i < RAM_BYTES; i += 4) { uint32_t x = rnd(); memcpy(s_ram + i, &x, 4); }
    fill_threads();                             /* (sets s_fill_rows) */
    if (s_fill_rows != fill_rows)
        ways[1] = s_fill_rows;
    if (fill_pick(0, NULL) != fill_rows || fill_pick(0, "1") != fill_rows || fill_pick(1, "0") != fill_rows
        || fill_pick(1, NULL) == fill_rows) {
        printf("AVX2 is chosen without asking the processor or the player\n");
        bad++;
    }
    bad += odd_numbers();
    bad += !row_ends(v, ways);
    for (i = 0; i < states && bad < 10; i++) {
        int tris = 1 + (int)below(8), t, kind;
        const uint32_t was = s_rnd;
        const int wild = below(8) == 0;
        random_state();
        /* a texture in the surface that is drawn: the plain loop draws it, both times; alone, since even there
         * the picture hangs on which thread is first */
        s_pool.n = threads;
        if (below(16) == 0) {
            Texture *f = &s_gpu.texs[below(2)];
            f->offset = SURFACE + below(W * H) * 4;
            f->valid = 1;
            s_pool.n = 1;
        }
        for (k = 0; k < SURFACE_BYTES; k += 4) { uint32_t x = below(4) ? 0xFF336699u : rnd(); memcpy(before + k, &x, 4); }
        for (k = 0; k < NV_ZBUF_W * (H + 1); k++) zb[k] = (k & 7) ? 16777215.0f : 8388608.0f;
        for (k = 0; k < NV_ZBUF_W * (H + 1); k++) sb[k] = (uint8_t)(k * 7 >> 4);
        for (t = 0; t < tris; t++) {
            kind = (int)PICK(0, 0, 0, 1, 1, 2, 3, 4);
            for (k = 0; k < 3; k++) random_vertex(&v[3 * t + (int)k], kind, wild);
            if (below(4) == 0) v[3 * t + 1].pos[2] = v[3 * t + 2].pos[2] = v[3 * t].pos[2];
        }
        draw(v, tris, NULL, before, zb, sb, &r[0]);
        pixels += r[0].pixels; drew += r[0].pixels != 0;
        for (w = 0; w < 2 && ways[w]; w++) {
            draw(v, tris, ways[w], before, zb, sb, &r[1]);
            if (memcmp(r[0].surface, r[1].surface, SURFACE_BYTES) || memcmp(r[0].z, r[1].z, sizeof(float) * NV_ZBUF_W * (H + 1))
                || memcmp(r[0].st, r[1].st, (size_t)NV_ZBUF_W * (H + 1))
                || r[0].pixels != r[1].pixels || r[0].fail != r[1].fail || r[0].zpass != r[1].zpass) {
                uint32_t n = 0, at = 0, bpp = surface_bpp();
                for (k = 0; k < SURFACE_BYTES; k++) if (r[0].surface[k] != r[1].surface[k]) { if (!n) at = k; n++; }
                bad++;
                printf("%s: state %u (random %08X) differs: %u bytes of the picture, first at %u (x %u y %u); pixels %llu/%llu, depth failed %llu/%llu,"
                       " counted %u/%u; stages %08X, combiners %u, formats %02X %02X %02X %02X, blend %u, alpha test %u\n", name[w], i, was, n, at,
                       at >= 4096 ? (at - 4096) % s_gpu.pitch / bpp : 0, at >= 4096 ? (at - 4096) / s_gpu.pitch : 0,
                       (unsigned long long)r[0].pixels, (unsigned long long)r[1].pixels, (unsigned long long)r[0].fail,
                       (unsigned long long)r[1].fail, r[0].zpass, r[1].zpass, s_gpu.rc.stage_program, s_gpu.rc.control & 0xFF,
                       s_gpu.texs[0].color, s_gpu.texs[1].color, s_gpu.texs[2].color, s_gpu.texs[3].color,
                       s_gpu.blend_enable, s_gpu.alpha_test);
            }
        }
    }
    printf("%u states (%llu of them drew), %llu pixels, %s: %s\n", i, (unsigned long long)drew, (unsigned long long)pixels,
           ways[1] ? "with and without AVX2" : "without AVX2", bad ? "NOT THE SAME" : "the same both ways");
    return bad != 0;
}
#endif
