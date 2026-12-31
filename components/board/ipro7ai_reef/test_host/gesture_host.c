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
 * gesture_host.c - host checks of src/reef_touch_gesture.c (calibration mapping, median, taps and
 * swipes). Run by test_host/run.sh.
 */
#include <stdio.h>
#include <stdlib.h>

#include "reef_touch_gesture.h"

static int s_fail;

#define CHECK(cond)                                                     \
    do {                                                                \
        if (!(cond)) {                                                  \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);      \
            s_fail++;                                                   \
        }                                                               \
    } while (0)

static void test_map(void)
{
    int x = -1, y = -1;
    const reef_touch_cal_t plain = {.x0 = 200, .x1 = 3900, .y0 = 300, .y1 = 3800, .swap = 0};
    CHECK(reef_touch_map(&plain, 200, 300, 480, 320, &x, &y) == 0 && x == 0 && y == 0);
    CHECK(reef_touch_map(&plain, 3900, 3800, 480, 320, &x, &y) == 0 && x == 479 && y == 319);
    CHECK(reef_touch_map(&plain, 0, 4095, 480, 320, &x, &y) == 0 && x == 0 && y == 319);   /* clamped */

    /* Mirrored and swapped: the screen's x runs on raw Y, falling. */
    const reef_touch_cal_t turned = {.x0 = 3932, .x1 = 300, .y0 = 294, .y1 = 3801, .swap = 1};
    CHECK(reef_touch_map(&turned, 294, 3932, 480, 320, &x, &y) == 0 && x == 0 && y == 0);
    CHECK(reef_touch_map(&turned, 3801, 300, 480, 320, &x, &y) == 0 && x == 479 && y == 319);
    CHECK(reef_touch_map(&turned, 2047, 2116, 480, 320, &x, &y) == 0 && abs(x - 239) <= 1 && abs(y - 159) <= 1);

    const reef_touch_cal_t empty = {.x0 = 100, .x1 = 100, .y0 = 0, .y1 = 4095, .swap = 0};
    CHECK(reef_touch_map(&empty, 100, 100, 480, 320, &x, &y) == -1);
}

static void test_median(void)
{
    int16_t a[5] = {900, 12, 905, 910, 4000};       /* one low and one high outlier */
    CHECK(reef_touch_median(a, 5) == 905);
    int16_t b[1] = {7};
    CHECK(reef_touch_median(b, 1) == 7);
}

/* Presses at (x0, y0), moves in `steps` polls of 20 ms to (x1, y1), releases; returns the event
 * the release gave. */
static reef_touch_ev_t stroke(int x0, int y0, int x1, int y1, int steps)
{
    reef_touch_track_t t = {0};
    uint32_t ms = 1000;
    reef_touch_ev_t ev = reef_touch_track_feed(&t, true, x0, y0, ms);
    CHECK(ev == REEF_TOUCH_EV_PRESS);
    for (int i = 1; i <= steps; i++) {
        ms += 20;
        ev = reef_touch_track_feed(&t, true, x0 + (x1 - x0) * i / steps, y0 + (y1 - y0) * i / steps, ms);
        CHECK(ev == REEF_TOUCH_EV_NONE);
    }
    ms += 20;
    CHECK(reef_touch_track_feed(&t, false, 0, 0, ms) == REEF_TOUCH_EV_NONE);     /* one empty poll: bounce */
    ms += 20;
    return reef_touch_track_feed(&t, false, 0, 0, ms);
}

static void test_gestures(void)
{
    CHECK(stroke(240, 160, 245, 158, 5) == REEF_TOUCH_EV_TAP);
    CHECK(stroke(400, 160, 150, 180, 10) == REEF_TOUCH_EV_SWIPE_LEFT);
    CHECK(stroke(60, 200, 320, 190, 10) == REEF_TOUCH_EV_SWIPE_RIGHT);
    CHECK(stroke(240, 40, 260, 280, 10) == REEF_TOUCH_EV_RELEASE);          /* vertical: neither */
    CHECK(stroke(240, 160, 242, 161, 50) == REEF_TOUCH_EV_RELEASE);         /* held 1 s: not a tap */
    CHECK(stroke(400, 160, 150, 160, 60) == REEF_TOUCH_EV_RELEASE);         /* a slow drag: not a swipe */

    /* A one-poll dropout in the middle of a press does not end it. */
    reef_touch_track_t t = {0};
    CHECK(reef_touch_track_feed(&t, true, 300, 100, 0) == REEF_TOUCH_EV_PRESS);
    CHECK(reef_touch_track_feed(&t, false, 0, 0, 20) == REEF_TOUCH_EV_NONE);
    CHECK(reef_touch_track_feed(&t, true, 200, 100, 40) == REEF_TOUCH_EV_NONE);
    CHECK(reef_touch_track_feed(&t, true, 120, 100, 60) == REEF_TOUCH_EV_NONE);
    CHECK(reef_touch_track_feed(&t, false, 0, 0, 80) == REEF_TOUCH_EV_NONE);
    CHECK(reef_touch_track_feed(&t, false, 0, 0, 100) == REEF_TOUCH_EV_SWIPE_LEFT);
    CHECK(reef_touch_track_feed(&t, false, 0, 0, 120) == REEF_TOUCH_EV_NONE);    /* already released */
}

int main(void)
{
    test_map();
    test_median();
    test_gestures();
    printf("reef_touch_gesture: %s\n", s_fail ? "FAILED" : "ok");
    return s_fail ? 1 : 0;
}
