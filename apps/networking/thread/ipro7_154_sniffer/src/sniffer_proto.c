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
 * @file sniffer_proto.c
 * @brief Record encoder for the 802.15.4 sniffer stream (see sniffer_proto.h)
 */
#include "sniffer_proto.h"

#include <string.h>

uint16_t sniffer_crc16(uint16_t crc, const uint8_t *data, size_t len)
{
    for (size_t i = 0; i < len; i++) {
        crc ^= (uint16_t)((uint16_t)data[i] << 8);
        for (int bit = 0; bit < 8; bit++) {
            crc = (crc & 0x8000u) ? (uint16_t)((crc << 1) ^ 0x1021u) : (uint16_t)(crc << 1);
        }
    }
    return crc;
}

static uint8_t *put_u16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    return p + 2;
}

static uint8_t *put_u32(uint8_t *p, uint32_t v)
{
    for (int i = 0; i < 4; i++) {
        p[i] = (uint8_t)(v >> (8 * i));
    }
    return p + 4;
}

static uint8_t *put_u64(uint8_t *p, uint64_t v)
{
    for (int i = 0; i < 8; i++) {
        p[i] = (uint8_t)(v >> (8 * i));
    }
    return p + 8;
}

/* Header in front of @p payload_len bytes the caller has already written at
 * out + SNIFFER_HDR_SIZE; appends the CRC. Returns the record length. */
static size_t seal(uint8_t *out, uint8_t type, size_t payload_len)
{
    out[0] = SNIFFER_SYNC0;
    out[1] = SNIFFER_SYNC1;
    out[2] = type;
    (void)put_u16(&out[3], (uint16_t)payload_len);
    uint16_t crc = sniffer_crc16(0xFFFFu, &out[2], 3u + payload_len);
    (void)put_u16(&out[SNIFFER_HDR_SIZE + payload_len], crc);
    return SNIFFER_HDR_SIZE + payload_len + SNIFFER_CRC_SIZE;
}

size_t sniffer_encode_frame(const sniffer_frame_t *frame, uint8_t *out, size_t out_size)
{
    if (!frame || !out || frame->psdu_len > SNIFFER_MAX_PSDU || (frame->psdu_len && !frame->psdu)) {
        return 0;
    }
    const size_t payload = SNIFFER_FRAME_META_SIZE + frame->psdu_len;
    if (out_size < SNIFFER_HDR_SIZE + payload + SNIFFER_CRC_SIZE) {
        return 0;
    }
    uint8_t *p = &out[SNIFFER_HDR_SIZE];
    p = put_u32(p, frame->seq);
    p = put_u64(p, frame->timestamp_us);
    *p++ = frame->channel;
    *p++ = (uint8_t)frame->rssi;
    *p++ = frame->lqi;
    *p++ = frame->flags;
    if (frame->psdu_len) {
        memcpy(p, frame->psdu, frame->psdu_len);
    }
    return seal(out, SNIFFER_REC_FRAME, payload);
}

size_t sniffer_encode_status(const sniffer_status_t *status, uint8_t *out, size_t out_size)
{
    if (!status || !out || out_size < SNIFFER_HDR_SIZE + SNIFFER_STATUS_SIZE + SNIFFER_CRC_SIZE) {
        return 0;
    }
    uint8_t *p = &out[SNIFFER_HDR_SIZE];
    *p++ = SNIFFER_PROTO_VERSION;
    *p++ = status->running;
    *p++ = status->channel;
    *p++ = status->options;
    p = put_u64(p, status->now_us);
    p = put_u32(p, status->frames);
    p = put_u32(p, status->dropped);
    (void)put_u32(p, status->bad_fcs);
    return seal(out, SNIFFER_REC_STATUS, SNIFFER_STATUS_SIZE);
}
