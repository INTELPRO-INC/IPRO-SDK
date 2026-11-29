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
 * @file now_probe.c
 * @brief IPRO NOW feasibility probe: raw 802.11 frames between two IPRO6M EVKs, with no AP / STA
 *        association. Both boards sit in monitor mode on one channel. One injects vendor action
 *        frames and the other counts them.
 *
 *   now mon <channel>          monitor mode on <channel> (both boards)
 *   now sta <channel>          no monitor: the unconnected station stays on <channel> (remain on
 *                              channel) and our vendor action frames come through the management
 *                              path, so unicast frames to this board are ACKed by the MAC
 *   now tx <n> <len> [<mac>]   send <n> frames of <len> bytes, broadcast or to <mac> (aa:bb:cc:dd:ee:ff)
 *   now rate <fmt> <mcs>       rate of the raw frames: fmt 0 = OFDM, mcs = HW rate index
 *                              (4 = 6 Mbps .. 11 = 54 Mbps); fmt 2 = HT, MCS 0..7
 *   now inflight <k>           frames handed to the MAC before the first confirmation (default 2)
 *   now stat | now clear       receive counters
 *
 * Needs CONFIG_WIFI_MONITOR=y (monitor mode) and the txl_frame_nocck_rate_set() hook in macsw.
 */

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <generated/autoconf.h>

#include <FreeRTOS.h>
#include <semphr.h>
#include <task.h>

#ifdef CONFIG_SHELL
#include "shell.h"
#endif

#include "fhost_api.h"
#include "wifi_mgmr_ext.h"

#include "link_common.h"
#include "link_wifi.h"

#if defined(CONFIG_SHELL) && defined(CFG_FHOST_MONITOR)

extern void txl_frame_nocck_rate_set(uint8_t format_mod, uint8_t mcs); /* macsw txl_frame.c */
extern void txl_frame_nocck_pwr_set(int16_t level);
extern uint8_t txl_frame_ofdm_max_pwr_level(void);
extern void txl_frame_timing_get(uint32_t out[7], bool reset); /* macsw txl_frame.c */
extern void txl_frame_noack_set(bool on);
extern void txl_frame_retry_get(uint32_t out[8]);                       /* macsw txl_frame.c */
extern uint32_t txl_frame_cca_busy_us(void);
extern int fhost_search_itf(char *name);                                /* fhost.c */
/* LMAC receive counters (rxl_cntrl.c): frames the MAC took correctly but from no known station
 * (our raw frames land here), and frames that failed the FCS check */
extern volatile uint32_t macsw_rxl_up_nokey, macsw_rxl_up_nosucc;
extern void fhost_rx_set_vendor_action_cb(const uint8_t oui[3], cb_fhost_rx cb, void *arg); /* fhost_rx.c */
/* remain-on-channel length. The MAC keeps it in microseconds and compares times as signed 32-bit, so
 * it must stay well under 2^31 us (35 min): a one-hour ROC ended at once and the station could not send. */
#define NOW_ROC_MS_DEFAULT 1800000u
/* declared in wifi_mgmr_ext.h only under NX_FHOST_MONITOR, which comes from macsw's rwnx_config.h */
extern int wifi_mgmr_sniffer_enable(wifi_mgmr_sniffer_item_t sniffer_item);

#define NOW_ITF        "wl1"
#define NOW_HDR_LEN    24u                     /* 802.11 management header */
#define NOW_CATEGORY   127u                    /* vendor-specific action */
#define NOW_MAX_LEN    1600u
#define NOW_MAGIC      0x574F4E49u             /* "INOW" little-endian */
static const uint8_t NOW_OUI[3] = { 0x02, 0x49, 0x50 };

/* body: category(1) OUI(3) magic(4) seq(4) payload... */
#define NOW_BODY_MIN   12u

static int s_fvif = -1;
static uint8_t s_mac[6];
static SemaphoreHandle_t s_slots;
static volatile unsigned s_inflight_max = 2u;
static volatile bool s_tx_busy; /* one send at a time: they share the frame buffer and the slots */

static struct {
    uint32_t frames, bytes, lost, reorder, last_seq;
    int32_t  rssi_sum;
    int8_t   rssi_min, rssi_max;
    uint32_t first_us, last_us;
    bool     any;
    uint32_t nokey0, nosucc0, t0_us; /* LMAC counters at `now clear` */
    uint32_t gap[6];                 /* runs of lost frames: 1, 2-3, 4-10, 11-30, 31-100, >100 */
    uint32_t gap_max;
} s_rx;

static void count_gap(uint32_t n)
{
    s_rx.gap[n == 1u ? 0 : n <= 3u ? 1 : n <= 10u ? 2 : n <= 30u ? 3 : n <= 100u ? 4 : 5]++;
    s_rx.gap_max = n > s_rx.gap_max ? n : s_rx.gap_max;
}

static struct {
    volatile uint32_t cfm, acked;
    uint32_t sent_us[64];          /* send time by seq & 63 */
    uint64_t lat_sum;              /* send -> confirmation, us */
    uint32_t lat_max, call_max_us, calls_slow;
} s_tx;

static void rx_cb(struct fhost_frame_info *info, void *arg)
{
    const uint8_t *p = info->payload;
    uint32_t seq, now;

    (void)arg;
    if (p == NULL || info->length < NOW_HDR_LEN + NOW_BODY_MIN || p[0] != 0xD0u ||
        p[NOW_HDR_LEN] != NOW_CATEGORY || memcmp(&p[NOW_HDR_LEN + 1u], NOW_OUI, 3) != 0) {
        return;
    }
    if (p[NOW_HDR_LEN + 4] != 'I' || p[NOW_HDR_LEN + 5] != 'N' || p[NOW_HDR_LEN + 6] != 'O' ||
        p[NOW_HDR_LEN + 7] != 'W') {
        return;
    }
    memcpy(&seq, &p[NOW_HDR_LEN + 8u], 4);
    now = link_now_us();
    if (!s_rx.any) {
        s_rx.any = true;
        s_rx.first_us = now;
        s_rx.rssi_min = s_rx.rssi_max = info->rssi;
    } else if (seq > s_rx.last_seq) {
        s_rx.lost += seq - s_rx.last_seq - 1u;
        if (seq - s_rx.last_seq > 1u) {
            count_gap(seq - s_rx.last_seq - 1u);
        }
    } else {
        s_rx.reorder++;
    }
    s_rx.last_seq = seq;
    s_rx.last_us = now;
    s_rx.frames++;
    s_rx.bytes += info->length;
    s_rx.rssi_sum += info->rssi;
    s_rx.rssi_min = info->rssi < s_rx.rssi_min ? info->rssi : s_rx.rssi_min;
    s_rx.rssi_max = info->rssi > s_rx.rssi_max ? info->rssi : s_rx.rssi_max;
}

static void tx_cfm(uint32_t frame_id, bool acknowledged, void *arg)
{
    uint32_t lat = link_now_us() - s_tx.sent_us[(uint32_t)(uintptr_t)arg & 63u];

    (void)frame_id;
    s_tx.lat_sum += lat;
    s_tx.lat_max = lat > s_tx.lat_max ? lat : s_tx.lat_max;
    s_tx.cfm++;
    if (acknowledged) {
        s_tx.acked++;
    }
    xSemaphoreGive(s_slots);
}

static int mon_start(int channel)
{
    wifi_mgmr_sniffer_item_t item;
    int rc;

    if (s_fvif >= 0) {
        printf("now: monitor already on\r\n");
        return 0;
    }
    rc = link_wifi_init(10000);
    if (rc != 0) {
        printf("now: Wi-Fi start failed (%d)\r\n", rc);
        return rc;
    }
    memset(&item, 0, sizeof(item));
    item.itf = NOW_ITF;
    item.prim20_freq = (uint16_t)(2407 + 5 * channel);
    item.cb = (void *)rx_cb;
    rc = wifi_mgmr_sniffer_enable(item);
    if (rc != 0) {
        printf("now: monitor failed (%d)\r\n", rc);
        return rc;
    }
    s_fvif = fhost_search_itf(NOW_ITF);
    (void)wifi_mgmr_sta_mac_get(s_mac);
    s_slots = xSemaphoreCreateCounting(16, 16);
    printf("now: monitor on channel %d (%u MHz), itf %s (vif %d), mac %02x:%02x:%02x:%02x:%02x:%02x\r\n", channel,
           (unsigned)item.prim20_freq, NOW_ITF, s_fvif, s_mac[0], s_mac[1], s_mac[2], s_mac[3], s_mac[4], s_mac[5]);
    return 0;
}

static uint16_t s_roc_freq;
static uint32_t s_roc_ms;
static volatile uint32_t s_roc_rearms, s_roc_fails;

/* Keeps the station on its channel. A new remain-on-channel is refused while one is running, so
 * wait until just before the current one ends and then retry every 10 ms until it is taken: the
 * station is off its channel for at most about that long once per ROC. */
static void roc_task(void *arg)
{
    (void)arg;
    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(s_roc_ms - 20u));
        for (uint32_t tries = 0; tries < 200u; tries++) {
            if (wifi_mgmr_remain_on_channel(NOW_ITF, s_roc_freq, s_roc_ms) == 0) {
                s_roc_rearms++;
                break;
            }
            s_roc_fails++;
            vTaskDelay(pdMS_TO_TICKS(10));
        }
    }
}

static int sta_start(int channel, uint32_t roc_ms)
{
    uint16_t freq = (uint16_t)(2407 + 5 * channel);
    int rc;

    if (s_fvif >= 0) {
        printf("now: already started\r\n");
        return 0;
    }
    rc = link_wifi_init(10000);
    if (rc != 0) {
        printf("now: Wi-Fi start failed (%d)\r\n", rc);
        return rc;
    }
    fhost_rx_set_vendor_action_cb(NOW_OUI, rx_cb, NULL);
    rc = wifi_mgmr_remain_on_channel(NOW_ITF, freq, roc_ms);
    if (rc != 0) {
        printf("now: remain on channel failed (%d)\r\n", rc);
        return rc;
    }
    s_fvif = fhost_search_itf(NOW_ITF);
    (void)wifi_mgmr_sta_mac_get(s_mac);
    s_slots = xSemaphoreCreateCounting(16, 16);
    s_roc_freq = freq;
    s_roc_ms = roc_ms < 5000u ? 5000u : roc_ms;
    (void)xTaskCreate(roc_task, "now_roc", 512, NULL, LINK_ROLE_PRIORITY + 1, NULL);
    printf("now: station on channel %d (%u MHz) for %lu s, itf %s (vif %d), mac %02x:%02x:%02x:%02x:%02x:%02x\r\n",
           channel, (unsigned)freq, (unsigned long)(roc_ms / 1000u), NOW_ITF, s_fvif, s_mac[0], s_mac[1],
           s_mac[2], s_mac[3], s_mac[4], s_mac[5]);
    return 0;
}

/* Use an interface that is already up (a connected station "wl1" or the soft-AP "wl2"): no
 * monitor, no remain-on-channel; the radio stays on that interface's own operating channel. */
static int attach(char *itf)
{
    if (s_fvif >= 0) {
        printf("now: already started\r\n");
        return 0;
    }
    s_fvif = fhost_search_itf(itf);
    if (s_fvif < 0) {
        printf("now: no interface %s\r\n", itf);
        return -1;
    }
    fhost_rx_set_vendor_action_cb(NOW_OUI, rx_cb, NULL);
    if (wifi_mgmr_sta_mac_get(s_mac) != 0 || strcmp(itf, "wl2") == 0) {
        (void)wifi_mgmr_ap_mac_get(s_mac);
    }
    s_slots = xSemaphoreCreateCounting(16, 16);
    printf("now: attached to %s (vif %d), mac %02x:%02x:%02x:%02x:%02x:%02x\r\n", itf, s_fvif, s_mac[0], s_mac[1],
           s_mac[2], s_mac[3], s_mac[4], s_mac[5]);
    return 0;
}

typedef struct {
    uint32_t n, len;
    uint8_t  dst[6];
} tx_job_t;

static void tx_task(void *arg)
{
    static uint8_t frame[NOW_MAX_LEN] __attribute__((aligned(4)));
    tx_job_t job = *(tx_job_t *)arg;
    uint32_t sent = 0, errs = 0, waits = 0, t0, dt, cca0, cca, cfm0 = s_tx.cfm, ack0 = s_tx.acked;
    unsigned tokens = s_inflight_max;

    vPortFree(arg);
    memset(frame, 0, sizeof(frame));
    frame[0] = 0xD0; /* action */
    memcpy(&frame[4], job.dst, 6);
    memcpy(&frame[10], s_mac, 6);
    memcpy(&frame[16], s_mac, 6);
    frame[NOW_HDR_LEN] = NOW_CATEGORY;
    memcpy(&frame[NOW_HDR_LEN + 1u], NOW_OUI, 3);
    memcpy(&frame[NOW_HDR_LEN + 4u], "INOW", 4);
    for (uint32_t i = NOW_HDR_LEN + NOW_BODY_MIN; i < job.len; i++) {
        frame[i] = (uint8_t)(i * 7u);
    }
    /* only s_inflight_max of the 16 slots may be out at once */
    for (unsigned i = 0; i < 16u - tokens; i++) {
        (void)xSemaphoreTake(s_slots, 0);
    }
    s_tx.lat_sum = 0;
    s_tx.lat_max = s_tx.call_max_us = s_tx.calls_slow = 0;
    {
        uint32_t discard[7];
        txl_frame_timing_get(discard, true);
    }
    t0 = link_now_us();
    cca0 = txl_frame_cca_busy_us();
    for (uint32_t seq = 1; seq <= job.n; seq++) {
        if (xSemaphoreTake(s_slots, pdMS_TO_TICKS(200)) != pdTRUE) {
            waits++;
            continue;
        }
        memcpy(&frame[NOW_HDR_LEN + 8u], &seq, 4);
        uint32_t c0 = link_now_us(), call;
        s_tx.sent_us[seq & 63u] = c0;
        uint32_t id = fhost_send_80211_frame(s_fvif, frame, job.len, 1, tx_cfm, (void *)(uintptr_t)seq);
        call = link_now_us() - c0;
        s_tx.call_max_us = call > s_tx.call_max_us ? call : s_tx.call_max_us;
        s_tx.calls_slow += call > 20000u;
        if (id <= 3u) {
            errs++;
            xSemaphoreGive(s_slots);
            vTaskDelay(1);
            continue;
        }
        sent++;
    }
    while (s_tx.cfm - cfm0 < sent && link_now_us() - t0 < 5000000u) {
        vTaskDelay(1);
    }
    dt = link_now_us() - t0;
    cca = txl_frame_cca_busy_us() - cca0;
    printf("now tx: %lu of %lu frames of %lu B in %lu ms: %lu frames/s, %lu kbit/s; confirmed %lu, acked %lu, "
           "send errors %lu, slot timeouts %lu (in flight %u)\r\n",
           (unsigned long)sent, (unsigned long)job.n, (unsigned long)job.len, (unsigned long)(dt / 1000u),
           (unsigned long)(dt ? (uint64_t)sent * 1000000u / dt : 0u),
           (unsigned long)(dt ? (uint64_t)sent * job.len * 8u * 1000u / dt : 0u),
           (unsigned long)(s_tx.cfm - cfm0), (unsigned long)(s_tx.acked - ack0), (unsigned long)errs,
           (unsigned long)waits, tokens);
    printf("now tx timing: send -> confirmation avg %lu us max %lu us; send call max %lu us, %lu calls over 20 ms\r\n",
           (unsigned long)(s_tx.cfm - cfm0 ? s_tx.lat_sum / (s_tx.cfm - cfm0) : 0u), (unsigned long)s_tx.lat_max,
           (unsigned long)s_tx.call_max_us, (unsigned long)s_tx.calls_slow);
    {
        uint32_t t[7], r[8];
        txl_frame_timing_get(t, false);
        txl_frame_retry_get(r);
        printf("now lmac: %lu frames: push->tx done avg %lu max %lu us; tx done->cfm event avg %lu max %lu us; "
               "cfm callback avg %lu max %lu us; retries sum %lu max %lu [0:%lu 1:%lu 2:%lu 3-6:%lu 7+:%lu] "
               "limit %lu; cca busy %lu ms of %lu ms\r\n",
               (unsigned long)t[0], (unsigned long)t[1], (unsigned long)t[2], (unsigned long)t[3],
               (unsigned long)t[4], (unsigned long)t[5], (unsigned long)t[6], (unsigned long)r[0],
               (unsigned long)r[1], (unsigned long)r[2], (unsigned long)r[3], (unsigned long)r[4],
               (unsigned long)r[5], (unsigned long)r[6], (unsigned long)r[7], (unsigned long)(cca / 1000u),
               (unsigned long)(dt / 1000u));
    }
    /* hand back the slots held out of play */
    for (unsigned i = 0; i < 16u - tokens; i++) {
        xSemaphoreGive(s_slots);
    }
    s_tx_busy = false;
    vTaskDelete(NULL);
}

static bool parse_mac(const char *s, uint8_t out[6])
{
    unsigned v[6];

    if (sscanf(s, "%x:%x:%x:%x:%x:%x", &v[0], &v[1], &v[2], &v[3], &v[4], &v[5]) != 6) {
        return false;
    }
    for (int i = 0; i < 6; i++) {
        out[i] = (uint8_t)v[i];
    }
    return true;
}

static void print_rx(void)
{
    uint32_t dt = s_rx.last_us - s_rx.first_us;

    printf("now roc: re-armed %lu, failed %lu\r\n", (unsigned long)s_roc_rearms, (unsigned long)s_roc_fails);
    printf("now mac: since clear %lu ms: nokey (taken OK, unknown sender) +%lu, nosucc (FCS fail) +%lu\r\n",
           (unsigned long)((link_now_us() - s_rx.t0_us) / 1000u), (unsigned long)(macsw_rxl_up_nokey - s_rx.nokey0),
           (unsigned long)(macsw_rxl_up_nosucc - s_rx.nosucc0));
    printf("now gaps (runs of lost frames): 1:%lu 2-3:%lu 4-10:%lu 11-30:%lu 31-100:%lu >100:%lu, longest %lu\r\n",
           (unsigned long)s_rx.gap[0], (unsigned long)s_rx.gap[1], (unsigned long)s_rx.gap[2],
           (unsigned long)s_rx.gap[3], (unsigned long)s_rx.gap[4], (unsigned long)s_rx.gap[5],
           (unsigned long)s_rx.gap_max);
    printf("now rx: %lu frames, %lu B, lost %lu, reordered %lu, last seq %lu, over %lu ms = %lu frames/s, "
           "%lu kbit/s; RSSI avg %ld min %d max %d dBm\r\n",
           (unsigned long)s_rx.frames, (unsigned long)s_rx.bytes, (unsigned long)s_rx.lost,
           (unsigned long)s_rx.reorder, (unsigned long)s_rx.last_seq, (unsigned long)(dt / 1000u),
           (unsigned long)(dt ? (uint64_t)s_rx.frames * 1000000u / dt : 0u),
           (unsigned long)(dt ? (uint64_t)s_rx.bytes * 8u * 1000u / dt : 0u),
           (long)(s_rx.frames ? s_rx.rssi_sum / (int32_t)s_rx.frames : 0), s_rx.rssi_min, s_rx.rssi_max);
}

/* Receive-side counters kept by rxl_cntrl.c / fhost_rx.c (no shell command of their own): raw values,
 * read before and after a run and diffed on the host. */
extern volatile uint32_t macsw_rxl_total, macsw_rxl_upload, macsw_rxl_delete, macsw_rxl_keep, macsw_rxu_drop;
extern volatile uint32_t macsw_rxl_dma_int_cnt, macsw_rxl_cntrl_evt_cnt, macsw_rxl_buf_only_fail,
    macsw_rxl_stat_only_fail, macsw_rxl_thd_hit, macsw_rxl_drained_null;
extern volatile uint32_t macsw_rxu_handle_cnt, macsw_rxu_handle_sum_us, macsw_rxu_handle_max_us,
    macsw_rxu_handle_lt10us, macsw_rxu_handle_lt50us, macsw_rxu_handle_lt200us, macsw_rxu_handle_lt1ms,
    macsw_rxu_handle_ge1ms;
extern volatile uint32_t macsw_rxbuf_hold_cnt, macsw_rxbuf_hold_sum_us, macsw_rxbuf_hold_max_us,
    macsw_rxbuf_hold_lt100us, macsw_rxbuf_hold_lt500us, macsw_rxbuf_hold_lt1ms, macsw_rxbuf_hold_lt5ms,
    macsw_rxbuf_hold_lt10ms, macsw_rxbuf_hold_lt50ms, macsw_rxbuf_hold_ge50ms;
extern volatile uint32_t g_rxbuf_pinned[2];
extern volatile uint32_t macsw_rxl_drop_too_long; /* rxl_hwdesc.c: frames over one host buffer */

static void print_rxdiag(void)
{
    printf("now rxdiag: total %lu upload %lu delete %lu keep %lu rxu_drop %lu dma_int %lu cntrl_evt %lu "
           "buf_fail %lu stat_fail %lu thd_hit %lu drained %lu\r\n",
           (unsigned long)macsw_rxl_total, (unsigned long)macsw_rxl_upload, (unsigned long)macsw_rxl_delete,
           (unsigned long)macsw_rxl_keep, (unsigned long)macsw_rxu_drop, (unsigned long)macsw_rxl_dma_int_cnt,
           (unsigned long)macsw_rxl_cntrl_evt_cnt, (unsigned long)macsw_rxl_buf_only_fail,
           (unsigned long)macsw_rxl_stat_only_fail, (unsigned long)macsw_rxl_thd_hit,
           (unsigned long)macsw_rxl_drained_null);
    printf("now rxdiag: too_long %lu\r\n", (unsigned long)macsw_rxl_drop_too_long);
    printf("now rxdiag: rxu_handle cnt %lu sum_us %lu max_us %lu <10 %lu <50 %lu <200 %lu <1ms %lu >=1ms %lu\r\n",
           (unsigned long)macsw_rxu_handle_cnt, (unsigned long)macsw_rxu_handle_sum_us,
           (unsigned long)macsw_rxu_handle_max_us, (unsigned long)macsw_rxu_handle_lt10us,
           (unsigned long)macsw_rxu_handle_lt50us, (unsigned long)macsw_rxu_handle_lt200us,
           (unsigned long)macsw_rxu_handle_lt1ms, (unsigned long)macsw_rxu_handle_ge1ms);
    printf("now rxdiag: buf_hold cnt %lu sum_us %lu max_us %lu <100 %lu <500 %lu <1ms %lu <5ms %lu <10ms %lu "
           "<50ms %lu >=50ms %lu pinned_hw %lu now %lu\r\n",
           (unsigned long)macsw_rxbuf_hold_cnt, (unsigned long)macsw_rxbuf_hold_sum_us,
           (unsigned long)macsw_rxbuf_hold_max_us, (unsigned long)macsw_rxbuf_hold_lt100us,
           (unsigned long)macsw_rxbuf_hold_lt500us, (unsigned long)macsw_rxbuf_hold_lt1ms,
           (unsigned long)macsw_rxbuf_hold_lt5ms, (unsigned long)macsw_rxbuf_hold_lt10ms,
           (unsigned long)macsw_rxbuf_hold_lt50ms, (unsigned long)macsw_rxbuf_hold_ge50ms,
           (unsigned long)g_rxbuf_pinned[0], (unsigned long)g_rxbuf_pinned[1]);
}

static int cmd_now(int argc, char **argv)
{
    const char *sub = argc > 1 ? argv[1] : "stat";

    if (strcmp(sub, "mon") == 0 && argc > 2) {
        return mon_start(atoi(argv[2]));
    }
    if (strcmp(sub, "attach") == 0 && argc > 2) {
        return attach(argv[2]);
    }
    if (strcmp(sub, "sta") == 0 && argc > 2) {
        return sta_start(atoi(argv[2]), argc > 3 ? (uint32_t)strtoul(argv[3], NULL, 0) : NOW_ROC_MS_DEFAULT);
    }
    if (strcmp(sub, "rate") == 0 && argc > 3) {
        txl_frame_nocck_rate_set((uint8_t)atoi(argv[2]), (uint8_t)atoi(argv[3]));
        printf("now: raw frame rate format %s mcs/index %s\r\n", argv[2], argv[3]);
        return 0;
    }
    if (strcmp(sub, "pwr") == 0) {
        if (argc > 2) {
            txl_frame_nocck_pwr_set((int16_t)atoi(argv[2]));
        }
        printf("now: raw frame power level %s (OFDM max level %u)\r\n", argc > 2 ? argv[2] : "max",
               (unsigned)txl_frame_ofdm_max_pwr_level());
        return 0;
    }
    if (strcmp(sub, "noack") == 0 && argc > 2) {
        txl_frame_noack_set(atoi(argv[2]) != 0);
        printf("now: unicast %s\r\n", atoi(argv[2]) ? "without ACK" : "with ACK");
        return 0;
    }
    if (strcmp(sub, "inflight") == 0 && argc > 2) {
        int k = atoi(argv[2]);
        s_inflight_max = (unsigned)(k < 1 ? 1 : (k > 16 ? 16 : k));
        printf("now: in flight %u\r\n", s_inflight_max);
        return 0;
    }
    if (strcmp(sub, "tx") == 0 && argc > 3) {
        tx_job_t *job;
        if (s_fvif < 0) {
            printf("now: `now mon <channel>` or `now sta <channel>` first\r\n");
            return -1;
        }
        if (s_tx_busy) {
            printf("now: a send is still running\r\n");
            return -1;
        }
        job = pvPortMalloc(sizeof(*job));
        if (job == NULL) {
            return -1;
        }
        job->n = (uint32_t)strtoul(argv[2], NULL, 0);
        job->len = (uint32_t)strtoul(argv[3], NULL, 0);
        memset(job->dst, 0xFF, 6);
        if (job->len < NOW_HDR_LEN + NOW_BODY_MIN || job->len > NOW_MAX_LEN ||
            (argc > 4 && !parse_mac(argv[4], job->dst))) {
            printf("now: tx <n> <len %u..%u> [aa:bb:cc:dd:ee:ff]\r\n", (unsigned)(NOW_HDR_LEN + NOW_BODY_MIN),
                   (unsigned)NOW_MAX_LEN);
            vPortFree(job);
            return -1;
        }
        s_tx_busy = true;
        if (xTaskCreate(tx_task, "now_tx", 1024, job, LINK_ROLE_PRIORITY, NULL) != pdPASS) {
            s_tx_busy = false;
            vPortFree(job);
            return -1;
        }
        return 0;
    }
    if (strcmp(sub, "clear") == 0) {
        memset(&s_rx, 0, sizeof(s_rx));
        s_rx.nokey0 = macsw_rxl_up_nokey;
        s_rx.nosucc0 = macsw_rxl_up_nosucc;
        s_rx.t0_us = link_now_us();
        return 0;
    }
    if (strcmp(sub, "stat") == 0) {
        print_rx();
        return 0;
    }
    if (strcmp(sub, "cca") == 0) {
        /* share of time the MAC saw the medium busy, with nothing of ours on the air */
        uint32_t ms = argc > 2 ? (uint32_t)strtoul(argv[2], NULL, 0) : 1000u;
        uint32_t b0 = txl_frame_cca_busy_us(), t0 = link_now_us(), b, t;
        vTaskDelay(pdMS_TO_TICKS(ms));
        b = txl_frame_cca_busy_us() - b0;
        t = link_now_us() - t0;
        printf("now cca: busy %lu ms of %lu ms (%lu %%)\r\n", (unsigned long)(b / 1000u), (unsigned long)(t / 1000u),
               (unsigned long)(t ? (uint64_t)b * 100u / t : 0u));
        return 0;
    }
    if (strcmp(sub, "rxdiag") == 0) {
        print_rxdiag();
        return 0;
    }
    printf("usage: now mon <ch> | sta <ch> | tx <n> <len> [<mac>] | rate <fmt> <mcs> | inflight <k> | stat | clear\r\n");
    return -1;
}

SHELL_CMD_EXPORT_ALIAS(cmd_now, now, IPRO NOW probe: raw 802.11 frames between two boards);

#endif /* CONFIG_SHELL && CFG_FHOST_MONITOR */

#ifdef CONFIG_IPRO_NOW_SHELL
/* `inow init` (components/wireless/ipro_now) starts Wi-Fi the way this application does. */
int ipro_now_shell_wifi_start(void)
{
    return link_wifi_init(10000);
}
#endif
