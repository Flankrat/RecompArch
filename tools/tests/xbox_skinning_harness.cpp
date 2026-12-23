// SPDX-License-Identifier: GPL-3.0-or-later
/* Behaviour check of the original Xbox core's toolkit patch 0025 (blend skinned vertices), built and
 * run by tools/tests/test_xbox_skinning_patch.py. That test cuts the code the patch adds out of
 * cores/xbox/patches/0025-blend-skinned-vertices.patch into three files in a temporary folder:
 *   skin_funcs.inc  skin_matrices() and skin_vertex() (MIT, xboxrecomp patch; compiled here only)
 *   skin_lit.inc    the lines lit_color() gains (its eye position and normal)
 *   skin_ffp.inc    the lines ffp_vertex() gains (the position the composite matrix gets)
 * and compiles this file against them. Here the executor's state is a stub: the register file s_reg
 * (SET_SKIN_MODE at 0x0328, model-view matrices from 0x0480, 0x40 bytes each, row-major) and the
 * vertex attributes, read by a fetch_attr with the toolkit's defaults (missing components 0, w 1).
 * Every number is compared with a sum written out here, independently of the patch.
 * Exit 0 = all passed; each failure prints a line starting with FAIL. Written as plain C that also
 * compiles as C++ (the tests' compiler is a C++ one). */
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

/* ---- the stub of the executor's state ---- */
typedef struct { uint32_t size; const float *data; uint32_t count; int broken; } VertexAttr;
static uint32_t s_reg[0x2000 / 4];
static struct { VertexAttr attr[16]; } s_gpu;

/* the toolkit's fetch_attr: 0 when the attribute is off or unreadable, else up to 4 floats */
static int fetch_attr(const VertexAttr *a, uint32_t index, float out[4])
{
    uint32_t i;
    out[0] = out[1] = out[2] = 0.0f;
    out[3] = 1.0f;
    if (!a->size || a->broken || index >= a->count)
        return 0;
    for (i = 0; i < a->size && i < 4; i++)
        out[i] = a->data[index * a->size + i];
    return 1;
}

#include "skin_funcs.inc"

/* lit_color as far as it concerns the patch: the rigid eye position and normal (matrix 0), then
 * the patch's lines; 0 when the vertex is refused */
static int lit_part(uint32_t index, float e[3], float n[3])
{
    const float *mv = (const float *)&s_reg[0x0480 / 4];
    float pos[4], nrm[4];
    int i;

    if (!fetch_attr(&s_gpu.attr[0], index, pos) || !fetch_attr(&s_gpu.attr[2], index, nrm))
        return 0;
    for (i = 0; i < 3; i++) {
        e[i] = mv[4 * i] * pos[0] + mv[4 * i + 1] * pos[1] + mv[4 * i + 2] * pos[2] + mv[4 * i + 3];
        n[i] = mv[4 * i] * nrm[0] + mv[4 * i + 1] * nrm[1] + mv[4 * i + 2] * nrm[2];
    }
#include "skin_lit.inc"
    return 1;
}

/* ffp_vertex up to the composite matrix: the vector it multiplies; 0 when the vertex is refused */
static int ffp_part(uint32_t index, float in[4])
{
    if (!fetch_attr(&s_gpu.attr[0], index, in))
        return 0;
#include "skin_ffp.inc"
    return 1;
}

/* ---- the checks ---- */
static int fails, checks;
static void near(const char *what, int k, float got, float want)
{
    checks++;
    if (!(fabsf(got - want) <= 1e-4f * (1.0f + fabsf(want)))) {
        printf("FAIL %s [%d]: got %g, want %g\n", what, k, (double)got, (double)want);
        fails++;
    }
}
static void yes(const char *what, int ok)
{
    checks++;
    if (!ok) {
        printf("FAIL %s\n", what);
        fails++;
    }
}

/* four different bones, each with a translation: two moves, a turn of 90 degrees about z, a scale */
static const float BONE[4][16] = {
    {1, 0, 0, 10,   0, 1, 0, 0,    0, 0, 1, 0,    0, 0, 0, 1},
    {1, 0, 0, 0,    0, 1, 0, 20,   0, 0, 1, 0,    0, 0, 0, 1},
    {0, -1, 0, 0,   1, 0, 0, 0,    0, 0, 1, 30,   0, 0, 0, 1},
    {2, 0, 0, 7,    0, 2, 0, 0,    0, 0, 2, 0,    0, 0, 0, 1},
};
static const float POS[4] = {1, 2, 3, 1}, NRM[4] = {0.6f, 0.8f, 0, 0};
static float weights[4];

/* matrices per mode (D3D: 2 weights-1, 2, 3 weights-1, 3, 4 weights-1, 4) and weights sent */
static const int COUNT[8] = {0, 2, 2, 3, 3, 4, 4, 0};
static int sent(int mode) { return COUNT[mode] - (mode & 1); }

static void setup(uint32_t mode, int nweights)
{
    int b;
    memset(s_reg, 0, sizeof s_reg);
    for (b = 0; b < 4; b++)
        memcpy(&s_reg[(0x0480 + 0x40 * b) / 4], BONE[b], sizeof BONE[b]);
    s_reg[0x0328 / 4] = mode;
    memset(&s_gpu, 0, sizeof s_gpu);
    s_gpu.attr[0].size = 4; s_gpu.attr[0].data = POS; s_gpu.attr[0].count = 1;
    s_gpu.attr[1].size = (uint32_t)nweights; s_gpu.attr[1].data = weights; s_gpu.attr[1].count = 1;
    s_gpu.attr[2].size = 3; s_gpu.attr[2].data = NRM; s_gpu.attr[2].count = 1;
}

/* the expected blend, written out: position (with translation), normal (without), sum of weights */
static void expect(int mode, float e[3], float n[3], float *wsum)
{
    int cnt = COUNT[mode], i, k;
    float rest = 1.0f;
    for (k = 0; k < 3; k++) e[k] = n[k] = 0.0f;
    *wsum = 0.0f;
    for (i = 0; i < cnt; i++) {
        const float *m = BONE[i];
        float w = (mode & 1) && i == cnt - 1 ? rest : weights[i];
        rest -= w;
        *wsum += w;
        for (k = 0; k < 3; k++) {
            e[k] += w * (m[4 * k] * POS[0] + m[4 * k + 1] * POS[1] + m[4 * k + 2] * POS[2] + m[4 * k + 3]);
            n[k] += w * (m[4 * k] * NRM[0] + m[4 * k + 1] * NRM[1] + m[4 * k + 2] * NRM[2]);
        }
    }
}

int main(void)
{
    char what[96];
    float e[3], n[3], we[3], wn[3], ws, in[4];
    int mode, k;

    /* how many matrices each mode blends; anything else is rigid */
    for (mode = 0; mode <= 7; mode++) {
        setup((uint32_t)mode, 4);
        snprintf(what, sizeof what, "mode %d blends %d matrices", mode, COUNT[mode]);
        yes(what, skin_matrices() == COUNT[mode]);
    }
    setup(0xFFFFFFFFu, 4);
    yes("a garbage mode is rigid", skin_matrices() == 0);
    setup(6, 0);
    yes("no weights (attribute 1 off) is rigid", skin_matrices() == 0);

    /* every blending mode, weights that don't add up to 1 in the even modes */
    weights[0] = 0.1f; weights[1] = 0.2f; weights[2] = 0.3f; weights[3] = 0.25f;
    for (mode = 1; mode <= 6; mode++) {
        setup((uint32_t)mode, sent(mode));
        expect(mode, we, wn, &ws);
        snprintf(what, sizeof what, "mode %d: skin_vertex takes the vertex", mode);
        yes(what, skin_vertex(0, POS, NRM, e, n, NULL) == 1);
        snprintf(what, sizeof what, "mode %d: blended position", mode);
        for (k = 0; k < 3; k++) near(what, k, e[k], we[k]);
        snprintf(what, sizeof what, "mode %d: blended normal", mode);
        for (k = 0; k < 3; k++) near(what, k, n[k], wn[k]);
        /* the same position without a normal asked for */
        float e2[3], ws2 = -1.0f;
        snprintf(what, sizeof what, "mode %d: position alone, sum of weights", mode);
        yes(what, skin_vertex(0, POS, NULL, e2, NULL, &ws2) == 1);
        for (k = 0; k < 3; k++) near(what, k, e2[k], we[k]);
        near(what, 3, ws2, ws);
        /* what the composite matrix gets */
        snprintf(what, sizeof what, "mode %d: ffp_vertex uses the blended position", mode);
        yes(what, ffp_part(0, in) == 1);
        for (k = 0; k < 3; k++) near(what, k, in[k], we[k]);
        snprintf(what, sizeof what, "mode %d: ffp_vertex's w is the sum of the weights", mode);
        near(what, 3, in[3], ws);
        /* what the lights see */
        snprintf(what, sizeof what, "mode %d: lit_color uses the blended position and normal", mode);
        yes(what, lit_part(0, e, n) == 1);
        for (k = 0; k < 3; k++) near(what, k, e[k], we[k]);
        for (k = 0; k < 3; k++) near(what, k + 3, n[k], wn[k]);
    }

    /* in the odd modes the last bone takes what is missing to 1: 2 matrices, weight 0.25 */
    weights[0] = 0.25f;
    setup(1, 1);
    skin_vertex(0, POS, NULL, e, NULL, &ws);
    near("mode 1: last weight is 1 - w0", 0, e[0], 0.25f * 11.0f + 0.75f * 1.0f);
    near("mode 1: last weight is 1 - w0", 1, e[1], 0.25f * 2.0f + 0.75f * 22.0f);
    near("mode 1: the weights add up to 1", 0, ws, 1.0f);

    /* a rigid batch keeps the old path untouched */
    setup(0, 4);
    yes("rigid: ffp_vertex takes the vertex", ffp_part(0, in) == 1);
    for (k = 0; k < 4; k++) near("rigid: ffp_vertex gets the vertex as fetched", k, in[k], POS[k]);
    yes("rigid: lit_color takes the vertex", lit_part(0, e, n) == 1);
    near("rigid: lit_color's eye position is model-view 0's", 0, e[0], POS[0] + 10.0f);
    near("rigid: lit_color's normal is model-view 0's", 0, n[0], NRM[0]);

    /* a vertex whose weights can't be read is refused, as one whose position can't be */
    weights[0] = 0.5f;
    setup(2, 2);
    s_gpu.attr[1].broken = 1;
    yes("unreadable weights: skin_matrices still says blended", skin_matrices() == 2);
    yes("unreadable weights: skin_vertex refuses", skin_vertex(0, POS, NRM, e, n, NULL) == 0);
    yes("unreadable weights: ffp_vertex refuses", ffp_part(0, in) == 0);
    yes("unreadable weights: lit_color refuses", lit_part(0, e, n) == 0);

    printf("%d of %d checks passed\n", checks - fails, checks);
    return fails != 0;
}
