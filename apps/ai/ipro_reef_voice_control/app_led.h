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
 * @file app_led.h
 * @brief The Reef's RGB LED (LED1) as this example's "product": the fan.
 *
 * Fan off - dark. Fan on - green, brighter with the speed. While the board
 * listens the LED is cyan and follows the voice; while it thinks, amber; a
 * request that is not a command blinks red.
 */
#ifndef APP_LED_H
#define APP_LED_H

#include <stdbool.h>

int app_led_init(void);
/* The fan as it is now: shown whenever the voice pipeline is idle. */
void app_led_fan(bool on, int speed);
void app_led_listening(int level);      /* 0..100 */
void app_led_thinking(void);
void app_led_refused(void);             /* two red blinks, then the fan again */
void app_led_idle(void);

#endif /* APP_LED_H */
