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
 * Host preview of the BR status panel: builds br_panel_ui.c against the same
 * LVGL tree and settings as the firmware, renders a few states into a 320 x 240
 * RGB565 frame and writes each one as <out>/<name>.ppm. Layout only; colours
 * are the RGB565 values the panel receives.
 */
#include <stdio.h>
#include <string.h>

#include "lvgl.h"
#include "br_panel_ui.h"

#define W 320
#define H 240

static uint16_t sFrame[W * H];
static uint8_t sDrawBuf[W * 8 * 2] __attribute__((aligned(4)));
static uint32_t sNow;

static uint32_t tick(void)
{
    return sNow;
}

static void flush(lv_display_t *disp, const lv_area_t *a, uint8_t *px)
{
    const int32_t w = a->x2 - a->x1 + 1;
    const uint16_t *src = (const uint16_t *)px;

    for (int32_t y = a->y1; y <= a->y2; y++) {
        memcpy(&sFrame[y * W + a->x1], src, (size_t)w * 2u);
        src += w;
    }
    lv_display_flush_ready(disp);
}

static void run(uint32_t ms)
{
    for (uint32_t t = 0; t < ms; t += 10) {
        sNow += 10;
        lv_timer_handler();
    }
}

static int save(const char *dir, const char *name)
{
    char path[256];
    snprintf(path, sizeof(path), "%s/%s.ppm", dir, name);
    FILE *f = fopen(path, "wb");
    if (!f) {
        perror(path);
        return -1;
    }
    fprintf(f, "P6\n%d %d\n255\n", W, H);
    for (int i = 0; i < W * H; i++) {
        const uint16_t c = sFrame[i];
        const uint8_t rgb[3] = { (uint8_t)(((c >> 11) & 0x1F) * 255 / 31), (uint8_t)(((c >> 5) & 0x3F) * 255 / 63),
                                 (uint8_t)((c & 0x1F) * 255 / 31) };
        fwrite(rgb, 1, 3, f);
    }
    fclose(f);
    return 0;
}

static struct br_panel_view connected(void)
{
    struct br_panel_view v;
    memset(&v, 0, sizeof(v));
    v.bonded = true;
    v.wifi_level = PANEL_GOOD;
    snprintf(v.ssid, sizeof(v.ssid), "MyHomeWiFi");
    snprintf(v.wifi_detail, sizeof(v.wifi_detail), "192.168.1.20");
    v.rssi_pct = 100;
    v.wifi_channel = 2;
    v.thread_level = PANEL_GOOD;
    v.thread_role = "LEADER";
    snprintf(v.network, sizeof(v.network), "OpenThread-6937");
    v.thread_channel = 20;
    v.rcp_level = PANEL_GOOD;
    v.rcp_text = "OK";
    v.ble_level = PANEL_GOOD;
    v.ble_text = "PAIRED";
    v.uptime_s = 26;
    return v;
}

int main(int argc, char **argv)
{
    const char *dir = argc > 1 ? argv[1] : ".";

    lv_init();
    lv_tick_set_cb(tick);
    lv_display_t *disp = lv_display_create(W, H);
    lv_display_set_flush_cb(disp, flush);
    lv_display_set_buffers(disp, sDrawBuf, NULL, sizeof(sDrawBuf), LV_DISPLAY_RENDER_MODE_PARTIAL);
    br_panel_ui_build("FW 2.0-a5439e383e  ipro6m_evk");
    br_panel_ui_set_identity(0xD6AF, "IPROBR1-D6AF-123456");

    struct br_panel_view v = connected();
    br_panel_ui_update(&v);
    run(500);
    save(dir, "1_paired_leader");

    v.thread_level = PANEL_WARN;
    v.thread_role = "DETACHED";
    v.thread_channel = 20;
    br_panel_ui_update(&v);
    run(500);
    save(dir, "2_paired_detached");

    v = connected();
    v.bonded = false;
    v.window_open = true;
    v.window_left_s = 600;
    v.ble_level = PANEL_INFO;
    v.ble_text = "PAIRING";
    v.wifi_level = PANEL_IDLE;
    v.ssid[0] = '\0';
    snprintf(v.wifi_detail, sizeof(v.wifi_detail), "Set up in the app");
    v.rssi_pct = -1;
    v.wifi_channel = 0;
    v.thread_level = PANEL_IDLE;
    v.thread_role = "NOT SET";
    v.network[0] = '\0';
    v.thread_channel = 0;
    br_panel_ui_update(&v);
    run(500);
    v.window_left_s = 421;
    br_panel_ui_update(&v);
    run(1000);
    save(dir, "3_setup_qr");

    v.wifi_level = PANEL_WARN;
    v.wifi_busy = true;
    snprintf(v.ssid, sizeof(v.ssid), "INTELPRO-Guest-5G-Long-Name");
    snprintf(v.wifi_detail, sizeof(v.wifi_detail), "Connecting");
    v.rcp_level = PANEL_BAD;
    v.rcp_text = "DOWN";
    br_panel_ui_update(&v);
    run(800);
    save(dir, "4_connecting_rcp_down");

    lv_mem_monitor_t mon;
    lv_mem_monitor(&mon);
    printf("LVGL pool peak %u of %u B\n", (unsigned)mon.max_used, (unsigned)mon.total_size);
    return 0;
}
