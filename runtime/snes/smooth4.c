/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "smooth4.h"

/* One sample distance, in half steps: places lie in the middle of 256 steps. */
#define SPAN (2 * SMOOTH4_PLACES)

/* An exact weight is a whole numerator over this. */
#define DENOMINATOR (6 * (SPAN * SPAN / SMOOTH4_UNITY) * SPAN)

/* Numerator for a sample that is 2*SPAN - n half steps from the place. */
static int32_t tail(int32_t n)
{
    return n * n * n;
}

/* Numerator for a sample that is n half steps from the place, n <= SPAN. */
static int32_t core(int32_t n)
{
    const int32_t span = SPAN;

    return 3 * n * n * n - 6 * span * n * n + 4 * span * span * span;
}

/* Numerators are odd and the denominator is a multiple of 4: never a tie. */
static int32_t nearest(int32_t numerator)
{
    return (numerator + DENOMINATOR / 2) / DENOMINATOR;
}

void smooth4_prepare(struct smooth4_weights *weights)
{
    for (int32_t place = 0; place < SMOOTH4_PLACES / 2; place++) {
        const int32_t after = 2 * place + 1;  /* half steps past sample 1 */
        const int32_t before = SPAN - after;  /* half steps up to sample 2 */
        int32_t w[4];

        /* Where the curve is flat: to the nearest whole number. */
        w[1] = nearest(core(after));
        w[3] = nearest(tail(after));

        /*
         * Where it is steep: down first, then hand out what is missing to
         * the full sum. That is always 0, 1 or 2 (DESIGN.md, section 3).
         */
        const int32_t oldest = tail(before);
        const int32_t third = core(before);

        w[0] = oldest / DENOMINATOR;
        w[2] = third / DENOMINATOR;

        const int32_t missing = SMOOTH4_UNITY - (w[0] + w[1] + w[2] + w[3]);

        if (missing == 2) {
            w[0]++;
            w[2]++;
        } else if (missing == 1) {
            if (oldest % DENOMINATOR > third % DENOMINATOR)
                w[0]++;
            else
                w[2]++;
        }

        /* The mirrored place uses the same four, the other way round. */
        for (int i = 0; i < 4; i++) {
            weights->row[place][i] = (int16_t)w[i];
            weights->row[SMOOTH4_PLACES - 1 - place][3 - i] = (int16_t)w[i];
        }
    }
}

/* sample * weight / SMOOTH4_UNITY, rounded towards minus infinity. */
static int32_t share(int16_t sample, int16_t weight)
{
    const int32_t product = (int32_t)sample * weight;
    const int32_t quotient = product / SMOOTH4_UNITY;

    return product % SMOOTH4_UNITY < 0 ? quotient - 1 : quotient;
}

/* Keep 16 bits and read them as a signed number. */
static int32_t wrap16(int32_t value)
{
    const int32_t low = (int32_t)((uint32_t)value & 0xFFFFu);

    return low > INT16_MAX ? low - 0x10000 : low;
}

int16_t smooth4_apply(const struct smooth4_weights *weights,
                      const int16_t samples[4], uint8_t place)
{
    const int16_t *w = weights->row[place];
    int32_t sum;

    /*
     * The first three wrap, the last one is limited. With the weights from
     * smooth4_prepare() neither ever happens (DESIGN.md, section 4).
     */
    sum = wrap16(share(samples[0], w[0]) + share(samples[1], w[1]) +
                 share(samples[2], w[2]));
    sum += share(samples[3], w[3]);

    if (sum > INT16_MAX)
        sum = INT16_MAX;
    else if (sum < INT16_MIN)
        sum = INT16_MIN;

    return (int16_t)(sum & ~INT32_C(1));
}
