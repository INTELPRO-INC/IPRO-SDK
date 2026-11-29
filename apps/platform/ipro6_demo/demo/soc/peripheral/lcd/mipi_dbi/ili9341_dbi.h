/**
 * @file ili9341_dbi.h
 * @brief ILI9341 (240x320) on the IPRO6 DBI Type C 4-wire interface.
 *
 * Written for the IPRO6M EVK V1.0 J_LCD14 socket and the red 14-pin 2.8" SPI module
 * (LCDWIKI MSP2807 type, the one the REEF voice panel drives as ILI9341):
 *   GPIO4 SCL, GPIO5 CS, GPIO6 SDA, GPIO7 DC (the same pins as ili9488_dbi.c),
 *   GPIO9 panel RESET (LCD_CAM_RST, pulled low on the board), GPIO24 backlight (pulled low on the board).
 * The DBI peripheral layer is the one of ili9488_dbi.c (RGB666 pixels, NRGB 888 FIFO), so the panel
 * runs in 18-bit mode (0x3A = 0x66).
 *
 * Copyright (c) 2026 IntelPro team
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef _ILI9341_DBI_H_
#define _ILI9341_DBI_H_

#include "platform_common.h"
#include "drv_gpio.h"
#include "hal_gpio.h"

#define ILI9341_DBI_SCL_PIN GLB_GPIO_PIN_4
#define ILI9341_DBI_CS_PIN  GLB_GPIO_PIN_5
#define ILI9341_DBI_SDA_PIN GLB_GPIO_PIN_6
#define ILI9341_DBI_DC_PIN  GLB_GPIO_PIN_7
#define ILI9341_DBI_RST_PIN 9  /* LCD_CAM_RST: also releases the camera reset */
#define ILI9341_DBI_BL_PIN  24 /* LCD_BL_PWM -> R_BL -> module LED pin (high = on) */

/* Landscape as the module sits on the EVK (14-pin header east): MADCTL MV | BGR */
#define ILI9341_DBI_MADCTL_DEFAULT 0x28
#define ILI9341_DBI_W              320
#define ILI9341_DBI_H              240

/* Measured 2026-11-25 on the IPRO6M EVK: a 320x240 RGB666 fill takes 92 ms x (len + 1), i.e. about
 * 20 / (len + 1) Mbit/s: hs 0 -> ~20 MHz SCL (default, picture + colours + orientation confirmed), hs 1 -> ~10 MHz. ls is used for commands. */
#define ILI9341_DBI_HS_LEN_DEFAULT 0
#define ILI9341_DBI_LS_LEN_DEFAULT 3

#define ILI9341_DBI_COLOR_DEPTH 32
typedef uint32_t ili9341_dbi_color_t;

typedef struct {
    uint8_t cmd; /* 0xFF : delay(databytes) ms */
    const char *data;
    uint8_t databytes;
} ili9341_dbi_init_cmd_t;

int ili9341_dbi_init(void);
void ili9341_dbi_config(uint8_t hs_len, uint8_t ls_len, uint8_t madctl);
void ili9341_dbi_config_clk(uint8_t cpha, uint8_t cpol);
void ili9341_dbi_backlight(int on);
void ili9341_dbi_bitbang_test(void);
void ili9341_dbi_async_callback_register(void (*callback)(void));
int ili9341_dbi_set_dir(uint8_t dir, uint8_t mir_flag);
void ili9341_dbi_set_draw_window(uint16_t x1, uint16_t y1, uint16_t x2, uint16_t y2);
void ili9341_dbi_draw_point(uint16_t x, uint16_t y, ili9341_dbi_color_t color);
void ili9341_dbi_draw_area(uint16_t x1, uint16_t y1, uint16_t x2, uint16_t y2, ili9341_dbi_color_t color);
void ili9341_dbi_draw_area_nonblocking(uint16_t x1, uint16_t y1, uint16_t x2, uint16_t y2, ili9341_dbi_color_t color);
void ili9341_dbi_draw_picture_nonblocking(uint16_t x1, uint16_t y1, uint16_t x2, uint16_t y2, ili9341_dbi_color_t *picture);
void ili9341_dbi_draw_picture_blocking(uint16_t x1, uint16_t y1, uint16_t x2, uint16_t y2, ili9341_dbi_color_t *picture);
int ili9341_dbi_draw_is_busy(void);

#endif
