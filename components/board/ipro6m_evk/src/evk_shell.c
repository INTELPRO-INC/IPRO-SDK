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
 * @file evk_shell.c
 * @brief The `evk` shell command (CONFIG_IPRO6M_EVK_SHELL): check every block of the board by hand.
 *
 *   evk info                          board, eFuse package / flash / PSRAM, MAC
 *   evk lcd test                      colour bars + a pixel-order pattern (see below)
 *   evk lcd bench                     panel speed: full-screen fill and camera-view frame rate
 *   evk lcd dbi [clk <div> | ph0 ph1 interval]  clocks, DBI registers; clock divider or pixel timing
 *   evk lcd fill <rgb565> | bl <0|1> | order <0|1> | bgr <0|1> | text <words...>
 *   evk cam probe | start | stop | stats | bars <0|1> | flip [<vflip 0|1> <mirror 0|1>]
 *   evk cam fmt [rgb|yuv]             frame buffer format: RGB565 goes to the panel by DMA, no conversion
 *   evk cam pix                       eight raw pixels across the middle row (check bars / byte order)
 *   evk cam timing [frames]           when the DVP overwrites rows after the frame callback
 *   evk cam reg <hex reg> [hex value]  read (and write) one OV5640 register
 *   evk cam view [seconds] [tag]      live preview; the tag is drawn large in the corner
 *   evk jpeg loop [seconds] [quality] camera -> JPEG -> band decode -> LCD on one board, with timings
 *   evk key [seconds]                 print key events (default 10 s)
 *   evk key raw [seconds]             print the raw pad levels on every change
 *   evk key scan [seconds]            input level of every pad on every change (which pad a key reaches)
 *   evk led <0|1> | pulse [ms]
 *
 * One command name for everything: SHELL_CMD_EXPORT_ALIAS makes a global symbol per name, and an
 * app with its own `lcd` or `cam` command would otherwise clash with the library's.
 */

#include <generated/autoconf.h>

#include "shell.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <FreeRTOS.h>
#include <task.h>

#include "platform_common.h"
#include "drv_clock.h"
#include "drv_glb.h"
#include "glb_reg.h"

#include "evk.h"

static int need_begin(void)
{
    if (!evk_ready() && evk_begin() != 0) {
        printf("evk_begin() failed\r\n");
        return -1;
    }
    return 0;
}

static void info(void)
{
    evk_info_t in;

    (void)evk_info_read(&in);
    printf("%s: eFuse 0x18 = 0x%08lx -> package %s, flash %s, PSRAM %s, chip rev %u%s\r\n", EVK_BOARD_NAME,
           (unsigned long)in.word18, evk_info_package_name(in.device_info), evk_info_flash_name(in.flash_info),
           evk_info_psram_name(in.psram_info), in.chip_rev,
           evk_info_is_ipro6m(&in) ? "" : "  <- not QFN56: burn device_info (ipro6_demo efuse_devinfo)");
    if (in.mac_valid) {
        printf("MAC %02x:%02x:%02x:%02x:%02x:%02x (eFuse)\r\n", in.mac[0], in.mac[1], in.mac[2], in.mac[3],
               in.mac[4], in.mac[5]);
    } else {
        printf("MAC: none in eFuse (Wi-Fi makes up a random one every boot)\r\n");
    }
    printf("LCD %s %ux%u, backlight %d; keys USER %s BOOT %s; LED %s; camera %s\r\n",
           ili9341_is_ready() ? "ready" : "not started", ili9341_width(), ili9341_height(), ili9341_get_backlight(),
           evk_key_is_down(EVK_KEY_USER) ? "down" : "up", evk_key_is_down(EVK_KEY_BOOT) ? "down" : "up",
           evk_led_get() ? "on" : "off", EVK_HAS_CAMERA ? "built in" : "not built (CONFIG_IPRO6M_EVK_CAMERA)");
}

/* Eight colour bars on the top half; on the bottom half, columns alternating red / blue in pairs of one
 * pixel. With the right pixel order the bottom looks magenta from a distance and the bars read, left to
 * right: white yellow cyan green magenta red blue black. */
static void lcd_test(void)
{
    static const uint16_t bars[8] = { ILI9341_WHITE, ILI9341_YELLOW, ILI9341_CYAN, ILI9341_GREEN,
                                      ILI9341_RGB565(255, 0, 255), ILI9341_RED, ILI9341_BLUE, ILI9341_BLACK };
    static uint16_t row[ILI9341_MAX_DIM] __attribute__((aligned(4)));
    uint16_t w = ili9341_width(), h = ili9341_height();

    for (uint16_t x = 0; x < w; x++) {
        row[x] = ili9341_swap(bars[(uint32_t)x * 8u / w]);
    }
    ili9341_blit_start(0, 0, (uint16_t)(w - 1u), (uint16_t)(h / 2u - 1u));
    for (uint16_t y = 0; y < h / 2u; y++) {
        ili9341_blit_push(row, w);
    }
    ili9341_blit_end();
    for (uint16_t x = 0; x < w; x++) {
        row[x] = ili9341_swap((x & 1u) ? ILI9341_BLUE : ILI9341_RED);
    }
    row[0] = ili9341_swap(ILI9341_GREEN); /* one green pixel at x 0: on the far left only if the order is right */
    ili9341_blit_start(0, (uint16_t)(h / 2u), (uint16_t)(w - 1u), (uint16_t)(h - 1u));
    for (uint16_t y = h / 2u; y < h; y++) {
        ili9341_blit_push(row, w);
    }
    ili9341_blit_end();
    printf("expect: bars white yellow cyan green magenta red blue black; bottom half fine red/blue stripes "
           "with a green column at the very left edge (order %d, bgr %d)\r\n",
           ili9341_get_pair_swap(), ili9341_get_bgr());
}

/* How fast the panel takes pixels: full-screen fills, and the camera view's 320x180 YUYV -> RGB565 rows. */
#define BENCH_W 320u
#define BENCH_H 180u
/* `evk lcd dbi [clk <div> | ph0 ph1 interval]`: clocks and DBI registers; optionally the DBI clock divider
 * or the pixel-phase timing, used from the next transfer on (`evk lcd bench` to measure). */
static void lcd_dbi(int argc, char **argv)
{
    volatile uint32_t *dbi = (volatile uint32_t *)DBI_BASE;

    printf("clocks: cpu %lu pbclk %lu xclk %lu Hz; DBI %lu Hz (pixel SCL = DBI / 2)\r\n",
           (unsigned long)Clock_System_Clock_Get(DRV_SYSTEM_CLOCK_MCU_CLK),
           (unsigned long)Clock_System_Clock_Get(DRV_SYSTEM_CLOCK_MCU_PBCLK),
           (unsigned long)Clock_System_Clock_Get(DRV_SYSTEM_CLOCK_XCLK),
           (unsigned long)Clock_Peripheral_Clock_Get(DRV_PERIPHERAL_CLOCK_DBI));
    printf("GLB dbi_cfg0 0x%08lx; DBI config 0x%08lx pix_cnt 0x%08lx prd 0x%08lx fifo 0x%08lx 0x%08lx\r\n",
           (unsigned long)*(volatile uint32_t *)(GLB_BASE + GLB_DBI_CFG0_OFFSET), (unsigned long)dbi[0],
           (unsigned long)dbi[2], (unsigned long)dbi[3], (unsigned long)dbi[0x80 / 4], (unsigned long)dbi[0x84 / 4]);
    if (argc > 4 && strcmp(argv[3], "clk") == 0) {
        ili9341_set_dbi_clk_div((uint8_t)atoi(argv[4]));
        printf("DBI clock divider %u: GLB dbi_cfg0 0x%08lx, pixel SCL %lu Hz\r\n", ili9341_get_dbi_clk_div(),
               (unsigned long)*(volatile uint32_t *)(GLB_BASE + GLB_DBI_CFG0_OFFSET),
               (unsigned long)(Clock_Peripheral_Clock_Get(DRV_PERIPHERAL_CLOCK_DBI) / 2u));
    } else if (argc > 5) {
        ili9341_set_pixel_period((uint8_t)atoi(argv[3]), (uint8_t)atoi(argv[4]), (uint8_t)atoi(argv[5]));
        printf("pixel period ph0 %d ph1 %d interval %d\r\n", atoi(argv[3]), atoi(argv[4]), atoi(argv[5]));
    }
}

static void lcd_bench(void)
{
    static uint16_t row[ILI9341_MAX_DIM] __attribute__((aligned(4)));
    static uint32_t yuyv[BENCH_W / 2];
    const int n = 10;
    TickType_t t0;
    uint32_t ms;

    t0 = xTaskGetTickCount();
    for (int i = 0; i < n; i++) {
        ili9341_fill_screen((i & 1) ? ILI9341_BLUE : ILI9341_BLACK);
    }
    ms = (uint32_t)((xTaskGetTickCount() - t0) * portTICK_PERIOD_MS);
    printf("fill %ux%u: %lu ms per frame = %lu.%lu fps, %lu.%lu Mbit/s\r\n", ili9341_width(), ili9341_height(),
           (unsigned long)(ms / n), (unsigned long)(n * 1000u / ms), (unsigned long)(n * 10000u / ms % 10u),
           (unsigned long)((uint64_t)n * ili9341_width() * ili9341_height() * 16u / 1000u / ms),
           (unsigned long)((uint64_t)n * ili9341_width() * ili9341_height() * 16u / 100u / ms % 10u));
    for (uint32_t i = 0; i < BENCH_W / 2; i++) {
        yuyv[i] = 0x80508050u + i; /* any picture: the cost does not depend on it */
    }
    t0 = xTaskGetTickCount();
    for (int i = 0; i < n; i++) {
        ili9341_bus_lock();
        ili9341_blit_start(0, 30, BENCH_W - 1u, 30u + BENCH_H - 1u);
        for (uint16_t y = 0; y < BENCH_H; y++) {
            evk_gfx_yuyv_row(yuyv, row, BENCH_W, false, false);
            ili9341_blit_push(row, BENCH_W);
        }
        ili9341_blit_end();
        ili9341_bus_unlock();
    }
    ms = (uint32_t)((xTaskGetTickCount() - t0) * portTICK_PERIOD_MS);
    printf("camera view %ux%u (YUYV convert + push): %lu ms per frame = %lu.%lu fps\r\n", BENCH_W, BENCH_H,
           (unsigned long)(ms / n), (unsigned long)(n * 1000u / ms), (unsigned long)(n * 10000u / ms % 10u));
}

static int cmd_lcd(int argc, char **argv)
{
    const char *sub = argc > 2 ? argv[2] : "test";
    int v = argc > 3 ? (int)strtol(argv[3], NULL, 0) : 1;

    if (need_begin() != 0) {
        return -1;
    }
    if (strcmp(sub, "test") == 0) {
        lcd_test();
    } else if (strcmp(sub, "bench") == 0) {
        lcd_bench();
    } else if (strcmp(sub, "dbi") == 0) {
        lcd_dbi(argc, argv);
    } else if (strcmp(sub, "fill") == 0) {
        ili9341_fill_screen((uint16_t)v);
    } else if (strcmp(sub, "bl") == 0) {
        ili9341_set_backlight(v);
    } else if (strcmp(sub, "order") == 0) {
        ili9341_set_pair_swap(v);
        lcd_test();
    } else if (strcmp(sub, "bgr") == 0) {
        ili9341_set_bgr(v);
        lcd_test();
    } else if (strcmp(sub, "text") == 0) {
        char line[EVK_GFX_MAX_CHARS + 1] = "";
        for (int i = 3; i < argc; i++) {
            strncat(line, argv[i], sizeof(line) - strlen(line) - 1);
            if (i + 1 < argc) {
                strncat(line, " ", sizeof(line) - strlen(line) - 1);
            }
        }
        evk_gfx_splash(line[0] ? line : EVK_BOARD_NAME, "evk lcd text");
    } else {
        printf("usage: evk lcd test | bench | dbi [clk <div> | ph0 ph1 iv] | fill <rgb565> | bl <0|1> | order <0|1> | bgr <0|1> | text <words>\r\n");
    }
    return 0;
}

#ifdef CONFIG_IPRO6M_EVK_CAMERA

static TaskHandle_t volatile s_view_task;
static volatile uint32_t s_cb_cycle;

static inline uint32_t cycles(void)
{
    uint32_t c;
    __asm__ volatile("csrr %0, mcycle" : "=r"(c));
    return c;
}

static void on_frame(uint32_t addr, void *arg)
{
    BaseType_t woken = pdFALSE;

    (void)addr;
    (void)arg;
    s_cb_cycle = cycles();
    if (s_view_task != NULL) {
        vTaskNotifyGiveFromISR(s_view_task, &woken);
        portYIELD_FROM_ISR(woken);
    }
}

/* When does the DVP write which row, measured from the frame callback: a marker word goes into the
 * first, middle and last row as the callback arrives, then the time until the DVP overwrites each is
 * taken. Callback at frame end -> row 0 changes after the vertical blank, the last row a frame later. */
static void cam_timing(int frames)
{
    static const uint16_t rows[3] = { 0, EVK_CAM_H / 2, EVK_CAM_H - 1 };
    const uint32_t mhz = Clock_System_Clock_Get(DRV_SYSTEM_CLOCK_MCU_CLK) / 1000000u;
    const uint32_t marker = 0x13579BDFu, limit = 80000u * mhz; /* 80 ms */
    uint32_t sum[3] = { 0 }, lo[3] = { UINT32_MAX, UINT32_MAX, UINT32_MAX }, hi[3] = { 0 }, miss[3] = { 0 };
    uint32_t lat_sum = 0, per_sum = 0, prev_cb = 0, n = 0;

    s_view_task = xTaskGetCurrentTaskHandle();
    evk_cam_set_frame_cb(on_frame, NULL);
    for (int f = 0; f < frames + 1; f++) {
        (void)ulTaskNotifyTake(pdTRUE, 0); /* drop notifications that piled up while polling */
        if (ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(500)) == 0) {
            continue;
        }
        uint32_t cb = s_cb_cycle, lat = cycles() - cb, done[3] = { 0 };
        const uint8_t *frame = evk_cam_frame();
        volatile uint32_t *w[3];
        int left = 3;

        if (frame == NULL) {
            break;
        }
        for (int i = 0; i < 3; i++) {
            w[i] = (volatile uint32_t *)(uintptr_t)(frame + (uint32_t)rows[i] * EVK_CAM_W * 2u + 64u);
            *w[i] = marker;
            L1C_DCACHE_CLEAN_RANGE((unsigned long)w[i], 32);
        }
        while (left > 0 && cycles() - cb < limit) {
            for (int i = 0; i < 3; i++) {
                if (done[i] == 0) {
                    L1C_DCACHE_INVALID_RANGE((unsigned long)w[i], 32);
                    if (*w[i] != marker) {
                        done[i] = cycles() - cb;
                        left--;
                    }
                }
            }
        }
        if (f == 0) { /* the first one only sets the reference */
            prev_cb = cb;
            continue;
        }
        n++;
        lat_sum += lat;
        per_sum += cb - prev_cb;
        prev_cb = cb;
        for (int i = 0; i < 3; i++) {
            if (done[i] == 0) {
                miss[i]++;
                continue;
            }
            sum[i] += done[i];
            lo[i] = done[i] < lo[i] ? done[i] : lo[i];
            hi[i] = done[i] > hi[i] ? done[i] : hi[i];
        }
    }
    evk_cam_set_frame_cb(NULL, NULL);
    s_view_task = NULL;
    if (n == 0) {
        printf("cam timing: no frames\r\n");
        return;
    }
    printf("cam timing over %lu frames: callback every %lu us, task wake-up %lu us after it\r\n", (unsigned long)n,
           (unsigned long)(per_sum / n / mhz), (unsigned long)(lat_sum / n / mhz));
    for (int i = 0; i < 3; i++) {
        uint32_t got = n - miss[i];
        printf("  row %3u overwritten %lu us after the callback (min %lu, max %lu; not within 80 ms: %lu)\r\n",
               rows[i], (unsigned long)(got ? sum[i] / got / mhz : 0), (unsigned long)(got ? lo[i] / mhz : 0),
               (unsigned long)(got ? hi[i] / mhz : 0), (unsigned long)miss[i]);
    }
}

/* Frames to the LCD for @p seconds, with the shown and the sensor frame rates in a bar on top. */
static void cam_view(uint32_t seconds, const char *tag)
{
    static uint16_t row[ILI9341_MAX_DIM] __attribute__((aligned(4)));
    evk_cam_geometry_t g;
    evk_cam_stats_t st0, st1;
    evk_text_t label;
    char text[48];
    TickType_t t0 = xTaskGetTickCount(), end = t0 + pdMS_TO_TICKS(seconds * 1000u);
    uint32_t shown = 0, write_cyc = 0, mhz = Clock_System_Clock_Get(DRV_SYSTEM_CLOCK_MCU_CLK) / 1000000u;

    evk_cam_get_geometry(&g);
    evk_cam_get_stats(&st0);
    evk_text_set(&label, "", 1, ILI9341_WHITE, true, 4, 4);
    ili9341_fill_screen(ILI9341_BLACK);
    s_view_task = xTaskGetCurrentTaskHandle();
    evk_cam_set_frame_cb(on_frame, NULL);
    while ((int32_t)(end - xTaskGetTickCount()) > 0) {
        if (ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(500)) == 0) {
            continue;
        }
        const uint8_t *frame = evk_cam_frame();
        if (frame == NULL) {
            break;
        }
        L1C_DCACHE_INVALID_RANGE((unsigned long)frame, EVK_CAM_FRAME_BYTES);
        bool vflip, mirror, rgb = evk_cam_get_format() == EVK_CAM_FMT_RGB565;
        evk_cam_get_flip(&vflip, &mirror);
        uint32_t w0 = cycles();
        ili9341_bus_lock();
        /* the buffer is read top-down, as the sensor writes it, so the read stays ahead of the next frame;
         * an upside-down picture is turned by the panel, not by reading the rows backwards (that tears) */
        if (vflip) {
            ili9341_blit_start_vflip(g.ox, g.oy, (uint16_t)(g.ox + g.img_w - 1u), (uint16_t)(g.oy + g.img_h - 1u));
        } else {
            ili9341_blit_start(g.ox, g.oy, (uint16_t)(g.ox + g.img_w - 1u), (uint16_t)(g.oy + g.img_h - 1u));
        }
        if (rgb) {
            /* the frame is already panel pixels: straight to the panel by DMA, no CPU work, no overlay */
            ili9341_blit_push_run(frame, (uint32_t)g.img_w * g.img_h);
        } else {
            for (uint16_t y = 0; y < g.img_h; y++) {
                evk_gfx_yuyv_row((const uint32_t *)(frame + (uint32_t)y * g.img_w * 2u), row, g.img_w, false, mirror);
                evk_text_row(&label, row, g.img_w, vflip ? (uint16_t)(g.img_h - 1u - y) : y);
                ili9341_blit_push(row, g.img_w);
            }
        }
        ili9341_blit_end();
        ili9341_bus_unlock();
        write_cyc += cycles() - w0;
        shown++;
        if (rgb && shown % 15u == 1u) { /* the rate goes in the black bar above the picture */
            evk_gfx_draw_bar(0, g.oy, &label, NULL, ILI9341_BLACK);
        }
        uint32_t ms = (uint32_t)((xTaskGetTickCount() - t0) * portTICK_PERIOD_MS);
        evk_cam_get_stats(&st1);
        if (ms > 0) {
            snprintf(text, sizeof(text), "%s%sLCD %lu.%lu FPS  CAM %lu FRAMES", tag, tag[0] ? "  " : "",
                     (unsigned long)(shown * 1000u / ms), (unsigned long)(shown * 10000u / ms % 10u),
                     (unsigned long)(st1.frames0 - st0.frames0));
            evk_text_set(&label, text, tag[0] ? 2 : 1, ILI9341_WHITE, true, 4, 4);
            if (label.w > (int)g.img_w - 8) { /* too wide at double size: the panel would cut it off */
                evk_text_set(&label, text, 1, ILI9341_WHITE, true, 4, 4);
            }
        }
    }
    evk_cam_set_frame_cb(NULL, NULL);
    s_view_task = NULL;
    evk_cam_get_stats(&st1);
    printf("cam view (%s): %lu frames shown, %lu from the sensor in %lu s, %lu us per frame to the panel; "
           "errors fifo %lu vsync %lu hsync %lu\r\n", evk_cam_get_format() == EVK_CAM_FMT_RGB565 ? "RGB565" : "YUYV",
           (unsigned long)shown, (unsigned long)(st1.frames0 - st0.frames0), (unsigned long)seconds,
           (unsigned long)(shown ? write_cyc / shown / mhz : 0), (unsigned long)st1.fifo_err,
           (unsigned long)st1.vsync_err, (unsigned long)st1.hsync_err);
}

#ifdef CONFIG_IPRO6M_EVK_JPEG
#define JPEG_H     176u   /* 4:2:2 needs a multiple of 8: the middle 176 of the camera's 180 rows */
#define JPEG_CAP   (32u * 1024u)

/* Camera -> JPEG -> band decode -> LCD on one board: the path two boards will split over Wi-Fi. */
static void jpeg_loop(uint32_t seconds, uint8_t quality)
{
    const uint32_t mhz = Clock_System_Clock_Get(DRV_SYSTEM_CLOCK_MCU_CLK) / 1000000u;
    TickType_t t0 = xTaskGetTickCount(), end = t0 + pdMS_TO_TICKS(seconds * 1000u);
    uint32_t frames = 0, bytes = 0, max_len = 0, fails = 0;
    uint64_t enc_cyc = 0, dec_cyc = 0, wait_cyc = 0, conv_cyc = 0, push_cyc = 0; /* 32 bits wrap in ~18 s */
    uint32_t xf0, fe0, xf1, fe1;
    evk_jpeg_stats_t js;
    uint8_t *raw = pvPortMalloc(JPEG_CAP + 32u), *jpg;
    evk_cam_geometry_t g;
    evk_text_t label;
    char text[48];
    int last_err = 0;

    if (raw == NULL) {
        printf("no memory for the %u-byte JPEG buffer\r\n", (unsigned)JPEG_CAP);
        return;
    }
    jpg = (uint8_t *)(((uintptr_t)raw + 31u) & ~(uintptr_t)31u);
    ili9341_get_xfer_stats(&xf0, &fe0);
    evk_cam_get_geometry(&g);
    evk_text_set(&label, "", 2, ILI9341_WHITE, true, 4, 4);
    ili9341_fill_screen(ILI9341_BLACK);
    s_view_task = xTaskGetCurrentTaskHandle();
    evk_cam_set_frame_cb(on_frame, NULL);
    while ((int32_t)(end - xTaskGetTickCount()) > 0) {
        if (ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(500)) == 0) {
            continue;
        }
        const uint8_t *frame = evk_cam_frame();
        bool vflip;
        uint32_t len = 0, c0, c1, c2;
        int rc;

        if (frame == NULL) {
            break;
        }
        evk_cam_get_flip(&vflip, NULL);
        c0 = cycles();
        rc = evk_jpeg_encode(frame + (uint32_t)(EVK_CAM_H - JPEG_H) / 2u * EVK_CAM_W * 2u, EVK_CAM_W, JPEG_H, quality,
                             jpg, JPEG_CAP, &len);
        c1 = cycles();
        if (rc == EVK_JPEG_OK) {
            rc = evk_jpeg_show(jpg, len, EVK_CAM_W, JPEG_H, g.ox, (uint16_t)(g.oy + (EVK_CAM_H - JPEG_H) / 2u), vflip);
        }
        c2 = cycles();
        if (rc != EVK_JPEG_OK) {
            fails++;
            last_err = rc;
            continue;
        }
        frames++;
        bytes += len;
        max_len = len > max_len ? len : max_len;
        evk_jpeg_get_stats(&js);
        wait_cyc += js.wait;
        conv_cyc += js.convert;
        push_cyc += js.push;
        enc_cyc += c1 - c0;
        dec_cyc += c2 - c1;
        if (frames % 15u == 1u) {
            uint32_t ms = (uint32_t)((xTaskGetTickCount() - t0) * portTICK_PERIOD_MS);
            snprintf(text, sizeof(text), "JPEG Q%u %lu.%lu FPS %lu KB", quality, (unsigned long)(frames * 1000u / ms),
                     (unsigned long)(frames * 10000u / ms % 10u), (unsigned long)((len + 512u) / 1024u));
            evk_text_set(&label, text, 2, ILI9341_WHITE, true, 4, 4);
            if (label.w > (int)g.img_w - 8) {
                evk_text_set(&label, text, 1, ILI9341_WHITE, true, 4, 4);
            }
            evk_gfx_draw_bar(0, g.oy, &label, NULL, ILI9341_BLACK);
        }
    }
    evk_cam_set_frame_cb(NULL, NULL);
    s_view_task = NULL;
    vPortFree(raw);
    if (frames == 0) {
        printf("jpeg loop: no frame made it (%lu failures, last error %d)\r\n", (unsigned long)fails, last_err);
        return;
    }
    printf("jpeg loop Q%u %ux%u: %lu frames in %lu s, JPEG avg %lu B max %lu B, encode %lu us, decode+panel %lu us "
           "per frame; %lu failures (last error %d); heap %u\r\n", quality, (unsigned)EVK_CAM_W, (unsigned)JPEG_H,
           (unsigned long)frames, (unsigned long)seconds, (unsigned long)(bytes / frames), (unsigned long)max_len,
           (unsigned long)(enc_cyc / frames / mhz), (unsigned long)(dec_cyc / frames / mhz), (unsigned long)fails,
           last_err, (unsigned)xPortGetFreeHeapSize());
    printf("  decode+panel per frame: waiting for bands %lu us, NV16->RGB565 %lu us, to the panel %lu us\r\n",
           (unsigned long)(wait_cyc / frames / mhz), (unsigned long)(conv_cyc / frames / mhz),
           (unsigned long)(push_cyc / frames / mhz));
    ili9341_get_xfer_stats(&xf1, &fe1);
    printf("  panel: %lu transfers, %lu with a DBI FIFO error\r\n", (unsigned long)(xf1 - xf0),
           (unsigned long)(fe1 - fe0));
}

static int cmd_jpeg(int argc, char **argv)
{
    const char *sub = argc > 2 ? argv[2] : "loop";
    int rc;

    if (need_begin() != 0) {
        return -1;
    }
    if (strcmp(sub, "loop") == 0) {
        (void)evk_cam_set_format(EVK_CAM_FMT_YUYV); /* the encoder takes YUYV */
        if (!evk_cam_is_running() && (rc = evk_cam_start()) != EVK_CAM_OK) {
            printf("evk_cam_start() = %d\r\n", rc);
            return rc;
        }
        jpeg_loop(argc > 3 ? (uint32_t)strtoul(argv[3], NULL, 0) : 10u, argc > 4 ? (uint8_t)atoi(argv[4]) : 70u);
    } else {
        printf("usage: evk jpeg loop [seconds] [quality 1-100]\r\n");
    }
    return 0;
}
#endif /* CONFIG_IPRO6M_EVK_JPEG */

static int cmd_cam(int argc, char **argv)
{
    const char *sub = argc > 2 ? argv[2] : "stats";
    evk_cam_stats_t st;
    int rc = 0;

    if (need_begin() != 0) {
        return -1;
    }
    if (strcmp(sub, "probe") == 0) {
        rc = evk_cam_probe();
        printf("OV5640 %s\r\n", rc == EVK_CAM_OK ? "found (0x5640)" : "not found: is SW_CAM on CAM?");
    } else if (strcmp(sub, "start") == 0) {
        rc = evk_cam_start();
        printf("evk_cam_start() = %d\r\n", rc);
    } else if (strcmp(sub, "stop") == 0) {
        evk_cam_stop();
    } else if (strcmp(sub, "bars") == 0) {
        rc = evk_cam_set_test_pattern(argc > 3 && atoi(argv[3]) != 0);
    } else if (strcmp(sub, "flip") == 0) {
        bool v, h;
        if (argc > 4) {
            evk_cam_set_flip(atoi(argv[3]) != 0, atoi(argv[4]) != 0);
        }
        evk_cam_get_flip(&v, &h);
        printf("camera vflip %d mirror %d\r\n", v, h);
    } else if (strcmp(sub, "view") == 0) {
        if (!evk_cam_is_running() && (rc = evk_cam_start()) != EVK_CAM_OK) {
            printf("evk_cam_start() = %d\r\n", rc);
            return rc;
        }
        cam_view(argc > 3 ? (uint32_t)strtoul(argv[3], NULL, 0) : 10u, argc > 4 ? argv[4] : "");
    } else if (strcmp(sub, "fmt") == 0) {
        if (argc > 3) {
            rc = evk_cam_set_format(strcmp(argv[3], "rgb") == 0 ? EVK_CAM_FMT_RGB565 : EVK_CAM_FMT_YUYV);
        }
        printf("camera format %s\r\n", evk_cam_get_format() == EVK_CAM_FMT_RGB565 ? "RGB565" : "YUYV");
    } else if (strcmp(sub, "pix") == 0) {
        /* raw 16-bit words across the middle row, 8 samples (bar centres with `evk cam bars 1`) */
        const uint8_t *frame = evk_cam_frame();
        if (frame == NULL) {
            printf("camera not running\r\n");
            return -1;
        }
        L1C_DCACHE_INVALID_RANGE((unsigned long)frame, EVK_CAM_FRAME_BYTES);
        for (int i = 0; i < 8; i++) {
            uint32_t x = (uint32_t)(2 * i + 1) * EVK_CAM_W / 16u;
            const uint16_t v = *(const uint16_t *)(const void *)(frame + ((uint32_t)EVK_CAM_H / 2u * EVK_CAM_W + x) * 2u);
            printf("x %3lu: 0x%04x  as RGB565 r%2u g%2u b%2u | swapped r%2u g%2u b%2u\r\n", (unsigned long)x, v,
                   (unsigned)(v >> 11), (unsigned)((v >> 5) & 63u), (unsigned)(v & 31u),
                   (unsigned)(((v >> 8) | (v << 8)) >> 11 & 31u), (unsigned)((((v >> 8) | (v << 8)) >> 5) & 63u),
                   (unsigned)(((v >> 8) | (v << 8)) & 31u));
        }
    } else if (strcmp(sub, "timing") == 0) {
        if (!evk_cam_is_running() && (rc = evk_cam_start()) != EVK_CAM_OK) {
            printf("evk_cam_start() = %d\r\n", rc);
            return rc;
        }
        cam_timing(argc > 3 ? atoi(argv[3]) : 10);
    } else if (strcmp(sub, "reg") == 0 && argc > 3) {
        uint16_t reg = (uint16_t)strtoul(argv[3], NULL, 16);
        uint8_t val = 0;
        if (argc > 4) {
            rc = evk_cam_sccb_write(reg, (uint8_t)strtoul(argv[4], NULL, 16));
        }
        rc |= evk_cam_sccb_read(reg, &val);
        printf("OV5640 0x%04x = 0x%02x%s\r\n", reg, val, rc ? " (SCCB error)" : "");
    } else if (strcmp(sub, "stats") == 0) {
        evk_cam_get_stats(&st);
        printf("camera %s: frames %lu, fifo %lu, vsync %lu, hsync %lu errors; heap %u\r\n",
               evk_cam_is_running() ? "running" : "stopped", (unsigned long)st.frames0, (unsigned long)st.fifo_err,
               (unsigned long)st.vsync_err, (unsigned long)st.hsync_err, (unsigned)xPortGetFreeHeapSize());
    } else {
        printf("usage: evk cam probe | start | stop | stats | bars <0|1> | flip [<vflip> <mirror>] | fmt [rgb|yuv] | pix | timing [n] | reg <hex> [hex] | view [seconds] [tag]\r\n");
    }
    return rc;
}
#endif /* CONFIG_IPRO6M_EVK_CAMERA */

/* Raw pad levels every 10 ms, one line per change: tells a pad problem from a debounce problem. */
static void key_raw(uint32_t seconds)
{
    TickType_t t0 = xTaskGetTickCount(), end = t0 + pdMS_TO_TICKS(seconds * 1000u);
    int last_u = -1, last_b = -1;

    printf("raw pads for %lu s: USER GPIO%d (pressed = 0), BOOT GPIO%d (pressed = 1)\r\n", (unsigned long)seconds,
           EVK_KEY_USER_PIN, EVK_KEY_BOOT_PIN);
    for (int i = 0; i < 2; i++) {
        uint8_t pin = i ? EVK_KEY_BOOT_PIN : EVK_KEY_USER_PIN;
        uint32_t c = evk_pad_cfg(pin);
        printf("  GPIO%-2u cfg 0x%08lx: func %lu ie %lu pu %lu pd %lu oe %lu in %lu\r\n", pin, (unsigned long)c,
               (unsigned long)((c >> 8) & 0x1Fu), (unsigned long)(c & 1u), (unsigned long)((c >> 4) & 1u),
               (unsigned long)((c >> 5) & 1u), (unsigned long)((c >> 6) & 1u), (unsigned long)((c >> 28) & 1u));
    }
    while ((int32_t)(end - xTaskGetTickCount()) > 0) {
        int u = evk_pad_read(EVK_KEY_USER_PIN), b = evk_pad_read(EVK_KEY_BOOT_PIN);
        if (u != last_u || b != last_b) {
            printf("%6lu ms  USER pad %d  BOOT pad %d\r\n",
                   (unsigned long)((xTaskGetTickCount() - t0) * portTICK_PERIOD_MS), u, b);
            last_u = u;
            last_b = b;
        }
        vTaskDelay(pdMS_TO_TICKS(10));
    }
}

/* Input level of every pad, one line per change: finds which pad a key really reaches. The input
 * buffer is turned on for the scan and every pad config is restored afterwards. */
static void key_scan(uint32_t seconds)
{
    static uint32_t saved[EVK_PAD_COUNT];
    TickType_t t0 = xTaskGetTickCount(), end = t0 + pdMS_TO_TICKS(seconds * 1000u);
    uint64_t last = 0;
    uint32_t ticks = 0;

    for (uint8_t p = 0; p < EVK_PAD_COUNT; p++) {
        saved[p] = evk_pad_cfg(p);
        evk_pad_cfg_set(p, saved[p] | 1u);
    }
    vTaskDelay(pdMS_TO_TICKS(5));
    for (uint8_t p = 0; p < EVK_PAD_COUNT; p++) {
        last |= (uint64_t)((evk_pad_cfg(p) >> 28) & 1u) << p;
    }
    printf("pad levels (GPIO0..%d): ", EVK_PAD_COUNT - 1);
    for (int p = 0; p < EVK_PAD_COUNT; p++) {
        printf("%d%s", (int)((last >> p) & 1u), (p % 8 == 7) ? " " : "");
    }
    printf("\r\nwatching %lu s; press the key\r\n", (unsigned long)seconds);
    while ((int32_t)(end - xTaskGetTickCount()) > 0) {
        uint64_t now = 0;
        for (uint8_t p = 0; p < EVK_PAD_COUNT; p++) {
            now |= (uint64_t)((evk_pad_cfg(p) >> 28) & 1u) << p;
        }
        for (int p = 0; p < EVK_PAD_COUNT; p++) {
            if (((now ^ last) >> p) & 1u) {
                printf("%6lu ms  GPIO%d -> %d\r\n", (unsigned long)((xTaskGetTickCount() - t0) * portTICK_PERIOD_MS), p,
                       (int)((now >> p) & 1u));
            }
        }
        last = now;
        if (++ticks % 100u == 0) { /* once a second: the two key pads, so a quiet log still shows time passing */
            printf("%6lu ms  GPIO%d=%d GPIO%d=%d\r\n", (unsigned long)((xTaskGetTickCount() - t0) * portTICK_PERIOD_MS),
                   EVK_KEY_BOOT_PIN, (int)((now >> EVK_KEY_BOOT_PIN) & 1u), EVK_KEY_USER_PIN,
                   (int)((now >> EVK_KEY_USER_PIN) & 1u));
        }
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    for (uint8_t p = 0; p < EVK_PAD_COUNT; p++) {
        evk_pad_cfg_set(p, (evk_pad_cfg(p) & ~1u) | (saved[p] & 1u));
    }
}

static void key_watch(uint32_t seconds)
{
    TickType_t end = xTaskGetTickCount() + pdMS_TO_TICKS(seconds * 1000u);
    evk_key_t k;

    printf("press USER / BOOT (short, or hold %u ms for long) for %lu s\r\n", (unsigned)EVK_KEY_LONG_MS,
           (unsigned long)seconds);
    while ((int32_t)(end - xTaskGetTickCount()) > 0) {
        evk_key_event_t ev = evk_key_get_event(&k, 100);
        if (ev != EVK_KEY_EV_NONE) {
            printf("key %s %s\r\n", evk_key_name(k), ev == EVK_KEY_EV_LONG ? "LONG" : "SHORT");
            evk_led_pulse(150);
        }
    }
}

static int cmd_evk(int argc, char **argv)
{
    const char *what = argc > 1 ? argv[1] : "info";

    if (strcmp(what, "info") == 0) {
        info();
    } else if (strcmp(what, "lcd") == 0) {
        return cmd_lcd(argc, argv);
#ifdef CONFIG_IPRO6M_EVK_CAMERA
    } else if (strcmp(what, "cam") == 0) {
        return cmd_cam(argc, argv);
#ifdef CONFIG_IPRO6M_EVK_JPEG
    } else if (strcmp(what, "jpeg") == 0) {
        return cmd_jpeg(argc, argv);
#endif
#endif
    } else if (strcmp(what, "key") == 0) {
        if (need_begin() != 0) {
            return -1;
        }
        if (argc > 2 && strcmp(argv[2], "scan") == 0) {
            key_scan(argc > 3 ? (uint32_t)strtoul(argv[3], NULL, 0) : 10u);
        } else if (argc > 2 && strcmp(argv[2], "raw") == 0) {
            key_raw(argc > 3 ? (uint32_t)strtoul(argv[3], NULL, 0) : 10u);
        } else {
            key_watch(argc > 2 ? (uint32_t)strtoul(argv[2], NULL, 0) : 10u);
        }
    } else if (strcmp(what, "led") == 0) {
        if (argc > 2 && strcmp(argv[2], "pulse") == 0) {
            evk_led_pulse(argc > 3 ? (uint32_t)strtoul(argv[3], NULL, 0) : 200u);
        } else {
            evk_led_set(argc > 2 && atoi(argv[2]) != 0);
        }
    } else {
        printf("usage: evk info | lcd ... | cam ... | jpeg ... | key [s] | led <0|1>|pulse [ms]\r\n");
    }
    return 0;
}

SHELL_CMD_EXPORT_ALIAS(cmd_evk, evk, IPRO6M EVK board library: evk info|lcd|cam|jpeg|key|led);
