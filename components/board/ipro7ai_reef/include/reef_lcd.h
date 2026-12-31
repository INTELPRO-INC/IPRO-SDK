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
 * @file reef_lcd.h
 * @brief The Reef's standard LCD: a Waveshare 3.5inch RPi LCD (G) on the 40-pin header.
 *
 * ST7796S 480x320 IPS, landscape (MADCTL = BOARD_LCD_MADCTL, 0xE8, inversion on), on SPI0. The pins are the board
 * header's BOARD_LCD_* (ipro7ai_reef_board_config.h): SCLK GPIO7, MOSI GPIO4, MISO GPIO5,
 * CS GPIO6, DC GPIO15, RST GPIO14, backlight GPIO0. SW7 must be on GPIO and the microSD card out.
 *
 * Polled SPI0 at 48 MHz (BCLK 96 MHz / 2): a full frame takes about 70 ms, a 40-line strip 13 ms.
 * The controller is read back over MISO at start-up (RDID4); the Waveshare panel does not drive
 * its SDO, so an unreadable ID means ST7796S. An ILI9488 (also 480x320, 18-bit pixels) is driven
 * when it answers.
 *
 * SPI0 is shared with the WS2812 (GPIO24, SPI0's other MOSI pad, reef_rgb.c) and with the touch
 * controller (bit-banged on the same pads, reef_touch.c): reef_spi0_take() hands the engine and
 * the pads to one user at a time.
 */
#ifndef REEF_LCD_H
#define REEF_LCD_H

#include <stdbool.h>
#include <stdint.h>

#define REEF_LCD_WIDTH  480
#define REEF_LCD_HEIGHT 320

typedef enum { REEF_LCD_CTRL_UNKNOWN = 0, REEF_LCD_CTRL_ST7796S, REEF_LCD_CTRL_ILI9488 } reef_lcd_ctrl_t;

typedef enum { REEF_SPI0_NONE = 0, REEF_SPI0_LCD, REEF_SPI0_LED, REEF_SPI0_TOUCH } reef_spi0_user_t;

/** Reset, identify and initialise the panel, clear it to black and turn the backlight on. 0 when
 *  the bus came up (the panel cannot report that it shows anything). */
int reef_lcd_init(void);

/** Writes the inclusive rectangle (x1, y1)-(x2, y2) of native RGB565 pixels, row-major. */
void reef_lcd_blit(int x1, int y1, int x2, int y2, const uint16_t *px);

/** Fills the screen with one RGB565 colour. */
void reef_lcd_fill(uint16_t color);

void reef_lcd_backlight(bool on);

reef_lcd_ctrl_t reef_lcd_ctrl(void);
const char *reef_lcd_ctrl_name(reef_lcd_ctrl_t c);

/** Milliseconds the last full-screen fill took (0 before the first one). */
uint32_t reef_lcd_fill_ms(void);

/** SPI0 and its pads for `who` until reef_spi0_give(); reprograms the engine when the user
 *  changes. Recursive: the same task may take it again. */
void reef_spi0_take(reef_spi0_user_t who);
void reef_spi0_give(void);

/** SPI mode 0, MSB first, about 400 kHz, over SCLK / MOSI / MISO while REEF_SPI0_TOUCH holds them:
 *  clocks n bytes of tx out and the bytes seen on MISO into rx. The caller drives its own CS. */
void reef_spi0_bitbang(const uint8_t *tx, uint8_t *rx, int n);

#endif /* REEF_LCD_H */
