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
 * reef_rgb.c - the WS2812 on GPIO24 through SPI0 MOSI, sharing SPI0 with the LCD. See reef_rgb.h.
 * Same frame as apps/ai/ipro_reef_voice_panel/src/rgb_led_spi0.c.
 */
#include "reef_rgb.h"

#include <string.h>

#include <generated/autoconf.h>

#include <FreeRTOS.h>
#include <task.h>

#include "hal_spi.h"
#include "reef_lcd.h"

#define WS2812_SPI_BYTES   12u     /* 24 bits x 4 SPI bits */
#define WS2812_RESET_BYTES 40u     /* 100 us low after the frame */
#define DRAIN_SPIN         200000u

static uint8_t s_r, s_g, s_b;

static void encode_byte(uint8_t v, uint8_t *dst)
{
    static const uint8_t nibble[4] = {0x88, 0x8C, 0xC8, 0xCC};   /* 00 01 10 11 */
    dst[0] = nibble[(v >> 6) & 3];
    dst[1] = nibble[(v >> 4) & 3];
    dst[2] = nibble[(v >> 2) & 3];
    dst[3] = nibble[(v >> 0) & 3];
}

int reef_rgb_set(uint8_t r, uint8_t g, uint8_t b)
{
    static uint8_t frame[WS2812_SPI_BYTES + WS2812_RESET_BYTES];   /* GRB, then the low tail */
    reef_spi0_take(REEF_SPI0_LED);  /* also serialises the frame buffer between callers */
    encode_byte(g, &frame[0]);
    encode_byte(r, &frame[4]);
    encode_byte(b, &frame[8]);
    memset(&frame[WS2812_SPI_BYTES], 0, WS2812_RESET_BYTES);
    taskENTER_CRITICAL();           /* a gap inside the 12 data bytes would latch a wrong colour */
    const int rc = spi_transmit(SPI0_INDEX, frame, sizeof frame);
    taskEXIT_CRITICAL();
    for (uint32_t spin = DRAIN_SPIN; spi_ioctl(SPI0_INDEX, SPI_CTRL_GET_BUS_BUSY_STATUS, NULL) && --spin;) {
    }                               /* the tail is still shifting out: keep the engine until it is done */
    reef_spi0_give();
    if (rc != 0) {
        return -1;
    }
    s_r = r;
    s_g = g;
    s_b = b;
    return 0;
}

int reef_rgb_init(void)
{
    return reef_rgb_set(0, 0, 0);
}

void reef_rgb_get(uint8_t *r, uint8_t *g, uint8_t *b)
{
    if (r) *r = s_r;
    if (g) *g = s_g;
    if (b) *b = s_b;
}

void reef_rgb_from_hsv(uint16_t hue, uint8_t sat, uint8_t val, uint8_t *r, uint8_t *g, uint8_t *b)
{
    hue %= 360;
    const uint32_t region = hue / 60u;
    const uint32_t rem = (uint32_t)(hue - region * 60u) * 255u / 60u;   /* 0..255 within the sector */
    const uint8_t p = (uint8_t)((uint32_t)val * (255u - sat) / 255u);
    const uint8_t q = (uint8_t)((uint32_t)val * (255u - (uint32_t)sat * rem / 255u) / 255u);
    const uint8_t t = (uint8_t)((uint32_t)val * (255u - (uint32_t)sat * (255u - rem) / 255u) / 255u);
    uint8_t rr, gg, bb;
    switch (region) {
    case 0:  rr = val; gg = t;   bb = p;   break;
    case 1:  rr = q;   gg = val; bb = p;   break;
    case 2:  rr = p;   gg = val; bb = t;   break;
    case 3:  rr = p;   gg = q;   bb = val; break;
    case 4:  rr = t;   gg = p;   bb = val; break;
    default: rr = val; gg = p;   bb = q;   break;
    }
    if (r) *r = rr;
    if (g) *g = gg;
    if (b) *b = bb;
}

#ifdef CONFIG_REEF_SHELL
#include <stdio.h>
#include <stdlib.h>

#include "shell.h"

static int cmd_rgb(int argc, char **argv)
{
    if (argc == 4) {
        const int rc = reef_rgb_set((uint8_t)atoi(argv[1]), (uint8_t)atoi(argv[2]), (uint8_t)atoi(argv[3]));
        printf("%s\r\n", rc == 0 ? "ok" : "SPI write failed");
        return rc;
    }
    if (argc == 2 && !strcmp(argv[1], "off")) {
        return reef_rgb_set(0, 0, 0);
    }
    uint8_t r, g, b;
    reef_rgb_get(&r, &g, &b);
    printf("rgb <r> <g> <b> | rgb off   (now %u %u %u)\r\n", r, g, b);
    return 0;
}
SHELL_CMD_EXPORT_ALIAS(cmd_rgb, rgb, Reef WS2812 LED);
#endif /* CONFIG_REEF_SHELL */
