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
 * @file ipro_now_frame.c
 * @brief IPRO NOW protocol core (see ipro_now_frame.h). No RTOS, no Wi-Fi stack.
 */

#include "ipro_now_frame.h"

#include <stdlib.h>
#include <string.h>

/* Locally administered (bit 1 of the first octet), so it cannot collide with an assigned OUI */
const uint8_t inow_oui[3] = { 0x02, 0x49, 0x50 };

/* RSSI smoothing: each frame moves the average 1/8 of the way */
#define INOW_RSSI_SHIFT 3

bool inow_mac_is_broadcast(const uint8_t mac[6])
{
    static const uint8_t bc[6] = { 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF };

    return mac != NULL && memcmp(mac, bc, 6) == 0;
}

size_t inow_frame_build(uint8_t *buf, size_t cap, const uint8_t dst[6], const uint8_t src[6], uint8_t type,
                        uint16_t seq, const void *data, size_t len)
{
    if (buf == NULL || dst == NULL || src == NULL || len > IPRO_NOW_MAX_DATA_LEN || (data == NULL && len != 0u) ||
        cap < INOW_HDR_LEN + len) {
        return 0;
    }
    memset(buf, 0, INOW_HDR_LEN);
    buf[0] = INOW_FC_ACTION;
    memcpy(&buf[4], dst, 6);
    memcpy(&buf[10], src, 6);
    if (inow_mac_is_broadcast(dst)) {
        /* The MAC of an unconnected IPRO6 station passes a group-addressed frame only when A3 equals
         * its BSSID register, which is zero until it joins an access point. The wildcard BSSID
         * ff:ff:ff:ff:ff:ff does not pass (measured: 0 of 200; zero: received). */
        memset(&buf[16], 0x00, 6);
    } else {
        memcpy(&buf[16], src, 6);
    }
    buf[24] = INOW_CATEGORY;
    memcpy(&buf[25], inow_oui, 3);
    buf[28] = INOW_PROTO;
    buf[29] = (uint8_t)((INOW_VERSION << 4) | (type & 0x0Fu));
    buf[30] = (uint8_t)(seq & 0xFFu);
    buf[31] = (uint8_t)(seq >> 8);
    if (len != 0u) {
        memcpy(&buf[INOW_HDR_LEN], data, len);
    }
    return INOW_HDR_LEN + len;
}

int inow_frame_parse(const uint8_t *frame, size_t len, inow_frame_t *out)
{
    uint8_t type;

    if (frame == NULL || out == NULL || len < INOW_HDR_LEN || len - INOW_HDR_LEN > IPRO_NOW_MAX_DATA_LEN) {
        return -1;
    }
    if (frame[0] != INOW_FC_ACTION || frame[24] != INOW_CATEGORY || memcmp(&frame[25], inow_oui, 3) != 0 ||
        frame[28] != INOW_PROTO) {
        return -2;
    }
    type = frame[29] & 0x0Fu;
    if ((frame[29] >> 4) != INOW_VERSION || (type != INOW_TYPE_DATA && type != INOW_TYPE_HELLO)) {
        return -3;
    }
    memcpy(out->dst, &frame[4], 6);
    memcpy(out->src, &frame[10], 6);
    out->type = type;
    out->retry = (frame[1] & INOW_FC1_RETRY) != 0u;
    out->seq = (uint16_t)(frame[30] | (frame[31] << 8));
    out->data = &frame[INOW_HDR_LEN];
    out->len = len - INOW_HDR_LEN;
    return 0;
}

void inow_table_init(inow_table_t *t)
{
    memset(t, 0, sizeof(*t));
}

inow_sta_t *inow_table_find(inow_table_t *t, const uint8_t mac[6])
{
    for (size_t i = 0; i < INOW_TABLE_SIZE; i++) {
        if (t->e[i].used && memcmp(t->e[i].mac, mac, 6) == 0) {
            return &t->e[i];
        }
    }
    return NULL;
}

size_t inow_table_peer_count(const inow_table_t *t)
{
    size_t n = 0;

    for (size_t i = 0; i < INOW_TABLE_SIZE; i++) {
        n += (t->e[i].used && t->e[i].peer) ? 1u : 0u;
    }
    return n;
}

/* A free entry, else the non-peer heard least recently; NULL if every entry is a peer */
static inow_sta_t *table_slot(inow_table_t *t)
{
    inow_sta_t *old = NULL;

    for (size_t i = 0; i < INOW_TABLE_SIZE; i++) {
        inow_sta_t *e = &t->e[i];
        if (!e->used) {
            return e;
        }
        if (!e->peer && (old == NULL || (int32_t)(e->last_rx_ms - old->last_rx_ms) < 0)) {
            old = e;
        }
    }
    return old;
}

static void sta_reset(inow_sta_t *e, const uint8_t mac[6])
{
    memset(e, 0, sizeof(*e));
    memcpy(e->mac, mac, 6);
    e->used = true;
}

int inow_table_add_peer(inow_table_t *t, const uint8_t mac[6], uint16_t seq0)
{
    inow_sta_t *e = inow_table_find(t, mac);

    if (e != NULL && e->peer) {
        return IPRO_NOW_OK;
    }
    if (inow_table_peer_count(t) >= IPRO_NOW_MAX_PEERS) {
        return IPRO_NOW_ERR_FULL;
    }
    if (e == NULL) {
        e = table_slot(t);
        if (e == NULL) {
            return IPRO_NOW_ERR_FULL;
        }
        sta_reset(e, mac);
    }
    e->peer = true;
    e->tx_seq = seq0;
    return IPRO_NOW_OK;
}

int inow_table_del_peer(inow_table_t *t, const uint8_t mac[6])
{
    inow_sta_t *e = inow_table_find(t, mac);

    if (e == NULL || !e->peer) {
        return IPRO_NOW_ERR_NOT_FOUND;
    }
    memset(e, 0, sizeof(*e));
    return IPRO_NOW_OK;
}

inow_sta_t *inow_table_track(inow_table_t *t, const uint8_t mac[6])
{
    inow_sta_t *e = inow_table_find(t, mac);

    if (e != NULL) {
        return e;
    }
    e = table_slot(t);
    if (e != NULL) {
        sta_reset(e, mac);
    }
    return e;
}

void inow_sta_heard(inow_sta_t *s, int8_t rssi, uint32_t now_ms)
{
    int16_t q = (int16_t)(rssi * 16);

    s->rx_frames++;
    s->last_rx_ms = now_ms;
    if (!s->rssi_valid) {
        s->rssi_q4 = q;
        s->rssi_valid = true;
    } else {
        s->rssi_q4 = (int16_t)(s->rssi_q4 + (q - s->rssi_q4) / (1 << INOW_RSSI_SHIFT));
    }
}

bool inow_sta_rx(inow_sta_t *s, uint16_t seq, bool retry, int8_t rssi, uint32_t now_ms)
{
    bool dup = retry && s->rx_seq_valid && seq == s->rx_seq;

    inow_sta_heard(s, rssi, now_ms);
    if (!dup) {
        s->rx_seq = seq;
        s->rx_seq_valid = true;
    }
    return !dup;
}

void inow_sta_hello(inow_sta_t *s, const uint8_t *data, size_t len)
{
    if (data != NULL && len >= 1u && data[0] >= 1u && data[0] <= 14u) {
        s->hello_channel = data[0];
        s->hellos++;
    }
}

int8_t inow_sta_rssi(const inow_sta_t *s)
{
    int q = s->rssi_q4;

    if (!s->rssi_valid) {
        return 0;
    }
    return (int8_t)(q >= 0 ? (q + 8) / 16 : -((-q + 8) / 16));
}

uint8_t inow_pick_channel(const uint8_t busy[IPRO_NOW_SURVEY_CHANNELS])
{
    /* the three channels that do not overlap first, so a tie lands where other networks least spill */
    static const uint8_t order[IPRO_NOW_SURVEY_CHANNELS] = { 1, 6, 11, 2, 3, 4, 5, 7, 8, 9, 10 };
    uint8_t best = order[0];

    for (size_t i = 1; i < IPRO_NOW_SURVEY_CHANNELS; i++) {
        if (busy[order[i] - 1u] < busy[best - 1u]) {
            best = order[i];
        }
    }
    return best;
}

static const char *const rate_names[IPRO_NOW_RATE_COUNT] = {
    "6m", "9m", "12m", "18m", "24m", "36m", "48m", "54m",
    "mcs0", "mcs1", "mcs2", "mcs3", "mcs4", "mcs5", "mcs6", "mcs7",
};

bool inow_rate_hw(ipro_now_rate_t r, uint8_t *format_mod, uint8_t *index)
{
    if ((unsigned)r >= (unsigned)IPRO_NOW_RATE_COUNT) {
        return false;
    }
    if (r <= IPRO_NOW_RATE_54M) {
        *format_mod = 0;                  /* FORMATMOD_NON_HT */
        *index = (uint8_t)(4u + (unsigned)r); /* HW_RATE_6MBPS = 4 .. HW_RATE_54MBPS = 11 */
    } else {
        *format_mod = 2;                  /* FORMATMOD_HT_MF */
        *index = (uint8_t)((unsigned)r - (unsigned)IPRO_NOW_RATE_MCS0);
    }
    return true;
}

bool inow_rate_parse(const char *s, ipro_now_rate_t *r)
{
    if (s == NULL) {
        return false;
    }
    for (int i = 0; i < IPRO_NOW_RATE_COUNT; i++) {
        if (strcmp(s, rate_names[i]) == 0) {
            *r = (ipro_now_rate_t)i;
            return true;
        }
    }
    return false;
}

const char *inow_rate_name(ipro_now_rate_t r)
{
    return (unsigned)r < (unsigned)IPRO_NOW_RATE_COUNT ? rate_names[r] : "?";
}

static const uint8_t bw_mhz[IPRO_NOW_BW_COUNT] = { 20, 10, 5 };

uint8_t inow_bw_mhz(ipro_now_bw_t bw)
{
    return (unsigned)bw < (unsigned)IPRO_NOW_BW_COUNT ? bw_mhz[bw] : 0u;
}

bool inow_bw_parse(const char *s, ipro_now_bw_t *bw)
{
    char *end;
    unsigned long v;

    if (s == NULL || *s < '0' || *s > '9') {
        return false;
    }
    v = strtoul(s, &end, 10);
    if (*end != '\0' && strcmp(end, "m") != 0 && strcmp(end, "mhz") != 0) {
        return false;
    }
    for (int i = 0; i < IPRO_NOW_BW_COUNT; i++) {
        if (v == bw_mhz[i]) {
            *bw = (ipro_now_bw_t)i;
            return true;
        }
    }
    return false;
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

bool inow_mac_parse(const char *s, uint8_t mac[6])
{
    if (s == NULL || strlen(s) != 17u) {
        return false;
    }
    for (int i = 0; i < 6; i++) {
        int hi = hex_digit(s[i * 3]), lo = hex_digit(s[i * 3 + 1]);
        if (hi < 0 || lo < 0 || (i < 5 && s[i * 3 + 2] != ':')) {
            return false;
        }
        mac[i] = (uint8_t)(hi << 4 | lo);
    }
    return true;
}
