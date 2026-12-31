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
 * @file reef.h
 * @brief IPRO7AI Reef board library - the standard LCD and what shares its bus.
 *
 * The Reef V4 has no display of its own; its standard LCD is a Waveshare 3.5inch RPi LCD (G)
 * (ST7796S 480x320 IPS + XPT2046 resistive touch) plugged on the 40-pin header, pins BOARD_LCD_* /
 * BOARD_TOUCH_* in bsp/board/ipro7/ipro7ai_reef_board_config.h. Set SW7 to GPIO (the camera is
 * then off) and take the microSD card out (GPIO15 / GPIO14 are its card detect and supply switch).
 *
 *   reef_lcd_*     the panel on SPI0, and SPI0's arbitration (reef_spi0_take / give)
 *   reef_touch_*   the XPT2046: taps, swipes, the last point (reef_touch_gesture.h is board-free)
 *   reef_rgb_*     the WS2812 on GPIO24, SPI0's other MOSI pad
 *   reef_lvgl_*    LVGL v9 display + pointer on top of them (CONFIG_REEF_LVGL)
 *
 * .config: CONFIG_COMPONENTS_IPRO7AI_REEF_ENABLE=y (+ CONFIG_REEF_LVGL=y with
 * CONFIG_COMPONENTS_LVGL_ENABLE=y, CONFIG_REEF_LVGL_SHOT=y for `lvgl shot`, CONFIG_REEF_SHELL=y for
 * the lcd / touch / rgb / lvgl commands).
 */
#ifndef REEF_H
#define REEF_H

#include <generated/autoconf.h>

#include "reef_lcd.h"
#include "reef_rgb.h"
#include "reef_touch.h"
#include "reef_touch_gesture.h"
#ifdef CONFIG_REEF_LVGL
#include "reef_lvgl.h"
#endif

#endif /* REEF_H */
