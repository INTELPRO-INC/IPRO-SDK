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

/* Host test for the camera's data-rate ladder (src/link_rate.c). */
#include <stdio.h>

#include "link_rate.h"

static int failures;

#define CHECK(c)                                                                                     \
    do {                                                                                             \
        if (!(c)) {                                                                                  \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c);                                      \
            failures++;                                                                              \
        }                                                                                            \
    } while (0)

/* frames of 8 fragments a window */
#define FPW (LINK_RATE_WINDOW / 8u)

/* frames of 8 fragments, @p lost of them lost each, 33 ms apart; returns the rung after the last */
static uint8_t frames(link_rate_t *r, unsigned n, unsigned lost, uint32_t *t)
{
    uint8_t rung = r->rung;

    for (unsigned i = 0; i < n; i++) {
        rung = link_rate_frame(r, 8, lost, *t);
        *t += 33u;
    }
    return rung;
}

static void test_steps_down_on_loss(void)
{
    link_rate_t r;
    uint32_t t = 1000;

    link_rate_init(&r, 4, t);
    CHECK(r.rung == 0);
    CHECK(frames(&r, FPW - 1u, 8, &t) == 0);  /* short of a window: no decision yet */
    CHECK(link_rate_frame(&r, 8, 0, t) == 1);  /* most of a window lost */
    CHECK(r.last_sent == LINK_RATE_WINDOW && r.last_lost == 8u * (FPW - 1u));
    CHECK(frames(&r, FPW, 2, &t) == 2);        /* 2 of 8 a frame: over 1 in 10 */
    CHECK(frames(&r, FPW, 8, &t) == 3);
    CHECK(frames(&r, 10u * FPW, 8, &t) == 3);  /* the slowest rung is the floor */
}

static void test_small_loss_stays(void)
{
    link_rate_t r;
    uint32_t t = 0;

    link_rate_init(&r, 4, t);
    r.rung = 2;
    /* 1 in 16 (6 %): neither down nor up, however long it lasts */
    for (int i = 0; i < 200; i++) {
        CHECK(link_rate_frame(&r, 8, (i % 2) == 0 ? 1u : 0u, t) == 2);
        t += 33u;
    }
    /* 3 in 32 (9 %) is still under 1 in 10; 4 in 32 is over */
    CHECK(link_rate_frame(&r, 32, 3, t) == 2 && link_rate_frame(&r, 32, 4, t) == 3);
}

static void test_steps_up_when_clean_and_backs_off(void)
{
    link_rate_t r;
    uint32_t t = 0;

    link_rate_init(&r, 4, t);
    CHECK(frames(&r, FPW, 8, &t) == 1);
    /* clean, but not for LINK_RATE_HOLD_MS yet (20 frames of 33 ms) */
    CHECK(frames(&r, 20, 0, &t) == 1);
    CHECK(frames(&r, 12, 0, &t) == 0 && r.trying);
    /* the try fails: back down, and the next try waits twice as long */
    CHECK(frames(&r, FPW, 4, &t) == 1 && !r.trying && r.hold_ms == 2u * LINK_RATE_HOLD_MS);
    {
        uint32_t t0 = t;
        uint8_t rung = 1;
        while (rung == 1 && t - t0 < 10000u) {
            rung = link_rate_frame(&r, 8, 0, t);
            t += 33u;
        }
        CHECK(rung == 0 && t - t0 >= 2u * LINK_RATE_HOLD_MS && t - t0 < 2u * LINK_RATE_HOLD_MS + 200u);
    }
    /* one clean window is not enough: still a try, the doubled wait kept */
    CHECK(frames(&r, FPW, 0, &t) == 0 && r.trying && r.hold_ms == 2u * LINK_RATE_HOLD_MS);
    /* clean for LINK_RATE_HOLD_MS: it lasted, the wait goes back to the base */
    CHECK(frames(&r, 32, 0, &t) == 0 && !r.trying && r.hold_ms == LINK_RATE_HOLD_MS);
}

static void test_try_failing_after_one_good_window(void)
{
    link_rate_t r;
    uint32_t t = 0;

    /* the pattern seen at 5 MHz: each try upwards gets one clean window, then loses 4 of 32 */
    link_rate_init(&r, 3, t);
    CHECK(frames(&r, FPW, 8, &t) == 1);
    for (int i = 0; i < 4; i++) {
        uint32_t t0 = t;
        while (link_rate_frame(&r, 8, 0, t) == 1) { /* wait for the try */
            t += 33u;
        }
        t += 33u;
        CHECK(r.trying && t - t0 >= (LINK_RATE_HOLD_MS << i) && t - t0 < (LINK_RATE_HOLD_MS << i) + 400u);
        CHECK(frames(&r, FPW, 0, &t) == 0);  /* one clean window */
        CHECK(frames(&r, FPW, 1, &t) == 1);  /* then 4 of 32: back down */
    }
    CHECK(r.hold_ms == LINK_RATE_HOLD_MAX_MS); /* 1, 2, 4, 8 s: capped */
}

static void test_hold_is_capped(void)
{
    link_rate_t r;
    uint32_t t = 0;

    link_rate_init(&r, 3, t);
    r.rung = 1;
    for (int i = 0; i < 8; i++) {
        r.trying = true; /* as if each try upwards failed */
        (void)frames(&r, FPW, 8, &t);
    }
    CHECK(r.hold_ms == LINK_RATE_HOLD_MAX_MS);
}

static void test_air_time(void)
{
    /* 1436 bytes at HT MCS7 (65 Mbps): 36 + 177 us at 20 MHz, twice / four times that narrower */
    CHECK(link_rate_air_us(65000, 20, 1436) == 213u);
    CHECK(link_rate_air_us(65000, 10, 1436) == 426u);
    CHECK(link_rate_air_us(65000, 5, 1436) == 852u);
    CHECK(link_rate_air_us(6500, 5, 1436) == 4u * (36u + 1768u));
    CHECK(link_rate_air_us(0, 20, 100) == 0u && link_rate_air_us(6000, 0, 100) == 0u);
    CHECK(link_rate_air_us(6000, 40, 1) == 36u + 2u); /* wider than 20: no stretch */
}

static void test_edges(void)
{
    link_rate_t r;

    link_rate_init(&r, 0, 0);
    CHECK(r.rungs == 1);
    CHECK(link_rate_frame(&r, 0, 0, 0) == 0); /* nothing sent: nothing learnt */
    CHECK(link_rate_frame(&r, LINK_RATE_WINDOW, 40, 0) == 0 && r.sent == 0); /* lost > sent clamped; one rung */
    CHECK(r.last_lost == LINK_RATE_WINDOW);
    link_rate_init(&r, 2, 0);
    CHECK(link_rate_frame(&r, 60000, 0, 0) == 0 && link_rate_frame(&r, 60000, 0, 0) == 0);
}

int main(void)
{
    test_steps_down_on_loss();
    test_small_loss_stays();
    test_steps_up_when_clean_and_backs_off();
    test_hold_is_capped();
    test_try_failing_after_one_good_window();
    test_air_time();
    test_edges();
    if (failures != 0) {
        printf("link_rate_test: %d failure(s)\n", failures);
        return 1;
    }
    printf("link_rate_test: all passed\n");
    return 0;
}
