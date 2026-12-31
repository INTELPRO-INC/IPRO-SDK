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
 * LVGL settings of the Thread BR status panel (CONFIG_THREAD_BR_PANEL),
 * included by components/3rdparty/lvgl/lv_conf.h through LV_CONF_APP_OVERRIDE.
 *
 * The BR's heap is close to its floor once Wi-Fi, BLE and OpenThread run, so
 * LVGL gets none of it: no OS layer (one task calls LVGL, so no "swdraw"
 * thread and no locks), and the pool sits in the unused tail of the Wi-Fi RAM
 * (.wram_bss, NOLOAD: the TLSF pool needs no zeroing).
 */
#ifndef BR_LV_CONF_APP_H
#define BR_LV_CONF_APP_H

#define LV_USE_OS                     LV_OS_NONE
#ifndef LV_MEM_SIZE  /* panel/host: 64-bit objects need about twice as much */
#define LV_MEM_SIZE                   (20 * 1024U)
#endif
#ifndef LV_ATTRIBUTE_LARGE_RAM_ARRAY  /* panel/host leaves it out */
#define LV_ATTRIBUTE_LARGE_RAM_ARRAY  __attribute__((section(".wram_bss.lvgl_pool")))
#endif
#define LV_DEF_REFR_PERIOD            40   /* smooth scrolling labels and bar animations */
#define LV_USE_FLEX                   1
/* Builds qrcodegen, which br_panel_ui.c paints into an RGB565 canvas; the
 * lv_qrcode widget is not used (an I1 image this RGB565-only renderer cannot
 * draw without expanding it to ARGB8888). */
#define LV_USE_QRCODE                 1

#endif
