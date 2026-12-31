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
 * reef_lvgl.c - LVGL v9 display and pointer on the Reef's standard LCD. See reef_lvgl.h.
 */
#include "reef_lvgl.h"

#include <stdio.h>
#include <string.h>

#include <generated/autoconf.h>

#include <FreeRTOS.h>
#include <task.h>

#include "hal_mtimer.h"
#include "lv_port_tick.h"
#include "reef_lcd.h"
#include "reef_touch.h"

#define STRIP_LINES 40
#define STRIP_BYTES (REEF_LCD_WIDTH * STRIP_LINES * 2)

/* Heap, not statics: a PSRAM static is initialised data, so its zeros would be stored in flash. */
static uint8_t *s_strip[2];
static lv_display_t *s_disp;
static lv_indev_t *s_pointer;
static volatile uint32_t s_fps, s_flushes, s_frame_ms;
static uint32_t s_frames, s_fps_t0, s_frame_t0;
#ifdef CONFIG_REEF_LVGL_SHOT
static uint16_t *s_shadow;
#endif

static uint32_t now_ms(void)
{
    return (uint32_t)(mtimer_get_time_us() / 1000u);
}

static void flush_cb(lv_display_t *disp, const lv_area_t *area, uint8_t *px_map)
{
    const uint32_t t = now_ms();
    if (!s_frame_t0) {
        s_frame_t0 = t;
    }
    reef_lcd_blit(area->x1, area->y1, area->x2, area->y2, (const uint16_t *)px_map);
#ifdef CONFIG_REEF_LVGL_SHOT
    if (s_shadow) {
        const int w = lv_area_get_width(area);
        const uint16_t *src = (const uint16_t *)px_map;
        for (int y = area->y1; y <= area->y2; y++, src += w) {
            memcpy(&s_shadow[(size_t)y * REEF_LCD_WIDTH + area->x1], src, (size_t)w * 2);
        }
    }
#endif
    s_flushes++;
    if (lv_display_flush_is_last(disp)) {
        const uint32_t done = now_ms();
        s_frame_ms = done - s_frame_t0;
        s_frame_t0 = 0;
        s_frames++;
        if (done - s_fps_t0 >= 1000u) {
            s_fps = s_frames * 1000u / (done - s_fps_t0);
            s_frames = 0;
            s_fps_t0 = done;
        }
    }
    lv_display_flush_ready(disp);
}

static void pointer_read(lv_indev_t *indev, lv_indev_data_t *data)
{
    (void)indev;
    int x = 0, y = 0;
    const bool down = reef_touch_point(&x, &y);
    data->point.x = (int32_t)x;
    data->point.y = (int32_t)y;
    data->state = down ? LV_INDEV_STATE_PRESSED : LV_INDEV_STATE_RELEASED;
}

/* Frames stop when nothing changes: let the frame rate fall to 0 instead of holding its last value. */
static void fps_idle_cb(lv_timer_t *t)
{
    (void)t;
    if (now_ms() - s_fps_t0 >= 2000u) {
        s_fps = 0;
        s_frames = 0;
        s_fps_t0 = now_ms();
    }
}

static void free_buffers(void)
{
    for (int i = 0; i < 2; i++) {
        if (s_strip[i]) {
            vPortFree(s_strip[i]);
            s_strip[i] = NULL;
        }
    }
#ifdef CONFIG_REEF_LVGL_SHOT
    if (s_shadow) {
        vPortFree(s_shadow);
        s_shadow = NULL;
    }
#endif
}

int reef_lvgl_begin(void)
{
    if (s_disp) {
        return 0;
    }
    s_strip[0] = pvPortMalloc(STRIP_BYTES);
    s_strip[1] = pvPortMalloc(STRIP_BYTES);
    if (!s_strip[0] || !s_strip[1]) {
        printf("[REEF] no memory for the LVGL draw strips\r\n");
        free_buffers();
        return -1;
    }
#ifdef CONFIG_REEF_LVGL_SHOT
    s_shadow = pvPortMalloc((size_t)REEF_LCD_WIDTH * REEF_LCD_HEIGHT * 2);
    if (!s_shadow) {
        printf("[REEF] no memory for the screenshot frame: `lvgl shot` is off\r\n");
    } else {
        memset(s_shadow, 0, (size_t)REEF_LCD_WIDTH * REEF_LCD_HEIGHT * 2);
    }
#endif
    if (reef_lcd_init() != 0) {
        printf("[REEF] LCD init failed\r\n");
    }
    const int touch_rc = reef_touch_init();
    lv_init();
    s_disp = lv_display_create(REEF_LCD_WIDTH, REEF_LCD_HEIGHT);
    if (!s_disp) {
        printf("[REEF] lv_display_create failed\r\n");
        free_buffers();
        return -1;
    }
    lv_display_set_color_format(s_disp, LV_COLOR_FORMAT_RGB565);
    lv_display_set_buffers(s_disp, s_strip[0], s_strip[1], STRIP_BYTES, LV_DISPLAY_RENDER_MODE_PARTIAL);
    lv_display_set_flush_cb(s_disp, flush_cb);
    if (touch_rc == 0) {
        s_pointer = lv_indev_create();
        if (s_pointer) {
            lv_indev_set_type(s_pointer, LV_INDEV_TYPE_POINTER);
            lv_indev_set_read_cb(s_pointer, pointer_read);
        }
    }
    (void)lv_timer_create(fps_idle_cb, 1000, NULL);
    s_fps_t0 = now_ms();
    lv_port_tick_init();            /* the 1 ms tick timer and the lv_timer_handler task */
    printf("[REEF] LVGL %dx%d on the %s, touch %s\r\n", REEF_LCD_WIDTH, REEF_LCD_HEIGHT,
           reef_lcd_ctrl_name(reef_lcd_ctrl()), s_pointer ? "on" : "off");
    return 0;
}

lv_display_t *reef_lvgl_display(void) { return s_disp; }
lv_indev_t *reef_lvgl_pointer(void) { return s_pointer; }
uint32_t reef_lvgl_fps(void) { return s_fps; }
uint32_t reef_lvgl_flushes(void) { return s_flushes; }
uint32_t reef_lvgl_frame_ms(void) { return s_frame_ms; }

#ifdef CONFIG_REEF_LVGL_SHOT
/* Runs of one pixel colour as 3 bytes each (count - 1, colour high, colour low), base64 lines of
 * 76 characters. A CRC-32 of the raw frame closes the dump. */

static const char B64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

typedef struct {
    uint8_t in[57];                 /* 57 bytes -> 76 characters */
    int n;
    uint32_t bytes;
} b64_line_t;

static void b64_flush(b64_line_t *l)
{
    char out[77];
    int o = 0;
    for (int i = 0; i < l->n; i += 3) {
        const uint32_t v = ((uint32_t)l->in[i] << 16) | ((i + 1 < l->n ? (uint32_t)l->in[i + 1] : 0u) << 8) |
                           (i + 2 < l->n ? (uint32_t)l->in[i + 2] : 0u);
        out[o++] = B64[(v >> 18) & 63];
        out[o++] = B64[(v >> 12) & 63];
        out[o++] = i + 1 < l->n ? B64[(v >> 6) & 63] : '=';
        out[o++] = i + 2 < l->n ? B64[v & 63] : '=';
    }
    out[o] = 0;
    if (o) {
        printf("%s\r\n", out);
    }
    l->n = 0;
}

static void b64_put(b64_line_t *l, uint8_t b)
{
    l->in[l->n++] = b;
    l->bytes++;
    if (l->n == (int)sizeof l->in) {
        b64_flush(l);
    }
}

static uint32_t crc32_update(uint32_t crc, const uint8_t *p, size_t n)
{
    crc = ~crc;
    while (n--) {
        crc ^= *p++;
        for (int k = 0; k < 8; k++) {
            crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1u)));
        }
    }
    return ~crc;
}

int reef_lvgl_shot(void)
{
    if (!s_shadow) {
        printf("no screenshot frame\r\n");
        return -1;
    }
    lv_lock();                      /* no flush while the frame is read */
    const size_t n = (size_t)REEF_LCD_WIDTH * REEF_LCD_HEIGHT;
    const uint32_t crc = crc32_update(0, (const uint8_t *)s_shadow, n * 2);
    printf("REEF-SHOT-BEGIN %d %d rle3 crc32=%08lx\r\n", REEF_LCD_WIDTH, REEF_LCD_HEIGHT, (unsigned long)crc);
    b64_line_t l = {.n = 0, .bytes = 0};
    for (size_t i = 0; i < n;) {
        const uint16_t c = s_shadow[i];
        size_t run = 1;
        while (i + run < n && run < 256 && s_shadow[i + run] == c) {
            run++;
        }
        b64_put(&l, (uint8_t)(run - 1));
        b64_put(&l, (uint8_t)(c >> 8));
        b64_put(&l, (uint8_t)c);
        i += run;
    }
    b64_flush(&l);
    printf("REEF-SHOT-END %lu\r\n", (unsigned long)l.bytes);
    lv_unlock();
    return 0;
}
#else
int reef_lvgl_shot(void)
{
    printf("built without CONFIG_REEF_LVGL_SHOT\r\n");
    return -1;
}
#endif /* CONFIG_REEF_LVGL_SHOT */

#ifdef CONFIG_REEF_SHELL
#include "shell.h"

static int cmd_lvgl(int argc, char **argv)
{
    if (argc > 1 && !strcmp(argv[1], "shot")) {
        return reef_lvgl_shot();
    }
    printf("LVGL %d fps, last frame %lu ms, %lu strips flushed, %lu passes/s; lvgl shot\r\n", (int)reef_lvgl_fps(),
           (unsigned long)reef_lvgl_frame_ms(), (unsigned long)reef_lvgl_flushes(),
           (unsigned long)lv_port_tick_get_fps());
    return 0;
}
SHELL_CMD_EXPORT_ALIAS(cmd_lvgl, lvgl, LVGL on the Reef LCD: stat shot);
#endif /* CONFIG_REEF_SHELL */
