// SPDX-License-Identifier: GPL-3.0-or-later
// Runs cores/xbox/host/xbox_renderer.h (which renderer draws an original Xbox game) through every case
// that matters: the [xbox] renderer row's value -> the switch RECOMP_XBOX_GPU -> what is picked, with a
// graphics card that starts and one that doesn't. Built and run by test_xbox_renderer_default.py; the
// header is included from the folder given with -I, so the test can also run planted faults through it.
#include <cstdio>
#include <cstring>
#include "xbox_renderer.h"

static int failures, checks;
static void check(bool ok, const char *what)
{
    checks++;
    if (!ok) { failures++; std::printf("FAIL %s\n", what); }
}

static int starts;   // how often the graphics card was asked to start
static int card_ok(void *) { starts++; return 1; }
static int card_missing(void *) { starts++; return 0; }

int main()
{
    // the row's default is the graphics card
    check(std::strcmp(XBOX_RENDERER_DEFAULT, "gpu") == 0, "the default row value is gpu");
    // row -> switch: only "software" gives 0; the default, gpu, a missing row and anything unknown give 1
    check(std::strcmp(xbox_renderer_switch("software"), "0") == 0, "software -> RECOMP_XBOX_GPU=0");
    check(std::strcmp(xbox_renderer_switch("gpu"), "1") == 0, "gpu -> RECOMP_XBOX_GPU=1");
    check(std::strcmp(xbox_renderer_switch(XBOX_RENDERER_DEFAULT), "1") == 0, "the default -> RECOMP_XBOX_GPU=1");
    check(std::strcmp(xbox_renderer_switch(nullptr), "1") == 0, "no row -> RECOMP_XBOX_GPU=1");
    check(std::strcmp(xbox_renderer_switch(""), "1") == 0, "an empty row -> RECOMP_XBOX_GPU=1");
    check(std::strcmp(xbox_renderer_switch("Software"), "1") == 0, "an unknown value (case differs) -> the default");
    check(std::strcmp(xbox_renderer_switch("softwarex"), "1") == 0, "an unknown value -> the default");
    // the switch: unset, empty or above 0 asks for the graphics card; 0 or below is software
    check(xbox_renderer_wants_gpu(nullptr), "unset -> graphics card");
    check(xbox_renderer_wants_gpu(""), "empty -> graphics card");
    check(xbox_renderer_wants_gpu("1"), "1 -> graphics card");
    check(xbox_renderer_wants_gpu("2"), "2 -> graphics card");
    check(!xbox_renderer_wants_gpu("0"), "0 -> software");
    check(!xbox_renderer_wants_gpu("-1"), "-1 -> software");
    check(!xbox_renderer_wants_gpu("no"), "a word (atoi 0) -> software");
    // the decision, with a card that starts
    starts = 0;
    check(xbox_renderer_pick(nullptr, card_ok, nullptr) == XBOX_RENDERER_GPU && starts == 1, "unset + a card -> graphics card");
    check(xbox_renderer_pick("1", card_ok, nullptr) == XBOX_RENDERER_GPU && starts == 2, "1 + a card -> graphics card");
    check(xbox_renderer_pick("0", card_ok, nullptr) == XBOX_RENDERER_SOFTWARE_CHOSEN && starts == 2,
          "0 + a card -> software, and the card is not started");
    // with no usable card: software by itself
    starts = 0;
    check(xbox_renderer_pick(nullptr, card_missing, nullptr) == XBOX_RENDERER_SOFTWARE_FALLBACK && starts == 1,
          "unset + no usable card -> software fallback");
    check(xbox_renderer_pick("1", card_missing, nullptr) == XBOX_RENDERER_SOFTWARE_FALLBACK && starts == 2,
          "1 + no usable card -> software fallback");
    check(xbox_renderer_pick(nullptr, nullptr, nullptr) == XBOX_RENDERER_SOFTWARE_FALLBACK,
          "a build without the graphics-card renderer -> software fallback");
    check(xbox_renderer_pick("0", card_missing, nullptr) == XBOX_RENDERER_SOFTWARE_CHOSEN && starts == 2,
          "0 + no usable card -> software as chosen, not a fallback");
    // the whole way from the row, as family.c goes: row -> switch -> pick
    check(xbox_renderer_pick(xbox_renderer_switch(XBOX_RENDERER_DEFAULT), card_ok, nullptr) == XBOX_RENDERER_GPU,
          "default row + a card -> graphics card");
    check(xbox_renderer_pick(xbox_renderer_switch("software"), card_ok, nullptr) == XBOX_RENDERER_SOFTWARE_CHOSEN,
          "software row + a card -> software");
    check(xbox_renderer_pick(xbox_renderer_switch(XBOX_RENDERER_DEFAULT), card_missing, nullptr) == XBOX_RENDERER_SOFTWARE_FALLBACK,
          "default row + no usable card -> software fallback");
    std::printf("%d checks, %d failed\n", checks, failures);
    return failures ? 1 : 0;
}
