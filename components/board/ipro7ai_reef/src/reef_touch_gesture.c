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
 * reef_touch_gesture.c - raw touch readings to pixels, and taps / swipes. See reef_touch_gesture.h.
 * Same logic as apps/ai/ipro_reef_voice_panel/src/touch_gesture.c.
 */
#include "reef_touch_gesture.h"

#include <stdlib.h>

static int scale(int raw, int lo, int hi, int size)
{
    int v = (raw - lo) * (size - 1) / (hi - lo);
    return v < 0 ? 0 : v > size - 1 ? size - 1 : v;
}

int reef_touch_map(const reef_touch_cal_t *cal, int raw_x, int raw_y, int w, int h, int *sx, int *sy)
{
    if (cal->x0 == cal->x1 || cal->y0 == cal->y1 || w < 1 || h < 1) {
        return -1;
    }
    const int a = cal->swap ? raw_y : raw_x;   /* the channel that runs along the screen's x */
    const int b = cal->swap ? raw_x : raw_y;
    *sx = scale(a, cal->x0, cal->x1, w);
    *sy = scale(b, cal->y0, cal->y1, h);
    return 0;
}

int reef_touch_median(int16_t *v, int n)
{
    for (int i = 1; i < n; i++) {               /* insertion sort: n is a handful */
        const int16_t k = v[i];
        int j = i - 1;
        while (j >= 0 && v[j] > k) {
            v[j + 1] = v[j];
            j--;
        }
        v[j + 1] = k;
    }
    return n > 0 ? v[n / 2] : 0;
}

static reef_touch_ev_t classify(const reef_touch_track_t *t)
{
    const int dx = t->x - t->x0, dy = t->y - t->y0;
    const uint32_t dt = t->t - t->t0;
    if (abs(dx) >= REEF_TOUCH_SWIPE_MIN_PX && abs(dx) > 2 * abs(dy) && dt <= REEF_TOUCH_SWIPE_MAX_MS) {
        return dx < 0 ? REEF_TOUCH_EV_SWIPE_LEFT : REEF_TOUCH_EV_SWIPE_RIGHT;
    }
    if (abs(dx) < REEF_TOUCH_TAP_SLOP_PX && abs(dy) < REEF_TOUCH_TAP_SLOP_PX && dt <= REEF_TOUCH_TAP_MAX_MS) {
        return REEF_TOUCH_EV_TAP;
    }
    return REEF_TOUCH_EV_RELEASE;
}

reef_touch_ev_t reef_touch_track_feed(reef_touch_track_t *t, bool pressed, int x, int y, uint32_t now_ms)
{
    if (pressed) {
        t->up_polls = 0;
        t->x = x;
        t->y = y;
        t->t = now_ms;
        if (!t->down) {
            t->down = true;
            t->x0 = x;
            t->y0 = y;
            t->t0 = now_ms;
            return REEF_TOUCH_EV_PRESS;
        }
        return REEF_TOUCH_EV_NONE;
    }
    if (!t->down || ++t->up_polls < REEF_TOUCH_UP_POLLS) {
        return REEF_TOUCH_EV_NONE;
    }
    t->down = false;
    t->up_polls = 0;
    return classify(t);                         /* t->x / t->y / t->t: the last pressed poll */
}

const char *reef_touch_ev_name(reef_touch_ev_t ev)
{
    static const char *const N[] = {"none", "press", "tap", "swipe left", "swipe right", "release"};
    return (unsigned)ev < sizeof N / sizeof N[0] ? N[ev] : "?";
}
