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
 * Status panel screen (CONFIG_THREAD_BR_PANEL): LVGL widgets only, no BR
 * state. 320 x 240, dark theme, flex layout:
 *
 *   header   IPRO BR D6AF                      wifi  ble   0:12:34
 *   setup    QR code + pairing countdown        | Wi-Fi card
 *            (a "phone paired" badge once bonded) | Thread card
 *                                                 | RCP / BLE chips
 *   footer   firmware version
 *
 * The QR code is an RGB565 canvas, one module = 3 px, inside a white box that
 * is its quiet zone. RGB565 is the only format this build's software renderer
 * draws (shared lv_conf.h), so the canvas is drawn as it is, untransformed.
 */
#include "br_panel_ui.h"

#include <stdio.h>
#include <string.h>

#include "lvgl.h"
#include "src/libs/qrcode/qrcodegen.h"

#define SCREEN_W 320
#define SCREEN_H 240
#define HEADER_H 28
#define FOOTER_H 20
#define GAP      6
#define SETUP_W  118
#define BADGE_D  44

#define QR_MAX_VERSION 2   /* IPROBR1-XXXX-NNNNNN fits version 2 at ECC M */
#define QR_MODULES     (4 * QR_MAX_VERSION + 17)
#define QR_MODULE_PX   3
#define QR_CANVAS_PX   (QR_MODULES * QR_MODULE_PX)
#define QR_QUIET_PX    (4 * QR_MODULE_PX)
#define QR_BUF_LEN     qrcodegen_BUFFER_LEN_FOR_VERSION(QR_MAX_VERSION)

/* A TN panel: dark greys turn blue at an angle, so the background is black. */
#define C_BG     0x000000
#define C_CARD   0x14181E
#define C_LINE   0x2D333B
#define C_TEXT   0xE6EDF3
#define C_MUTED  0x8B949E
#define C_GOOD   0x3FB950
#define C_WARN   0xD29922
#define C_BAD    0xF85149
#define C_INFO   0x58A6FF

/* NOLOAD Wi-Fi RAM (see br_panel.c): written in full before use. The host
 * preview (panel/host) builds this file with the attribute left out. */
#ifndef WRAM_BSS
#define WRAM_BSS __attribute__((section(".wram_bss.br_panel_ui")))
#endif

static uint16_t sQrPixels[QR_CANVAS_PX * QR_CANVAS_PX] WRAM_BSS __attribute__((aligned(4)));
static uint8_t sQrCode[QR_BUF_LEN] WRAM_BSS;
static uint8_t sQrTemp[QR_BUF_LEN] WRAM_BSS;

static lv_style_t sCardStyle;
static lv_style_t sChipStyle;

static lv_obj_t *sTitle, *sHeadWifi, *sHeadBle, *sUptime;
static lv_obj_t *sSetupView, *sQrBox, *sQr, *sCaption, *sWindowBar, *sPairedView;
static lv_obj_t *sWifiIcon, *sSsid, *sWifiSpin, *sWifiDetail, *sRssiBar, *sWifiCh;
static lv_obj_t *sThreadIcon, *sNetwork, *sRoleChip, *sThreadCh;
static lv_obj_t *sRcpChip, *sBleChip;
static bool sHaveQr;
static uint32_t sWindowSpan;

static lv_color_t level_color(enum panel_level level)
{
    switch (level) {
    case PANEL_GOOD: return lv_color_hex(C_GOOD);
    case PANEL_WARN: return lv_color_hex(C_WARN);
    case PANEL_BAD: return lv_color_hex(C_BAD);
    case PANEL_INFO: return lv_color_hex(C_INFO);
    default: return lv_color_hex(C_MUTED);
    }
}

/* ---- change-only setters: a repeated value must not restart a scrolling
 * label or redraw its area every second ---- */

static void set_text(lv_obj_t *label, const char *text)
{
    if (strcmp(lv_label_get_text(label), text) != 0) {
        lv_label_set_text(label, text);
    }
}

static void set_text_color(lv_obj_t *obj, lv_color_t color)
{
    if (!lv_color_eq(lv_obj_get_style_text_color(obj, LV_PART_MAIN), color)) {
        lv_obj_set_style_text_color(obj, color, 0);
    }
}

static void set_bg_color(lv_obj_t *obj, lv_color_t color, lv_part_t part)
{
    if (!lv_color_eq(lv_obj_get_style_bg_color(obj, part), color)) {
        lv_obj_set_style_bg_color(obj, color, part);
    }
}

static void set_hidden(lv_obj_t *obj, bool hidden)
{
    if (hidden != lv_obj_has_flag(obj, LV_OBJ_FLAG_HIDDEN)) {
        if (hidden) lv_obj_add_flag(obj, LV_OBJ_FLAG_HIDDEN);
        else lv_obj_remove_flag(obj, LV_OBJ_FLAG_HIDDEN);
    }
}

static void set_chip(lv_obj_t *chip, const char *text, enum panel_level level)
{
    set_text(chip, text);
    set_bg_color(chip, level_color(level), LV_PART_MAIN);
}

/* ---- building blocks ---- */

static void init_styles(void)
{
    lv_style_init(&sCardStyle);
    lv_style_set_bg_color(&sCardStyle, lv_color_hex(C_CARD));
    lv_style_set_bg_opa(&sCardStyle, LV_OPA_COVER);
    lv_style_set_border_color(&sCardStyle, lv_color_hex(C_LINE));
    lv_style_set_border_width(&sCardStyle, 1);
    lv_style_set_radius(&sCardStyle, 8);
    lv_style_set_pad_all(&sCardStyle, GAP);
    lv_style_set_pad_row(&sCardStyle, 3);

    lv_style_init(&sChipStyle);
    lv_style_set_bg_opa(&sChipStyle, LV_OPA_COVER);
    lv_style_set_radius(&sChipStyle, LV_RADIUS_CIRCLE);
    lv_style_set_pad_hor(&sChipStyle, 6);
    lv_style_set_pad_ver(&sChipStyle, 1);
    lv_style_set_text_color(&sChipStyle, lv_color_hex(C_BG));
}

/* A plain flex container: no theme style, no scrolling. */
static lv_obj_t *box(lv_obj_t *parent, const lv_style_t *style, lv_flex_flow_t flow)
{
    lv_obj_t *obj = lv_obj_create(parent);

    lv_obj_remove_style_all(obj);
    if (style) {
        lv_obj_add_style(obj, style, 0);
    }
    lv_obj_remove_flag(obj, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_flex_flow(obj, flow);
    return obj;
}

/* grow: take a share of the column's spare height, content centred. */
static lv_obj_t *card(lv_obj_t *parent, bool grow)
{
    lv_obj_t *obj = box(parent, &sCardStyle, LV_FLEX_FLOW_COLUMN);

    lv_obj_set_size(obj, LV_PCT(100), LV_SIZE_CONTENT);
    lv_obj_set_flex_align(obj, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
    if (grow) {
        lv_obj_set_flex_grow(obj, 1);
    }
    return obj;
}

static lv_obj_t *row(lv_obj_t *parent)
{
    lv_obj_t *obj = box(parent, NULL, LV_FLEX_FLOW_ROW);

    lv_obj_set_size(obj, LV_PCT(100), LV_SIZE_CONTENT);
    lv_obj_set_flex_align(obj, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(obj, GAP, 0);
    return obj;
}

static lv_obj_t *text(lv_obj_t *parent, const char *s, uint32_t color)
{
    lv_obj_t *label = lv_label_create(parent);

    lv_label_set_text(label, s);
    lv_obj_set_style_text_color(label, lv_color_hex(color), 0);
    return label;
}

/* One line that takes the row's free width; long text scrolls or ends in "...". */
static lv_obj_t *fill_text(lv_obj_t *parent, uint32_t color, lv_label_long_mode_t mode)
{
    lv_obj_t *label = text(parent, "", color);

    lv_obj_set_flex_grow(label, 1);
    lv_obj_set_height(label, lv_font_get_line_height(LV_FONT_DEFAULT));
    lv_label_set_long_mode(label, mode);
    return label;
}

static lv_obj_t *chip(lv_obj_t *parent)
{
    lv_obj_t *label = lv_label_create(parent);

    lv_obj_add_style(label, &sChipStyle, 0);
    lv_label_set_text(label, "");
    return label;
}

static lv_obj_t *thin_bar(lv_obj_t *parent, int32_t width, int32_t height)
{
    lv_obj_t *bar = lv_bar_create(parent);

    lv_obj_set_size(bar, width, height);
    lv_obj_set_style_bg_color(bar, lv_color_hex(C_LINE), LV_PART_MAIN);
    lv_obj_set_style_radius(bar, height / 2, LV_PART_MAIN);
    lv_obj_set_style_radius(bar, height / 2, LV_PART_INDICATOR);
    lv_obj_set_style_anim_duration(bar, 400, LV_PART_MAIN);
    return bar;
}

/* ---- screen ---- */

static void build_header(lv_obj_t *screen)
{
    lv_obj_t *bar = box(screen, NULL, LV_FLEX_FLOW_ROW);

    lv_obj_set_size(bar, SCREEN_W, HEADER_H);
    lv_obj_set_style_bg_color(bar, lv_color_hex(C_CARD), 0);
    lv_obj_set_style_bg_opa(bar, LV_OPA_COVER, 0);
    lv_obj_set_style_border_side(bar, LV_BORDER_SIDE_BOTTOM, 0);
    lv_obj_set_style_border_width(bar, 1, 0);
    lv_obj_set_style_border_color(bar, lv_color_hex(C_LINE), 0);
    lv_obj_set_style_pad_hor(bar, 8, 0);
    lv_obj_set_style_pad_column(bar, 8, 0);
    lv_obj_set_flex_align(bar, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);

    sTitle = text(bar, "IPRO BR", C_TEXT);
    lv_obj_set_flex_grow(sTitle, 1);
    sHeadWifi = text(bar, LV_SYMBOL_WIFI, C_MUTED);
    sHeadBle = text(bar, LV_SYMBOL_BLUETOOTH, C_MUTED);
    sUptime = text(bar, "", C_MUTED);
}

static void build_paired_view(lv_obj_t *parent)
{
    sPairedView = box(parent, NULL, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_size(sPairedView, LV_PCT(100), LV_SIZE_CONTENT);
    lv_obj_set_flex_align(sPairedView, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_row(sPairedView, GAP, 0);

    lv_obj_t *badge = box(sPairedView, NULL, LV_FLEX_FLOW_ROW);
    lv_obj_set_size(badge, BADGE_D, BADGE_D);
    lv_obj_set_style_radius(badge, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(badge, lv_color_hex(C_GOOD), 0);
    lv_obj_set_style_bg_opa(badge, LV_OPA_COVER, 0);
    lv_obj_set_flex_align(badge, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    text(badge, LV_SYMBOL_OK, C_BG);

    text(sPairedView, "Phone paired", C_TEXT);
    lv_obj_t *hint = text(sPairedView, "One phone per BR", C_MUTED);
    lv_obj_set_width(hint, LV_PCT(100));
    lv_obj_set_style_text_align(hint, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_add_flag(sPairedView, LV_OBJ_FLAG_HIDDEN);
}

static void build_setup_card(lv_obj_t *parent)
{
    lv_obj_t *obj = box(parent, &sCardStyle, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_size(obj, SETUP_W, LV_PCT(100));
    lv_obj_set_flex_align(obj, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);

    sSetupView = box(obj, NULL, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_size(sSetupView, LV_PCT(100), LV_SIZE_CONTENT);
    lv_obj_set_flex_align(sSetupView, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_row(sSetupView, GAP, 0);

    sQrBox = box(sSetupView, NULL, LV_FLEX_FLOW_ROW);
    lv_obj_set_size(sQrBox, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_set_style_bg_color(sQrBox, lv_color_white(), 0);
    lv_obj_set_style_bg_opa(sQrBox, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(sQrBox, 4, 0);
    lv_obj_set_style_pad_all(sQrBox, QR_QUIET_PX, 0);
    sQr = lv_canvas_create(sQrBox);
    lv_canvas_set_buffer(sQr, sQrPixels, QR_CANVAS_PX, QR_CANVAS_PX, LV_COLOR_FORMAT_RGB565);
    lv_obj_add_flag(sQrBox, LV_OBJ_FLAG_HIDDEN);

    sCaption = text(sSetupView, "Starting...", C_MUTED);
    lv_obj_set_width(sCaption, LV_PCT(100));
    lv_obj_set_style_text_align(sCaption, LV_TEXT_ALIGN_CENTER, 0);
    sWindowBar = thin_bar(sSetupView, LV_PCT(100), 4);

    build_paired_view(obj);
}

static void build_wifi_card(lv_obj_t *parent)
{
    lv_obj_t *obj = card(parent, true);
    lv_obj_t *line = row(obj);

    sWifiIcon = text(line, LV_SYMBOL_WIFI, C_MUTED);
    sSsid = fill_text(line, C_TEXT, LV_LABEL_LONG_MODE_SCROLL_CIRCULAR);
    sWifiSpin = lv_spinner_create(line);
    lv_obj_set_size(sWifiSpin, 14, 14);
    lv_obj_set_style_arc_width(sWifiSpin, 2, LV_PART_MAIN);
    lv_obj_set_style_arc_width(sWifiSpin, 2, LV_PART_INDICATOR);
    lv_obj_set_style_arc_color(sWifiSpin, lv_color_hex(C_WARN), LV_PART_INDICATOR);
    lv_obj_add_flag(sWifiSpin, LV_OBJ_FLAG_HIDDEN);

    line = row(obj);
    sWifiDetail = fill_text(line, C_MUTED, LV_LABEL_LONG_MODE_DOTS);
    sRssiBar = thin_bar(line, 34, 6);
    lv_bar_set_range(sRssiBar, 0, 100);
    sWifiCh = text(line, "", C_MUTED);
}

static void build_thread_card(lv_obj_t *parent)
{
    lv_obj_t *obj = card(parent, true);
    lv_obj_t *line = row(obj);

    sThreadIcon = text(line, LV_SYMBOL_SHUFFLE, C_MUTED);
    sNetwork = fill_text(line, C_TEXT, LV_LABEL_LONG_MODE_SCROLL_CIRCULAR);

    line = row(obj);
    sRoleChip = chip(line);
    sThreadCh = text(line, "", C_MUTED); /* content width: never squeezed into a column */
}

/* Self-describing chips on a wrapping row: a long state takes a second line
 * instead of running past the card. */
static void build_links_card(lv_obj_t *parent)
{
    lv_obj_t *obj = card(parent, false);
    lv_obj_t *line = row(obj);

    lv_obj_set_flex_flow(line, LV_FLEX_FLOW_ROW_WRAP);
    lv_obj_set_style_pad_row(line, 4, 0);
    sRcpChip = chip(line);
    sBleChip = chip(line);
}

void br_panel_ui_build(const char *fw_line)
{
    lv_obj_t *screen = lv_screen_active();

    init_styles();
    lv_obj_set_style_bg_color(screen, lv_color_hex(C_BG), 0);
    lv_obj_set_style_bg_opa(screen, LV_OPA_COVER, 0);
    lv_obj_set_style_text_color(screen, lv_color_hex(C_TEXT), 0);
    lv_obj_remove_flag(screen, LV_OBJ_FLAG_SCROLLABLE);

    build_header(screen);

    lv_obj_t *body = box(screen, NULL, LV_FLEX_FLOW_ROW);
    lv_obj_set_pos(body, 0, HEADER_H);
    lv_obj_set_size(body, SCREEN_W, SCREEN_H - HEADER_H - FOOTER_H);
    lv_obj_set_style_pad_all(body, GAP, 0);
    lv_obj_set_style_pad_column(body, GAP, 0);
    build_setup_card(body);

    lv_obj_t *right = box(body, NULL, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_height(right, LV_PCT(100));
    lv_obj_set_flex_grow(right, 1);
    lv_obj_set_style_pad_row(right, GAP, 0);
    build_wifi_card(right);
    build_thread_card(right);
    build_links_card(right);

    lv_obj_t *footer = text(screen, fw_line, C_MUTED);
    lv_obj_set_pos(footer, 8, SCREEN_H - FOOTER_H + 2);
}

/* ---- identity ---- */

static void paint_qr(void)
{
    const int offset = (QR_MODULES - qrcodegen_getSize(sQrCode)) * QR_MODULE_PX / 2;

    for (int y = 0; y < QR_CANVAS_PX; y++) {
        for (int x = 0; x < QR_CANVAS_PX; x++) {
            /* out of range reads as light: a version 1 code sits centred */
            const bool dark = x >= offset && y >= offset &&
                              qrcodegen_getModule(sQrCode, (x - offset) / QR_MODULE_PX, (y - offset) / QR_MODULE_PX);
            sQrPixels[y * QR_CANVAS_PX + x] = dark ? 0x0000u : 0xFFFFu;
        }
    }
    lv_obj_invalidate(sQr);
}

bool br_panel_ui_set_identity(uint16_t setup_id, const char *qr_text)
{
    char title[20];

    snprintf(title, sizeof(title), "IPRO BR %04X", setup_id);
    set_text(sTitle, title);
    sHaveQr = qrcodegen_encodeText(qr_text, sQrTemp, sQrCode, qrcodegen_Ecc_MEDIUM, 1, QR_MAX_VERSION,
                                   qrcodegen_Mask_AUTO, true);
    memset(sQrTemp, 0, sizeof(sQrTemp));
    if (sHaveQr) {
        paint_qr();
    }
    return sHaveQr;
}

/* ---- updates ---- */

static void update_header(const struct br_panel_view *v)
{
    char text_buf[24];
    const uint32_t s = v->uptime_s;

    set_text_color(sHeadWifi, level_color(v->wifi_level));
    set_text_color(sHeadBle, level_color(v->ble_level));
    snprintf(text_buf, sizeof(text_buf), "%lu:%02lu:%02lu", (unsigned long)(s / 3600u),
             (unsigned long)(s / 60u % 60u), (unsigned long)(s % 60u));
    set_text(sUptime, text_buf);
}

static void update_setup(const struct br_panel_view *v)
{
    char caption[40];
    const bool show_qr = sHaveQr && !v->bonded;

    set_hidden(sPairedView, !v->bonded);
    set_hidden(sSetupView, v->bonded);
    set_hidden(sQrBox, !show_qr);

    if (!sHaveQr) {
        set_text(sCaption, "No factory record\nUse br_ble_open");
    } else if (v->window_open) {
        snprintf(caption, sizeof(caption), "Scan to pair\n%lu:%02lu left",
                 (unsigned long)(v->window_left_s / 60u), (unsigned long)(v->window_left_s % 60u));
        set_text(sCaption, caption);
    } else {
        set_text(sCaption, "Pairing closed\nPower-cycle BR");
    }

    if (v->window_left_s > sWindowSpan || v->window_left_s == 0) {
        sWindowSpan = v->window_left_s; /* a new window starts full */
    }
    set_hidden(sWindowBar, !v->window_open || sWindowSpan == 0);
    if (sWindowSpan) {
        lv_bar_set_range(sWindowBar, 0, (int32_t)sWindowSpan);
        lv_bar_set_value(sWindowBar, (int32_t)v->window_left_s, LV_ANIM_ON);
    }
    set_bg_color(sWindowBar, level_color(v->window_left_s > 60 ? PANEL_GOOD : PANEL_WARN), LV_PART_INDICATOR);
}

static void update_wifi(const struct br_panel_view *v)
{
    char ch[12];

    set_text_color(sWifiIcon, level_color(v->wifi_level));
    set_text(sSsid, v->ssid[0] ? v->ssid : "Wi-Fi not set");
    set_text_color(sSsid, lv_color_hex(v->ssid[0] ? C_TEXT : C_MUTED));
    set_hidden(sWifiSpin, !v->wifi_busy);
    set_text(sWifiDetail, v->wifi_detail);
    set_text_color(sWifiDetail, v->wifi_level == PANEL_BAD ? level_color(PANEL_BAD) : lv_color_hex(C_MUTED));

    set_hidden(sRssiBar, v->rssi_pct < 0);
    if (v->rssi_pct >= 0) {
        lv_bar_set_value(sRssiBar, v->rssi_pct, LV_ANIM_ON);
        set_bg_color(sRssiBar, level_color(v->rssi_pct >= 50 ? PANEL_GOOD : v->rssi_pct >= 25 ? PANEL_WARN : PANEL_BAD),
                     LV_PART_INDICATOR);
    }
    if (v->wifi_channel) snprintf(ch, sizeof(ch), "ch %u", v->wifi_channel);
    else ch[0] = '\0';
    set_text(sWifiCh, ch);
}

static void update_thread(const struct br_panel_view *v)
{
    char buf[16];

    set_text_color(sThreadIcon, level_color(v->thread_level));
    set_text(sNetwork, v->network[0] ? v->network : "Thread not set");
    set_text_color(sNetwork, lv_color_hex(v->network[0] ? C_TEXT : C_MUTED));
    set_chip(sRoleChip, v->thread_role, v->thread_level);

    if (v->thread_channel) snprintf(buf, sizeof(buf), "ch %u", v->thread_channel);
    else buf[0] = '\0';
    set_text(sThreadCh, buf);
}

void br_panel_ui_update(const struct br_panel_view *v)
{
    update_header(v);
    update_setup(v);
    update_wifi(v);
    update_thread(v);

    char chip_text[24];
    snprintf(chip_text, sizeof(chip_text), "RCP %s", v->rcp_text);
    set_chip(sRcpChip, chip_text, v->rcp_level);
    snprintf(chip_text, sizeof(chip_text), LV_SYMBOL_BLUETOOTH " %s", v->ble_text);
    set_chip(sBleChip, chip_text, v->ble_level);
}
