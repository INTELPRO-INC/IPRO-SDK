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
 * @file link_common.c
 * @brief Shared helpers of the image link. See link_common.h.
 */

#include "link_common.h"

#include <stdio.h>

#include <FreeRTOS.h>
#include <task.h>

#include "lwip/sockets.h"

#include "evk.h"
#include "hal_mtimer.h"
#include "link_config.h"

link_stat_t g_link_stat;
volatile uint8_t g_link_quality = LINK_QUALITY;
volatile bool g_link_preview = true;
volatile bool g_link_lcd_rotate = LINK_LCD_ROTATE != 0;

uint32_t link_now_ms(void)
{
    return (uint32_t)(xTaskGetTickCount() * portTICK_PERIOD_MS);
}

uint32_t link_now_us(void)
{
    return (uint32_t)mtimer_get_time_us();
}

const char *link_ip_str(uint32_t ip, char *out)
{
    const uint8_t *b = (const uint8_t *)&ip;

    snprintf(out, 16, "%u.%u.%u.%u", b[0], b[1], b[2], b[3]);
    return out;
}

/* One line of text across a bar of rows [y0, y0 + h): double size when it fits, else single. */
static void bar(int y0, int h, const char *text, uint16_t fg)
{
    evk_text_t t;

    evk_text_set(&t, text, 2, fg, false, 0, 0);
    if (t.w > (int)ili9341_width() - 8) {
        evk_text_set(&t, text, 1, fg, false, 0, 0);
    }
    evk_text_set(&t, text, t.scale, fg, false, ((int)ili9341_width() - t.w) / 2, y0 + (h - t.h) / 2);
    evk_gfx_draw_bar(y0, h, &t, NULL, ILI9341_BLACK);
}

void link_screen(const char *title, const char *l1, const char *l2, const char *l3)
{
    ili9341_fill_screen(ILI9341_BLACK);
    bar(40, 40, title, ILI9341_YELLOW);
    bar(100, 24, l1, ILI9341_WHITE);
    bar(130, 24, l2, ILI9341_WHITE);
    bar(160, 24, l3, ILI9341_CYAN);
}

void link_status(const char *top, const char *bottom)
{
    if (top != NULL) {
        bar(0, LINK_PIC_Y, top, ILI9341_WHITE);
    }
    if (bottom != NULL) {
        bar((int)LINK_PIC_Y + 180, 30, bottom, ILI9341_CYAN);
    }
}

bool link_lcd_rotate_apply(void)
{
    static bool applied; /* the panel starts the right way round (direction 0) */
    bool want = g_link_lcd_rotate;

    if (want == applied) {
        return false;
    }
    (void)ili9341_set_dir(want ? 2u : 0u, 0u); /* 2 = landscape turned 180 degrees */
    applied = want;
    ili9341_fill_screen(ILI9341_BLACK);
    return true;
}

void link_task_end(int sock, void *raw)
{
    if (sock >= 0) {
        (void)lwip_close(sock);
    }
    vPortFree(raw);
    vTaskDelete(NULL);
}
