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
 * @file app_led.c
 * @brief See app_led.h. The WS2812 driver is the Reef demo's (apps/platform/ipro7ai_reef_demo/src/rgb_led.c).
 */
#include "app_led.h"

#include <FreeRTOS.h>
#include <task.h>

#include "rgb_led.h"

#define SPEED_MAX 5

static bool s_fan_on;
static int s_speed = 1;

int app_led_init(void)
{
    return rgb_led_init();
}

void app_led_idle(void)
{
    if (s_fan_on) {
        (void)rgb_led_set(0, (uint8_t)(20 + 40 * s_speed), 0);      /* 60..220 */
    } else {
        (void)rgb_led_set(0, 0, 0);
    }
}

void app_led_fan(bool on, int speed)
{
    s_fan_on = on;
    s_speed = speed < 1 ? 1 : speed > SPEED_MAX ? SPEED_MAX : speed;
    app_led_idle();
}

void app_led_listening(int level)
{
    const uint8_t v = (uint8_t)(30 + level * 2);                   /* 30..230 */
    (void)rgb_led_set(0, v, v);
}

void app_led_thinking(void)
{
    (void)rgb_led_set(160, 90, 0);
}

void app_led_refused(void)
{
    for (int i = 0; i < 2; i++) {
        (void)rgb_led_set(200, 0, 0);
        vTaskDelay(pdMS_TO_TICKS(150));
        (void)rgb_led_set(0, 0, 0);
        vTaskDelay(pdMS_TO_TICKS(150));
    }
    app_led_idle();
}
