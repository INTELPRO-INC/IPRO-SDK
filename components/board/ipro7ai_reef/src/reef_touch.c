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
 * reef_touch.c - XPT2046 touch on the standard LCD. See reef_touch.h.
 * Ported from apps/ai/ipro_reef_voice_panel/src/touch_xpt2046.c (checked on a Reef V4, 2026-11-28).
 */
#include "reef_touch.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <generated/autoconf.h>

#include <FreeRTOS.h>
#include <task.h>

#include "board_config.h"
#include "drv_glb.h"
#include "hal_gpio.h"
#include "hal_mtimer.h"
#include "reef_lcd.h"

#define PIN_TP_CS     BOARD_TOUCH_CS_PIN   /* J_IO 26, GPIO34 */
#define PIN_TP_IRQ    BOARD_TOUCH_IRQ_PIN  /* J_IO 11, GPIO10, PENIRQ; SW3 through 1 kOhm pulls it low too */
#define POLL_MS       20
#define SAMPLES       5
#define Z_MIN_DEFAULT 300                  /* pressure below this is no touch (SW3 alone reads ~0) */
#define HIST          8
#define TASK_WORDS    1024
#define TASK_PRIO     2                    /* the LVGL task's */

/* Differential (SER/DFR = 0), 12 bits; PD = 01 keeps the converter on between the samples of a poll. */
#define CMD_X   0xD1
#define CMD_Y   0x91
#define CMD_Z1  0xB1
#define CMD_Z2  0xC1
#define CMD_OFF 0xD0                       /* X again with PD = 00: power down, PENIRQ on */

typedef struct {
    int16_t rx0, ry0, rx1, ry1;            /* raw at the press and at the release */
    int16_t x0, y0, x1, y1;                /* screen pixels */
    uint16_t z, ms;
    uint8_t ev;
} press_t;

/* The calibration that goes with the board's picture orientation (BOARD_LCD_MADCTL): see
 * BOARD_TOUCH_CAL_* in ipro7ai_reef_board_config.h for how it was measured. */
static reef_touch_cal_t s_cal = {.x0 = BOARD_TOUCH_CAL_X0, .x1 = BOARD_TOUCH_CAL_X1, .y0 = BOARD_TOUCH_CAL_Y0,
                                 .y1 = BOARD_TOUCH_CAL_Y1, .swap = BOARD_TOUCH_CAL_SWAP};
static int s_zmin = Z_MIN_DEFAULT;
static volatile bool s_pressed, s_log;
static volatile int16_t s_px, s_py;
static int16_t s_last_rx, s_last_ry, s_last_z;
static reef_touch_stats_t s_stats;
static press_t s_hist[HIST];
static uint32_t s_hist_n;
static reef_touch_cb_t s_cb;
static void *s_cb_ctx;
static TaskHandle_t s_task;

static uint32_t now_ms(void)
{
    return (uint32_t)(mtimer_get_time_us() / 1000u);
}

static int conv(uint8_t cmd)
{
    const uint8_t txb[3] = {cmd, 0, 0};
    uint8_t rxb[3];
    gpio_write(PIN_TP_CS, 0);
    reef_spi0_bitbang(txb, rxb, 3);
    gpio_write(PIN_TP_CS, 1);
    return (int)(((((unsigned)rxb[1] << 8) | rxb[2]) >> 3) & 0x0FFFu);
}

/* One reading: true when pressed, with the median raw X / Y. */
static bool sample(int *rx, int *ry, int *z)
{
    int16_t xs[SAMPLES], ys[SAMPLES];
    reef_spi0_take(REEF_SPI0_TOUCH);
    *z = conv(CMD_Z1) + 4095 - conv(CMD_Z2);
    const bool down = *z >= s_zmin;
    for (int i = 0; down && i < SAMPLES; i++) {
        xs[i] = (int16_t)conv(CMD_X);
        ys[i] = (int16_t)conv(CMD_Y);
    }
    (void)conv(CMD_OFF);
    reef_spi0_give();
    if (down) {
        *rx = reef_touch_median(xs, SAMPLES);
        *ry = reef_touch_median(ys, SAMPLES);
    }
    return down;
}

static void count(reef_touch_ev_t ev)
{
    switch (ev) {
    case REEF_TOUCH_EV_PRESS:       s_stats.presses++;      break;
    case REEF_TOUCH_EV_TAP:         s_stats.taps++;         break;
    case REEF_TOUCH_EV_SWIPE_LEFT:  s_stats.swipes_left++;  break;
    case REEF_TOUCH_EV_SWIPE_RIGHT: s_stats.swipes_right++; break;
    case REEF_TOUCH_EV_RELEASE:     s_stats.others++;       break;
    default: break;
    }
}

static void record(const press_t *p)
{
    s_hist[s_hist_n % HIST] = *p;
    s_hist_n++;
    if (s_log) {
        printf("[TOUCH] %s: raw %d,%d -> %d,%d, screen %d,%d -> %d,%d, %u ms, z %u\r\n",
               reef_touch_ev_name((reef_touch_ev_t)p->ev), p->rx0, p->ry0, p->rx1, p->ry1, p->x0, p->y0, p->x1,
               p->y1, p->ms, p->z);
    }
}

static void notify(reef_touch_ev_t ev, const reef_touch_track_t *t)
{
    const reef_touch_cb_t cb = s_cb;
    if (!cb) {
        return;
    }
    const reef_touch_event_t e = {
        .ev = ev, .x = (int16_t)t->x, .y = (int16_t)t->y, .x0 = (int16_t)t->x0, .y0 = (int16_t)t->y0,
        .ms = (uint16_t)(t->t - t->t0),
    };
    cb(&e, s_cb_ctx);
}

static void touch_task(void *arg)
{
    (void)arg;
    reef_touch_track_t t = {0};
    press_t cur = {0};
    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(POLL_MS));
        int rx = 0, ry = 0, z = 0, x = 0, y = 0;
        bool down = false;
        if (t.down || gpio_read(PIN_TP_IRQ) == 0) {
            down = sample(&rx, &ry, &z) &&
                   reef_touch_map(&s_cal, rx, ry, REEF_LCD_WIDTH, REEF_LCD_HEIGHT, &x, &y) == 0;
            s_last_z = (int16_t)z;
        }
        if (down) {
            s_last_rx = (int16_t)rx;
            s_last_ry = (int16_t)ry;
            s_px = (int16_t)x;
            s_py = (int16_t)y;
        }
        const reef_touch_ev_t ev = reef_touch_track_feed(&t, down, x, y, now_ms());
        /* The debounced state: one poll without pressure in the middle of a drag (a resistive panel
         * drops one now and then) keeps the press and its last point, so LVGL sees no release. */
        s_pressed = t.down;
        if (ev == REEF_TOUCH_EV_NONE) {
            if (down) {
                cur.rx1 = (int16_t)rx;
                cur.ry1 = (int16_t)ry;
                cur.x1 = (int16_t)x;
                cur.y1 = (int16_t)y;
            }
            continue;
        }
        count(ev);
        if (ev == REEF_TOUCH_EV_PRESS) {
            cur = (press_t){.rx0 = (int16_t)rx, .ry0 = (int16_t)ry, .rx1 = (int16_t)rx, .ry1 = (int16_t)ry,
                            .x0 = (int16_t)x, .y0 = (int16_t)y, .x1 = (int16_t)x, .y1 = (int16_t)y,
                            .z = (uint16_t)z};
        } else {
            cur.ms = (uint16_t)(t.t - t.t0);
            cur.ev = (uint8_t)ev;
            record(&cur);
        }
        notify(ev, &t);
    }
}

int reef_touch_init(void)
{
    if (s_task) {
        return 0;
    }
    gpio_set_mode(PIN_TP_CS, GPIO_OUTPUT_MODE);            /* already high: reef_lcd_init() set it first */
    gpio_write(PIN_TP_CS, 1);
    uint8_t irq[1] = {PIN_TP_IRQ};
    GLB_GPIO_Func_Init(GPIO_FUN_GPIO, irq, 1);
    gpio_set_mode(PIN_TP_IRQ, GPIO_INPUT_PP_MODE);         /* PENIRQ is open drain */
    if (xTaskCreate(touch_task, "touch", TASK_WORDS, NULL, TASK_PRIO, &s_task) != pdPASS) {
        printf("[TOUCH] start failed\r\n");
        s_task = NULL;
        return -1;
    }
    printf("[TOUCH] XPT2046 on CS GPIO%d, PENIRQ GPIO%d\r\n", PIN_TP_CS, PIN_TP_IRQ);
    return 0;
}

void reef_touch_set_callback(reef_touch_cb_t cb, void *ctx)
{
    taskENTER_CRITICAL();
    s_cb = cb;
    s_cb_ctx = ctx;
    taskEXIT_CRITICAL();
}

bool reef_touch_point(int *x, int *y)
{
    if (x) *x = s_px;
    if (y) *y = s_py;
    return s_pressed;
}

void reef_touch_set_cal(const reef_touch_cal_t *cal)
{
    if (cal && cal->x0 != cal->x1 && cal->y0 != cal->y1) {
        s_cal = *cal;
    }
}

void reef_touch_get_cal(reef_touch_cal_t *cal)
{
    if (cal) *cal = s_cal;
}

void reef_touch_get_stats(reef_touch_stats_t *st)
{
    if (st) *st = s_stats;
}

#ifdef CONFIG_REEF_SHELL
#include "shell.h"

static void print_state(void)
{
    printf("PENIRQ %s, last raw %d,%d z %d (pressed from %d), cal x %d..%d y %d..%d swap %u\r\n",
           gpio_read(PIN_TP_IRQ) ? "high" : "low", s_last_rx, s_last_ry, s_last_z, s_zmin, s_cal.x0, s_cal.x1,
           s_cal.y0, s_cal.y1, s_cal.swap);
    printf("presses %lu: taps %lu, swipes left %lu / right %lu, other %lu\r\n", (unsigned long)s_stats.presses,
           (unsigned long)s_stats.taps, (unsigned long)s_stats.swipes_left, (unsigned long)s_stats.swipes_right,
           (unsigned long)s_stats.others);
}

static void print_hist(void)
{
    const uint32_t n = s_hist_n < HIST ? s_hist_n : HIST;
    for (uint32_t i = 0; i < n; i++) {                     /* oldest first */
        const press_t *p = &s_hist[(s_hist_n - n + i) % HIST];
        printf("%lu %s: raw %d,%d -> %d,%d, screen %d,%d -> %d,%d, %u ms, z %u\r\n",
               (unsigned long)(s_hist_n - n + i + 1), reef_touch_ev_name((reef_touch_ev_t)p->ev), p->rx0, p->ry0,
               p->rx1, p->ry1, p->x0, p->y0, p->x1, p->y1, p->ms, p->z);
    }
    if (!n) {
        printf("no presses yet\r\n");
    }
}

static int cmd_touch(int argc, char **argv)
{
    const char *c = argc > 1 ? argv[1] : "stat";
    if (!strcmp(c, "stat")) {
        print_state();
    } else if (!strcmp(c, "hist")) {
        print_hist();
    } else if (!strcmp(c, "log") && argc > 2) {
        s_log = !strcmp(argv[2], "on");
    } else if (!strcmp(c, "zmin") && argc > 2) {
        s_zmin = atoi(argv[2]);
    } else if (!strcmp(c, "cal") && argc > 6) {
        const reef_touch_cal_t cal = {.x0 = (int16_t)atoi(argv[2]), .x1 = (int16_t)atoi(argv[3]),
                                      .y0 = (int16_t)atoi(argv[4]), .y1 = (int16_t)atoi(argv[5]),
                                      .swap = (uint8_t)(atoi(argv[6]) != 0)};
        if (cal.x0 == cal.x1 || cal.y0 == cal.y1) {
            printf("empty range\r\n");
            return -1;
        }
        s_cal = cal;
        print_state();
    } else {
        printf("touch stat | hist | log on|off | zmin <n> | cal <x0> <x1> <y0> <y1> <swap>\r\n"
               "  cal: raw readings at the screen's left, right, top and bottom edges; swap 1 = x follows raw Y\r\n");
    }
    return 0;
}
SHELL_CMD_EXPORT_ALIAS(cmd_touch, touch, Reef LCD touch: stat hist log cal);
#endif /* CONFIG_REEF_SHELL */
