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
 * @file link_proto.c
 * @brief Image-link datagram format and frame reassembly. See link_proto.h.
 */

#include "link_proto.h"

#include <string.h>

static void put16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v >> 8);
    p[1] = (uint8_t)v;
}

static void put32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);
    p[3] = (uint8_t)v;
}

static uint16_t get16(const uint8_t *p)
{
    return (uint16_t)((p[0] << 8) | p[1]);
}

static uint32_t get32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}

uint8_t link_frag_count(uint32_t len)
{
    uint32_t n = (len + LINK_MAX_PAYLOAD - 1u) / LINK_MAX_PAYLOAD;

    return (len == 0 || n > LINK_MAX_FRAGS) ? 0 : (uint8_t)n;
}

/* Payload bytes of fragment @p idx of a @p len-byte frame. */
static uint32_t frag_bytes(uint32_t len, uint8_t idx)
{
    uint32_t off = (uint32_t)idx * LINK_MAX_PAYLOAD;

    return off >= len ? 0 : (len - off > LINK_MAX_PAYLOAD ? LINK_MAX_PAYLOAD : len - off);
}

size_t link_pack(const link_hdr_t *frame, uint8_t idx, const uint8_t *jpeg, uint8_t *out)
{
    uint8_t cnt = link_frag_count(frame->frame_len);
    uint32_t n;

    if (cnt == 0 || idx >= cnt) {
        return 0;
    }
    n = frag_bytes(frame->frame_len, idx);
    put16(out + 0, (uint16_t)LINK_MAGIC);
    out[2] = (uint8_t)LINK_VERSION;
    out[3] = frame->flags;
    put16(out + 4, frame->frame_id);
    out[6] = idx;
    out[7] = cnt;
    put32(out + 8, frame->frame_len);
    put16(out + 12, frame->width);
    put16(out + 14, frame->height);
    memcpy(out + LINK_HDR_BYTES, jpeg + (uint32_t)idx * LINK_MAX_PAYLOAD, n);
    return LINK_HDR_BYTES + n;
}

int link_hdr_parse(const uint8_t *pkt, size_t len, link_hdr_t *out)
{
    link_hdr_t h;

    if (pkt == NULL || out == NULL || len < LINK_HDR_BYTES || get16(pkt) != LINK_MAGIC || pkt[2] != LINK_VERSION) {
        return -1;
    }
    h.flags = pkt[3];
    h.frame_id = get16(pkt + 4);
    h.frag_idx = pkt[6];
    h.frag_cnt = pkt[7];
    h.frame_len = get32(pkt + 8);
    h.width = get16(pkt + 12);
    h.height = get16(pkt + 14);
    if (h.frag_cnt == 0 || h.frag_cnt != link_frag_count(h.frame_len) || h.frag_idx >= h.frag_cnt) {
        return -2;
    }
    if (len - LINK_HDR_BYTES != frag_bytes(h.frame_len, h.frag_idx)) {
        return -3;
    }
    *out = h;
    return 0;
}

bool link_is_hello(const uint8_t *pkt, size_t len)
{
    return pkt != NULL && len == LINK_HELLO_LEN && memcmp(pkt, LINK_HELLO, LINK_HELLO_LEN) == 0;
}

size_t link_announce_pack(uint8_t state, uint8_t channel, uint8_t *out)
{
    memcpy(out, LINK_ANNOUNCE, 6);
    out[6] = LINK_VERSION;
    out[7] = state;
    out[8] = channel;
    return LINK_ANNOUNCE_LEN;
}

int link_announce_parse(const uint8_t *pkt, size_t len, uint8_t *state, uint8_t *channel)
{
    if (pkt == NULL || len != LINK_ANNOUNCE_LEN || memcmp(pkt, LINK_ANNOUNCE, 6) != 0) {
        return -1;
    }
    if (pkt[6] != LINK_VERSION || pkt[7] > LINK_CAM_BUSY || pkt[8] < 1u || pkt[8] > 14u) {
        return -2;
    }
    if (state != NULL) {
        *state = pkt[7];
    }
    if (channel != NULL) {
        *channel = pkt[8];
    }
    return 0;
}

size_t link_setbw_pack(uint8_t mhz, int8_t txoff, uint8_t *out)
{
    memcpy(out, LINK_SETBW, 5);
    out[5] = LINK_VERSION;
    out[6] = mhz;
    out[7] = (uint8_t)txoff;
    return LINK_SETBW_LEN;
}

int link_setbw_parse(const uint8_t *pkt, size_t len, uint8_t *mhz, int8_t *txoff)
{
    int8_t off;

    if (pkt == NULL || len != LINK_SETBW_LEN || memcmp(pkt, LINK_SETBW, 5) != 0) {
        return -1;
    }
    off = (int8_t)pkt[7];
    if (pkt[5] != LINK_VERSION || (pkt[6] != 20u && pkt[6] != 10u && pkt[6] != 5u) ||
        (off != LINK_TXOFF_KEEP && (off < -48 || off > 24))) {
        return -2;
    }
    if (mhz != NULL) {
        *mhz = pkt[6];
    }
    if (txoff != NULL) {
        *txoff = off;
    }
    return 0;
}

void link_rx_init(link_rx_t *rx, uint8_t *buf, uint32_t cap)
{
    memset(rx, 0, sizeof(*rx));
    rx->buf = buf;
    rx->cap = cap;
}

/* Count one late datagram. True when a run of them says the sender restarted with lower ids: the
 * datagram is then taken as the start of the new stream. */
static bool late_one(link_rx_t *rx)
{
    rx->late++;
    if (++rx->late_run < LINK_RESYNC_LATE) {
        return false;
    }
    rx->late_run = 0;
    rx->resyncs++;
    if (rx->active) {
        rx->dropped++;
        rx->active = false;
    }
    return true;
}

static void start_frame(link_rx_t *rx, const link_hdr_t *h)
{
    rx->cur = *h;
    rx->active = true;
    rx->got_mask = 0;
    rx->got = 0;
}

int link_rx_feed(link_rx_t *rx, const uint8_t *pkt, size_t len)
{
    link_hdr_t h;
    bool resynced = false; /* this datagram already ended a run of late ones: take it as new */

    if (link_hdr_parse(pkt, len, &h) != 0 || h.frame_len > rx->cap) {
        rx->bad++;
        return -1;
    }
    if (rx->active && h.frame_id != rx->cur.frame_id) {
        if ((int16_t)(uint16_t)(h.frame_id - rx->cur.frame_id) < 0) {
            if (!late_one(rx)) {
                return -2; /* belongs to a frame already finished or abandoned */
            }
            resynced = true;
        }
        if (rx->active) { /* a newer frame started before this one was complete (a resync already counted it) */
            rx->dropped++;
            rx->active = false;
        }
    }
    if (!rx->active) {
        if (!resynced && rx->frames != 0 && (int16_t)(uint16_t)(h.frame_id - rx->cur.frame_id) <= 0 &&
            !late_one(rx)) {
            return -2;  /* the frame just shown (or older): its stragglers */
        }
        start_frame(rx, &h);
    } else if (h.frame_len != rx->cur.frame_len || h.frag_cnt != rx->cur.frag_cnt) {
        rx->bad++;      /* same id, different frame: keep the one being collected */
        return -3;
    }
    rx->late_run = 0;
    rx->packets++;
    if (rx->got_mask & (1u << h.frag_idx)) {
        rx->dup++;
        return 0;
    }
    memcpy(rx->buf + (uint32_t)h.frag_idx * LINK_MAX_PAYLOAD, pkt + LINK_HDR_BYTES, len - LINK_HDR_BYTES);
    rx->got_mask |= 1u << h.frag_idx;
    rx->got++;
    if (rx->got < rx->cur.frag_cnt) {
        return 0;
    }
    rx->active = false; /* rx->cur keeps the finished frame's header for the caller */
    rx->frames++;
    return 1;
}
