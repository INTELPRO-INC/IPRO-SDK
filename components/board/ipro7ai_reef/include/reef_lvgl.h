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
 * @file reef_lvgl.h
 * @brief LVGL v9 on the Reef's standard LCD: a 480x320 RGB565 display drawn in 40-line strips
 *        straight to the panel, the touch as an LVGL pointer, and the LVGL task.
 *
 * reef_lvgl_begin() brings up the LCD (reef_lcd_init), the touch (reef_touch_init), lv_init(),
 * the display, the pointer and components/3rdparty/lvgl's handler task (~30 passes a second).
 * Build LVGL objects under lv_lock() from any task other than the LVGL one.
 *
 * With CONFIG_REEF_LVGL_SHOT a copy of every flushed strip is kept in a PSRAM frame (300 KB) and
 * reef_lvgl_shot() (shell `lvgl shot`) prints the screen on the console (run-length coded, base64 lines between
 * REEF-SHOT-BEGIN / REEF-SHOT-END); components/board/ipro7ai_reef/tools/reef_shot.py turns the
 * log into a PNG.
 */
#ifndef REEF_LVGL_H
#define REEF_LVGL_H

#include <stdint.h>

#include "lvgl/lvgl.h"

/** 0 on success. The LCD failing is reported and the display still created. */
int reef_lvgl_begin(void);

lv_display_t *reef_lvgl_display(void);
lv_indev_t *reef_lvgl_pointer(void);

/** Frames LVGL finished drawing in the last second (0 while nothing changes on screen). */
uint32_t reef_lvgl_fps(void);

/** Strips flushed since start, and the time from the first to the last strip of the last frame, ms. */
uint32_t reef_lvgl_flushes(void);
uint32_t reef_lvgl_frame_ms(void);

/** Prints the screen on the console (CONFIG_REEF_LVGL_SHOT); -1 when it is not built in. */
int reef_lvgl_shot(void);

#endif /* REEF_LVGL_H */
