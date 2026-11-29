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
 * @file sniffer_proto.h
 * @brief Wire format of the IPRO7 802.15.4 sniffer stream (device -> host)
 *
 * Every record on the console UART is
 *
 *     sync[2] = A5 15 | type u8 | len u16 LE | payload[len] | crc u16 LE
 *
 * crc = CRC-16/CCITT-FALSE (poly 0x1021, init 0xFFFF, no reflection) over
 * type, len and payload. Shell text (command echo, replies) shares the same
 * UART and sits between records; a host finds records by the sync bytes and
 * keeps only those whose length and CRC check out, so it can resynchronise
 * after lost or corrupted bytes.
 *
 * All multi-byte fields are little endian. Pure C, no SDK headers: the host
 * test in test_host/ builds this file with the system compiler.
 */
#ifndef SNIFFER_PROTO_H
#define SNIFFER_PROTO_H

#include <stddef.h>
#include <stdint.h>

#define SNIFFER_PROTO_VERSION     1u

#define SNIFFER_SYNC0             0xA5u
#define SNIFFER_SYNC1             0x15u

#define SNIFFER_REC_FRAME         0x01u /**< one received 802.15.4 frame */
#define SNIFFER_REC_STATUS        0x02u /**< state, channel and counters */

#define SNIFFER_HDR_SIZE          5u    /**< sync + type + len */
#define SNIFFER_CRC_SIZE          2u
#define SNIFFER_FRAME_META_SIZE   16u   /**< FRAME payload before the PSDU */
#define SNIFFER_STATUS_SIZE       24u   /**< STATUS payload */
#define SNIFFER_MAX_PSDU          255u  /**< multi-rate PHY limit */
#define SNIFFER_MAX_PAYLOAD       (SNIFFER_FRAME_META_SIZE + SNIFFER_MAX_PSDU)
#define SNIFFER_MAX_RECORD        (SNIFFER_HDR_SIZE + SNIFFER_MAX_PAYLOAD + SNIFFER_CRC_SIZE)

/* FRAME flags */
#define SNIFFER_FLAG_FCS_OK       0x01u        /**< the frame's own FCS checked out */
#define SNIFFER_FLAG_RATE_SHIFT   1u           /**< bits 1-2: 0=250k 1=500k 2=1M 3=2M */
#define SNIFFER_FLAG_RATE_MASK    (0x3u << SNIFFER_FLAG_RATE_SHIFT)
#define SNIFFER_FLAG_TS_ESTIMATED 0x08u        /**< the radio's timestamp was stale: taken from the interrupt */

/* STATUS options */
#define SNIFFER_OPT_BAD_FCS       0x01u /**< frames with a bad FCS are reported */
#define SNIFFER_OPT_MULTI_RATE    0x02u /**< 500k / 1M / 2M frames are received too */
#define SNIFFER_OPT_CONT_RX       0x04u /**< continuous (enhanced) promiscuous RX */

/** One received frame as the radio reported it. */
typedef struct {
    uint32_t seq;          /**< counts every frame seen since start, sent or dropped */
    uint64_t timestamp_us; /**< end of SFD on the 802.15.4 MAC clock */
    uint8_t channel;       /**< 11..26 */
    int8_t rssi;           /**< dBm */
    uint8_t lqi;
    uint8_t flags;         /**< SNIFFER_FLAG_* */
    uint8_t psdu_len;      /**< PHR value: MPDU including the 2-byte FCS */
    const uint8_t *psdu;
} sniffer_frame_t;

/** Sniffer state, sent on start / stop / channel change and once a second while running. */
typedef struct {
    uint8_t running;       /**< 0 stopped, 1 capturing */
    uint8_t channel;
    uint8_t options;       /**< SNIFFER_OPT_* */
    uint64_t now_us;       /**< MAC clock when the record was built */
    uint32_t frames;       /**< frames sent to the host since start */
    uint32_t dropped;      /**< frames lost because the host link was too slow */
    uint32_t bad_fcs;      /**< frames received with a bad FCS since start */
} sniffer_status_t;

/** CRC-16/CCITT-FALSE, continuing from @p crc (start with 0xFFFF). */
uint16_t sniffer_crc16(uint16_t crc, const uint8_t *data, size_t len);

/**
 * Encode a FRAME record into @p out.
 * @return bytes written, or 0 if @p out_size is too small or the PSDU too long
 */
size_t sniffer_encode_frame(const sniffer_frame_t *frame, uint8_t *out, size_t out_size);

/**
 * Encode a STATUS record into @p out.
 * @return bytes written, or 0 if @p out_size is too small
 */
size_t sniffer_encode_status(const sniffer_status_t *status, uint8_t *out, size_t out_size);

#endif /* SNIFFER_PROTO_H */
