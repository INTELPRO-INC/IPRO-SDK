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
 * @file ili9341.c
 * @brief ILI9341 on the IPRO6 DBI type C 4-wire interface, RGB565. See ili9341.h.
 *
 * From apps/platform/ipro6_demo/demo/soc/peripheral/lcd/mipi_dbi/ili9341_dbi.c (ipro/ipro_sdk!16),
 * changed from RGB666 (one 32-bit FIFO word per pixel) to RGB565 (two pixels per word): the panel's
 * 0x3A is 0x55 and the DBI uses DBI_PIXEL_RGB565 + DBI_FIFO_565_RGBRGB, so the wire carries 2 bytes a
 * pixel instead of 3 and row buffers are the uint16_t rows evk_gfx composites into.
 * Each row is one DBI pixel transfer fed by one DMA (DMA0 CH0), polled to completion.
 */

#include "ili9341.h"

#include <stdio.h>
#include <string.h>

#include <FreeRTOS.h>
#include <semphr.h>

#include "drv_dbi.h"
#include "drv_dma.h"
#include "drv_glb.h"
#include "hal_dma.h"
#include "platform_common.h"

#include "evk_port.h"

#define DMA_ID    DMA0_ID
#define DMA_INDEX DMA0_CH0_INDEX
#define HS_LEN    0   /* pixel phase: 2 DBI clocks per bit, SCL = 160 MHz / (div + 1) / 2 */
#define LS_LEN    3   /* command phase: 8 DBI clocks per bit (20 MHz at div 0; 5 MHz made no difference) */

/* DBI clock divider (GLB dbi_cfg0): 0 = 160 MHz -> 80 MHz SCL, 1 -> 40 MHz, 3 -> 20 MHz (reset value).
 * Measured on the EVK V1.0: 320x240 in 15 / 31 / 62 ms. 80 MHz is far past the ILI9341's 10 MHz
 * write-cycle rating but draws correctly on this board (short FPC); lower it with the Kconfig key. */
#ifdef CONFIG_IPRO6M_EVK_LCD_DBI_CLK_DIV
#define DBI_CLK_DIV_DEFAULT CONFIG_IPRO6M_EVK_LCD_DBI_CLK_DIV
#else
#define DBI_CLK_DIV_DEFAULT 0
#endif
#define MADCTL_MV  0x20u
#define MADCTL_BGR 0x08u
#define MADCTL_MX  0x40u
#define MADCTL_MY  0x80u

typedef struct {
    uint8_t cmd;
    const char *data;
    uint8_t len; /* or the delay in ms when cmd == 0xFF */
} init_cmd_t;

/* apps/ai/ipro_reef_voice_panel/src/lcd_spi.c ILI9341_INIT, 16 bits a pixel */
static const init_cmd_t k_init[] = {
    { 0x01, NULL, 0 },   /* software reset */
    { 0xFF, NULL, 10 },
    { 0x11, NULL, 0 },   /* sleep out */
    { 0xFF, NULL, 120 },
    { 0xCF, "\x00\xC1\x30", 3 },
    { 0xED, "\x64\x03\x12\x81", 4 },
    { 0xE8, "\x85\x00\x78", 3 },
    { 0xCB, "\x39\x2C\x00\x34\x02", 5 },
    { 0xF7, "\x20", 1 },
    { 0xEA, "\x00\x00", 2 },
    { 0xC0, "\x23", 1 },         /* power control 1 */
    { 0xC1, "\x10", 1 },         /* power control 2 */
    { 0xC5, "\x3E\x28", 2 },     /* VCOM control 1 */
    { 0xC7, "\x86", 1 },         /* VCOM control 2 */
    { 0x3A, "\x55", 1 },         /* 16 bits a pixel */
    { 0xB1, "\x00\x18", 2 },     /* frame rate */
    { 0xB6, "\x08\x82\x27", 3 }, /* display function control */
    { 0xF2, "\x00", 1 },
    { 0x26, "\x01", 1 },         /* gamma curve 1 */
    { 0xE0, "\x0F\x31\x2B\x0C\x0E\x08\x4E\xF1\x37\x07\x10\x03\x0E\x09\x00", 15 },
    { 0xE1, "\x00\x0E\x14\x03\x11\x07\x31\xC1\x48\x08\x0F\x0C\x31\x36\x0F", 15 },
};

static dma_device_t s_dma = {
    .id = DMA_ID,
    .ch = DMA_INDEX,
    .transfer_mode = DMA_LLI_ONCE_MODE,
    .direction = DMA_MEMORY_TO_PERIPH,
    .src_req = DMA_REQUEST_NONE,
    .dst_req = DMA_REQUEST_DBI_TX,
    .src_addr_inc = DMA_ADDR_INCREMENT_ENABLE,
    .dst_addr_inc = DMA_ADDR_INCREMENT_DISABLE,
    .src_burst_size = DMA_BURST_INCR1,
    .dst_burst_size = DMA_BURST_INCR1,
    .src_width = DMA_TRANSFER_WIDTH_32BIT,
    .dst_width = DMA_TRANSFER_WIDTH_32BIT,
    .lli_cfg = NULL,
    .callback = NULL,
};

static DBI_CFG_Type s_cfg;
static DBI_Period_CFG_Type s_period_hs, s_period_ls;
static uint8_t s_clk_div = DBI_CLK_DIV_DEFAULT;
static SemaphoreHandle_t s_lock;
static bool s_ready;
static int s_backlight;
static int s_pair_swap;
static uint8_t s_dir;
static uint8_t s_mirror;
static uint8_t s_bgr = 1;
static uint16_t s_w = ILI9341_W, s_h = ILI9341_H;

/* blit state */
static uint16_t s_bx0, s_bx1, s_by;
/* word-aligned copy of one row (the DMA reads 32-bit words); also where the pair swap happens */
static uint32_t s_row_words[(ILI9341_MAX_DIM + 1) / 2];
#define FILL_CHUNK_PIX 8000u /* 4000 DMA words: under the 4095-transfer limit of one run */
static uint8_t s_blit_cmd = 0x2C;
static bool s_blit_vflip;
static volatile uint32_t s_fifo_errors, s_xfers;
static bool s_after_pixels; /* the last thing on the bus was a memory write */
static bool s_px_busy;      /* a pixel transfer was started and not yet finished */
static void px_finish(void);

static void period(DBI_Period_CFG_Type *p, uint8_t len)
{
    p->startLen = len;
    p->dataPhase0Len = len;
    p->dataPhase1Len = len;
    p->intervalLen = len;
}

void ili9341_set_dbi_clk_div(uint8_t div)
{
    ili9341_bus_lock();
    px_finish();
    s_clk_div = (uint8_t)(div & 0x1Fu);
    GLB_Set_DBI_CLK(ENABLE, GLB_DBI_CLK_MCU_MUXPLL_160M, s_clk_div);

    ili9341_bus_unlock();
}

void ili9341_get_xfer_stats(uint32_t *xfers, uint32_t *fifo_errors)
{
    if (xfers != NULL) {
        *xfers = s_xfers;
    }
    if (fifo_errors != NULL) {
        *fifo_errors = s_fifo_errors;
    }
}

uint8_t ili9341_get_dbi_clk_div(void)
{
    return s_clk_div;
}

void ili9341_set_pixel_period(uint8_t ph0, uint8_t ph1, uint8_t interval)
{
    ili9341_bus_lock();
    s_period_hs.dataPhase0Len = ph0;
    s_period_hs.dataPhase1Len = ph1;
    s_period_hs.intervalLen = interval;
    ili9341_bus_unlock();
}

/* After a memory write the panel loses the first command that follows: a lost CASET leaves the old
 * column range and the rows wrap at the wrong place, a lost MADCTL leaves the picture turned (seen at
 * 80 MHz, 2026-11-26: text drawn after a JPEG frame or a fill came out sheared). A NOP takes the hit. */
static void cmd_guard(void)
{
    px_finish(); /* an asynchronous memory write still running ends first */
    if (s_after_pixels) {
        s_after_pixels = false;
        DBI_SetPhaseState(ENABLE, DISABLE);
        DBI_SendCmdWithNormalData(0x00, 0, NULL);
        DBI_SetPhaseState(ENABLE, ENABLE);
    }
}

static void send_cmd(uint8_t cmd, const uint8_t *data, uint8_t len)
{
    cmd_guard();
    DBI_SetPhaseState(ENABLE, DISABLE);
    DBI_SendCmdWithNormalData(cmd, 0, NULL);
    DBI_SetPhaseState(DISABLE, ENABLE);
    for (uint8_t i = 0; i < len; i++) {
        DBI_SendCmdWithNormalData(0xFF, 1, (uint8_t *)&data[i]);
    }
    DBI_SetPhaseState(ENABLE, ENABLE);
}

static void hw_reset(void)
{
    evk_pad_out(EVK_LCD_RST_PIN, 1);
    arch_delay_ms(5);
    evk_pad_out(EVK_LCD_RST_PIN, 0);
    arch_delay_ms(10);
    evk_pad_out(EVK_LCD_RST_PIN, 1);
    arch_delay_ms(150);
}

static void dbi_pads(void)
{
    static const uint8_t pins[4] = { EVK_LCD_SCL_PIN, EVK_LCD_CS_PIN, EVK_LCD_SDA_PIN, EVK_LCD_DC_PIN };

    for (uint32_t i = 0; i < sizeof(pins); i++) {
        evk_pad_func(pins[i], GPIO_FUN_DBI_C, GPIO_MODE_AF, GPIO_PULL_NONE);
    }
}

static uint8_t madctl(void)
{
    /* rows/columns exchange for landscape; rotation + mirror on top, as in ili9341_dbi_set_dir() */
    static const uint8_t base[4][2] = { { 0x20, 0x60 }, { 0x00, 0x40 }, { 0xE0, 0xA0 }, { 0xC0, 0x80 } };

    return (uint8_t)(base[s_dir & 3][s_mirror ? 1 : 0] | (s_bgr ? MADCTL_BGR : 0));
}

int ili9341_init(void)
{
    uint8_t m;

    if (s_lock == NULL) {
        s_lock = xSemaphoreCreateRecursiveMutex();
    }
    ili9341_bus_lock();
    GLB_Set_DBI_CLK(ENABLE, GLB_DBI_CLK_MCU_MUXPLL_160M, s_clk_div);
    hw_reset();
    dbi_pads();
    period(&s_period_hs, HS_LEN);
    period(&s_period_ls, LS_LEN);
    memset(&s_cfg, 0, sizeof(s_cfg));
    s_cfg.mode = DBI_TYPE_C_4_WIRE;
    s_cfg.continueEn = ENABLE;
    s_cfg.dummyEn = DISABLE;
    s_cfg.dummyCnt = 0;
    s_cfg.clkPhase = 0;
    s_cfg.clkPolarity = 0;
    s_cfg.period = s_period_ls;
    s_cfg.CSStretchMode = DBI_CS_STRETCHMODE_DISABLE;
    s_cfg.pixelFormat = DBI_PIXEL_RGB565;
    s_cfg.fifoFormat = DBI_FIFO_565_RGBRGB;
    DBI_Init(&s_cfg);
    DBI_SetTxFifoThreshold(3);
    dma_setConfig(&s_dma);
    dma_init(s_dma.id, s_dma.ch);

    for (uint32_t i = 0; i < sizeof(k_init) / sizeof(k_init[0]); i++) {
        if (k_init[i].cmd == 0xFF) {
            arch_delay_ms(k_init[i].len);
        } else {
            send_cmd(k_init[i].cmd, (const uint8_t *)k_init[i].data, k_init[i].len);
        }
    }
    m = madctl();
    send_cmd(0x36, &m, 1);
    send_cmd(0x29, NULL, 0); /* display on */
    arch_delay_ms(20);
    s_ready = true;
    ili9341_bus_unlock();
    return 0;
}

bool ili9341_is_ready(void)
{
    return s_ready;
}

uint16_t ili9341_width(void)
{
    return s_w;
}

uint16_t ili9341_height(void)
{
    return s_h;
}

void ili9341_bus_lock(void)
{
    if (s_lock != NULL) {
        (void)xSemaphoreTakeRecursive(s_lock, portMAX_DELAY);
    }
}

void ili9341_bus_unlock(void)
{
    if (s_lock != NULL) {
        (void)xSemaphoreGiveRecursive(s_lock);
    }
}

static void set_window(uint16_t x0, uint16_t y0, uint16_t x1, uint16_t y1)
{
    uint8_t p[4];

    cmd_guard();
    p[0] = (uint8_t)(x0 >> 8);
    p[1] = (uint8_t)x0;
    p[2] = (uint8_t)(x1 >> 8);
    p[3] = (uint8_t)x1;
    DBI_SetPhaseState(ENABLE, ENABLE);
    DBI_SendCmdWithNormalData(0x2A, 4, p);
    p[0] = (uint8_t)(y0 >> 8);
    p[1] = (uint8_t)y0;
    p[2] = (uint8_t)(y1 >> 8);
    p[3] = (uint8_t)y1;
    DBI_SendCmdWithNormalData(0x2B, 4, p);
}

/* One pixel transfer of @p npix pixels into the current window, @p words already in FIFO order;
 * src_inc 0 repeats one word (a fill of npix pixels of one colour). Polled to the end. */
/* RAMWR (0x2C, from the window start) or RAMWR continue (0x3C) followed by @p npix pixels by DMA. */
/* Start a memory write of @p npix pixels by DMA; px_finish() waits for it and tidies up. */
static void px_start(uint8_t cmd, const uint32_t *words, uint32_t npix, int src_inc)
{
    uint32_t nwords = (npix + 1u) / 2u;

    if (s_px_busy) {
        px_finish();
    }

    DBI_Disable();
    DBI_SetPeriod(&s_period_hs);
    DBI_TxFifoClear();
    DBI_IntClear();
    DBI_SetCommand(cmd);
    DBI_SetPhaseState(ENABLE, ENABLE);
    DBI_SetDataTypeAndCount(DBI_DATA_PIXEL, npix);

    dma_close(s_dma.id, s_dma.ch);
    s_dma.src_addr_inc = src_inc ? DMA_ADDR_INCREMENT_ENABLE : DMA_ADDR_INCREMENT_DISABLE;
    dma_setConfig(&s_dma);
    dma_init(s_dma.id, s_dma.ch);
    L1C_DCACHE_CLEAN_RANGE((unsigned long)words, src_inc ? nwords * 4u : 4u);
    dma_reload(s_dma.id, s_dma.ch, (uint32_t)words, (uint32_t)DMA_ADDR_DBI_TDR, nwords * 4u, NULL);
    DBI_SetDMA(ENABLE);
    dma_channel_start(s_dma.id, s_dma.ch);
    DBI_Enable();
    s_px_busy = true;
}

static void px_finish(void)
{
    if (!s_px_busy) {
        return;
    }
    s_px_busy = false;
    while (dma_channel_check_busy(s_dma.id, s_dma.ch)) {
    }
    while (DBI_GetBusBusyStatus()) {
    }
    s_xfers++;
    s_after_pixels = true;
    if (DBI_GetIntStatus(DBI_INT_FIFO_ERR)) {
        s_fifo_errors++; /* TX FIFO underflow / overflow during this transfer */
    }
    DBI_SetDMA(DISABLE);
    DBI_IntClear();
    DBI_SetPeriod(&s_period_ls);
    dma_close(s_dma.id, s_dma.ch);
}

static void write_pixels(uint8_t cmd, const uint32_t *words, uint32_t npix, int src_inc)
{
    px_start(cmd, words, npix, src_inc);
    px_finish();
}

void ili9341_blit_start(uint16_t x0, uint16_t y0, uint16_t x1, uint16_t y1)
{
    ili9341_bus_lock();
    s_bx0 = x0;
    s_bx1 = x1;
    s_by = y0;
    s_blit_cmd = 0x2C;
    if (s_ready) {
        set_window(x0, y0, x1, y1); /* once: the rows that follow continue with 0x3C, the panel wraps at x1 */
    }
}

void ili9341_blit_push(const uint16_t *pixels, uint16_t npix)
{
    uint32_t n = npix;

    if (!s_ready || n == 0 || n > ILI9341_MAX_DIM) {
        return;
    }
    const uint32_t *words = (const uint32_t *)(uintptr_t)pixels;
    if (s_pair_swap || ((uintptr_t)pixels & 3u) != 0) {
        /* the FIFO takes two pixels per word, low half first: a word-aligned row in the default order
         * already is that layout and goes out as it is; anything else is repacked */
        for (uint32_t i = 0; i < n; i += 2) {
            uint32_t a = pixels[i], b = (i + 1 < n) ? pixels[i + 1] : 0u;
            s_row_words[i / 2] = s_pair_swap ? ((a << 16) | b) : ((b << 16) | a);
        }
        words = s_row_words;
    }
    /* Each row gets its own window: if the panel misreads a command after a memory write, one row is
     * wrong, not every row after it (a continued write wraps by the column range it last understood). */
    set_window(s_bx0, s_by, s_bx1, s_by);
    write_pixels(0x2C, words, n, 1);
    s_by++;
}

void ili9341_blit_start_vflip(uint16_t x0, uint16_t y0, uint16_t x1, uint16_t y1)
{
    uint8_t m = madctl();

    /* the row-order bit for the screen's vertical axis: MX once rows and columns are exchanged (landscape) */
    m = (uint8_t)(m ^ ((m & MADCTL_MV) ? MADCTL_MX : MADCTL_MY));
    ili9341_bus_lock();
    if (s_ready) {
        send_cmd(0x36, &m, 1);
    }
    s_blit_vflip = true;
    /* with the axis reversed, page p lands on screen row (h - 1 - p) */
    ili9341_blit_start(x0, (uint16_t)(s_h - 1u - y1), x1, (uint16_t)(s_h - 1u - y0));
}

void ili9341_blit_push_run(const void *pixels, uint32_t npix)
{
    const uint32_t *words = (const uint32_t *)pixels;

    if (!s_ready || npix == 0 || ((uintptr_t)pixels & 3u) != 0 || s_pair_swap) {
        return;
    }
    while (npix > 0) {
        uint32_t n = npix > FILL_CHUNK_PIX ? FILL_CHUNK_PIX : npix;
        write_pixels(s_blit_cmd, words, n, 1);
        s_blit_cmd = 0x3C;
        words += n / 2u;
        npix -= n;
    }
}

void ili9341_blit_push_run_async(const void *pixels, uint32_t npix)
{
    if (!s_ready || npix == 0 || npix > FILL_CHUNK_PIX || ((uintptr_t)pixels & 3u) != 0 || s_pair_swap) {
        return;
    }
    px_start(s_blit_cmd, (const uint32_t *)pixels, npix, 1); /* a transfer still running is finished first */
    s_blit_cmd = 0x3C;
}

void ili9341_blit_wait(void)
{
    px_finish();
}

void ili9341_blit_end(void)
{
    px_finish();
    if (s_blit_vflip) {
        uint8_t m = madctl();
        if (s_ready) {
            send_cmd(0x36, &m, 1);
        }
        s_blit_vflip = false;
        ili9341_bus_unlock(); /* the extra lock taken by ili9341_blit_start_vflip() */
    }
    ili9341_bus_unlock();
}

void ili9341_fill_rect(uint16_t x0, uint16_t y0, uint16_t x1, uint16_t y1, uint16_t color)
{
    uint16_t c = ili9341_swap(color);

    if (!s_ready || x1 < x0 || y1 < y0 || x1 >= s_w || y1 >= s_h) {
        return;
    }
    static uint32_t word;
    uint32_t left = (uint32_t)(x1 - x0 + 1u) * (uint32_t)(y1 - y0 + 1u);
    uint8_t cmd = 0x2C;

    /* one fixed word, no source increment: the whole area in a few DMA runs instead of row by row */
    word = s_pair_swap ? (((uint32_t)c << 16) | c) : (((uint32_t)c << 16) | c);
    ili9341_blit_start(x0, y0, x1, y1);
    while (left > 0) {
        uint32_t n = left > FILL_CHUNK_PIX ? FILL_CHUNK_PIX : left;
        write_pixels(cmd, &word, n, 0);
        cmd = 0x3C;
        left -= n;
    }
    ili9341_blit_end();
}

void ili9341_fill_screen(uint16_t color)
{
    ili9341_fill_rect(0, 0, (uint16_t)(s_w - 1u), (uint16_t)(s_h - 1u), color);
}

void ili9341_set_backlight(int on)
{
    evk_pad_out(EVK_LCD_BL_PIN, on ? 1 : 0);
    s_backlight = on ? 1 : 0;
}

int ili9341_get_backlight(void)
{
    return s_backlight;
}

int ili9341_set_dir(uint8_t dir, uint8_t mirror)
{
    uint8_t m;

    if (dir > 3) {
        return -1;
    }
    s_dir = dir;
    s_mirror = mirror ? 1 : 0;
    s_w = (dir & 1) ? ILI9341_H : ILI9341_W;
    s_h = (dir & 1) ? ILI9341_W : ILI9341_H;
    if (s_ready) {
        m = madctl();
        ili9341_bus_lock();
        send_cmd(0x36, &m, 1);
        ili9341_bus_unlock();
    }
    return dir;
}

void ili9341_set_pair_swap(int on)
{
    s_pair_swap = on ? 1 : 0;
}

int ili9341_get_pair_swap(void)
{
    return s_pair_swap;
}

void ili9341_set_bgr(int bgr)
{
    s_bgr = bgr ? 1 : 0;
    (void)ili9341_set_dir(s_dir, s_mirror);
}

int ili9341_get_bgr(void)
{
    return s_bgr;
}
