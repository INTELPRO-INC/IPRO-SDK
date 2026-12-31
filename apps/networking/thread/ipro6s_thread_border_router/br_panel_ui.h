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

#ifndef BR_PANEL_UI_H
#define BR_PANEL_UI_H

#include <stdbool.h>
#include <stdint.h>

/* How a value is coloured: idle grey, good green, warning amber, error red,
 * info blue. */
enum panel_level { PANEL_IDLE, PANEL_GOOD, PANEL_WARN, PANEL_BAD, PANEL_INFO };

/* What the panel shows; br_panel.c fills it from the BR state once a second. */
struct br_panel_view {
    bool bonded;
    bool window_open;
    uint32_t window_left_s;

    enum panel_level wifi_level;
    bool wifi_busy;        /* connecting / testing: spinner */
    char ssid[33];         /* printable ASCII, "" = not set */
    char wifi_detail[24];  /* IPv4, or the failure reason */
    int rssi_pct;          /* 0..100, -1 = not associated */
    uint8_t wifi_channel;

    enum panel_level thread_level;
    const char *thread_role;
    char network[17];      /* OpenThread network name, "" = unknown */
    uint8_t thread_channel;

    enum panel_level rcp_level;
    const char *rcp_text;  /* short: shown as "RCP <text>" */
    enum panel_level ble_level;
    const char *ble_text;

    uint32_t uptime_s;
};

/* Builds the screen; fw_line goes in the footer. */
void br_panel_ui_build(const char *fw_line);
/* The unit's factory identity: title and setup QR code. False when the QR
 * code could not be encoded. qr_text is copied into the code, not kept. */
bool br_panel_ui_set_identity(uint16_t setup_id, const char *qr_text);
/* Applies a new view; widgets change only where a value changed. */
void br_panel_ui_update(const struct br_panel_view *view);

#endif
