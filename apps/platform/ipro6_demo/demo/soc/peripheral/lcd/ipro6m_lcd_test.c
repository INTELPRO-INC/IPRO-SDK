/**
 * @file ipro6m_lcd_test.c
 * @brief `lcd9341` shell command: bring-up test of the 2.8" ILI9341 module on the IPRO6M EVK J_LCD14.
 *
 *   lcd9341                       init (if needed) + test pattern
 *   lcd9341 init [hs] [ls] [mad] [cpha] [cpol]
 *                                 re-init: SCL period lengths (~20/(len+1) MHz), MADCTL (hex), clock mode
 *   lcd9341 test                  full-screen fills (timed), colour bars, frame, text
 *   lcd9341 bb                    bit-banged SPI on GPIO4-7 (no DBI): red screen, green / blue boxes
 *   lcd9341 bl 0|1                backlight (GPIO24)
 *
 * Copyright (c) 2026 IntelPro team
 * SPDX-License-Identifier: Apache-2.0
 */

#include "lcd.h"

#if defined(LCD_DBI_ILI9341)

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "shell.h"
#include "FreeRTOS.h"
#include "task.h"
#include "drv_glb.h"

static int s_ready;

static uint32_t now_ms(void)
{
    return (uint32_t)(xTaskGetTickCount() * portTICK_PERIOD_MS);
}

static void lcd9341_init(uint8_t hs, uint8_t ls, uint8_t madctl)
{
    ili9341_dbi_config(hs, ls, madctl);
    lcd_init();
    ili9341_dbi_backlight(1);
    s_ready = 1;
}

static void lcd9341_fills(void)
{
    static const struct { const char *name; lcd_color_t c; } fills[] = {
        { "red", LCD_COLOR_RGB(0xFF, 0, 0) },     { "green", LCD_COLOR_RGB(0, 0xFF, 0) },
        { "blue", LCD_COLOR_RGB(0, 0, 0xFF) },    { "white", LCD_COLOR_RGB(0xFF, 0xFF, 0xFF) },
        { "black", LCD_COLOR_RGB(0, 0, 0) },
    };
    for (uint32_t i = 0; i < sizeof(fills) / sizeof(fills[0]); i++) {
        uint32_t t0 = now_ms();
        lcd_clear(fills[i].c);
        printf("[lcd9341] fill %-5s %lu ms\r\n", fills[i].name, (unsigned long)(now_ms() - t0));
        vTaskDelay(pdMS_TO_TICKS(600));
    }
}

static void lcd9341_pattern(void)
{
    static const lcd_color_t bars[8] = {
        LCD_COLOR_RGB(0xFF, 0xFF, 0xFF), LCD_COLOR_RGB(0xFF, 0xFF, 0), LCD_COLOR_RGB(0, 0xFF, 0xFF),
        LCD_COLOR_RGB(0, 0xFF, 0),       LCD_COLOR_RGB(0xFF, 0, 0xFF), LCD_COLOR_RGB(0xFF, 0, 0),
        LCD_COLOR_RGB(0, 0, 0xFF),       LCD_COLOR_RGB(0, 0, 0),
    };
    const uint16_t w = LCD_W / 8;
    char text[40];

    for (uint16_t i = 0; i < 8; i++) {
        lcd_draw_area(i * w, 0, (uint16_t)(i * w + w - 1), LCD_H / 2 - 1, bars[i]);
    }
    lcd_draw_area(0, LCD_H / 2, LCD_W - 1, LCD_H - 1, LCD_COLOR_RGB(0, 0, 0x40));
    lcd_draw_rectangle(0, 0, LCD_W - 1, LCD_H - 1, LCD_COLOR_RGB(0xFF, 0xFF, 0xFF));
    lcd_draw_circle(LCD_W - 40, LCD_H * 3 / 4, 28, LCD_COLOR_RGB(0xFF, 0xFF, 0));

    snprintf(text, sizeof(text), "IPRO6M EVK V1.0");
    lcd_draw_str_ascii16(12, LCD_H / 2 + 16, LCD_COLOR_RGB(0xFF, 0xFF, 0xFF), LCD_COLOR_RGB(0, 0, 0x40),
                         (uint8_t *)text, (uint8_t)strlen(text));
    snprintf(text, sizeof(text), "ILI9341 DBI-C %dx%d", LCD_W, LCD_H);
    lcd_draw_str_ascii16(12, LCD_H / 2 + 40, LCD_COLOR_RGB(0, 0xFF, 0), LCD_COLOR_RGB(0, 0, 0x40),
                         (uint8_t *)text, (uint8_t)strlen(text));
    snprintf(text, sizeof(text), "top-left = WHITE bar");
    lcd_draw_str_ascii16(12, LCD_H / 2 + 64, LCD_COLOR_RGB(0xFF, 0x80, 0), LCD_COLOR_RGB(0, 0, 0x40),
                         (uint8_t *)text, (uint8_t)strlen(text));
    printf("[lcd9341] pattern: top half 8 bars W Y C G M R B K (left->right), frame, yellow circle, 3 text lines\r\n");
}

static int cmd_lcd9341(int argc, char **argv)
{
    const char *sub = argc > 1 ? argv[1] : "";

    if (strcmp(sub, "init") == 0) {
        uint8_t hs = argc > 2 ? (uint8_t)atoi(argv[2]) : ILI9341_DBI_HS_LEN_DEFAULT;
        uint8_t ls = argc > 3 ? (uint8_t)atoi(argv[3]) : ILI9341_DBI_LS_LEN_DEFAULT;
        uint8_t mad = argc > 4 ? (uint8_t)strtoul(argv[4], NULL, 16) : ILI9341_DBI_MADCTL_DEFAULT;
        ili9341_dbi_config_clk(argc > 5 ? (uint8_t)atoi(argv[5]) : 0, argc > 6 ? (uint8_t)atoi(argv[6]) : 0);
        lcd9341_init(hs, ls, mad);
        return 0;
    }
    if (strcmp(sub, "bb") == 0) {
        ili9341_dbi_backlight(1);
        ili9341_dbi_bitbang_test();
        s_ready = 0; /* pads left as GPIO: the next draw re-inits the DBI */
        return 0;
    }
    if (strcmp(sub, "bl") == 0) {
        ili9341_dbi_backlight(argc > 2 ? atoi(argv[2]) : 1);
        return 0;
    }
    if (!s_ready) {
        lcd9341_init(ILI9341_DBI_HS_LEN_DEFAULT, ILI9341_DBI_LS_LEN_DEFAULT, ILI9341_DBI_MADCTL_DEFAULT);
    }
    lcd9341_fills();
    lcd9341_pattern();
    return 0;
}

SHELL_CMD_EXPORT_ALIAS(cmd_lcd9341, lcd9341, IPRO6M EVK ILI9341 LCD test: [init hs ls madctl cpha cpol | test | bb | bl 0/1]);

/* ---- `io6m`: USER LED (GPIO27, high = on) blinks 5 times, then USER key SW3 (GPIO21, low = pressed) is logged for 2 min ---- */

#define IO_LED_PIN 27
#define IO_KEY_PIN 21
#define IO_CFG(p)  (GLB_BASE + 0x8C4 + 4 * (uint32_t)(p))

static void io_pad(uint8_t pin, uint8_t mode, uint8_t pull)
{
    GLB_GPIO_Cfg_Type c = {
        .gpioPin = pin, .gpioFun = GPIO_FUN_GPIO, .gpioMode = mode, .pullType = pull,
        .drive = 0, .smtCtrl = 1, .outputMode = 0,
    };
    GLB_GPIO_Init(&c);
}

static void io_set(uint8_t pin, int level)
{
    uint32_t v = readl(IO_CFG(pin));
    writel(level ? (v | (1u << 24)) : (v & ~(1u << 24)), IO_CFG(pin));
}

static int io_get(uint8_t pin)
{
    return (int)((readl(IO_CFG(pin)) >> 28) & 1u);
}

static void io6m_task(void *arg)
{
    (void)arg;
    io_pad(IO_LED_PIN, GPIO_MODE_OUTPUT, GPIO_PULL_NONE);
    io_pad(IO_KEY_PIN, GPIO_MODE_INPUT, GPIO_PULL_UP);
    printf("[io6m] LED2 (GPIO27) blinking 5x\r\n");
    for (int i = 0; i < 5; i++) {
        io_set(IO_LED_PIN, 1);
        vTaskDelay(pdMS_TO_TICKS(400));
        io_set(IO_LED_PIN, 0);
        vTaskDelay(pdMS_TO_TICKS(400));
    }
    int prev = io_get(IO_KEY_PIN), presses = 0;
    uint32_t t0 = now_ms();
    printf("[io6m] USER key SW3 (GPIO21) idle level %d (expect 1); logging presses for 120 s\r\n", prev);
    while (now_ms() - t0 < 120000u) {
        int k = io_get(IO_KEY_PIN);
        if (k != prev) {
            vTaskDelay(pdMS_TO_TICKS(20)); /* debounce */
            if (io_get(IO_KEY_PIN) == k) {
                presses += (k == 0);
                io_set(IO_LED_PIN, k == 0); /* LED2 follows the key */
                printf("[io6m] %6lu ms SW3 %s (#%d)\r\n", (unsigned long)(now_ms() - t0), k ? "released" : "PRESSED", presses);
                prev = k;
            }
        }
        vTaskDelay(pdMS_TO_TICKS(5));
    }
    io_set(IO_LED_PIN, 0);
    printf("[io6m] done: %d press(es)\r\n", presses);
    vTaskDelete(NULL);
}

static int cmd_io6m(int argc, char **argv)
{
    (void)argc;
    (void)argv;
    xTaskCreate(io6m_task, "io6m", 1024, NULL, 5, NULL);
    return 0;
}

SHELL_CMD_EXPORT_ALIAS(cmd_io6m, io6m, IPRO6M EVK USER LED blink + USER key log 120 s);

#endif /* LCD_DBI_ILI9341 */
