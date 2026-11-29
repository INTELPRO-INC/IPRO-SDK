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
 * @file evk.h
 * @brief IPRO6M EVK V1.0 board library - one include, one evk_begin().
 *
 * The board carries a 2.8" ILI9341 LCD (320x240 landscape), an OV5640 camera on DVP2, two keys
 * (USER, BOOT) and a blue LED. An app calls evk_begin() and then uses ili9341_* / evk_gfx_* (panel),
 * evk_cam_* (camera), evk_key_* (keys), evk_led_* (LED) and evk_info_* (eFuse package, flash, MAC).
 * The C API follows components/board/ipro7ai_evk (evk_begin, evk_gfx_*, evk_cam_*), so app code
 * moves between the two EVKs with few changes.
 *
 * What is compiled in follows the app's .config:
 *   CONFIG_COMPONENTS_IPRO6M_EVK_ENABLE  the library: panel, gfx, keys, LED, info
 *   CONFIG_IPRO6M_EVK_CAMERA             evk_cam (OV5640 -> DVP2 -> 320x180 YUYV or RGB565, 30 fps)
 *   CONFIG_IPRO6M_EVK_JPEG               evk_jpeg (encode YUYV, band-by-band decode to the LCD)
 *   CONFIG_IPRO6M_EVK_SHELL              the `evk` shell command (needs CONFIG_SHELL)
 *
 * Wiring: evk_port.h.
 */
#ifndef EVK_H
#define EVK_H

#include <stdbool.h>
#include <stdint.h>

#include <generated/autoconf.h>

#include "evk_port.h"
#include "ili9341.h"
#include "evk_gfx.h"
#include "evk_info.h"
#include "evk_keys.h"
#include "evk_led.h"
#ifdef CONFIG_IPRO6M_EVK_CAMERA
#include "evk_cam.h"
#endif
#ifdef CONFIG_IPRO6M_EVK_JPEG
#include "evk_jpeg.h"
#endif

#define EVK_BOARD_NAME  "IPRO6M EVK"

/** Which blocks this build carries. */
#define EVK_HAS_DISPLAY 1
#define EVK_HAS_KEYS    1
#define EVK_HAS_LED     1
#ifdef CONFIG_IPRO6M_EVK_CAMERA
#define EVK_HAS_CAMERA  1
#else
#define EVK_HAS_CAMERA  0
#endif

/**
 * @brief Bring the board up: LED off, keys polled, LCD reset + init (this also resets the camera,
 *        which shares the reset line), screen black, backlight on. Warns on the console when the
 *        eFuse package field is not QFN56. Call once from a task; repeated calls return 0.
 * @return 0, or the LCD init error.
 */
int  evk_begin(void);
bool evk_ready(void);

#endif /* EVK_H */
