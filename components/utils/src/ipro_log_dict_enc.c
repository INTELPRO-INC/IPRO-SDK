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
 * @file ipro_log_dict_enc.c
 * @brief Dictionary log record encoder (CONFIG_IPRO_LOG_DICT); the format is in ipro_log_dict_enc.h
 */

#include "ipro_log_dict_enc.h"
#include "ipro_log_dict.h"

#include <string.h>

#define NT_GNU_BUILD_ID 3u
#define PAYLOAD_MIN 16u

/* Payload writer that never passes its limit: a record that does not fit is dropped whole. */
typedef struct {
    uint8_t *p;
    uint32_t pos;
    uint32_t max;
    bool full;
} writer_t;

static void put_bytes(writer_t *w, const void *src, uint32_t n)
{
    if (w->full || n > w->max - w->pos) {
        w->full = true;
        return;
    }
    memcpy(w->p + w->pos, src, n);
    w->pos += n;
}

static void put_byte(writer_t *w, uint8_t b)
{
    put_bytes(w, &b, 1);
}

static void put_varint(writer_t *w, uint64_t v)
{
    uint8_t tmp[10];
    uint32_t n = 0;
    do {
        uint8_t b = (uint8_t)(v & 0x7Fu);
        v >>= 7;
        tmp[n++] = v ? (uint8_t)(b | 0x80u) : b;
    } while (v);
    put_bytes(w, tmp, n);
}

static uint32_t bounded_len(const char *s, uint32_t max)
{
    uint32_t n = 0;
    while (n < max && s[n] != '\0') {
        n++;
    }
    return n;
}

/* Bytes the arguments from index `from` on can take at most; a STR counts its length byte only. */
static uint32_t reserve_from(uint32_t sig, uint32_t from, uint32_t count)
{
    static const uint8_t worst[4] = { 5, 10, 8, 1 };
    uint32_t r = 0;
    for (uint32_t i = from; i < count; i++) {
        r += worst[(sig >> (4 + 2 * i)) & 0x3u];
    }
    return r;
}

/* Text of a STR argument, cut so the arguments after it still fit. */
static void put_str(writer_t *w, const char *s, uint32_t str_max, uint32_t reserve)
{
    if (s == NULL) {
        s = "(null)";
    }
    uint32_t left = w->max - w->pos;
    uint32_t room = left > reserve + 2 ? left - reserve - 2 : 0;
    uint32_t cap = str_max < room ? str_max : room;
    uint32_t len = bounded_len(s, cap + 1);
    uint32_t cut = len > cap;
    if (cut) {
        len = cap;
    }
    put_varint(w, ((uint64_t)len << 1) | cut);
    put_bytes(w, s, len);
}

static uint32_t finish(uint8_t *frame, uint32_t payload_len)
{
    frame[0] = IPRO_LOG_DICT_SYNC0;
    frame[1] = IPRO_LOG_DICT_SYNC1;
    frame[2] = (uint8_t)payload_len;
    uint16_t crc = ipro_log_dict_crc16(frame + 2, payload_len + 1);
    frame[3 + payload_len] = (uint8_t)(crc & 0xFFu);
    frame[4 + payload_len] = (uint8_t)(crc >> 8);
    return payload_len + IPRO_LOG_DICT_FRAME_OVERHEAD;
}

uint16_t ipro_log_dict_crc16(const uint8_t *data, uint32_t len)
{
    uint16_t crc = 0xFFFFu;
    for (uint32_t i = 0; i < len; i++) {
        crc ^= (uint16_t)data[i] << 8;
        for (int bit = 0; bit < 8; bit++) {
            crc = (crc & 0x8000u) ? (uint16_t)((crc << 1) ^ 0x1021u) : (uint16_t)(crc << 1);
        }
    }
    return crc;
}

uint32_t ipro_log_dict_encode(uint8_t *frame, uint32_t payload_max, uint32_t str_max,
                              const ipro_log_dict_meta_t *meta, uint32_t id, uint32_t sig, va_list ap)
{
    uint32_t count = sig & 0xFu;
    if (count > IPRO_LOG_DICT_MAX_ARGS || payload_max < PAYLOAD_MIN || payload_max > IPRO_LOG_DICT_PAYLOAD_MAX) {
        return 0;
    }
    writer_t w = { frame + 3, 0, payload_max, false };
    uint8_t hdr = (uint8_t)(meta->level & 0x7u);
    hdr |= meta->has_timestamp ? IPRO_LOG_DICT_HDR_TS : 0u;
    hdr |= meta->has_task ? IPRO_LOG_DICT_HDR_TASK : 0u;
    hdr |= meta->tag != NULL ? IPRO_LOG_DICT_HDR_TAG : 0u;
    hdr |= meta->colors ? IPRO_LOG_DICT_HDR_COLOR : 0u;
    put_byte(&w, hdr);
    if (meta->has_timestamp) {
        put_varint(&w, meta->timestamp_ms);
    }
    if (meta->has_task) {
        uint8_t task[4] = { (uint8_t)meta->task, (uint8_t)(meta->task >> 8),
                            (uint8_t)(meta->task >> 16), (uint8_t)(meta->task >> 24) };
        put_bytes(&w, task, sizeof(task));
    }
    if (meta->tag != NULL) {
        /* id (5) + sig (4) + the arguments must still fit after the tag. */
        put_str(&w, meta->tag, str_max, 9 + reserve_from(sig, 0, count));
    }
    put_varint(&w, id);
    put_varint(&w, sig & 0x0FFFFFFFu);
    for (uint32_t i = 0; i < count; i++) {
        switch ((sig >> (4 + 2 * i)) & 0x3u) {
        case IPRO_LOG_DICT_ARG_I32:
            put_varint(&w, va_arg(ap, unsigned int));
            break;
        case IPRO_LOG_DICT_ARG_I64:
            put_varint(&w, va_arg(ap, unsigned long long));
            break;
        case IPRO_LOG_DICT_ARG_F64: {
            /* Copied, not converted: no floating-point instruction runs here. */
            double d = va_arg(ap, double);
            uint8_t raw[8];
            memcpy(raw, &d, sizeof(raw));
            put_bytes(&w, raw, sizeof(raw));
            break;
        }
        default:
            put_str(&w, va_arg(ap, const char *), str_max, reserve_from(sig, i + 1, count));
            break;
        }
    }
    return w.full ? 0 : finish(frame, w.pos);
}

uint32_t ipro_log_dict_encode_identity(uint8_t *frame, const uint8_t *build_id, uint32_t n, bool boot)
{
    if (build_id == NULL || n > IPRO_LOG_DICT_BUILD_ID_MAX) {
        n = 0;
    }
    uint8_t *p = frame + 3;
    p[0] = IPRO_LOG_DICT_HDR_IDENTITY;
    p[1] = IPRO_LOG_DICT_VERSION;
    p[2] = boot ? IPRO_LOG_DICT_IDENTITY_BOOT : 0u;
    p[3] = (uint8_t)n;
    if (n > 0) {
        memcpy(p + 4, build_id, n);
    }
    return finish(frame, 4 + n);
}

static uint32_t le32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

const uint8_t *ipro_log_dict_build_id(const uint8_t *note, uint32_t size, uint32_t *n)
{
    *n = 0;
    if (note == NULL || size < 16) {
        return NULL;
    }
    uint32_t namesz = le32(note);
    uint32_t descsz = le32(note + 4);
    uint32_t name_room = (namesz + 3u) & ~3u;
    if (le32(note + 8) != NT_GNU_BUILD_ID || namesz != 4 || memcmp(note + 12, "GNU", 4) != 0
        || descsz == 0 || 12u + name_room + descsz > size) {
        return NULL;
    }
    *n = descsz < IPRO_LOG_DICT_BUILD_ID_MAX ? descsz : IPRO_LOG_DICT_BUILD_ID_MAX;
    return note + 12 + name_room;
}
