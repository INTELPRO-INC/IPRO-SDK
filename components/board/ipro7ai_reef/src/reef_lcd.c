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
 * reef_lcd.c - the Reef's standard LCD on the 40-pin header. See reef_lcd.h.
 *
 * Polled SPI0 (spi_transmit feeds the FIFO from the CPU), as the EVK's st7789p3.c. Command /
 * parameter framing: one CS window per command, D/C flipped only once the command byte is on the
 * wire. Ported from apps/ai/ipro_reef_voice_panel/src/lcd_spi.c (checked on a Reef V4, 2026-11-28).
 */
#include "reef_lcd.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <generated/autoconf.h>

#include <FreeRTOS.h>
#include <semphr.h>
#include <task.h>

#include "board_config.h"
#include "drv_common.h"
#include "drv_glb.h"
#include "drv_gpio.h"
#include "hal_gpio.h"
#include "hal_spi.h"

#if !defined(BOARD_LCD_SCLK_PIN) || !defined(BOARD_TOUCH_CS_PIN)
#error "reef_lcd.c needs the Reef board header (CONFIG_IPRO7AI_REEF): BOARD_LCD_* / BOARD_TOUCH_*"
#endif

#define PIN_SCLK   BOARD_LCD_SCLK_PIN      /* J_IO 23, GPIO7, SPI0 SCLK pad (7 % 4 == 3) */
#define PIN_MOSI   BOARD_LCD_MOSI_PIN      /* J_IO 19, GPIO4, SPI0 MOSI pad (4 % 4 == 0) */
#define PIN_MISO   BOARD_LCD_MISO_PIN      /* J_IO 21, GPIO5, read back by bit-banging */
#define PIN_CS     BOARD_LCD_CS_PIN        /* J_IO 24, GPIO6, a plain GPIO */
#define PIN_DC     BOARD_LCD_DC_PIN        /* J_IO 15, GPIO15, also SD_DET */
#define PIN_RST    BOARD_LCD_RST_PIN       /* J_IO 13, GPIO14, also SD_PWR_EN */
#define PIN_BL     BOARD_LCD_BL_PIN        /* J_IO 12, GPIO0 through the SW7 mux, high = on */
#define PIN_TP_CS  BOARD_TOUCH_CS_PIN      /* J_IO 26, GPIO34, held high while the LCD talks */
#define PIN_LED    BOARD_RGB_LED_PIN       /* the WS2812, SPI0's other MOSI pad */

/* Above 16 MHz SPI0 runs from BCLK (96 MHz on the Reef) and only 96/(2k) MHz exist: 48, 24, 16... */
#define SPI_HZ_DEFAULT  48000000u
#define LED_SPI_HZ      3200000u           /* reef_rgb.c's 4 SPI bits per WS2812 bit */
#define BUSY_SPIN       2000000u
#define MADCTL_DEFAULT  BOARD_LCD_MADCTL   /* landscape, the Reef's standard orientation (board header) */
#define INVERT_DEFAULT  1                  /* an IPS panel: `lcd inv 0` if the colours come out negative */
#define CHUNK_PX        256                /* pixels packed per FIFO burst */

typedef struct { uint8_t cmd, len; uint8_t data[15]; uint16_t delay_ms; } lcd_cmd_t;

static const lcd_cmd_t ST7796S_INIT[] = {
    {0x01, 0, {0}, 120},                                   /* SWRESET */
    {0x11, 0, {0}, 120},                                   /* SLPOUT */
    {0xF0, 1, {0xC3}, 0},                                  /* command set control: unlock */
    {0xF0, 1, {0x96}, 0},
    {0x3A, 1, {0x55}, 0},                                  /* 16 bits a pixel */
    {0xB4, 1, {0x01}, 0},                                  /* 1-dot inversion */
    {0xB6, 3, {0x80, 0x02, 0x3B}, 0},                      /* display function control */
    {0xE8, 8, {0x40, 0x8A, 0x00, 0x00, 0x29, 0x19, 0xA5, 0x33}, 0},
    {0xC1, 1, {0x06}, 0},
    {0xC2, 1, {0xA7}, 0},
    {0xC5, 1, {0x18}, 120},                                /* VCOM */
    {0xE0, 14, {0xF0, 0x09, 0x0B, 0x06, 0x04, 0x15, 0x2F, 0x54, 0x42, 0x3C, 0x17, 0x14, 0x18, 0x1B}, 0},
    {0xE1, 14, {0xE0, 0x09, 0x0B, 0x06, 0x04, 0x03, 0x2B, 0x43, 0x42, 0x3B, 0x16, 0x14, 0x17, 0x1B}, 0},
    {0xF0, 1, {0x3C}, 0},                                  /* lock */
    {0xF0, 1, {0x69}, 120},
};

static const lcd_cmd_t ILI9488_INIT[] = {
    {0x01, 0, {0}, 120},
    {0xE0, 15, {0x00, 0x03, 0x09, 0x08, 0x16, 0x0A, 0x3F, 0x78, 0x4C, 0x09, 0x0A, 0x08, 0x16, 0x1A, 0x0F}, 0},
    {0xE1, 15, {0x00, 0x16, 0x19, 0x03, 0x0F, 0x05, 0x32, 0x45, 0x46, 0x04, 0x0E, 0x0D, 0x35, 0x37, 0x0F}, 0},
    {0xC0, 2, {0x17, 0x15}, 0},
    {0xC1, 1, {0x41}, 0},
    {0xC5, 3, {0x00, 0x12, 0x80}, 0},
    {0x3A, 1, {0x66}, 0},                                  /* 18 bits a pixel: all SPI takes */
    {0xB0, 1, {0x00}, 0},
    {0xB1, 1, {0xA0}, 0},
    {0xB4, 1, {0x02}, 0},
    {0xB6, 3, {0x02, 0x02, 0x3B}, 0},
    {0xB7, 1, {0xC6}, 0},
    {0xF7, 4, {0xA9, 0x51, 0x2C, 0x82}, 0},
    {0x11, 0, {0}, 120},
};

static SemaphoreHandle_t s_mtx;
static reef_spi0_user_t s_owner = REEF_SPI0_NONE;
static uint32_t s_hz = SPI_HZ_DEFAULT;
static reef_lcd_ctrl_t s_ctrl = REEF_LCD_CTRL_UNKNOWN;
static uint8_t s_madctl = MADCTL_DEFAULT;
static int s_invert = INVERT_DEFAULT;
static int s_ready;
static uint32_t s_fill_ms;
static uint8_t s_id[5];

/* ---- SPI0 sharing ---- */

static void pins_gpio_out(const uint8_t *pins, int n, int level)
{
    GLB_GPIO_Func_Init(GPIO_FUN_GPIO, (uint8_t *)pins, (uint8_t)n);
    for (int i = 0; i < n; i++) {
        gpio_set_mode(pins[i], GPIO_OUTPUT_MODE);
        gpio_write(pins[i], (uint32_t)level);
    }
}

static void spi0_program(uint32_t hz, int ignore_cs)
{
    spi_device_t dev = {
        .id = SPI0_INDEX, .clk = hz, .mode = SPI_MASTER_MODE, .direction = SPI_MSB_BYTE0_DIRECTION_FIRST,
        .ignore_cs = (uint8_t)ignore_cs, .clk_polaraity = SPI_POLARITY_LOW, .clk_phase = SPI_PHASE_1EDGE,
        .datasize = SPI_DATASIZE_8BIT, .fifo_threshold = 0,
        .pin_swap_enable = 0,                              /* pin % 4 == 0 is MOSI only unswapped */
        .delitch_cnt = 0,
    };
    spi_setConfig(&dev);                                   /* must precede spi_init() */
    spi_init(SPI0_INDEX);
    spi_enable(SPI0_INDEX, 1);
}

static void spi0_switch(reef_spi0_user_t who)
{
    static const uint8_t lcd_pads[2] = {PIN_SCLK, PIN_MOSI};
    static const uint8_t led_pad[1] = {PIN_LED};
    if (who == REEF_SPI0_LCD) {
        pins_gpio_out(led_pad, 1, 0);                      /* the LED line idles low */
        GLB_GPIO_Func_Init(GPIO_FUN_SPI, (uint8_t *)lcd_pads, 2);
        spi0_program(s_hz, 0);
    } else if (who == REEF_SPI0_TOUCH) {
        uint8_t miso[1] = {PIN_MISO};
        pins_gpio_out(led_pad, 1, 0);
        pins_gpio_out(lcd_pads, 2, 0);                     /* mode 0: SCK idles low */
        GLB_GPIO_Func_Init(GPIO_FUN_GPIO, miso, 1);
        gpio_set_mode(PIN_MISO, GPIO_INPUT_PP_MODE);
    } else {
        pins_gpio_out(lcd_pads, 2, 0);                     /* CS is high: the panel ignores these */
        spi0_program(LED_SPI_HZ, 1);
        GLB_GPIO_Cfg_Type cfg = {.gpioPin = PIN_LED, .gpioFun = GPIO_FUN_SPI, .gpioMode = GPIO_MODE_AF,
                                 .pullType = GPIO_PULL_NONE, .drive = 1, .smtCtrl = 1};
        GLB_GPIO_Init(&cfg);
    }
    s_owner = who;
}

static void ensure_mutex(void)
{
    if (!s_mtx) {
        taskENTER_CRITICAL();
        if (!s_mtx) {
            s_mtx = xSemaphoreCreateRecursiveMutex();
        }
        taskEXIT_CRITICAL();
    }
}

void reef_spi0_take(reef_spi0_user_t who)
{
    ensure_mutex();
    if (s_mtx) {
        xSemaphoreTakeRecursive(s_mtx, portMAX_DELAY);
    }
    if (s_owner != who) {
        spi0_switch(who);
    }
}

void reef_spi0_give(void)
{
    if (s_mtx) {
        xSemaphoreGiveRecursive(s_mtx);
    }
}

void reef_spi0_bitbang(const uint8_t *tx, uint8_t *rx, int n)
{
    for (int i = 0; i < n; i++) {
        uint8_t in = 0;
        for (int b = 7; b >= 0; b--) {
            gpio_write(PIN_MOSI, (uint32_t)((tx[i] >> b) & 1u));
            arch_delay_us(1);
            gpio_write(PIN_SCLK, 1);                       /* both ends sample on the rising edge */
            in = (uint8_t)((in << 1) | (gpio_read(PIN_MISO) & 1u));
            arch_delay_us(1);
            gpio_write(PIN_SCLK, 0);
        }
        rx[i] = in;
    }
    gpio_write(PIN_MOSI, 0);
}

/* ---- bus primitives (SPI0 held for the LCD) ---- */

static inline void cs(int v) { gpio_write(PIN_CS, (uint32_t)v); }
static inline void dc(int v) { gpio_write(PIN_DC, (uint32_t)v); }

/* spi_transmit() returns once the last frame is queued; busy may not have asserted yet. */
static void wait_idle(void)
{
    uint32_t spin = 256;
    while (!spi_ioctl(SPI0_INDEX, SPI_CTRL_GET_BUS_BUSY_STATUS, NULL) && --spin) {
    }
    spin = BUSY_SPIN;
    while (spi_ioctl(SPI0_INDEX, SPI_CTRL_GET_BUS_BUSY_STATUS, NULL) && --spin) {
    }
}

static void tx(const void *buf, uint32_t n)
{
    spi_transmit(SPI0_INDEX, (void *)buf, n);
    wait_idle();
}

static void command(uint8_t c, const uint8_t *args, uint32_t n)
{
    dc(0);
    cs(0);
    tx(&c, 1);
    if (n && args) {
        dc(1);
        tx(args, n);
    }
    cs(1);
    dc(1);
}

static void run(const lcd_cmd_t *seq, int n)
{
    for (int i = 0; i < n; i++) {
        command(seq[i].cmd, seq[i].data, seq[i].len);
        if (seq[i].delay_ms) {
            vTaskDelay(pdMS_TO_TICKS(seq[i].delay_ms));
        }
    }
}

/* Bit-banged read over the separate SDO line (SCK/SDI as GPIOs): n bytes after cmd, no dummy
 * cycle skipped - the caller looks for the ID at any bit offset. */
static void read_bits(uint8_t c, uint8_t *out, int n)
{
    static const uint8_t pads[2] = {PIN_SCLK, PIN_MOSI};
    uint8_t miso[1] = {PIN_MISO};
    pins_gpio_out(pads, 2, 0);
    GLB_GPIO_Func_Init(GPIO_FUN_GPIO, miso, 1);
    gpio_set_mode(PIN_MISO, GPIO_INPUT_PP_MODE);
    s_owner = REEF_SPI0_NONE;                              /* the pads are GPIOs now */
    cs(0);
    dc(0);
    for (int i = 7; i >= 0; i--) {
        gpio_write(PIN_MOSI, (uint32_t)((c >> i) & 1u));
        arch_delay_us(1);
        gpio_write(PIN_SCLK, 1);
        arch_delay_us(1);
        gpio_write(PIN_SCLK, 0);
    }
    dc(1);
    for (int b = 0; b < n; b++) {
        uint8_t v = 0;
        for (int i = 7; i >= 0; i--) {
            gpio_write(PIN_SCLK, 1);
            arch_delay_us(1);
            v = (uint8_t)(v | ((gpio_read(PIN_MISO) ? 1u : 0u) << i));
            gpio_write(PIN_SCLK, 0);
            arch_delay_us(1);
        }
        out[b] = v;
    }
    cs(1);
}

/* The 16-bit ID anywhere in the 40 bits read (a dummy bit or byte comes first on some parts). */
static reef_lcd_ctrl_t identify(const uint8_t *id)
{
    uint64_t bits = 0;
    for (int i = 0; i < 5; i++) {
        bits = (bits << 8) | id[i];
    }
    for (int sh = 0; sh <= 24; sh++) {
        const uint32_t v = (uint32_t)(bits >> sh) & 0xFFFFu;
        if (v == 0x7796u) return REEF_LCD_CTRL_ST7796S;
        if (v == 0x9488u) return REEF_LCD_CTRL_ILI9488;
    }
    return REEF_LCD_CTRL_UNKNOWN;
}

const char *reef_lcd_ctrl_name(reef_lcd_ctrl_t c)
{
    static const char *const N[] = {"unknown", "ST7796S", "ILI9488"};
    return c <= REEF_LCD_CTRL_ILI9488 ? N[c] : "?";
}

reef_lcd_ctrl_t reef_lcd_ctrl(void) { return s_ctrl; }

uint32_t reef_lcd_fill_ms(void) { return s_fill_ms; }

static void start_ram(int x1, int y1, int x2, int y2)
{
    const uint8_t ca[4] = {(uint8_t)(x1 >> 8), (uint8_t)x1, (uint8_t)(x2 >> 8), (uint8_t)x2};
    const uint8_t ra[4] = {(uint8_t)(y1 >> 8), (uint8_t)y1, (uint8_t)(y2 >> 8), (uint8_t)y2};
    const uint8_t ramwr = 0x2C;
    command(0x2A, ca, 4);
    command(0x2B, ra, 4);
    dc(0);
    cs(0);
    tx(&ramwr, 1);
    dc(1);
}

/* Pixels of one RAMWR, as the controller takes them. */
static void push(const uint16_t *px, uint32_t n)
{
    if (s_ctrl == REEF_LCD_CTRL_ILI9488) {
        static uint8_t rgb[CHUNK_PX * 3];
        while (n) {
            const uint32_t m = n < CHUNK_PX ? n : CHUNK_PX;
            for (uint32_t i = 0; i < m; i++) {
                const uint16_t c = px[i];
                rgb[3 * i] = (uint8_t)((c >> 8) & 0xF8);
                rgb[3 * i + 1] = (uint8_t)((c >> 3) & 0xFC);
                rgb[3 * i + 2] = (uint8_t)(c << 3);
            }
            tx(rgb, m * 3);
            px += m;
            n -= m;
        }
        return;
    }
    /* RGB565 high byte first. The engine puts a frame's byte 0 on the wire first, so native
     * uint16 pixels in 16-bit frames came out low byte first (wrong colours). The TX FIFO is 4
     * frames deep: in 8-bit frames the CPU cannot keep it fed above ~16 MHz, so two pixels go per
     * 32-bit frame (bytes hi0 lo0 hi1 lo1), and an odd last pixel in one 8-bit pair. */
    static uint32_t w32[CHUNK_PX / 2];
    if (n >= 2) {
        spi_ioctl(SPI0_INDEX, SPI_CTRL_SET_FRAME_SIZE, (void *)(uintptr_t)SPI_DATASIZE_32BIT);
        while (n >= 2) {
            const uint32_t m = (n < CHUNK_PX ? n : CHUNK_PX) & ~1u;
            for (uint32_t i = 0; i < m; i += 2) {
                const uint32_t a = px[i], b = px[i + 1];
                w32[i / 2] = (a >> 8) | ((a & 0xFFu) << 8) | ((b >> 8) << 16) | ((b & 0xFFu) << 24);
            }
            tx(w32, m / 2);                                /* length in frames */
            px += m;
            n -= m;
        }
        spi_ioctl(SPI0_INDEX, SPI_CTRL_SET_FRAME_SIZE, (void *)(uintptr_t)SPI_DATASIZE_8BIT);
    }
    if (n) {
        const uint8_t last[2] = {(uint8_t)(px[0] >> 8), (uint8_t)px[0]};
        tx(last, 2);
    }
}

void reef_lcd_blit(int x1, int y1, int x2, int y2, const uint16_t *px)
{
    if (!s_ready || !px || x1 < 0 || y1 < 0 || x2 >= REEF_LCD_WIDTH || y2 >= REEF_LCD_HEIGHT || x2 < x1 ||
        y2 < y1) {
        return;
    }
    reef_spi0_take(REEF_SPI0_LCD);
    start_ram(x1, y1, x2, y2);
    push(px, (uint32_t)(x2 - x1 + 1) * (uint32_t)(y2 - y1 + 1));
    cs(1);
    reef_spi0_give();
}

void reef_lcd_fill(uint16_t color)
{
    static uint16_t row[REEF_LCD_WIDTH];   /* under the SPI0 mutex: two fills cannot mix */
    if (!s_ready) {
        return;
    }
    const TickType_t t0 = xTaskGetTickCount();
    reef_spi0_take(REEF_SPI0_LCD);
    for (int i = 0; i < REEF_LCD_WIDTH; i++) {
        row[i] = color;
    }
    start_ram(0, 0, REEF_LCD_WIDTH - 1, REEF_LCD_HEIGHT - 1);
    for (int y = 0; y < REEF_LCD_HEIGHT; y++) {
        push(row, REEF_LCD_WIDTH);
    }
    cs(1);
    reef_spi0_give();
    s_fill_ms = (uint32_t)((xTaskGetTickCount() - t0) * portTICK_PERIOD_MS);
}

void reef_lcd_backlight(bool on)
{
    gpio_write(PIN_BL, on ? 1u : 0u);
}

static void configure(void)
{
    if (s_ctrl == REEF_LCD_CTRL_ILI9488) {
        run(ILI9488_INIT, (int)(sizeof ILI9488_INIT / sizeof ILI9488_INIT[0]));
    } else {
        run(ST7796S_INIT, (int)(sizeof ST7796S_INIT / sizeof ST7796S_INIT[0]));
    }
    command(0x36, &s_madctl, 1);
    command(s_invert ? 0x21 : 0x20, NULL, 0);
    command(0x29, NULL, 0);                                /* DISPON */
    vTaskDelay(pdMS_TO_TICKS(20));
}

static void bring_up(reef_lcd_ctrl_t force)
{
    static const uint8_t ctl[3] = {PIN_CS, PIN_DC, PIN_RST};
    static const uint8_t touch_cs[1] = {PIN_TP_CS}, backlight[1] = {PIN_BL};
    pins_gpio_out(ctl, 3, 1);                              /* CS high, DC data, RST released */
    pins_gpio_out(touch_cs, 1, 1);                         /* the XPT2046 stays off MISO */
    pins_gpio_out(backlight, 1, 0);                        /* dark until the panel is set up */
    gpio_write(PIN_RST, 0);
    vTaskDelay(pdMS_TO_TICKS(10));
    gpio_write(PIN_RST, 1);
    vTaskDelay(pdMS_TO_TICKS(150));
    read_bits(0xD3, s_id, (int)sizeof s_id);               /* RDID4 */
    const reef_lcd_ctrl_t seen = identify(s_id);
    s_ctrl = force != REEF_LCD_CTRL_UNKNOWN ? force : seen != REEF_LCD_CTRL_UNKNOWN ? seen : REEF_LCD_CTRL_ST7796S;
    printf("[LCD] RDID4 %02x %02x %02x %02x %02x -> %s%s, SPI %lu Hz\r\n", s_id[0], s_id[1], s_id[2], s_id[3],
           s_id[4], reef_lcd_ctrl_name(seen),
           seen == s_ctrl ? "" : force != REEF_LCD_CTRL_UNKNOWN ? " (driving as forced)" : " (driving as ST7796S)",
           (unsigned long)s_hz);
    s_madctl = MADCTL_DEFAULT;
    reef_spi0_take(REEF_SPI0_LCD);
    configure();
    reef_spi0_give();
    s_ready = 1;
}

int reef_lcd_init(void)
{
    ensure_mutex();
    if (!s_mtx) {
        printf("[LCD] no mutex\r\n");
        return -1;
    }
    xSemaphoreTakeRecursive(s_mtx, portMAX_DELAY);
    bring_up(REEF_LCD_CTRL_UNKNOWN);
    xSemaphoreGiveRecursive(s_mtx);
    reef_lcd_fill(0x0000);
    reef_lcd_backlight(true);
    return 0;
}

#ifdef CONFIG_REEF_SHELL
#include "shell.h"
#ifdef CONFIG_REEF_LVGL
#include "lvgl/lvgl.h"
/* The panel is reconfigured between LVGL frames, not in the middle of one. */
static void ui_lock(void) { lv_lock(); }
static void ui_unlock(void) { lv_unlock(); }
#else
static void ui_lock(void) {}
static void ui_unlock(void) {}
#endif

#define CLK_MIN_HZ 1000000u

static int cmd_lcd(int argc, char **argv)
{
    const char *c = argc > 1 ? argv[1] : "help";
    static const uint16_t BARS[8] = {0xFFFF, 0xFFE0, 0x07FF, 0x07E0, 0xF81F, 0xF800, 0x001F, 0x0000};
    if (!strcmp(c, "id")) {
        printf("%s, RDID4 %02x %02x %02x %02x %02x, SPI %lu Hz, MADCTL 0x%02x, inversion %s, full fill %lu ms\r\n",
               reef_lcd_ctrl_name(s_ctrl), s_id[0], s_id[1], s_id[2], s_id[3], s_id[4], (unsigned long)s_hz, s_madctl,
               s_invert ? "on" : "off", (unsigned long)s_fill_ms);
        return 0;
    }
    if (!strcmp(c, "ctrl") && argc > 2) {                  /* re-run the init as another controller */
        const reef_lcd_ctrl_t f = !strcmp(argv[2], "7796") ? REEF_LCD_CTRL_ST7796S
                                : !strcmp(argv[2], "9488") ? REEF_LCD_CTRL_ILI9488 : REEF_LCD_CTRL_UNKNOWN;
        ui_lock();
        xSemaphoreTakeRecursive(s_mtx, portMAX_DELAY);
        bring_up(f);
        xSemaphoreGiveRecursive(s_mtx);
        reef_lcd_fill(0x0000);
        reef_lcd_backlight(true);
        ui_unlock();
        printf("now driving %s; the next screen change redraws it\r\n", reef_lcd_ctrl_name(s_ctrl));
        return 0;
    }
    if ((!strcmp(c, "madctl") || !strcmp(c, "inv") || !strcmp(c, "clk")) && argc > 2) {
        const unsigned long v = strtoul(argv[2], NULL, 0);
        if (c[0] == 'c' && (v < CLK_MIN_HZ || v > SPI_HZ_DEFAULT)) {
            printf("clk %lu..%lu Hz (above 16 MHz only 48, 24 and 16 MHz exist)\r\n", (unsigned long)CLK_MIN_HZ,
                   (unsigned long)SPI_HZ_DEFAULT);
            return -1;
        }
        ui_lock();
        reef_spi0_take(REEF_SPI0_LCD);
        if (c[0] == 'm') {
            s_madctl = (uint8_t)v;
            command(0x36, &s_madctl, 1);
        } else if (c[0] == 'i') {
            s_invert = v != 0;
            command(s_invert ? 0x21 : 0x20, NULL, 0);
        } else {
            s_hz = (uint32_t)v;
            spi0_program(s_hz, 0);
        }
        reef_spi0_give();
        ui_unlock();
        return 0;
    }
    if (!strcmp(c, "bl") && argc > 2) {
        reef_lcd_backlight(atoi(argv[2]) != 0);
        return 0;
    }
    if (!strcmp(c, "test")) {                              /* eight vertical colour bars */
        static uint16_t row[REEF_LCD_WIDTH];
        for (int x = 0; x < REEF_LCD_WIDTH; x++) {
            row[x] = BARS[x * 8 / REEF_LCD_WIDTH];
        }
        const TickType_t t0 = xTaskGetTickCount();
        reef_spi0_take(REEF_SPI0_LCD);
        start_ram(0, 0, REEF_LCD_WIDTH - 1, REEF_LCD_HEIGHT - 1);
        for (int y = 0; y < REEF_LCD_HEIGHT; y++) {
            push(row, REEF_LCD_WIDTH);
        }
        cs(1);
        reef_spi0_give();
        printf("bars (white yellow cyan green magenta red blue black), full frame %lu ms\r\n",
               (unsigned long)((xTaskGetTickCount() - t0) * portTICK_PERIOD_MS));
        return 0;
    }
    printf("lcd id | test | bl <0|1> | ctrl <7796|9488> | madctl <hex> | inv <0|1> | clk <hz>\r\n");
    return 0;
}
SHELL_CMD_EXPORT_ALIAS(cmd_lcd, lcd, Reef standard LCD);
#endif /* CONFIG_REEF_SHELL */
