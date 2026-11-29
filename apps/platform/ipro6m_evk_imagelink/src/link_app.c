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
 * @file link_app.c
 * @brief IPRO6M EVK image link: roles, Wi-Fi bring-up, start screen and the `link` shell command.
 *        The roles themselves are in link_cam.c (camera) and link_recv.c (receiver). See link_app.h.
 */

#include "link_app.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <generated/autoconf.h>

#include <FreeRTOS.h>
#include <task.h>

#include "lwip/inet.h"

#include "ipro_now.h"

#ifdef CONFIG_SHELL
#include "shell.h"
#endif

#include "evk.h"
#include "hal_sys.h"
#include "link_common.h"
#include "link_config.h"
#include "link_now.h"
#include "link_pair.h"
#include "link_roles.h"
#include "link_wifi.h"

typedef enum { ROLE_NONE = 0, ROLE_RX, ROLE_TX, ROLE_JOIN } role_t;

static volatile role_t s_role;

static bool take_role(role_t r)
{
    bool ok;

    taskENTER_CRITICAL();
    ok = s_role == ROLE_NONE;
    if (ok) {
        s_role = r;
    }
    taskEXIT_CRITICAL();
    return ok;
}

int link_app_start_rx(link_mode_t mode, const uint8_t cam[6])
{
    bool lan = mode == LINK_MODE_LAN;
    char m[18];
    int rc;

    if (!take_role(ROLE_RX)) {
        return -1;
    }
    (void)link_lcd_rotate_apply(); /* the receiver's screens from the first one on */
    if (mode == LINK_MODE_NOW) {
        link_screen("RECEIVER", "IPRO NOW", "STARTING WI-FI", cam != NULL ? link_mac_str(cam, m) : "");
    } else {
        link_screen("RECEIVER", lan ? "JOINING THE LAN" : "JOINING " LINK_AP_SSID, "", "");
    }
    rc = link_wifi_init(10000);
    if (rc == 0 && mode != LINK_MODE_NOW) {
        rc = lan ? link_wifi_sta_connect(LINK_LAN_SSID, LINK_LAN_PSK, 30000)
                 : link_wifi_sta_connect_static(LINK_AP_SSID, LINK_AP_PSK, inet_addr(LINK_RX_IP), 0);
        if (!lan && rc == -2) {
            rc = 0; /* the receiver's screen task waits for the camera's soft-AP */
        }
    }
    if (rc != 0) {
        printf("[link] receiver: Wi-Fi failed (%d)\r\n", rc);
        link_screen("RECEIVER", "WI-FI FAILED", lan ? "CHECK LINK_LAN_SSID" : "", "RESET TO TRY AGAIN");
        return rc;
    }
    if (mode == LINK_MODE_NOW) {
        if (cam != NULL) {
            printf("[link] receiver: IPRO NOW, looking for camera %s\r\n", link_mac_str(cam, m));
        } else {
            printf("[link] receiver: IPRO NOW, pairing with the nearest camera\r\n");
        }
    }
    return link_recv_start(mode, cam);
}

int link_app_start_tx(link_mode_t mode, uint32_t peer_ip)
{
    bool lan = mode == LINK_MODE_LAN;
    char ipa[16], ipb[16], m[18];
    uint8_t mac[6];
    int rc;

    if (!take_role(ROLE_TX)) {
        return -1;
    }
    if (mode == LINK_MODE_NOW) {
        link_screen("CAMERA", "IPRO NOW",
                    LINK_NOW_CHANNEL == 0 && link_now_start_channel() == 0u ? "CHOOSING A CHANNEL" : "STARTING WI-FI",
                    "");
    } else {
        link_screen("CAMERA", lan ? "JOINING THE LAN" : "STARTING SOFT-AP", lan ? "" : LINK_AP_SSID, "");
    }
    rc = link_wifi_init(10000);
    if (rc == 0) {
        if (mode == LINK_MODE_NOW) {
            rc = link_now_cam_up();
            rc = rc > 0 ? 0 : (rc == 0 ? -1 : rc);
        } else {
            rc = lan ? link_wifi_sta_connect(LINK_LAN_SSID, LINK_LAN_PSK, 30000)
                     : link_wifi_ap_start(LINK_AP_SSID, LINK_AP_PSK, LINK_AP_CHANNEL);
        }
    }
    if (rc != 0) {
        printf("[link] camera: Wi-Fi failed (%d)\r\n", rc);
        link_screen("CAMERA", mode == LINK_MODE_NOW ? "IPRO NOW FAILED" : "WI-FI FAILED",
                    lan ? "CHECK LINK_LAN_SSID" : "", "RESET TO TRY AGAIN");
        return rc;
    }
    if (mode == LINK_MODE_NOW) {
        (void)ipro_now_get_mac(mac);
        /* the receiver needs this address: `link rx now <mac>` */
        printf("[link] camera: IPRO NOW on channel %u, mac %s, waiting for the receiver\r\n",
               (unsigned)link_now_channel(), link_mac_str(mac, m));
    } else if (lan) {
        printf("[link] camera on %s, sending to %s:%u\r\n", link_ip_str(link_wifi_ip(), ipa),
               link_ip_str(peer_ip, ipb), (unsigned)LINK_PORT);
    } else {
        vTaskDelay(pdMS_TO_TICKS(500)); /* the AP's address is set right after it starts */
        printf("[link] camera: soft-AP %s on %s, waiting for the receiver\r\n", LINK_AP_SSID,
               link_ip_str(link_wifi_ip(), ipa));
    }
    return link_cam_start(mode, peer_ip);
}

/* Station only, no stream: joins the camera's soft-AP (or the LAN) so the link can be measured with
 * rw_iperf. */
static int join_only(bool lan)
{
    char ipa[16];
    int rc;

    if (!take_role(ROLE_JOIN)) {
        return -1;
    }
    rc = link_wifi_init(10000);
    if (rc == 0) {
        rc = lan ? link_wifi_sta_connect(LINK_LAN_SSID, LINK_LAN_PSK, 30000)
                 : link_wifi_sta_connect_static(LINK_AP_SSID, LINK_AP_PSK, inet_addr(LINK_RX_IP), 30000);
    }
    if (rc == 0) {
        printf("[link] joined %s, ip %s (no stream; measure with rw_iperf)\r\n", lan ? "the LAN" : LINK_AP_SSID,
               link_ip_str(link_wifi_ip(), ipa));
    }
    return rc;
}

/* ---- pairing kept across power cycles (LINK_AUTO_RECONNECT) --------------------------------- */

#if LINK_AUTO_RECONNECT
/* A paired board starts its role by itself: the camera on its channel, serving only its receiver;
 * the receiver looking only for its camera, from the channel the camera was last on. */
static void start_paired(const link_pair_t *p)
{
    char m[18];

    printf("[link] paired: this board is the %s, with %s, channel %u: starting by itself "
           "(`link forget`, or BOOT held %u s, unpairs)\r\n",
           link_pair_role_name(p->role), link_mac_str(p->peer, m), (unsigned)p->channel,
           (unsigned)(LINK_FORGET_HOLD_MS / 1000u));
    link_now_set_start_channel(p->channel);
    if (p->role == LINK_PAIR_CAMERA) {
        link_now_cam_bind(p->peer);
        (void)link_app_start_tx(LINK_MODE_NOW, 0);
    } else {
        (void)link_app_start_rx(LINK_MODE_NOW, p->peer);
    }
}

/* While a role runs: BOOT held LINK_FORGET_HOLD_MS forgets the pairing and restarts the board, which
 * then waits at the start screen. The restart waits for BOOT to be released: it is also the download
 * strap, and held through a reset the board would stay in the ROM download mode. */
static void watch_forget(void)
{
    uint32_t down_ms = 0;
    evk_key_t key;

    for (;;) {
        (void)evk_key_get_event(&key, 100); /* nothing else uses the keys now; this also paces the loop */
        if (!evk_key_is_down(EVK_KEY_BOOT)) {
            down_ms = 0;
            continue;
        }
        if (down_ms == 0u) {
            down_ms = link_now_ms() | 1u;
            continue;
        }
        if (link_now_ms() - down_ms < LINK_FORGET_HOLD_MS) {
            continue;
        }
        printf("[link] BOOT held: pairing %s; release BOOT to restart\r\n",
               link_pair_forget() == 0 ? "forgotten" : "NOT forgotten (flash error)");
        while (evk_key_is_down(EVK_KEY_BOOT)) {
            vTaskDelay(pdMS_TO_TICKS(50));
        }
        vTaskDelay(pdMS_TO_TICKS(200));
        hal_reboot();
    }
}
#endif

/* ---- start screen and keys ------------------------------------------------------------------ */

static void ui_task(void *arg)
{
    evk_key_t key;

    (void)arg;
    if (evk_begin() != 0) {
        printf("[link] board start failed\r\n");
        vTaskDelete(NULL);
        return;
    }
#if LINK_AUTO_RECONNECT
    {
        link_pair_t pair;
        if (link_pair_load(&pair)) {
            start_paired(&pair);
        }
    }
#endif
    link_mode_t mode = LINK_BOOT_NOW ? LINK_MODE_NOW : LINK_MODE_AP;
    uint8_t cam_mac[6];
    const uint8_t *cam = NULL; /* receiver on IPRO NOW: pair with the nearest camera */
#ifdef LINK_NOW_CAM_MAC
    if (link_mac_parse(LINK_NOW_CAM_MAC, cam_mac) == 0) {
        cam = cam_mac; /* only this camera */
    }
#else
    (void)cam_mac;
#endif

    if (s_role == ROLE_NONE) {
        link_screen(mode == LINK_MODE_NOW ? "IPRO6M IMAGE LINK (NOW)" : "IPRO6M IMAGE LINK", "BOOT SHORT: RECEIVER",
                    "BOOT HOLD: CAMERA",
                    mode == LINK_MODE_NOW ? "OR `link rx now` / `link tx now`" : "OR `link rx` / `link tx`");
    }
    while (s_role == ROLE_NONE) {
        evk_key_event_t ev = evk_key_get_event(&key, 200);
        if (ev == EVK_KEY_EV_NONE || key != EVK_KEY_BOOT) {
            continue;
        }
        if (ev == EVK_KEY_EV_SHORT) {
            (void)link_app_start_rx(mode, cam);
        } else {
            (void)link_app_start_tx(mode, 0);
        }
    }
#if LINK_AUTO_RECONNECT
    watch_forget();
#endif
    vTaskDelete(NULL);
}

void link_app_init(void)
{
    (void)xTaskCreate(ui_task, "link_ui", 1024, NULL, LINK_ROLE_PRIORITY, NULL);
}

/* ---- shell ---------------------------------------------------------------------------------- */

#ifdef CONFIG_SHELL
static void print_stat(void)
{
    const link_stat_t *st = &g_link_stat;
    char ipa[16];

    printf("role %s, ip %s, frames %lu, avg %lu B, max %lu B, errors %lu (last %d), skipped %lu, not sent %lu, "
           "queue waits %lu ms (errno %d), Wi-Fi drops %lu\r\n",
           s_role == ROLE_RX ? "receiver" : (s_role == ROLE_TX ? "camera" : (s_role == ROLE_JOIN ? "joined" : "none")),
           link_ip_str(link_wifi_ip(), ipa), (unsigned long)st->frames,
           (unsigned long)(st->frames ? st->bytes / st->frames : 0u), (unsigned long)st->max_len,
           (unsigned long)st->errors, st->last_err, (unsigned long)st->skipped, (unsigned long)st->not_sent,
           (unsigned long)st->wait_ms, st->last_errno, (unsigned long)link_wifi_disconnects());
    if (st->frames != 0 && s_role == ROLE_TX) {
        printf("per frame: encode %lu us (max %lu), send %lu us\r\n", (unsigned long)(st->work_us / st->frames),
               (unsigned long)st->work_max_us, (unsigned long)(st->send_us / st->frames));
    } else if (st->frames != 0) {
        printf("per frame: decode + panel %lu us (max %lu), first datagram -> on screen %lu us (max %lu); "
               "skipped stale %lu\r\n",
               (unsigned long)(st->work_us / st->frames), (unsigned long)st->work_max_us,
               (unsigned long)(st->age_us / st->frames), (unsigned long)st->age_max_us, (unsigned long)st->stale);
    }
    if (st->rx != NULL) {
        printf("rx: packets %lu, frames %lu, lost %lu, late %lu, dup %lu, bad %lu, resyncs %lu\r\n",
               (unsigned long)st->rx->packets, (unsigned long)st->rx->frames, (unsigned long)st->rx->dropped,
               (unsigned long)st->rx->late, (unsigned long)st->rx->dup, (unsigned long)st->rx->bad,
               (unsigned long)st->rx->resyncs);
    }
}

static int cmd_link(int argc, char **argv)
{
    const char *sub = argc > 1 ? argv[1] : "stat";
    bool lan = argc > 2 && strcmp(argv[2], "lan") == 0, now = argc > 2 && strcmp(argv[2], "now") == 0;
    link_mode_t mode = now ? LINK_MODE_NOW : (lan ? LINK_MODE_LAN : LINK_MODE_AP);
    int rc = 0;

    if (strcmp(sub, "rx") == 0) {
        uint8_t cam[6] = { 0 };
        if (now && argc > 3 && link_mac_parse(argv[3], cam) != 0) {
            printf("usage: link rx now [camera mac aa:bb:cc:dd:ee:ff] (none: pair with the nearest camera)\r\n");
            return -1;
        }
        rc = link_app_start_rx(mode, now && argc <= 3 ? NULL : cam);
    } else if (strcmp(sub, "tx") == 0) {
        uint32_t ip = lan && argc > 3 ? inet_addr(argv[3]) : 0;
        if (lan && (ip == 0 || ip == 0xFFFFFFFFu)) {
            printf("usage: link tx lan <receiver ip>\r\n");
            return -1;
        }
        rc = link_app_start_tx(mode, ip);
    } else if (strcmp(sub, "join") == 0) {
        if (now) {
            printf("link join: soft-AP or LAN only\r\n");
            return -1;
        }
        rc = join_only(lan);
    } else if (strcmp(sub, "q") == 0 && argc > 2) {
        int q = atoi(argv[2]);
        g_link_quality = (uint8_t)(q < 1 ? 1 : (q > 100 ? 100 : q));
        printf("quality %u\r\n", g_link_quality);
    } else if (strcmp(sub, "preview") == 0 && argc > 2) {
        g_link_preview = atoi(argv[2]) != 0;
    } else if (strcmp(sub, "flip") == 0 && argc > 2) {
        bool on = atoi(argv[2]) != 0;
        if (s_role == ROLE_RX) {
            g_link_lcd_rotate = on; /* this LCD only, all of it; the screen task turns it between frames */
            printf("receiver LCD: %s\r\n", on ? "turned round (180 degrees)" : "the normal way round");
        } else {
            link_set_vflip(on); /* at the source: the camera's LCD and the receiver's */
            printf("camera: picture %s on both LCDs\r\n", on ? "bottom-up" : "top-down");
        }
    } else if (strcmp(sub, "bw") == 0 && argc > 2) {
        int mhz = atoi(argv[2]), off = argc > 3 ? atoi(argv[3]) : LINK_TXOFF_KEEP;
        if ((mhz != 20 && mhz != 10 && mhz != 5) || (off != LINK_TXOFF_KEEP && (off < -48 || off > 24))) {
            printf("usage: link bw <20|10|5> [TX step of 10/5 MHz in quarter dB, -48..24; default -12 / -24]\r\n");
            return -1;
        }
        if (s_role != ROLE_TX) {
            printf("link bw: on the camera (over IPRO NOW): it changes the receiver, then itself\r\n");
            return -1;
        }
        link_now_cam_request_bw((uint8_t)mhz, (int8_t)off);
    } else if (strcmp(sub, "stat") == 0) {
        print_stat();
#if LINK_AUTO_RECONNECT
    } else if (strcmp(sub, "pair") == 0) {
        link_pair_t p;
        char m[18];
        if (link_pair_load(&p)) {
            printf("paired: this board is the %s, with %s, channel %u\r\n", link_pair_role_name(p.role),
                   link_mac_str(p.peer, m), (unsigned)p.channel);
        } else {
            printf("not paired\r\n");
        }
    } else if (strcmp(sub, "forget") == 0) {
        rc = link_pair_forget();
        link_now_cam_bind(NULL); /* a camera takes any receiver again */
        printf(rc == 0 ? "pairing forgotten: after a reset this board waits for BOOT or `link rx|tx`\r\n"
                       : "pairing NOT forgotten (flash error)\r\n");
#endif
    } else {
        printf("usage: link rx [lan | now [camera mac]] | tx [lan <receiver ip> | now] | join [lan] | q <1-100> | "
               "preview <0|1> | flip <0|1> | bw <20|10|5> [qdB] | stat | pair | forget\r\n");
        return -1;
    }
    if (rc != 0) {
        printf("link %s: %d%s\r\n", sub, rc, rc == -1 ? " (a role is already running: reset to change)" : "");
    }
    return rc;
}

SHELL_CMD_EXPORT_ALIAS(cmd_link, link, IPRO6M image link: link rx [lan | now [mac]] | tx [lan <ip> | now] | join [lan] | q <n> | preview <0|1> | flip <0|1> | stat | pair | forget);
#endif
