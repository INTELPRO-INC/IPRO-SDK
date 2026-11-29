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
 * @file ipro_now_frame.h
 * @brief IPRO NOW protocol core: frame layout, the table of boards heard and sent to, duplicate
 *        detection, channel choice. No RTOS, no Wi-Fi stack: built and tested on the host as well
 *        (test_host/).
 *
 * Frame (an 802.11 action frame, vendor specific):
 *
 *   0   FC 0xD0 0x00 (the MAC sets the retry bit, 0x08 in byte 1, on a retransmission)
 *   2   duration
 *   4   A1 destination      10  A2 source      16  A3 = source; 00:00:00:00:00:00 when A1 is the
 *                                                     broadcast address (an unconnected station's BSSID)
 *   22  sequence control (the MAC's own counter)
 *   24  category 127 (vendor specific)
 *   25  OUI 02:49:50
 *   28  protocol 0x4E ('N')
 *   29  version (high nibble) | type (low nibble): 0 data, 1 hello
 *   30  sequence number, little endian, per sender and destination
 *   32  payload, up to IPRO_NOW_MAX_DATA_LEN; a hello's is the channel its sender is on (1 byte,
 *       empty from versions before 2026-11-27; receivers ignore the rest)
 */

#ifndef IPRO_NOW_FRAME_H
#define IPRO_NOW_FRAME_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "ipro_now.h"

#define INOW_MAC_HDR_LEN  24u
#define INOW_BODY_HDR_LEN 8u
#define INOW_HDR_LEN      (INOW_MAC_HDR_LEN + INOW_BODY_HDR_LEN)
#define INOW_FRAME_MAX    (INOW_HDR_LEN + IPRO_NOW_MAX_DATA_LEN)

#define INOW_FC_ACTION 0xD0u
#define INOW_FC1_RETRY 0x08u
#define INOW_CATEGORY  127u
#define INOW_PROTO     0x4Eu
#define INOW_VERSION   1u

enum {
    INOW_TYPE_DATA = 0,
    INOW_TYPE_HELLO = 1,
};

extern const uint8_t inow_oui[3];

typedef struct {
    uint8_t dst[6];
    uint8_t src[6];
    uint8_t type;
    bool retry; /**< the MAC's retransmission of a frame (FC retry bit) */
    uint16_t seq;
    const uint8_t *data;
    size_t len;
} inow_frame_t;

/** True for ff:ff:ff:ff:ff:ff */
bool inow_mac_is_broadcast(const uint8_t mac[6]);

/** Write a frame into buf; returns its length, or 0 if it does not fit or len is too long. */
size_t inow_frame_build(uint8_t *buf, size_t cap, const uint8_t dst[6], const uint8_t src[6], uint8_t type,
                        uint16_t seq, const void *data, size_t len);
/** 0 and *out filled if frame is an IPRO NOW frame of this version, negative otherwise. */
int inow_frame_parse(const uint8_t *frame, size_t len, inow_frame_t *out);

/* Peers plus boards heard that are not peers (with accept_any), kept for duplicate detection; the
 * least recently heard non-peer makes room for a new one. */
#define INOW_TABLE_SIZE (IPRO_NOW_MAX_PEERS + 8u)

typedef struct {
    uint8_t mac[6];
    bool used;
    bool peer;
    bool rx_seq_valid;
    uint16_t rx_seq; /**< last sequence number received from it */
    uint16_t tx_seq; /**< next sequence number to send it */
    bool rssi_valid;
    int16_t rssi_q4; /**< smoothed RSSI, 1/16 dB */
    uint32_t rx_frames;
    uint32_t last_rx_ms;
    uint8_t hello_channel;  /**< the channel its last hello said it is on; 0 = none said */
    uint32_t hellos;        /**< hellos that said one */
} inow_sta_t;

typedef struct {
    inow_sta_t e[INOW_TABLE_SIZE];
} inow_table_t;

void inow_table_init(inow_table_t *t);
/** IPRO_NOW_OK (also if it already is a peer), IPRO_NOW_ERR_FULL. tx_seq starts at seq0. */
int inow_table_add_peer(inow_table_t *t, const uint8_t mac[6], uint16_t seq0);
/** IPRO_NOW_OK, IPRO_NOW_ERR_NOT_FOUND */
int inow_table_del_peer(inow_table_t *t, const uint8_t mac[6]);
inow_sta_t *inow_table_find(inow_table_t *t, const uint8_t mac[6]);
/** The entry of a sender that is not a peer: found, or a free / least recently heard non-peer one. */
inow_sta_t *inow_table_track(inow_table_t *t, const uint8_t mac[6]);
size_t inow_table_peer_count(const inow_table_t *t);

/**
 * A frame from s: records it and returns true if it is new, false if it is the MAC's retransmission
 * of the frame already received (lost acknowledgement) and must be dropped.
 */
bool inow_sta_rx(inow_sta_t *s, uint16_t seq, bool retry, int8_t rssi, uint32_t now_ms);
/** A broadcast frame from s: its RSSI and time count, its sequence number does not (broadcasts have
 *  their own, and are never retransmitted). */
void inow_sta_heard(inow_sta_t *s, int8_t rssi, uint32_t now_ms);
/** The payload of a hello from s: records the channel it names (1..14), ignores anything else. */
void inow_sta_hello(inow_sta_t *s, const uint8_t *data, size_t len);

/** Smoothed RSSI in dBm, 0 if nothing heard */
int8_t inow_sta_rssi(const inow_sta_t *s);

/** Least busy of channels 1..11 (busy[0] = channel 1); ties go to 1, 6, 11, then the lowest. */
uint8_t inow_pick_channel(const uint8_t busy[IPRO_NOW_SURVEY_CHANNELS]);

/** MAC rate of r: format 0 = legacy OFDM with a HW rate index (4 = 6 Mbps .. 11 = 54 Mbps), 2 = HT MCS. */
bool inow_rate_hw(ipro_now_rate_t r, uint8_t *format_mod, uint8_t *index);
/** "6m" .. "54m", "mcs0" .. "mcs7" -> rate; false if unknown */
bool inow_rate_parse(const char *s, ipro_now_rate_t *r);
const char *inow_rate_name(ipro_now_rate_t r);

/** Channel width of bw in MHz (20, 10, 5); 0 if bw is not one */
uint8_t inow_bw_mhz(ipro_now_bw_t bw);
/** "20", "10", "5", each also with "m" or "mhz" after it -> bw; false if unknown */
bool inow_bw_parse(const char *s, ipro_now_bw_t *bw);

/** "aa:bb:cc:dd:ee:ff" -> mac; false if malformed */
bool inow_mac_parse(const char *s, uint8_t mac[6]);

#endif /* IPRO_NOW_FRAME_H */
