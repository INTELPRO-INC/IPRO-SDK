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
 * @file evk_led.h
 * @brief LED2 (blue, GPIO27, high = on). It doubles as the ROM boot-log TX, so it flickers at reset.
 */
#ifndef EVK_LED_H
#define EVK_LED_H

#include <stdbool.h>
#include <stdint.h>

/** Pad as an output, LED off. Called by evk_begin(). */
void evk_led_init(void);
void evk_led_set(bool on);
bool evk_led_get(void);
/** Turn the LED on now and off again after @p ms (a one-shot timer; a new call restarts it). */
void evk_led_pulse(uint32_t ms);

#endif /* EVK_LED_H */
