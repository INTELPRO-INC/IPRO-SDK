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
 * IPRO6M EVK status panel (CONFIG_THREAD_BR_PANEL): the LVGL port on the 2.8"
 * ILI9341 (DBI type C, 320 x 240), the panel task, and the BR state the
 * screen (br_panel_ui.c) shows:
 *  - the setup QR code (IPROBR1-<setup id>-<passkey>, what the unit's label
 *    carries) with the pairing window countdown while no phone is bonded;
 *  - Wi-Fi, Thread, RCP and BLE state from the SETUP_STATE snapshot the app
 *    reads (br_management_status), once a second.
 *
 * Memory: LVGL runs without an OS layer, called from this task only. Its pool
 * (panel/lv_conf_app.h), the partial draw buffer, the QR canvas and this
 * task's stack are in .wram_bss, the unused tail of the Wi-Fi RAM, so the BR
 * heap is untouched.
 */
#include <generated/autoconf.h>

#include <stdio.h>
#include <string.h>

#include "FreeRTOS.h"
#include "task.h"
#include "lvgl.h"
#include "ili9341.h"
#include "br_panel.h"
#include "br_panel_ui.h"
#include "br_management.h"
#include "br_ble_management.h"
#include "br_onboarding_codec.h"
#include "br_factory_record.h"
#include "br_build_info.h"
#include "ipro_log.h"
#include <openthread/thread.h>
#include "openthread_port.h"

#define TAG "BR-PANEL"

#define PANEL_W           ILI9341_W
#define PANEL_H           ILI9341_H
#define PANEL_DRAW_LINES  8
/* Flex layout, rounded cards and the spinner's arc masks: 4 KB overflowed. */
#define PANEL_STACK_WORDS 2048
#define PANEL_PRIORITY    2
#define PANEL_UPDATE_MS   1000
#define PANEL_IDLE_MAX_MS 40
#define PANEL_POOL_LOG_S  10

/* NOLOAD Wi-Fi RAM: nothing here may rely on zero initialisation. */
#define WRAM_BSS __attribute__((section(".wram_bss.br_panel")))

static uint8_t sDrawBuf[PANEL_W * PANEL_DRAW_LINES * 2] WRAM_BSS __attribute__((aligned(4)));
static StackType_t sStack[PANEL_STACK_WORDS] WRAM_BSS;
static StaticTask_t sTcb;

static bool sIdentity;
static char sNetwork[OT_NETWORK_NAME_MAX_SIZE + 1];

static uint32_t panel_tick(void)
{
    return (uint32_t)(xTaskGetTickCount() * portTICK_PERIOD_MS);
}

/* LVGL renders RGB565 in host order, which is what the DBI FIFO takes. */
static void panel_flush(lv_display_t *disp, const lv_area_t *area, uint8_t *px_map)
{
    const uint32_t w = (uint32_t)(area->x2 - area->x1 + 1);
    const uint32_t h = (uint32_t)(area->y2 - area->y1 + 1);

    ili9341_blit_start((uint16_t)area->x1, (uint16_t)area->y1, (uint16_t)area->x2, (uint16_t)area->y2);
    ili9341_blit_push_run(px_map, w * h);
    ili9341_blit_end();
    lv_display_flush_ready(disp);
}

/* The BLE worker loads the factory record after the network startup, which a
 * factory reset (erase at boot) delays past the panel's start: retried on
 * every update until it is there. The passkey only goes into the QR code. */
static void load_identity(void)
{
    char text[24];
    uint32_t passkey = 0;
    const uint16_t setup_id = br_factory_setup_id();

    if (sIdentity || setup_id == 0 || !br_factory_passkey(&passkey)) {
        return;
    }
    snprintf(text, sizeof(text), "IPROBR1-%04X-%06lu", setup_id, (unsigned long)passkey);
    sIdentity = br_panel_ui_set_identity(setup_id, text);
    memset(text, 0, sizeof(text));
    passkey = 0;
    if (!sIdentity) {
        IPRO_LOGW(TAG, "setup QR code not encoded");
        sIdentity = true; /* do not retry every second */
    }
}

/* ---- BR state -> view ---- */

/* SSIDs are bytes: anything the ASCII font cannot draw becomes '?'. */
static void printable(char *out, size_t size, const uint8_t *in, size_t length)
{
    const size_t n = length < size - 1 ? length : size - 1;

    for (size_t i = 0; i < n; i++) {
        out[i] = (in[i] >= 0x20 && in[i] < 0x7F) ? (char)in[i] : '?';
    }
    out[n] = '\0';
}

static const char *wifi_reason(uint8_t reason)
{
    switch (reason) {
    case BR_WIFI_REASON_WRONG_KEY: return "Wrong password";
    case BR_WIFI_REASON_NOT_FOUND: return "AP not found";
    case BR_WIFI_REASON_TIMEOUT: return "Timed out";
    case BR_WIFI_REASON_NO_IP: return "No IP address";
    case BR_WIFI_REASON_REJECTED: return "Rejected";
    case BR_WIFI_REASON_UNSUPPORTED_SECURITY: return "Unsupported security";
    default: return "Failed";
    }
}

static void view_wifi(struct br_panel_view *v, const struct br_setup_state *st)
{
    const uint8_t *ip = st->ipv4;

    printable(v->ssid, sizeof(v->ssid), st->ssid, st->ssid_len);
    v->rssi_pct = -1;
    switch (st->wifi_state) {
    case BR_WIFI_CONNECTED:
        v->wifi_level = PANEL_GOOD;
        v->rssi_pct = st->wifi_rssi >= -30 ? 100 : st->wifi_rssi <= -90 ? 0 : (st->wifi_rssi + 90) * 100 / 60;
        v->wifi_channel = st->wifi_channel;
        snprintf(v->wifi_detail, sizeof(v->wifi_detail), "%u.%u.%u.%u", ip[0], ip[1], ip[2], ip[3]);
        break;
    case BR_WIFI_CONNECTING:
    case BR_WIFI_TESTING:
        v->wifi_level = PANEL_WARN;
        v->wifi_busy = true;
        snprintf(v->wifi_detail, sizeof(v->wifi_detail), "Connecting");
        break;
    case BR_WIFI_FAILED:
        v->wifi_level = PANEL_BAD;
        snprintf(v->wifi_detail, sizeof(v->wifi_detail), "%s", wifi_reason(st->wifi_reason));
        break;
    default:
        v->wifi_level = PANEL_IDLE;
        snprintf(v->wifi_detail, sizeof(v->wifi_detail), "Set up in the app");
        break;
    }
}

/* The OT task holds its mutex only briefly; on a miss keep the last values. */
static void read_network(void)
{
    otInstance *instance = otrGetInstanceIfReady();

    if (!instance || !otrTryLock()) {
        return;
    }
    const char *name = otThreadGetNetworkName(instance);
    snprintf(sNetwork, sizeof(sNetwork), "%s", name ? name : "");
    otrUnlock();
}

static void view_thread(struct br_panel_view *v, const struct br_setup_state *st)
{
    static const char *const kRoles[] = {
        [BR_THREAD_NOT_CONFIGURED] = "NOT SET", [BR_THREAD_DISABLED] = "OFF",
        [BR_THREAD_DETACHED] = "DETACHED",      [BR_THREAD_CHILD] = "CHILD",
        [BR_THREAD_ROUTER] = "ROUTER",          [BR_THREAD_LEADER] = "LEADER",
        [BR_THREAD_UNAVAILABLE] = "STARTING",
    };
    const uint8_t state = st->thread_state;
    const bool configured = state != BR_THREAD_NOT_CONFIGURED && state != BR_THREAD_UNAVAILABLE;

    v->thread_role = state < sizeof(kRoles) / sizeof(kRoles[0]) ? kRoles[state] : "?";
    v->thread_level = state == BR_THREAD_LEADER || state == BR_THREAD_ROUTER || state == BR_THREAD_CHILD ? PANEL_GOOD
                      : state == BR_THREAD_DETACHED ? PANEL_WARN : PANEL_IDLE;
    v->thread_channel = st->thread_channel;
    if (configured) {
        read_network();
    } else {
        sNetwork[0] = '\0';
    }
    snprintf(v->network, sizeof(v->network), "%s", sNetwork);
}

static void view_links(struct br_panel_view *v, const struct br_setup_state *st)
{
    switch (st->rcp_state) {
    case BR_RCP_OK: v->rcp_level = PANEL_GOOD; v->rcp_text = "OK"; break;
    case BR_RCP_NOT_RESPONDING: v->rcp_level = PANEL_BAD; v->rcp_text = "DOWN"; break;
    case BR_RCP_INCOMPATIBLE: v->rcp_level = PANEL_BAD; v->rcp_text = "BAD FW"; break;
    case BR_RCP_RECOVERING: v->rcp_level = PANEL_WARN; v->rcp_text = "RESET"; break;
    default: v->rcp_level = PANEL_IDLE; v->rcp_text = "WAIT"; break;
    }
    if (v->bonded) {
        v->ble_level = PANEL_GOOD; v->ble_text = "PAIRED";
    } else if (v->window_open) {
        v->ble_level = PANEL_INFO; v->ble_text = "PAIRING";
    } else {
        v->ble_level = PANEL_IDLE; v->ble_text = "CLOSED";
    }
}

static void panel_update(void)
{
    struct br_setup_state st;
    struct br_panel_view view;

    load_identity();
    memset(&st, 0, sizeof(st));
    if (!br_management_status(&st)) {
        return; /* management busy: keep the last picture */
    }
    memset(&view, 0, sizeof(view));
    view.bonded = (st.flags & BR_SETUP_BONDED) != 0;
    view.window_open = (st.flags & BR_SETUP_PAIRING) != 0;
    view.window_left_s = view.window_open ? br_ble_management_window_left_s() : 0;
    view.uptime_s = st.uptime_s;
    view_wifi(&view, &st);
    view_thread(&view, &st);
    view_links(&view, &st);
    br_panel_ui_update(&view);
}

/* ---- task ---- */

static int panel_open(void)
{
    char fw_line[64];

    if (ili9341_init() != 0) {
        return -1;
    }
    ili9341_fill_screen(ILI9341_BLACK);
    ili9341_set_backlight(1);

    lv_init();
    lv_tick_set_cb(panel_tick);
    lv_display_t *disp = lv_display_create(PANEL_W, PANEL_H);
    if (!disp) {
        return -2;
    }
    lv_display_set_flush_cb(disp, panel_flush);
    lv_display_set_buffers(disp, sDrawBuf, NULL, sizeof(sDrawBuf), LV_DISPLAY_RENDER_MODE_PARTIAL);
    snprintf(fw_line, sizeof(fw_line), "FW %s  %s", BR_FW_VERSION, BR_BUILD_PROFILE);
    br_panel_ui_build(fw_line);
    load_identity();
    return 0;
}

static void log_pool(void)
{
    lv_mem_monitor_t mon;

    lv_mem_monitor(&mon);
    IPRO_LOGI(TAG, "LVGL pool %u of %u B in use, peak %u B; stack %u of %u words never used",
              (unsigned)(mon.total_size - mon.free_size), (unsigned)mon.total_size, (unsigned)mon.max_used,
              (unsigned)uxTaskGetStackHighWaterMark(NULL), (unsigned)PANEL_STACK_WORDS);
}

static void panel_task(void *arg)
{
    (void)arg;
    const int rc = panel_open();
    if (rc != 0) {
        IPRO_LOGE(TAG, "status panel unavailable (%d)", rc);
        vTaskDelete(NULL);
        return;
    }
    IPRO_LOGI(TAG, "status panel on, %ux%u", (unsigned)PANEL_W, (unsigned)PANEL_H);

    const TickType_t pool_log_at = xTaskGetTickCount() + pdMS_TO_TICKS(PANEL_POOL_LOG_S * 1000u);
    bool pool_logged = false;
    TickType_t next = xTaskGetTickCount();
    for (;;) {
        if ((int32_t)(xTaskGetTickCount() - next) >= 0) {
            panel_update();
            next += pdMS_TO_TICKS(PANEL_UPDATE_MS);
        }
        if (!pool_logged && (int32_t)(xTaskGetTickCount() - pool_log_at) >= 0) {
            log_pool();
            pool_logged = true;
        }
        uint32_t idle = lv_timer_handler();
        if (idle > PANEL_IDLE_MAX_MS) idle = PANEL_IDLE_MAX_MS;
        vTaskDelay(pdMS_TO_TICKS(idle) ? pdMS_TO_TICKS(idle) : 1);
    }
}

int br_panel_start(void)
{
    TaskHandle_t task = xTaskCreateStatic(panel_task, "br_panel", PANEL_STACK_WORDS, NULL, PANEL_PRIORITY,
                                          sStack, &sTcb);
    return task ? 0 : -1;
}
