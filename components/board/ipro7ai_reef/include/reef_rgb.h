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
 * @file reef_rgb.h
 * @brief The Reef's WS2812 RGB LED (LED1, DI on GPIO24) next to the standard LCD.
 *
 * GPIO24 is SPI0's other MOSI pad, so the LED is driven by SPI0 (4 SPI bits per WS2812 bit at
 * 3.2 MHz, as apps/platform/ipro7ai_reef_demo/src/rgb_led.c) and every write borrows the engine
 * from the LCD through reef_spi0_take(REEF_SPI0_LED).
 */
#ifndef REEF_RGB_H
#define REEF_RGB_H

#include <stdint.h>

/** Turns the LED off. 0 on success. */
int reef_rgb_init(void);

/** 0..255 each. 0 on success. */
int reef_rgb_set(uint8_t r, uint8_t g, uint8_t b);

void reef_rgb_get(uint8_t *r, uint8_t *g, uint8_t *b);

/** HSV to RGB, integer only: hue 0..359, sat and val 0..255. */
void reef_rgb_from_hsv(uint16_t hue, uint8_t sat, uint8_t val, uint8_t *r, uint8_t *g, uint8_t *b);

#endif /* REEF_RGB_H */
