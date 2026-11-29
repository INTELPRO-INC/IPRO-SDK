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
 * @file ili9341.h
 * @brief 2.8" ILI9341 panel on the IPRO6M EVK (J_LCD14), DBI type C 4-wire, RGB565, landscape 320x240.
 *
 * No framebuffer: callers stream rows out of their own row buffer between ili9341_blit_start() and
 * ili9341_blit_end(), as the IPRO7AI EVK's ST7789P3 driver does, so evk_gfx works the same on both
 * boards. Pixels in a row buffer are in WIRE order (ili9341_swap()); colours passed to the fill
 * helpers are plain RGB565 (ILI9341_RGB565()).
 *
 * The shared reset line (GPIO9) also resets the OV5640: init the panel before the camera.
 */
#ifndef ILI9341_DRV_H
#define ILI9341_DRV_H

#include <stdbool.h>
#include <stdint.h>

#define ILI9341_W       320
#define ILI9341_H       240
#define ILI9341_MAX_DIM 320

#define ILI9341_RGB565(r, g, b) \
    ((uint16_t)((((uint16_t)(r) & 0xF8u) << 8) | (((uint16_t)(g) & 0xFCu) << 3) | ((uint16_t)(b) >> 3)))
#define ILI9341_BLACK   0x0000u
#define ILI9341_WHITE   0xFFFFu
#define ILI9341_GRAY    0x8410u
#define ILI9341_RED     0xF800u
#define ILI9341_GREEN   0x07E0u
#define ILI9341_BLUE    0x001Fu
#define ILI9341_YELLOW  0xFFE0u
#define ILI9341_CYAN    0x07FFu

/** Reset (panel and camera), DBI + DMA, init sequence, display on. Returns 0. */
int  ili9341_init(void);
bool ili9341_is_ready(void);

uint16_t ili9341_width(void);
uint16_t ili9341_height(void);

/** Host RGB565 -> the order the row buffer must hold. The DBI's 565 FIFO packs two pixels per
 *  32-bit word low half first, so this is the identity unless a board needs bytes swapped. */
static inline uint16_t ili9341_swap(uint16_t c)
{
    return c;
}

/** Recursive bus lock: hold it across a burst of blits from one task. */
void ili9341_bus_lock(void);
void ili9341_bus_unlock(void);

/** Window for the rows that follow; each ili9341_blit_push() writes the next row of it (push whole
 *  rows of x1 - x0 + 1 pixels; each row gets its own row window), ili9341_blit_push_run() streams a
 *  whole image into it. A word-aligned row buffer is sent without a copy. */
void ili9341_blit_start(uint16_t x0, uint16_t y0, uint16_t x1, uint16_t y1);
/** One row of @p npix wire-order pixels (npix = x1 - x0 + 1). Blocks until the DMA is done, so the
 *  caller may reuse the buffer right away. */
void ili9341_blit_push(const uint16_t *pixels, uint16_t npix);
/** As ili9341_blit_start(), but the panel stacks the rows bottom-up: the first push lands on row y1.
 *  For an upside-down camera, read its buffer top-down (the same way the sensor writes it, so the
 *  reader stays ahead of the next frame) and let the panel turn the picture. Ends with
 *  ili9341_blit_end(), which restores the normal orientation. */
void ili9341_blit_start_vflip(uint16_t x0, uint16_t y0, uint16_t x1, uint16_t y1);
/** @p npix contiguous wire-order pixels (a whole image whose width is the window's) in a few DMA runs,
 *  no copy. @p pixels must be word aligned and nothing in the CPU cache may be newer than memory
 *  (invalidate a DMA-written buffer first). Not with ili9341_set_pair_swap(1). */
void ili9341_blit_push_run(const void *pixels, uint32_t npix);
/** As ili9341_blit_push_run() for up to 8000 pixels, but returns once the DMA is started: the caller
 *  prepares the next block meanwhile and must not touch @p pixels before the next push, a
 *  ili9341_blit_wait() or ili9341_blit_end(). */
void ili9341_blit_push_run_async(const void *pixels, uint32_t npix);
void ili9341_blit_wait(void);
void ili9341_blit_end(void);

void ili9341_fill_rect(uint16_t x0, uint16_t y0, uint16_t x1, uint16_t y1, uint16_t color);
void ili9341_fill_screen(uint16_t color);

void ili9341_set_backlight(int on);
int  ili9341_get_backlight(void);

/** 0..3 = rotation in 90 degree steps (0 = landscape, J_LCD14 on the left), @p mirror flips X. */
int  ili9341_set_dir(uint8_t dir, uint8_t mirror);

/** Bring-up knobs (shell `evk lcd order|bgr`): swap the two pixels of each FIFO word, BGR bit. */
void ili9341_set_pair_swap(int on);
int  ili9341_get_pair_swap(void);
void ili9341_set_bgr(int bgr);
/** Pixel-phase timing in DBI clocks minus one: each data bit is (ph0 + 1) + (ph1 + 1) clocks, plus
 *  (interval + 1) between pixels. Default 0 / 0 / 0, the fastest. For `evk lcd dbi`. */
void ili9341_set_pixel_period(uint8_t ph0, uint8_t ph1, uint8_t interval);
/** DBI clock divider: SCL = 160 MHz / (div + 1) / 2 for pixels (0 = 80 MHz, the default; 1 = 40; 3 = 20). */
void    ili9341_set_dbi_clk_div(uint8_t div);
uint8_t ili9341_get_dbi_clk_div(void);
/** Pixel transfers since start, and how many of them saw a DBI TX FIFO underflow / overflow. */
void    ili9341_get_xfer_stats(uint32_t *xfers, uint32_t *fifo_errors);
int  ili9341_get_bgr(void);

#endif /* ILI9341_DRV_H */
