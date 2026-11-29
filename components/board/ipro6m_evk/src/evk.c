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
 * @file evk.c
 * @brief evk_begin() and the pad helpers. See evk.h and evk_port.h.
 */

#include "evk.h"

#include <stdio.h>

#include "drv_glb.h"
#include "drv_glb_gpio.h"
#include "glb_reg.h"

#define PAD_CFG_ADDR(p) (GLB_BASE + GLB_GPIO_CFG0_OFFSET + 4u * (uint32_t)(p))
#define PAD_OE          (1u << 6)
#define PAD_O           (1u << 24)

static bool s_ready;

void evk_pad_func(uint8_t pin, uint8_t func, uint8_t mode, uint8_t pull)
{
    GLB_GPIO_Cfg_Type cfg = {
        .gpioPin = pin, .gpioFun = func, .gpioMode = mode, .pullType = pull,
        .drive = 0, .smtCtrl = 1, .outputMode = 0,
    };

    GLB_GPIO_Init(&cfg);
}

void evk_pad_out(uint8_t pin, int level)
{
    uint32_t v;

    evk_pad_func(pin, GPIO_FUN_GPIO, GPIO_MODE_OUTPUT, GPIO_PULL_NONE);
    v = readl(PAD_CFG_ADDR(pin)) | PAD_OE;
    v = level ? (v | PAD_O) : (v & ~PAD_O);
    writel(v, PAD_CFG_ADDR(pin));
}

void evk_pad_in(uint8_t pin, int pull_up, int pull_down)
{
    evk_pad_func(pin, GPIO_FUN_GPIO, GPIO_MODE_INPUT,
                 pull_up ? GPIO_PULL_UP : (pull_down ? GPIO_PULL_DOWN : GPIO_PULL_NONE));
}

uint32_t evk_pad_cfg(uint8_t pin)
{
    return readl(PAD_CFG_ADDR(pin));
}

void evk_pad_cfg_set(uint8_t pin, uint32_t cfg)
{
    writel(cfg, PAD_CFG_ADDR(pin));
}

int evk_pad_read(uint8_t pin)
{
    return GLB_GPIO_Read(pin) == SET;
}

int evk_begin(void)
{
    evk_info_t info;
    int rc;

    if (s_ready) {
        return 0;
    }
    if (evk_info_read(&info) == 0 && !evk_info_is_ipro6m(&info)) {
        printf("[evk] eFuse device_info reads %s, not QFN56: GLB_GPIO_Write() refuses some pads on this chip "
               "(the board library does not depend on it; see tracker/ipro6#75)\r\n",
               evk_info_package_name(info.device_info));
    }
    evk_led_init();
    evk_keys_init();
    rc = ili9341_init(); /* resets the camera too (shared reset line): before any camera use */
    if (rc != 0) {
        printf("[evk] LCD init failed (%d)\r\n", rc);
        return rc;
    }
    ili9341_fill_screen(ILI9341_BLACK);
    ili9341_set_backlight(1);
    s_ready = true;
    return 0;
}

bool evk_ready(void)
{
    return s_ready;
}
