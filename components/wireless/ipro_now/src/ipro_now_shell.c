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
 * @file ipro_now_shell.c
 * @brief `inow` shell command: bring IPRO NOW up and measure it between two boards
 *        (CONFIG_IPRO_NOW_SHELL).
 *
 *   inow init [ch|0] [rate] [inflight] [auto|high|low] [20|10|5]   start (Wi-Fi running, unconnected)
 *   inow deinit
 *   inow mac                                             this board's address
 *   inow peer add|del <aa:bb:cc:dd:ee:ff> | inow peers
 *   inow send <mac> <n> [len]    n test frames of len bytes (default 1400); prints the rate reached
 *   inow stat | inow clear       link counters, and what arrived of the test frames
 *   inow chan <ch> | inow survey [dwell_ms] | inow rate <6m..54m|mcs0..mcs7> | inow gain auto|high|low
 *   inow bw <20|10|5>             channel width in MHz (both ends must match)
 *   inow txoff <10|5> [qdB]       digital TX gain step at that width (default -12 / -24)
 *   inow seek <mac> [timeout_ms]   find the channel the peer is on and move there
 *
 * The receiving board counts test frames by the number at their start and reports runs it missed.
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

#include "shell.h"

#include "ipro_now.h"
#include "ipro_now_frame.h"

#define TEST_MAGIC 0x54534554u /* "TEST" */

/* The application starts Wi-Fi its own way; override this to have `inow init` do it. */
__attribute__((weak)) int ipro_now_shell_wifi_start(void)
{
    return 0;
}

static struct {
    volatile uint32_t frames, bytes, lost, reorder, last_seq, bad_len, first_ms, last_ms;
    volatile int32_t rssi_sum;
    volatile bool any;
} s_rx;

static struct {
    volatile uint32_t acked, failed;
} s_tx;

static volatile bool s_busy;

static uint32_t ms(void)
{
    return (uint32_t)(xTaskGetTickCount() * portTICK_PERIOD_MS);
}

static void on_recv(const ipro_now_recv_info_t *info, const uint8_t *data, size_t len, void *arg)
{
    uint32_t magic, seq, sent_len;

    (void)arg;
    if (len < 12u) {
        return;
    }
    memcpy(&magic, data, 4);
    memcpy(&seq, data + 4, 4);
    memcpy(&sent_len, data + 8, 4);
    if (magic != TEST_MAGIC) {
        return;
    }
    if (sent_len != len) {
        s_rx.bad_len++;
    }
    if (!s_rx.any) {
        s_rx.any = true;
        s_rx.first_ms = ms();
    } else if (seq > s_rx.last_seq) {
        s_rx.lost += seq - s_rx.last_seq - 1u;
    } else {
        s_rx.reorder++;
    }
    s_rx.last_seq = seq;
    s_rx.last_ms = ms();
    s_rx.frames++;
    s_rx.bytes += (uint32_t)len;
    s_rx.rssi_sum += info->rssi;
}

static void on_sent(const uint8_t dst[6], bool acked, void *arg)
{
    (void)dst;
    (void)arg;
    if (acked) {
        s_tx.acked++;
    } else {
        s_tx.failed++;
    }
}

typedef struct {
    uint8_t dst[6];
    uint32_t n, len, gap_ms;
} send_job_t;

static void send_task(void *arg)
{
    static uint8_t buf[IPRO_NOW_MAX_DATA_LEN] __attribute__((aligned(4)));
    send_job_t job = *(send_job_t *)arg;
    uint32_t t0, dt, ok = 0, timeouts = 0, errs = 0, ack0 = s_tx.acked, fail0 = s_tx.failed, magic = TEST_MAGIC;
    ipro_now_stats_t st;

    vPortFree(arg);
    for (uint32_t i = 12; i < job.len; i++) {
        buf[i] = (uint8_t)(i * 7u);
    }
    memcpy(buf, &magic, 4);
    memcpy(buf + 8, &job.len, 4);
    t0 = ms();
    for (uint32_t seq = 1; seq <= job.n; seq++) {
        int rc;
        memcpy(buf + 4, &seq, 4);
        if (job.gap_ms != 0u && seq > 1u) {
            vTaskDelay(pdMS_TO_TICKS(job.gap_ms));
        }
        rc = ipro_now_send(job.dst, buf, job.len, 500);
        if (rc == IPRO_NOW_OK) {
            ok++;
        } else if (rc == IPRO_NOW_ERR_TIMEOUT) {
            timeouts++;
        } else {
            errs++;
            vTaskDelay(1);
        }
    }
    /* the last confirmations */
    while (s_tx.acked - ack0 + s_tx.failed - fail0 < ok && ms() - t0 < (job.n * (10u + job.gap_ms) + 5000u)) {
        vTaskDelay(1);
    }
    dt = ms() - t0;
    ipro_now_get_stats(&st);
    printf("inow send: %lu of %lu frames of %lu B in %lu ms: %lu frames/s, %lu kbit/s; acked %lu, not acked %lu, "
           "refused %lu, slot timeouts %lu; channel %u %u MHz gain rung %u\r\n",
           (unsigned long)ok, (unsigned long)job.n, (unsigned long)job.len, (unsigned long)dt,
           (unsigned long)(dt ? (uint64_t)ok * 1000u / dt : 0u),
           (unsigned long)(dt ? (uint64_t)ok * job.len * 8u / dt : 0u), (unsigned long)(s_tx.acked - ack0),
           (unsigned long)(s_tx.failed - fail0), (unsigned long)errs, (unsigned long)timeouts, st.channel,
           st.bandwidth_mhz, st.gain_state);
    s_busy = false;
    vTaskDelete(NULL);
}

static void print_stat(void)
{
    ipro_now_stats_t st;
    uint32_t dt = s_rx.last_ms - s_rx.first_ms;

    ipro_now_get_stats(&st);
    printf("inow stat: channel %u %u MHz gain rung %u | tx %lu frames %lu B, acked %lu, not acked %lu, refused %lu, "
           "broadcast %lu | rx %lu frames %lu B, broadcast %lu, dups %lu, filtered %lu, hellos %lu | roc %lu, "
           "roc errors %lu\r\n",
           st.channel, st.bandwidth_mhz, st.gain_state, (unsigned long)st.tx_frames, (unsigned long)st.tx_bytes,
           (unsigned long)st.tx_acked, (unsigned long)st.tx_failed, (unsigned long)st.tx_errors,
           (unsigned long)st.tx_broadcasts, (unsigned long)st.rx_frames, (unsigned long)st.rx_bytes,
           (unsigned long)st.rx_broadcasts, (unsigned long)st.rx_dups, (unsigned long)st.rx_filtered,
           (unsigned long)st.rx_hellos, (unsigned long)st.roc_rearms, (unsigned long)st.roc_errors);
    printf("inow test rx: %lu frames, %lu B, lost %lu, reordered %lu, wrong length %lu, last seq %lu, over %lu ms "
           "= %lu kbit/s, RSSI avg %ld dBm\r\n",
           (unsigned long)s_rx.frames, (unsigned long)s_rx.bytes, (unsigned long)s_rx.lost,
           (unsigned long)s_rx.reorder, (unsigned long)s_rx.bad_len, (unsigned long)s_rx.last_seq,
           (unsigned long)dt, (unsigned long)(dt ? (uint64_t)s_rx.bytes * 8u / dt : 0u),
           (long)(s_rx.frames ? s_rx.rssi_sum / (int32_t)s_rx.frames : 0));
}

static int parse_gain(const char *s, ipro_now_gain_t *g)
{
    if (strcmp(s, "auto") == 0) {
        *g = IPRO_NOW_GAIN_AUTO;
    } else if (strcmp(s, "high") == 0) {
        *g = IPRO_NOW_GAIN_HIGH;
    } else if (strcmp(s, "low") == 0) {
        *g = IPRO_NOW_GAIN_LOW;
    } else {
        return -1;
    }
    return 0;
}

static int cmd_init(int argc, char **argv)
{
    ipro_now_config_t cfg = IPRO_NOW_CONFIG_DEFAULT();
    uint8_t mac[6];
    int rc;

    if (argc > 2) {
        cfg.channel = (uint8_t)atoi(argv[2]);
    }
    if (argc > 3 && !inow_rate_parse(argv[3], &cfg.rate)) {
        printf("inow: rate 6m..54m or mcs0..mcs7\r\n");
        return -1;
    }
    if (argc > 4) {
        cfg.max_inflight = (uint8_t)atoi(argv[4]);
    }
    if (argc > 5 && parse_gain(argv[5], &cfg.gain) != 0) {
        printf("inow: gain auto, high or low\r\n");
        return -1;
    }
    if (argc > 6 && !inow_bw_parse(argv[6], &cfg.bandwidth)) {
        printf("inow: bandwidth 20, 10 or 5 (MHz)\r\n");
        return -1;
    }
    rc = ipro_now_shell_wifi_start();
    if (rc != 0) {
        printf("inow: Wi-Fi start failed (%d)\r\n", rc);
        return rc;
    }
    (void)ipro_now_register_recv_cb(on_recv, NULL);
    (void)ipro_now_register_send_cb(on_sent, NULL);
    rc = ipro_now_init(&cfg);
    if (rc != IPRO_NOW_OK) {
        printf("inow: init failed (%d)\r\n", rc);
        return rc;
    }
    (void)ipro_now_get_mac(mac);
    printf("inow: up on channel %d, %u MHz, rate %s, mac %02x:%02x:%02x:%02x:%02x:%02x\r\n", ipro_now_get_channel(),
           (unsigned)inow_bw_mhz(cfg.bandwidth), inow_rate_name(cfg.rate), mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
    return 0;
}

static int cmd_send(int argc, char **argv)
{
    send_job_t *job;

    if (s_busy) {
        printf("inow: a send is still running\r\n");
        return -1;
    }
    job = pvPortMalloc(sizeof(*job));
    if (job == NULL) {
        return -1;
    }
    job->n = (uint32_t)strtoul(argv[3], NULL, 0);
    job->len = argc > 4 ? (uint32_t)strtoul(argv[4], NULL, 0) : 1400u;
    job->gap_ms = argc > 5 ? (uint32_t)strtoul(argv[5], NULL, 0) : 0u;
    if (!inow_mac_parse(argv[2], job->dst) || job->len < 12u || job->len > IPRO_NOW_MAX_DATA_LEN) {
        printf("inow: send <aa:bb:cc:dd:ee:ff> <n> [len 12..%u] [gap ms]\r\n", (unsigned)IPRO_NOW_MAX_DATA_LEN);
        vPortFree(job);
        return -1;
    }
    s_busy = true;
    if (xTaskCreate(send_task, "inow_tx", 768, job, 9, NULL) != pdPASS) {
        s_busy = false;
        vPortFree(job);
        return -1;
    }
    return 0;
}

static void print_peer(const uint8_t m[6])
{
    ipro_now_peer_info_t pi;

    if (ipro_now_get_peer_info(m, &pi) == IPRO_NOW_OK) {
        printf("  %02x:%02x:%02x:%02x:%02x:%02x rssi %d dBm, %lu frames heard, last %lu ms ago, says channel %u\r\n",
               m[0], m[1], m[2], m[3], m[4], m[5], pi.rssi, (unsigned long)pi.rx_frames,
               (unsigned long)(pi.rx_frames ? ms() - pi.last_rx_ms : 0u), (unsigned)pi.channel);
    }
}

static uint8_t s_peers[IPRO_NOW_MAX_PEERS][6];
static unsigned s_npeers;

static int cmd_peer(int argc, char **argv)
{
    uint8_t m[6];
    int rc;

    if (argc < 4 || !inow_mac_parse(argv[3], m)) {
        printf("inow: peer add|del <aa:bb:cc:dd:ee:ff>\r\n");
        return -1;
    }
    if (strcmp(argv[2], "add") == 0) {
        rc = ipro_now_add_peer(m);
        if (rc == IPRO_NOW_OK && s_npeers < IPRO_NOW_MAX_PEERS) {
            memcpy(s_peers[s_npeers++], m, 6);
        }
    } else {
        rc = ipro_now_del_peer(m);
        for (unsigned i = 0; rc == IPRO_NOW_OK && i < s_npeers; i++) {
            if (memcmp(s_peers[i], m, 6) == 0) {
                memmove(s_peers[i], s_peers[i + 1], (s_npeers - i - 1u) * 6u);
                s_npeers--;
                break;
            }
        }
    }
    printf("inow: peer %s %s (%d)\r\n", argv[2], argv[3], rc);
    return rc;
}

static int cmd_survey(int argc, char **argv)
{
    uint8_t busy[IPRO_NOW_SURVEY_CHANNELS];
    int rc = ipro_now_survey(busy, (uint16_t)(argc > 2 ? atoi(argv[2]) : 300));

    if (rc != IPRO_NOW_OK) {
        printf("inow: survey failed (%d)\r\n", rc);
        return rc;
    }
    printf("inow survey busy %%:");
    for (unsigned i = 0; i < IPRO_NOW_SURVEY_CHANNELS; i++) {
        printf(" ch%u %u", i + 1u, busy[i]);
    }
    printf(" -> least busy ch%u\r\n", inow_pick_channel(busy));
    return 0;
}

static int cmd_inow(int argc, char **argv)
{
    const char *sub = argc > 1 ? argv[1] : "stat";
    ipro_now_rate_t rate;
    ipro_now_gain_t gain;

    if (strcmp(sub, "init") == 0) {
        return cmd_init(argc, argv);
    }
    if (strcmp(sub, "deinit") == 0) {
        s_npeers = 0;
        return ipro_now_deinit();
    }
    if (strcmp(sub, "mac") == 0) {
        uint8_t m[6];
        if (ipro_now_get_mac(m) == IPRO_NOW_OK) {
            printf("inow mac %02x:%02x:%02x:%02x:%02x:%02x\r\n", m[0], m[1], m[2], m[3], m[4], m[5]);
        }
        return 0;
    }
    if (strcmp(sub, "peer") == 0) {
        return cmd_peer(argc, argv);
    }
    if (strcmp(sub, "peers") == 0) {
        for (unsigned i = 0; i < s_npeers; i++) {
            print_peer(s_peers[i]);
        }
        return 0;
    }
    if (strcmp(sub, "send") == 0 && argc > 3) {
        return cmd_send(argc, argv);
    }
    if (strcmp(sub, "stat") == 0) {
        print_stat();
        return 0;
    }
    if (strcmp(sub, "clear") == 0) {
        memset((void *)&s_rx, 0, sizeof(s_rx));
        ipro_now_reset_stats();
        return 0;
    }
    if (strcmp(sub, "chan") == 0 && argc > 2) {
        int rc = ipro_now_set_channel((uint8_t)atoi(argv[2]));
        printf("inow: channel %d (%d)\r\n", ipro_now_get_channel(), rc);
        return rc;
    }
    if (strcmp(sub, "survey") == 0) {
        return cmd_survey(argc, argv);
    }
    if (strcmp(sub, "seek") == 0 && argc > 2) {
        uint8_t m[6];
        uint32_t t0 = ms();
        int rc;
        if (!inow_mac_parse(argv[2], m)) {
            printf("inow: seek <aa:bb:cc:dd:ee:ff> [timeout_ms]\r\n");
            return -1;
        }
        rc = ipro_now_seek(m, argc > 3 ? (uint32_t)strtoul(argv[3], NULL, 0) : 5000u);
        printf("inow seek: %s %d after %lu ms\r\n", rc > 0 ? "found on channel" : "not found", rc,
               (unsigned long)(ms() - t0));
        return rc > 0 ? 0 : rc;
    }
    if (strcmp(sub, "rate") == 0 && argc > 2 && inow_rate_parse(argv[2], &rate)) {
        return ipro_now_set_rate(rate);
    }
    if (strcmp(sub, "gain") == 0 && argc > 2 && parse_gain(argv[2], &gain) == 0) {
        return ipro_now_set_gain(gain);
    }
    if (strcmp(sub, "bw") == 0 && argc > 2) {
        ipro_now_bw_t bw;
        int rc = inow_bw_parse(argv[2], &bw) ? ipro_now_set_bandwidth(bw) : IPRO_NOW_ERR_ARG;
        ipro_now_stats_t st;
        ipro_now_get_stats(&st);
        printf("inow: bandwidth %u MHz (%d)\r\n", (unsigned)st.bandwidth_mhz, rc);
        return rc;
    }
    if (strcmp(sub, "txoff") == 0 && argc > 2) {
        ipro_now_bw_t bw;
        int rc = IPRO_NOW_ERR_ARG;
        if (inow_bw_parse(argv[2], &bw)) {
            int q = argc > 3 ? atoi(argv[3]) : 0;
            rc = argc <= 3 ? IPRO_NOW_OK
                 : (q < -48 || q > 24) ? IPRO_NOW_ERR_ARG /* before the cast: 280 is not 24 */
                                       : ipro_now_set_tx_offset(bw, (int8_t)q);
            printf("inow: TX offset at %u MHz %d qdB (%d)\r\n", (unsigned)inow_bw_mhz(bw),
                   (int)ipro_now_get_tx_offset(bw), rc);
        }
        return rc;
    }
    if (strcmp(sub, "bcast") == 0 && argc > 2) {
        int rc = ipro_now_set_rx_broadcast(strcmp(argv[2], "on") == 0);
        printf("inow: broadcast reception %s (%d)\r\n", strcmp(argv[2], "on") == 0 ? "on" : "off", rc);
        return rc;
    }

    printf("usage: inow init [ch|0] [rate] [inflight] [auto|high|low] [20|10|5] | deinit | mac | peer add|del <mac> | peers |\r\n"
           "       send <mac> <n> [len] [gap ms] | stat | clear | chan <ch> | survey [ms] | seek <mac> [ms] | rate <r> |\r\n"
           "       gain <g> | bw 20|10|5 | txoff 10|5 [qdB] | bcast on|off\r\n");
    return -1;
}

SHELL_CMD_EXPORT_ALIAS(cmd_inow, inow, IPRO NOW: connectionless Wi-Fi link between boards);
