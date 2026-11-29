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
 * @file link_now.c
 * @brief The image link over IPRO NOW, camera side: its announcements, its peer from the receivers'
 *        hellos, which fragments were acknowledged. The receiver side is in link_now_rx.c. See link_now.h.
 */

#include "link_now.h"

#include <stdio.h>
#include <string.h>

#include <FreeRTOS.h>
#include <semphr.h>
#include <task.h>

#include "ipro_now.h"
#include "link_common.h"
#include "link_config.h"
#include "link_pair.h"
#include "link_proto.h"

#define LINK_NOW_CFM_GIVEUP_MS 200u /* a confirmation this late is not coming */

/* ---- camera ----------------------------------------------------------------------------------- */

static uint8_t s_hello_mac[6];  /* the board whose hello came last, written by the receive callback */
static uint32_t s_hello_ms;
static bool s_hello_seen;
static uint8_t s_peer[6];       /* the receiver that is an IPRO NOW peer now (camera task only) */
static bool s_have_peer;

static uint32_t s_hello_refused; /* hellos from another receiver while this one was served */

static uint8_t s_start_ch;      /* the stored pairing's channel, 0 = LINK_NOW_CHANNEL */
static volatile uint8_t s_bw_req_mhz; /* a width asked for by link_now_cam_request_bw(), 0 = none */
static volatile int8_t s_bw_req_off;
static volatile bool s_bound;   /* paired: only s_bound_mac is served */
static uint8_t s_bound_mac[6];

void link_now_set_start_channel(uint8_t ch)
{
    s_start_ch = ch <= 13u ? ch : 0u;
}

uint8_t link_now_start_channel(void)
{
    return s_start_ch;
}

void link_now_cam_bind(const uint8_t rx[6])
{
    taskENTER_CRITICAL();
    s_bound = rx != NULL;
    if (rx != NULL) {
        memcpy(s_bound_mac, rx, 6);
    }
    taskEXIT_CRITICAL();
}

/* Wi-Fi receive task: note who said hello; the camera task makes it the peer. First come, first
 * served: while the receiver it has keeps saying hello, another one's hellos are ignored, so no
 * receiver can take the camera from another (and two cannot take turns). */
static void cam_rx(const ipro_now_recv_info_t *info, const uint8_t *data, size_t len, void *arg)
{
    uint32_t now = link_now_ms();

    (void)arg;
    if (link_is_hello(data, len)) {
        taskENTER_CRITICAL();
        if (s_bound && memcmp(info->src, s_bound_mac, 6) != 0) {
            s_hello_refused++; /* paired with another receiver */
        } else if (!s_hello_seen || memcmp(info->src, s_hello_mac, 6) == 0 ||
                   (int32_t)(now - s_hello_ms) >= (int32_t)LINK_PEER_TIMEOUT_MS) {
            memcpy(s_hello_mac, info->src, 6);
            s_hello_ms = now;
            s_hello_seen = true;
        } else {
            s_hello_refused++;
        }
        taskEXIT_CRITICAL();
    }
}

/* ---- camera: which datagrams of a frame were acknowledged ------------------------------------- */

static SemaphoreHandle_t s_burst_done;
static uint8_t s_burst_idx[LINK_MAX_FRAGS]; /* fragment of the k-th datagram handed to the MAC */
static uint32_t s_burst_sent, s_burst_cfm, s_burst_nack;

/* Wi-Fi task: the confirmation of the oldest datagram still out */
static void cam_sent(const uint8_t dst[6], bool acked, void *arg)
{
    bool done;

    (void)arg;
    if (memcmp(dst, ipro_now_broadcast_mac, 6) == 0) {
        return; /* an announcement: not one of the frame's fragments */
    }
    taskENTER_CRITICAL();
    if (s_burst_cfm >= s_burst_sent) {
        /* nothing out: one given up on (see link_now_burst_begin()) that came after all */
        taskEXIT_CRITICAL();
        return;
    }
    if (!acked) {
        s_burst_nack |= 1u << s_burst_idx[s_burst_cfm];
    }
    s_burst_cfm++;
    done = s_burst_cfm >= s_burst_sent;
    taskEXIT_CRITICAL();
    if (done) {
        (void)xSemaphoreGive(s_burst_done);
    }
}

void link_now_burst_begin(void)
{
    uint32_t t0 = link_now_ms(), el;

    /* The last burst may have stopped waiting with confirmations still due. They come before any of
     * this burst's, so wait for them: counted here, each would be matched to the wrong fragment. One
     * that has not come in LINK_NOW_CFM_GIVEUP_MS never will (the MAC dropped it without a word). */
    while (s_burst_cfm < s_burst_sent && (el = link_now_ms() - t0) < LINK_NOW_CFM_GIVEUP_MS) {
        (void)xSemaphoreTake(s_burst_done, pdMS_TO_TICKS(LINK_NOW_CFM_GIVEUP_MS - el));
    }
    taskENTER_CRITICAL();
    s_burst_sent = 0;
    s_burst_cfm = 0;
    s_burst_nack = 0;
    taskEXIT_CRITICAL();
    (void)xSemaphoreTake(s_burst_done, 0);
}

int link_now_burst_send(const uint8_t dst[6], uint8_t idx, const uint8_t *pkt, size_t len, uint32_t timeout_ms)
{
    int rc;

    if (idx >= LINK_MAX_FRAGS || s_burst_sent >= LINK_MAX_FRAGS) {
        return IPRO_NOW_ERR_ARG;
    }
    /* noted before the send: its confirmation can come before ipro_now_send() returns */
    taskENTER_CRITICAL();
    s_burst_idx[s_burst_sent++] = idx;
    taskEXIT_CRITICAL();
    rc = link_now_send(dst, pkt, len, timeout_ms);
    if (rc != IPRO_NOW_OK) {
        taskENTER_CRITICAL();
        s_burst_sent--; /* never reached the MAC: no confirmation will come */
        taskEXIT_CRITICAL();
    }
    return rc;
}

uint32_t link_now_burst_wait(uint32_t timeout_ms)
{
    uint32_t t0 = link_now_ms(), nack, el;

    while (s_burst_cfm < s_burst_sent && (el = link_now_ms() - t0) < timeout_ms) {
        (void)xSemaphoreTake(s_burst_done, pdMS_TO_TICKS(timeout_ms - el));
    }
    taskENTER_CRITICAL();
    nack = s_burst_nack;
    for (uint32_t k = s_burst_cfm; k < s_burst_sent; k++) {
        nack |= 1u << s_burst_idx[k]; /* not confirmed in time: as good as lost */
    }
    taskEXIT_CRITICAL();
    return nack;
}

int link_now_cam_up(void)
{
    ipro_now_config_t cfg = IPRO_NOW_CONFIG_DEFAULT();
    int rc;

    if (s_burst_done == NULL && (s_burst_done = xSemaphoreCreateBinary()) == NULL) {
        return IPRO_NOW_ERR_NO_MEM;
    }
    (void)ipro_now_register_send_cb(cam_sent, NULL);
    cfg.channel = s_start_ch != 0u ? s_start_ch : LINK_NOW_CHANNEL;
    cfg.rate = LINK_NOW_RATE;
    cfg.bandwidth = LINK_NOW_BW;
    cfg.accept_any = true; /* the receivers are not known in advance: their hellos name them */
    (void)ipro_now_register_recv_cb(cam_rx, NULL);
    rc = ipro_now_init(&cfg);
    if (rc == IPRO_NOW_OK && s_bound) {
        /* paired: its IPRO NOW hellos are tracked from the start (see link_now_cam_peer()), and it gets
         * the camera's, which name the camera's channel */
        (void)ipro_now_add_peer(s_bound_mac);
    }
    return rc == IPRO_NOW_OK ? ipro_now_get_channel() : rc;
}

/* A paired camera's receiver is there while either of its hellos comes: the image link's LINK_HELLO
 * (a data frame, at the receiver's rate) or IPRO NOW's own (every 200 ms at 6 Mbps). At the edge of
 * range the second gets through when the first does not. When it does, *t is when it came. */
static bool bound_heard(uint8_t h[6], uint32_t *t, uint32_t now_ms)
{
    ipro_now_peer_info_t pi;

    if (!s_bound || ipro_now_get_peer_info(s_bound_mac, &pi) != IPRO_NOW_OK || pi.rx_frames == 0u ||
        (int32_t)(now_ms - pi.last_rx_ms) >= (int32_t)LINK_PEER_TIMEOUT_MS) {
        return false;
    }
    memcpy(h, s_bound_mac, 6);
    *t = pi.last_rx_ms;
    return true;
}

#if LINK_AUTO_RECONNECT
/* The first receiver of an unpaired camera becomes its pair: stored, and from now on the only one */
static void remember_receiver(const uint8_t rx[6])
{
    link_pair_t p = { LINK_PAIR_CAMERA, link_now_channel(), { 0 } }, was;
    char m[18];

    memcpy(p.peer, rx, 6);
    link_now_cam_bind(rx);
    if (link_pair_load(&was) && link_pair_equal(&was, &p)) {
        return; /* its paired receiver back */
    }
    /* before the write: the console can lose what is printed while the flash is busy */
    printf("[link] camera: paired with receiver %s on channel %u, kept across power cycles\r\n",
           link_mac_str(rx, m), (unsigned)p.channel);
    if (link_pair_save(&p) != 0) {
        printf("[link] camera: could not store the pairing\r\n");
    }
}
#endif

bool link_now_cam_peer(uint8_t mac[6], uint32_t now_ms)
{
    uint8_t h[6];
    uint32_t t;
    bool seen;
    char m[18];

    taskENTER_CRITICAL();
    memcpy(h, s_hello_mac, 6);
    t = s_hello_ms;
    seen = s_hello_seen;
    taskEXIT_CRITICAL();
    /* signed: a hello noted after now_ms was read is a little in the future, not 49 days old */
    if (!(seen && (int32_t)(now_ms - t) < (int32_t)LINK_PEER_TIMEOUT_MS)) {
        seen = bound_heard(h, &t, now_ms);
    }
    if (seen) {
        if (!s_have_peer || memcmp(h, s_peer, 6) != 0) {
            if (s_have_peer) {
                (void)ipro_now_del_peer(s_peer);
            }
            s_have_peer = ipro_now_add_peer(h) == IPRO_NOW_OK;
            if (!s_have_peer) {
                return false;
            }
            memcpy(s_peer, h, 6);
            printf("[link] camera: receiver %s\r\n", link_mac_str(s_peer, m));
#if LINK_AUTO_RECONNECT
            remember_receiver(s_peer);
#endif
        }
        memcpy(mac, s_peer, 6);
        return true;
    }
    if (s_have_peer) {
        printf("[link] camera: no word from the receiver for %u ms, waiting\r\n", (unsigned)LINK_PEER_TIMEOUT_MS);
        if (!s_bound || memcmp(s_peer, s_bound_mac, 6) != 0) {
            (void)ipro_now_del_peer(s_peer); /* a paired receiver stays a peer: its hellos are watched */
        }
        s_have_peer = false;
    }
    return false;
}

/* ---- channel width of the pair ---------------------------------------------------------------- */

int link_now_apply_bw(uint8_t mhz, int8_t txoff)
{
    ipro_now_bw_t bw = mhz == 5u ? IPRO_NOW_BW_5MHZ : (mhz == 10u ? IPRO_NOW_BW_10MHZ : IPRO_NOW_BW_20MHZ);
    ipro_now_stats_t st;
    int rc = IPRO_NOW_OK;

    if (mhz != 20u && mhz != 10u && mhz != 5u) {
        return IPRO_NOW_ERR_ARG;
    }
    if (txoff != LINK_TXOFF_KEEP && mhz != 20u) {
        rc = ipro_now_set_tx_offset(bw, txoff);
    }
    ipro_now_get_stats(&st);
    if (rc == IPRO_NOW_OK && st.bandwidth_mhz != mhz) {
        rc = ipro_now_set_bandwidth(bw);
    }
    printf("[link] %u MHz, TX step %d qdB (%d)\r\n", (unsigned)mhz, (int)ipro_now_get_tx_offset(bw), rc);
    return rc;
}

void link_now_cam_request_bw(uint8_t mhz, int8_t txoff)
{
    taskENTER_CRITICAL();
    s_bw_req_off = txoff;
    s_bw_req_mhz = mhz;
    taskEXIT_CRITICAL();
}

bool link_now_cam_poll_bw(bool have_peer, const uint8_t peer[6])
{
    uint8_t pkt[LINK_SETBW_LEN], mhz;
    int8_t off;
    bool taken = !have_peer;
    char m[18];

    taskENTER_CRITICAL();
    mhz = s_bw_req_mhz;
    off = s_bw_req_off;
    s_bw_req_mhz = 0;
    taskEXIT_CRITICAL();
    if (mhz == 0u) {
        return false;
    }
    (void)link_setbw_pack(mhz, off, pkt);
    /* one burst of one datagram each try: its confirmation is matched like a fragment's */
    for (int i = 0; i < 5 && !taken; i++) {
        link_now_burst_begin();
        if (link_now_burst_send(peer, 0, pkt, sizeof(pkt), 100u) == IPRO_NOW_OK) {
            taken = (link_now_burst_wait(300u) & 1u) == 0u;
        }
    }
    if (!taken) {
        printf("[link] camera: receiver %s did not take the change to %u MHz: nothing changed\r\n",
               link_mac_str(peer, m), (unsigned)mhz);
        return false;
    }
    if (have_peer) {
        printf("[link] camera: receiver %s takes %u MHz; changing too\r\n", link_mac_str(peer, m), (unsigned)mhz);
    }
    return link_now_apply_bw(mhz, off) == IPRO_NOW_OK;
}

void link_now_cam_announce(bool busy, uint32_t now_ms)
{
    static uint32_t t_last;
    uint8_t a[LINK_ANNOUNCE_LEN];

    if (now_ms - t_last < (busy ? LINK_ANNOUNCE_BUSY_MS : LINK_ANNOUNCE_MS)) {
        return;
    }
    t_last = now_ms;
    busy = busy || s_bound; /* paired: never free for another receiver */
    (void)link_announce_pack(busy ? LINK_CAM_BUSY : LINK_CAM_FREE, link_now_channel(), a);
    /* Free: twice. A broadcast is sent once and not acknowledged, and a receiver next to the camera
     * that has heard nothing yet is at its highest gain, where it gets about one frame in three
     * (measured at -14 dBm; the first one it hears lowers the gain). */
    for (unsigned i = 0; i < (busy ? 1u : LINK_ANNOUNCE_COPIES); i++) {
        /* busy: never hold a frame up, skip it if no slot is free. Free: wait a little for one, which
         * a busy channel can keep for some ms */
        (void)ipro_now_send(ipro_now_broadcast_mac, a, sizeof(a), busy ? 0u : 10u);
    }
}

int link_now_send(const uint8_t dst[6], const uint8_t *pkt, size_t len, uint32_t timeout_ms)
{
    uint32_t t0 = link_now_ms();
    int rc;

    /* ERR_SEND: the MAC refused, which it does for the few ms the channel is claimed again (every
     * 590 s); try again within the time allowed */
    while ((rc = ipro_now_send(dst, pkt, len, timeout_ms)) == IPRO_NOW_ERR_SEND &&
           link_now_ms() - t0 < timeout_ms) {
        vTaskDelay(1);
    }
    return rc;
}

uint8_t link_now_channel(void)
{
    int ch = ipro_now_get_channel();

    return ch > 0 ? (uint8_t)ch : 0u;
}

/* ---- addresses -------------------------------------------------------------------------------- */

const char *link_mac_str(const uint8_t mac[6], char *out)
{
    snprintf(out, 18, "%02x:%02x:%02x:%02x:%02x:%02x", mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
    return out;
}

static int hex_digit(char c)
{
    if (c >= '0' && c <= '9') {
        return c - '0';
    }
    if (c >= 'a' && c <= 'f') {
        return c - 'a' + 10;
    }
    if (c >= 'A' && c <= 'F') {
        return c - 'A' + 10;
    }
    return -1;
}

int link_mac_parse(const char *s, uint8_t mac[6])
{
    if (s == NULL || strlen(s) != 17u) {
        return -1;
    }
    for (unsigned i = 0; i < 6u; i++) {
        int hi = hex_digit(s[i * 3u]), lo = hex_digit(s[i * 3u + 1u]);
        if (hi < 0 || lo < 0 || (i < 5u && s[i * 3u + 2u] != ':')) {
            return -1;
        }
        mac[i] = (uint8_t)(hi << 4 | lo);
    }
    return (mac[0] & 1u) != 0u ? -1 : 0; /* a group address cannot be a peer */
}
