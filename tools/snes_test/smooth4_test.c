/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * Test for smooth4. Prints what is checked and pass or fail, never a weight.
 * Build: cc -std=c11 smooth4.c smooth4_test.c -lm
 * Only the frequency check uses floating point; the unit itself has none.
 */
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "smooth4.h"

#define PLACES SMOOTH4_PLACES
#define UNITY SMOOTH4_UNITY
#define GRID 512 /* reference points per sample distance */
#define LOWEST (-32768)
#define HIGHEST 32766

static int failures;

static void report(bool ok, const char *what)
{
    printf("%s  %s\n", ok ? "pass" : "FAIL", what);
    if (!ok)
        failures++;
}

/* ---- Reference: the curve built up from one box, in whole numbers ---- */

/* The exact weight of sample i at place p is exact[p][i] / exact_unit. */
static int64_t exact[PLACES][4];
static const int64_t exact_unit = INT64_C(6) * GRID * GRID * GRID / UNITY;

static void build_reference(void)
{
    static int64_t curve[4 * GRID];

    for (int k = 0; k < 4 * GRID; k++)
        curve[k] = k < GRID;

    /* From the top down, so that curve[k - GRID] is still the old one. */
    for (int boxes = 2; boxes <= 4; boxes++)
        for (int k = 4 * GRID - 1; k >= 0; k--) {
            const int64_t shifted = k >= GRID ? curve[k - GRID] : 0;

            curve[k] = k * curve[k] + (int64_t)(boxes * GRID - k) * shifted;
        }

    for (int p = 0; p < PLACES; p++)
        for (int i = 0; i < 4; i++)
            exact[p][i] = curve[(3 - i) * GRID + 2 * p + 1];
}

/* ---- Reference for the arithmetic, written differently from the unit ---- */

static int64_t floor_div(int64_t a, int64_t b)
{
    int64_t r = a % b;

    if (r < 0)
        r += b;
    return (a - r) / b;
}

static int64_t expected_output(const int16_t w[4], const int16_t s[4])
{
    int64_t sum = 0;

    for (int i = 0; i < 3; i++)
        sum += floor_div((int64_t)s[i] * w[i], UNITY);
    while (sum > 32767)
        sum -= 65536;
    while (sum < -32768)
        sum += 65536;
    sum += floor_div((int64_t)s[3] * w[3], UNITY);
    sum = sum > 32767 ? 32767 : sum < -32768 ? -32768 : sum;
    return 2 * floor_div(sum, 2);
}

static uint32_t random_state = 1;

static uint32_t next_random(void)
{
    random_state ^= random_state << 13;
    random_state ^= random_state >> 17;
    random_state ^= random_state << 5;
    return random_state;
}

static void random_samples(int16_t s[4])
{
    for (int i = 0; i < 4; i++)
        s[i] = (int16_t)(2 * (int32_t)(next_random() >> 17) + LOWEST);
}

static void corner_samples(int16_t s[4], int corner)
{
    for (int i = 0; i < 4; i++)
        s[i] = corner >> i & 1 ? HIGHEST : LOWEST;
}

/* ---- Checks ---- */

static void check_weights(const struct smooth4_weights *w)
{
    bool reference = true, sums = true, sign = true, close = true;
    bool mirror = true, order = true, ties = true;

    for (int p = 0; p < PLACES; p++) {
        int64_t exact_sum = 0;
        int sum = 0;

        for (int i = 0; i < 4; i++) {
            const int64_t value = w->row[p][i];
            const int64_t error = value * exact_unit - exact[p][i];

            sum += w->row[p][i];
            exact_sum += exact[p][i];
            sign = sign && value >= 0;
            close = close && error < exact_unit && -error < exact_unit;
            mirror = mirror && value == w->row[PLACES - 1 - p][3 - i];
            ties = ties && 2 * (exact[p][i] % exact_unit) != exact_unit;
        }
        sums = sums && sum == UNITY;
        reference = reference && exact_sum == exact_unit * UNITY;
        ties = ties && exact[p][0] % exact_unit != exact[p][2] % exact_unit;
        if (p > 0)
            order = order && w->row[p][0] <= w->row[p - 1][0] &&
                    w->row[p][1] <= w->row[p - 1][1] &&
                    w->row[p][2] >= w->row[p - 1][2] &&
                    w->row[p][3] >= w->row[p - 1][3];
    }
    report(reference, "reference: exact fractions add up to exactly 1 at all 256 places");
    report(sums, "weights add up to exactly 2048 at all 256 places");
    report(sign, "no weight is negative");
    report(close, "every weight is less than 1 from its exact value");
    report(mirror, "place p and place 255-p mirror each other exactly");
    report(order, "later samples' weights never fall, earlier samples' never rise");
    report(ties, "rounding never meets a tie");
}

static bool shape_ok(int near, int left, int right, int far)
{
    const int apart = left > right ? left - right : right - left;

    /* "About equally": within 1 % of 1.0. "Practically nothing": at most 1. */
    return near > left && near > right && 100 * apart <= UNITY && far <= 1;
}

static void check_ends(const struct smooth4_weights *w)
{
    const int16_t *a = w->row[0], *b = w->row[PLACES - 1];

    report(shape_ok(a[1], a[0], a[2], a[3]),
           "place 0: second most, first and third about equal, fourth nothing");
    report(shape_ok(b[2], b[3], b[1], b[0]),
           "place 255: third most, second and fourth about equal, first nothing");
}

static void check_repeatable(void)
{
    static struct smooth4_weights a, b;

    memset(&a, 0x00, sizeof a);
    memset(&b, 0xFF, sizeof b);
    smooth4_prepare(&a);
    smooth4_prepare(&b);
    report(memcmp(&a, &b, sizeof a) == 0,
           "preparing twice gives the same, whatever was in the memory");
}

/* Made-up weights that break the sum rule, so that each step shows. */
static void check_steps(void)
{
    static const struct {
        int16_t weight[4], sample[4];
        int16_t result;
        const char *what;
    } cases[] = {
        {{1, 0, 0, 0}, {-2, 0, 0, 0}, -2, "step 1 rounds down, not towards zero"},
        {{1, 0, 0, 0}, {2, 0, 0, 0}, 0, "step 1 rounds a small positive to 0"},
        {{1, 1, 1, 1}, {1024, 1024, 1024, 1024}, 0,
         "step 1 rounds each sample before adding (positive)"},
        {{1, 1, 1, 1}, {-2, -2, -2, -2}, -4,
         "step 1 rounds each sample before adding (negative)"},
        {{UNITY, UNITY, UNITY, UNITY}, {20000, 20000, 0, 0}, -25536,
         "step 2 wraps past the top"},
        {{UNITY, UNITY, UNITY, UNITY}, {0, -20000, -20000, 0}, 25536,
         "step 2 wraps past the bottom"},
        {{UNITY, UNITY, UNITY, UNITY}, {20000, 0, 0, 20000}, 32766,
         "step 3 is limited at the top and doesn't wrap"},
        {{UNITY, UNITY, UNITY, UNITY}, {-20000, 0, 0, -20000}, -32768,
         "step 3 is limited at the bottom and doesn't wrap"},
        {{UNITY, UNITY, UNITY, UNITY}, {20000, 20000, 0, -20000}, -32768,
         "step 2 wraps before step 3 limits"},
        {{UNITY / 2, 0, 0, 0}, {-6, 0, 0, 0}, -4,
         "step 4 clears the lowest bit of a negative number downwards"},
    };
    static struct smooth4_weights w;

    for (size_t c = 0; c < sizeof cases / sizeof cases[0]; c++) {
        memcpy(w.row[77], cases[c].weight, sizeof w.row[77]);
        report(smooth4_apply(&w, cases[c].sample, 77) == cases[c].result,
               cases[c].what);
    }
}

static void check_against_reference(const struct smooth4_weights *w)
{
    static struct smooth4_weights odd;
    bool corners = true, randoms = true, made_up = true;
    int16_t s[4];

    for (int p = 0; p < PLACES; p++)
        for (int corner = 0; corner < 16; corner++) {
            corner_samples(s, corner);
            corners = corners && smooth4_apply(w, s, (uint8_t)p) ==
                                     expected_output(w->row[p], s);
        }
    for (int n = 0; n < 2000000; n++) {
        const uint8_t p = (uint8_t)(next_random() >> 24);

        random_samples(s);
        randoms = randoms &&
                  smooth4_apply(w, s, p) == expected_output(w->row[p], s);
        for (int i = 0; i < 4; i++)
            odd.row[p][i] = (int16_t)(next_random() >> 20);
        made_up = made_up &&
                  smooth4_apply(&odd, s, p) == expected_output(odd.row[p], s);
    }
    report(corners, "all 16 extreme sample sets at all places match a second version");
    report(randoms, "2,000,000 random sample sets match a second version");
    report(made_up, "2,000,000 random sets with made-up weights match it too");
}

static void check_no_overflow(const struct smooth4_weights *w)
{
    bool inside = true;
    int16_t s[4];

    /* The sum rises with every sample, so the extremes are enough. */
    for (int p = 0; p < PLACES; p++)
        for (int corner = 0; corner < 8; corner++) {
            int64_t sum = 0;

            corner_samples(s, corner);
            for (int i = 0; i < 3; i++)
                sum += floor_div((int64_t)s[i] * w->row[p][i], UNITY);
            inside = inside && sum >= -32768 && sum <= 32767;
        }
    report(inside, "step 2 stays inside 16 bits for every valid input");
}

static void check_constant(const struct smooth4_weights *w)
{
    bool steady = true, bottom = true;

    for (int p = 0; p < PLACES; p++)
        for (int32_t c = LOWEST; c <= HIGHEST; c += 2) {
            const int16_t v = (int16_t)c;
            const int16_t s[4] = {v, v, v, v};
            const int32_t lost = c - smooth4_apply(w, s, (uint8_t)p);

            steady = steady && (lost == 0 || lost == 2 || lost == 4);
            if (c == LOWEST)
                bottom = bottom && lost == 0;
        }
    report(steady, "every constant input at every place comes out 0 to 2 smallest steps lower");
    report(bottom, "four samples at -32768 give exactly -32768 at every place");
}

static bool mirrors(const struct smooth4_weights *w, const int16_t s[4], int p)
{
    const int16_t back[4] = {s[3], s[2], s[1], s[0]};

    return smooth4_apply(w, s, (uint8_t)p) ==
           smooth4_apply(w, back, (uint8_t)(PLACES - 1 - p));
}

static void check_mirrored_input(const struct smooth4_weights *w)
{
    bool same = true;
    int16_t s[4];

    for (int p = 0; p < PLACES; p++) {
        for (int corner = 0; corner < 16; corner++) {
            corner_samples(s, corner);
            same = same && mirrors(w, s, p);
        }
        for (int n = 0; n < 4000; n++) {
            random_samples(s);
            same = same && mirrors(w, s, p);
        }
    }
    report(same, "mirrored samples at the mirrored place give the same output");
}

static void check_frequency(const struct smooth4_weights *w)
{
    const double pi = acos(-1.0);
    const double whole = (double)PLACES * UNITY;
    double rounding = 0.0, worst = 0.0, notch = 0.0;

    for (int p = 0; p < PLACES; p++)
        for (int i = 0; i < 4; i++)
            rounding += fabs(w->row[p][i] - (double)exact[p][i] / (double)exact_unit);
    rounding /= whole;

    for (int step = 0; step <= 8 * 64; step++) {
        const double f = step / 64.0;
        const double ideal = step ? pow(sin(pi * f) / (pi * f), 4.0) : 1.0;
        double got = 0.0;

        for (int p = 0; p < PLACES; p++)
            for (int i = 0; i < 4; i++) {
                const double distance = i - 1 - (p + 0.5) / PLACES;

                got += w->row[p][i] * cos(2.0 * pi * f * distance);
            }
        got /= whole;
        worst = fmax(worst, fabs(got - ideal));
        if (step > 0 && step % 64 == 0)
            notch = fmax(notch, fabs(got));
    }
    report(worst <= rounding + 1e-9,
           "frequency response, f = 0 to 8: matches the formula up to rounding");
    report(notch < 1e-12, "notches at f = 1 to 8 are exact");
    printf("      largest difference from the formula: %.1f dB below full level\n",
           -20.0 * log10(worst));
}

int main(void)
{
    static struct smooth4_weights weights;

    build_reference();
    smooth4_prepare(&weights);

    check_weights(&weights);
    check_ends(&weights);
    check_repeatable();
    check_steps();
    check_against_reference(&weights);
    check_no_overflow(&weights);
    check_constant(&weights);
    check_mirrored_input(&weights);
    check_frequency(&weights);

    printf("%s\n", failures ? "RESULT: FAILED" : "RESULT: all passed");
    return failures != 0;
}
