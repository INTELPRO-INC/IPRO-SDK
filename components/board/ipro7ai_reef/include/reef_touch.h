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
 * @file reef_touch.h
 * @brief The standard LCD's XPT2046 resistive touch (Waveshare 3.5inch RPi LCD (G)).
 *
 * CS on GPIO34 (J_IO 26), PENIRQ on GPIO10 (J_IO 11, also the SW3 key), the data lines are the
 * LCD's SPI0 pads, bit-banged between LCD transfers (reef_spi0_take(REEF_SPI0_TOUCH)). A task polls
 * every 20 ms while PENIRQ is low or a press is in progress: pressure Z1 + 4095 - Z2 >= 300, then
 * the median of 5 X / Y readings, mapped to screen pixels with the calibration measured on a
 * Reef V4 (BOARD_TOUCH_CAL_*, for BOARD_LCD_MADCTL). Presses become taps and left / right swipes (reef_touch_gesture.h).
 *
 * Call reef_lcd_init() first: it parks the touch CS high.
 */
#ifndef REEF_TOUCH_H
#define REEF_TOUCH_H

#include <stdbool.h>
#include <stdint.h>

#include "reef_touch_gesture.h"

typedef struct {
    reef_touch_ev_t ev;     /* REEF_TOUCH_EV_PRESS, then one of TAP / SWIPE_LEFT / SWIPE_RIGHT / RELEASE */
    int16_t x, y;           /* the point now (on a release: the last pressed one) */
    int16_t x0, y0;         /* where the press started */
    uint16_t ms;            /* how long the press lasted (release events) */
} reef_touch_event_t;

/* Called from the touch task (priority 2). Take lv_lock() before touching LVGL objects. */
typedef void (*reef_touch_cb_t)(const reef_touch_event_t *e, void *ctx);

typedef struct {
    uint32_t presses, taps, swipes_left, swipes_right, others;
} reef_touch_stats_t;

/** Configure CS and PENIRQ and start the poll task. 0 on success. */
int reef_touch_init(void);

/** One callback for presses and gestures (NULL to drop them). */
void reef_touch_set_callback(reef_touch_cb_t cb, void *ctx);

/** True while pressed; *x / *y get the last point seen (either may be NULL). */
bool reef_touch_point(int *x, int *y);

void reef_touch_set_cal(const reef_touch_cal_t *cal);
void reef_touch_get_cal(reef_touch_cal_t *cal);
void reef_touch_get_stats(reef_touch_stats_t *st);

#endif /* REEF_TOUCH_H */
