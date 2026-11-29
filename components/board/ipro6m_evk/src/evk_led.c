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
 * @file evk_led.c
 * @brief LED2 on GPIO27. See evk_led.h.
 */

#include "evk_led.h"

#include <FreeRTOS.h>
#include <timers.h>

#include "evk_port.h"

static bool s_on;
static TimerHandle_t s_off_timer;

static void led_off(TimerHandle_t t)
{
    (void)t;
    evk_led_set(false);
}

void evk_led_init(void)
{
    evk_pad_out(EVK_LED_PIN, 0);
    s_on = false;
    if (s_off_timer == NULL) {
        s_off_timer = xTimerCreate("evk_led", pdMS_TO_TICKS(100), pdFALSE, NULL, led_off);
    }
}

void evk_led_set(bool on)
{
    evk_pad_out(EVK_LED_PIN, on ? 1 : 0);
    s_on = on;
}

bool evk_led_get(void)
{
    return s_on;
}

void evk_led_pulse(uint32_t ms)
{
    evk_led_set(true);
    if (s_off_timer != NULL) {
        (void)xTimerChangePeriod(s_off_timer, pdMS_TO_TICKS(ms ? ms : 1), 0); /* also (re)starts it */
    }
}
