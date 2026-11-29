/*
 * Copyright (c) 2026 IntelPro Technology Co., Ltd.
 * All rights reserved.
 *
 * This software and associated documentation files (the "Software") are
 * proprietary and confidential to IntelPro Technology Co., Ltd..
 *
 * Access to and use of this Software is limited exclusively to authorized 
 * customers and partners of IntelPro Technology Co., Ltd. who have entered into a 
 * valid license or non-disclosure agreement.
 *
 * Unauthorized copying, modification, distribution, or reverse engineering 
 * of this Software, via any medium, is strictly prohibited without 
 * prior written permission from IntelPro Technology Co., Ltd..
 *
 * SPDX-License-Identifier: Proprietary
 */

/*
 * Host test for the key state machine (evk_keys.c, EVK_KEYS_HOST_TEST): debounce, short press,
 * long press while held, nothing on the release after a long press, bounce rejection.
 */
#include <stdio.h>

#include "evk_keys.h"

static int s_fail;

#define CHECK(c, ...)                         \
    do {                                      \
        if (!(c)) {                           \
            printf("FAIL %d: ", __LINE__);    \
            printf(__VA_ARGS__);              \
            printf("\n");                     \
            s_fail++;                         \
        }                                     \
    } while (0)

/* Feed @p n samples of @p raw, 10 ms apart from *t; count the events seen. */
static void feed(evk_key_sm_t *sm, uint32_t *t, int raw, int n, int *shorts, int *longs)
{
    for (int i = 0; i < n; i++) {
        evk_key_event_t ev = evk_key_sm_step(sm, raw != 0, *t);
        *t += EVK_KEY_POLL_MS;
        *shorts += ev == EVK_KEY_EV_SHORT;
        *longs += ev == EVK_KEY_EV_LONG;
    }
}

static void test_short(void)
{
    evk_key_sm_t sm = { 0 };
    uint32_t t = 0;
    int s = 0, l = 0;

    feed(&sm, &t, 1, 20, &s, &l);   /* 200 ms down */
    CHECK(sm.down && s == 0 && l == 0, "down after debounce, no event yet (s %d l %d)", s, l);
    feed(&sm, &t, 0, 10, &s, &l);
    CHECK(!sm.down && s == 1 && l == 0, "one SHORT on release (s %d l %d)", s, l);
}

static void test_long(void)
{
    evk_key_sm_t sm = { 0 };
    uint32_t t = 1000;
    int s = 0, l = 0;

    feed(&sm, &t, 1, 70, &s, &l);   /* 700 ms: not long yet */
    CHECK(l == 0, "no LONG before %u ms", (unsigned)EVK_KEY_LONG_MS);
    feed(&sm, &t, 1, 50, &s, &l);   /* 1200 ms held */
    CHECK(l == 1, "exactly one LONG while held (l %d)", l);
    feed(&sm, &t, 0, 10, &s, &l);
    CHECK(s == 0 && l == 1, "no SHORT on release after LONG (s %d l %d)", s, l);
}

static void test_bounce(void)
{
    evk_key_sm_t sm = { 0 };
    uint32_t t = 0;
    int s = 0, l = 0;

    for (int i = 0; i < 10; i++) {   /* 1-2 sample glitches never reach the 3-sample debounce */
        feed(&sm, &t, 1, 2, &s, &l);
        feed(&sm, &t, 0, 1, &s, &l);
    }
    CHECK(!sm.down && s == 0 && l == 0, "glitches ignored (down %d s %d l %d)", sm.down, s, l);
    feed(&sm, &t, 1, 3, &s, &l);
    CHECK(sm.down, "3 stable samples press");
}

static void test_held_at_start(void)
{
    evk_key_sm_t sm = { 0 };
    uint32_t t = 0;
    int s = 0, l = 0;

    evk_key_sm_arm(&sm, true);       /* key already down when the library starts (held, or stuck low) */
    CHECK(sm.wait_release, "blocked while held at start");
    feed(&sm, &t, 1, 500, &s, &l);   /* 5 s still down: no LONG for a press that never began */
    CHECK(!sm.down && s == 0 && l == 0, "no event while held at start (down %d s %d l %d)", sm.down, s, l);
    feed(&sm, &t, 0, 2, &s, &l);     /* a 2-sample release is a glitch: still blocked */
    feed(&sm, &t, 1, 5, &s, &l);
    CHECK(sm.wait_release && s == 0 && l == 0, "release must pass the debounce too");
    feed(&sm, &t, 0, 3, &s, &l);     /* a real release unblocks it, and is not an event */
    CHECK(!sm.wait_release && s == 0 && l == 0, "unblocked by a release (s %d l %d)", s, l);
    feed(&sm, &t, 1, 10, &s, &l);
    feed(&sm, &t, 0, 5, &s, &l);
    CHECK(s == 1 && l == 0, "the next press is a normal SHORT (s %d l %d)", s, l);

    evk_key_sm_t up = { 0 };
    evk_key_sm_arm(&up, false);      /* released at start: works at once */
    s = l = 0;
    feed(&up, &t, 1, 10, &s, &l);
    feed(&up, &t, 0, 5, &s, &l);
    CHECK(!up.wait_release && s == 1, "released at start: SHORT at once (s %d)", s);
}

static void test_wrap(void)
{
    evk_key_sm_t sm = { 0 };
    uint32_t t = 0xFFFFFF00u;        /* tick counter wraps while the key is held */
    int s = 0, l = 0;

    feed(&sm, &t, 1, 100, &s, &l);
    CHECK(l == 1, "LONG across the 32-bit wrap (l %d)", l);
}

int main(void)
{
    test_short();
    test_long();
    test_bounce();
    test_held_at_start();
    test_wrap();
    CHECK(evk_key_name(EVK_KEY_USER)[0] == 'U' && evk_key_name(EVK_KEY_BOOT)[0] == 'B', "names");
    printf("%s: keys host test\n", s_fail ? "FAILED" : "OK");
    return s_fail != 0;
}
