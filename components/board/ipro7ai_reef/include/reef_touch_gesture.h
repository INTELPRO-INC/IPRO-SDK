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

/**
 * @file reef_touch_gesture.h
 * @brief Board-free half of the touch screen: raw XPT2046 readings to screen pixels, and a
 *        press / release tracker that turns one touch into a tap or a left / right swipe.
 *        No hardware, no RTOS: test_host/gesture_host.c runs it on the host.
 */
#ifndef REEF_TOUCH_GESTURE_H
#define REEF_TOUCH_GESTURE_H

#include <stdbool.h>
#include <stdint.h>

/* Raw readings (0..4095) at the screen's left / right edges (x0, x1) and top / bottom edges
 * (y0, y1); x0 > x1 for a mirrored axis. swap: the screen's x follows the controller's Y
 * channel (and y its X channel), as on a panel turned to landscape. */
typedef struct {
    int16_t x0, x1, y0, y1;
    uint8_t swap;
} reef_touch_cal_t;

/* Screen pixel of a raw reading, clamped to the w x h screen. -1 when the calibration has an
 * empty range (x0 == x1 or y0 == y1). */
int reef_touch_map(const reef_touch_cal_t *cal, int raw_x, int raw_y, int w, int h, int *sx, int *sy);

/* The median of n values (n <= 16); the array is sorted in place. */
int reef_touch_median(int16_t *v, int n);

typedef enum { REEF_TOUCH_EV_NONE = 0, REEF_TOUCH_EV_PRESS, REEF_TOUCH_EV_TAP, REEF_TOUCH_EV_SWIPE_LEFT,
               REEF_TOUCH_EV_SWIPE_RIGHT, REEF_TOUCH_EV_RELEASE } reef_touch_ev_t;

#define REEF_TOUCH_TAP_SLOP_PX   24      /* a tap moves less than this either way */
#define REEF_TOUCH_TAP_MAX_MS    700
#define REEF_TOUCH_SWIPE_MIN_PX  80      /* horizontal travel of a swipe */
#define REEF_TOUCH_SWIPE_MAX_MS  900
#define REEF_TOUCH_UP_POLLS      2       /* polls without pressure before a release counts (bounce) */

typedef struct {
    bool down;
    uint8_t up_polls;
    int x0, y0, x, y;
    uint32_t t0, t;
} reef_touch_track_t;

/* One poll: pressed with the screen point (x, y) at now_ms. Returns REEF_TOUCH_EV_PRESS on the
 * first pressed poll, and on the release REEF_TOUCH_EV_TAP, _SWIPE_LEFT / _RIGHT (the finger moved
 * that way) or _RELEASE (neither); REEF_TOUCH_EV_NONE otherwise. */
reef_touch_ev_t reef_touch_track_feed(reef_touch_track_t *t, bool pressed, int x, int y, uint32_t now_ms);

const char *reef_touch_ev_name(reef_touch_ev_t ev);

#endif /* REEF_TOUCH_GESTURE_H */
