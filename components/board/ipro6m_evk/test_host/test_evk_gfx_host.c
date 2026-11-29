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
 * Host tests for the row-compositing gfx helpers against a virtual panel.
 *
 *   sh components/board/ipro7ai_evk/test_host/run.sh
 */
#include <stdio.h>
#include <string.h>

#include "evk_gfx.h"
#include "ili9341_stub.h"

static int g_fail, g_run;

#define CHECK(cond, ...) do {                                      \
    g_run++;                                                       \
    if (!(cond)) { g_fail++;                                       \
        printf("FAIL %s:%d  ", __func__, __LINE__);                \
        printf(__VA_ARGS__); printf("\n"); }                       \
} while (0)

static int count_color(int x0, int y0, int x1, int y1, uint16_t wire)
{
    int n = 0;
    for (int y = y0; y <= y1; y++)
        for (int x = x0; x <= x1; x++)
            n += stub_gram(x, y) == wire;
    return n;
}

static void test_text_metrics(void)
{
    CHECK(evk_text_width("", 1) == 0, "empty width");
    CHECK(evk_text_width("A", 1) == (FONT_ADVANCE - 1) + 2 * EVK_GFX_PAD, "one glyph: %d",
          evk_text_width("A", 1));
    CHECK(evk_text_width("AB", 2) == (2 * FONT_ADVANCE - 1) * 2 + 2 * EVK_GFX_PAD, "two glyphs x2");
    CHECK(evk_text_height(1) == FONT_H + 2 * EVK_GFX_PAD, "height x1");
    CHECK(evk_text_height(3) == FONT_H * 3 + 2 * EVK_GFX_PAD, "height x3");

    char longs[80];
    memset(longs, 'X', sizeof(longs) - 1);
    longs[sizeof(longs) - 1] = '\0';
    evk_text_t t;
    evk_text_set(&t, longs, 1, ILI9341_WHITE, false, 0, 0);
    CHECK(t.len == EVK_GFX_MAX_CHARS, "clips to %d chars: %d", EVK_GFX_MAX_CHARS, t.len);
    CHECK(evk_text_width(longs, 1) == t.w, "width agrees with the clipped box");
    evk_text_set(&t, NULL, 1, ILI9341_WHITE, false, 0, 0);
    CHECK(t.len == 0, "NULL is empty");
}

static void test_text_row(void)
{
    uint16_t row[64];
    evk_text_t t;
    const uint16_t fg = ili9341_swap(ILI9341_GREEN), bg = ili9341_swap(ILI9341_BLACK);

    /* "I" at (10, 5), scale 1, with backing: rows 5..15 get a black box
     * 10..10+w-1, glyph pixels inside it. */
    evk_text_set(&t, "I", 1, ILI9341_GREEN, true, 10, 5);
    for (int y = 0; y < 20; y++) {
        for (int i = 0; i < 64; i++) row[i] = 0x1234;
        evk_text_row(&t, row, 64, y);
        int in_box = (y >= t.y && y < t.y + t.h);
        CHECK(row[9] == 0x1234 && row[10 + t.w] == 0x1234, "row %d: untouched outside the box", y);
        if (!in_box) {
            CHECK(row[10] == 0x1234, "row %d: outside the box nothing drawn", y);
        } else {
            CHECK(row[10] == bg || row[10] == fg, "row %d: inside the box is bg or fg", y);
        }
    }
    /* The glyph row for the vertical bar of "I" (middle rows) has fg in the
     * centre column. */
    int hits = 0;
    for (int y = t.y + EVK_GFX_PAD; y < t.y + EVK_GFX_PAD + FONT_H; y++) {
        for (int i = 0; i < 64; i++) row[i] = 0;
        evk_text_row(&t, row, 64, y);
        for (int x = 0; x < 64; x++) hits += row[x] == fg;
    }
    CHECK(hits > 0, "some glyph pixels drawn (%d)", hits);

    /* Clipping: a box starting at x = -3 must not write before index 0. */
    evk_text_set(&t, "AB", 1, ILI9341_WHITE, true, -3, 0);
    for (int i = 0; i < 64; i++) row[i] = 0;
    evk_text_row(&t, row, 8, 3);                  /* narrow row: clipped right too */
    CHECK(row[8] == 0 && row[9] == 0, "no write past the row width");
}

static void test_rect_row(void)
{
    uint16_t row[32];
    evk_rect_t r = { .x1 = 4, .y1 = 2, .x2 = 20, .y2 = 10, .thickness = 2,
                     .color = ili9341_swap(ILI9341_RED) };

    for (int i = 0; i < 32; i++) row[i] = 0;
    evk_rect_row(&r, row, 32, 1);
    CHECK(row[4] == 0 && row[20] == 0, "above the box: nothing");

    for (int i = 0; i < 32; i++) row[i] = 0;
    evk_rect_row(&r, row, 32, 2);                 /* top edge: solid */
    int n = 0; for (int x = 4; x <= 20; x++) n += row[x] == r.color;
    CHECK(n == 17 && row[3] == 0 && row[21] == 0, "top edge solid 4..20 (%d)", n);

    for (int i = 0; i < 32; i++) row[i] = 0;
    evk_rect_row(&r, row, 32, 6);                 /* middle: 2 px each side */
    CHECK(row[4] == r.color && row[5] == r.color && row[6] == 0 &&
          row[19] == r.color && row[20] == r.color && row[18] == 0, "sides 2 px thick");

    for (int i = 0; i < 32; i++) row[i] = 0;
    evk_rect_row(&r, row, 32, 9);                 /* within thickness of the bottom */
    n = 0; for (int x = 4; x <= 20; x++) n += row[x] == r.color;
    CHECK(n == 17, "bottom edge (2 rows thick) solid (%d)", n);

    /* Clipping to the row width. */
    r.x2 = 40;
    for (int i = 0; i < 32; i++) row[i] = 0;
    evk_rect_row(&r, row, 32, 6);
    CHECK(row[31] == 0 || row[31] == r.color, "right side clipped");
}

/* NV16 (Y plane + interleaved U/V plane, what the JPEG decoder writes) must give exactly the pixels the
 * YUYV converter gives for the same samples. */
static void test_nv16(void)
{
    enum { N = 16 };
    uint8_t y[N], uv[N];
    uint32_t yuyv[N / 2];
    uint16_t a[N], b[N];

    for (int i = 0; i < N; i++) {
        y[i] = (uint8_t)(16 + i * 13);
        uv[i] = (uint8_t)(i & 1 ? 240 - i * 9 : 20 + i * 11); /* even = U (Cb), odd = V (Cr) */
    }
    for (int i = 0; i < N / 2; i++) {
        yuyv[i] = (uint32_t)y[2 * i] | ((uint32_t)uv[2 * i] << 8) | ((uint32_t)y[2 * i + 1] << 16) |
                  ((uint32_t)uv[2 * i + 1] << 24);
    }
    evk_gfx_yuyv_row(yuyv, a, N, false, false);
    evk_gfx_nv16_row(y, uv, b, N);
    for (int i = 0; i < N; i++) {
        CHECK(a[i] == b[i], "nv16 pixel %d: 0x%04x vs yuyv 0x%04x", i, b[i], a[i]);
    }
}

/* The colour arithmetic the converters must keep, bit for bit (written out here, independent of the
 * implementation): Cr/Cb about 128, integer BT.601-style coefficients, clamp to 0..255, RGB565. */
static uint16_t ref_pixel(int y, int cb, int cr)
{
    int dr = (359 * (cr - 128)) >> 8, dg = (88 * (cb - 128) + 183 * (cr - 128)) >> 8, db = (454 * (cb - 128)) >> 8;
    int r = y + dr, g = y - dg, b = y + db;
    r = r < 0 ? 0 : (r > 255 ? 255 : r);
    g = g < 0 ? 0 : (g > 255 ? 255 : g);
    b = b < 0 ? 0 : (b > 255 ? 255 : b);
    return ili9341_swap(ILI9341_RGB565(r, g, b));
}

/* Every (Cb, Cr) pair, with luma swept across its range including the extremes that clamp. */
static void test_convert_exact(void)
{
    static const int ys[] = { 0, 1, 16, 64, 127, 128, 200, 235, 254, 255 };
    uint8_t yv[2], uv[2];
    uint32_t w;
    uint16_t a[2], b[2];
    int bad = 0;

    for (int cb = 0; cb < 256; cb++) {
        for (int cr = 0; cr < 256; cr++) {
            for (unsigned i = 0; i + 1 < sizeof(ys) / sizeof(ys[0]); i += 2) {
                yv[0] = (uint8_t)ys[i];
                yv[1] = (uint8_t)ys[i + 1];
                uv[0] = (uint8_t)cb;
                uv[1] = (uint8_t)cr;
                w = (uint32_t)yv[0] | ((uint32_t)cb << 8) | ((uint32_t)yv[1] << 16) | ((uint32_t)cr << 24);
                evk_gfx_yuyv_row(&w, a, 2, false, false);
                evk_gfx_nv16_row(yv, uv, b, 2);
                for (int k = 0; k < 2; k++) {
                    uint16_t want = ref_pixel(yv[k], cb, cr);
                    if ((a[k] != want || b[k] != want) && bad++ < 5) {
                        printf("  y %d cb %d cr %d: yuyv %04x nv16 %04x want %04x\n", yv[k], cb, cr, a[k], b[k], want);
                    }
                }
            }
        }
    }
    CHECK(bad == 0, "converters match the reference arithmetic (%d mismatches)", bad);
}

static void test_yuyv(void)
{
    /* Two pixels per word [Y0 U Y1 V]: mid grey both -> RGB565 0x8410. */
    uint32_t src[2] = { 0x80808080u, 0x80FF80FFu };  /* pixels 2,3: Y=128 U=255 V=255 -> reddish/blue */
    uint16_t dst[4];

    evk_gfx_yuyv_row(src, dst, 4, false, false);
    CHECK(dst[0] == ili9341_swap(ILI9341_RGB565(128, 128, 128)), "grey pixel 0 = %04x", dst[0]);
    CHECK(dst[1] == dst[0], "grey pixel 1 identical");
    CHECK(dst[2] != dst[0], "chroma changes the colour");

    uint16_t mir[4];
    evk_gfx_yuyv_row(src, mir, 4, false, true);
    CHECK(mir[3] == dst[0] && mir[2] == dst[1] && mir[1] == dst[2] && mir[0] == dst[3],
          "mirror reverses the row");

    /* uv_swap exchanges Cb/Cr: for U=V it changes nothing. */
    uint16_t sw[4];
    evk_gfx_yuyv_row(src, sw, 4, true, false);
    CHECK(sw[0] == dst[0] && sw[2] == dst[2], "uv swap with U==V is identical");
}

static void test_direct_draw(void)
{
    stub_reset();
    evk_gfx_draw_bar(0, 30, NULL, NULL, ILI9341_BLUE);
    CHECK(count_color(0, 0, 319, 29, ili9341_swap(ILI9341_BLUE)) == 320 * 30, "bar fills 320x30");
    CHECK(stub_gram(0, 30) == 0xEEEE, "nothing below the bar");
    CHECK(g_lock_errors == 0 && g_lock_depth == 0, "bar took and released the lock");

    stub_reset();
    evk_gfx_text_at(100, 50, "HI", 2, ILI9341_WHITE, ILI9341_RED);
    int w = evk_text_width("HI", 2), h = evk_text_height(2);
    int red = count_color(100, 50, 100 + w - 1, 50 + h - 1, ili9341_swap(ILI9341_RED));
    int white = count_color(100, 50, 100 + w - 1, 50 + h - 1, ili9341_swap(ILI9341_WHITE));
    CHECK(red + white == w * h, "box fully painted (%d + %d of %d)", red, white, w * h);
    CHECK(white > 0, "glyph pixels present");
    CHECK(stub_gram(99, 50) == 0xEEEE && stub_gram(100 + w, 50) == 0xEEEE, "outside untouched");
    CHECK(g_lock_errors == 0, "text_at locked the bus");

    stub_reset();
    evk_gfx_text_at(315, 235, "WIDE TEXT", 2, ILI9341_WHITE, ILI9341_RED);
    CHECK(g_lock_errors == 0, "off-panel text does not break the burst");

    stub_reset();
    evk_gfx_splash("TITLE", "subtitle");
    CHECK(count_color(0, 0, 319, 239, ili9341_swap(ILI9341_BLACK)) > 320 * 200, "splash clears to black");
    CHECK(count_color(0, 0, 319, 239, ili9341_swap(ILI9341_WHITE)) > 0, "title drawn");
    CHECK(count_color(0, 0, 319, 239, ili9341_swap(ILI9341_GRAY)) > 0, "subtitle drawn");
    CHECK(g_lock_errors == 0 && g_lock_depth == 0, "splash lock balanced");
}

int main(void)
{
    stub_reset();
    test_text_metrics();
    test_text_row();
    test_rect_row();
    test_yuyv();
    test_nv16();
    test_convert_exact();
    test_direct_draw();
    printf("evk_gfx: %d checks, %d failed\n", g_run, g_fail);
    return g_fail ? 1 : 0;
}
