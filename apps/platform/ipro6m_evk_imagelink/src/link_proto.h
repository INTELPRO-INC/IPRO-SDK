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
 * @file link_proto.h
 * @brief IPRO6M EVK image link: JPEG frames over UDP, split into datagrams and put back together.
 *
 * Datagram = 16-byte header (big-endian) + up to LINK_MAX_PAYLOAD bytes of one JPEG:
 *
 *   0  u16 magic 0x494C ("IL")      2  u8 version (1)        3  u8 flags (bit 0: picture upside down)
 *   4  u16 frame id (wraps)         6  u8 fragment index     7  u8 fragment count
 *   8  u32 JPEG length             12  u16 width            14  u16 height
 *
 * Fragment i carries bytes [i * LINK_MAX_PAYLOAD, ...) of the JPEG. The receiver shows a frame only
 * when every fragment arrived; a newer frame id abandons an unfinished one (counted as dropped) and
 * an older one is ignored (late datagram).
 *
 * The other way, the receiver sends the 8 bytes LINK_HELLO to the camera every LINK_HELLO_MS: on the
 * camera's soft-AP that is how the camera learns where to send, and it stops after LINK_PEER_TIMEOUT_MS
 * without one. Pure C, no RTOS: the host tests build it as it is.
 */
#ifndef LINK_PROTO_H
#define LINK_PROTO_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define LINK_PORT          5600
#define LINK_MAGIC         0x494Cu
#define LINK_VERSION       1u
#define LINK_HDR_BYTES     16u
#define LINK_MAX_PAYLOAD   1400u          /* header + payload + UDP/IP stay under a 1500-byte MTU */
#define LINK_MAX_FRAGS     32u            /* one bit each in link_rx_t.got_mask */
#define LINK_FLAG_VFLIP    0x01u
#define LINK_RESYNC_LATE   16u            /* this many late datagrams in a row: the sender restarted */
#define LINK_HELLO         "IL-HELLO"     /* receiver -> camera, no terminating NUL on the wire */
#define LINK_HELLO_LEN     8u
#define LINK_HELLO_MS      1000u
#define LINK_PEER_TIMEOUT_MS 3500u        /* camera: no hello for this long -> the receiver is gone */
/* IPRO NOW only: the camera tells every board on its channel it is there (a broadcast), so that a
 * receiver can find it without knowing its address: "IL-CAM", version, state, the camera's channel
 * (a near camera is also heard on the channels next to its own) */
#define LINK_ANNOUNCE      "IL-CAM"
#define LINK_ANNOUNCE_LEN  9u
#define LINK_CAM_FREE      0u             /* state: no receiver */
#define LINK_CAM_BUSY      1u             /* state: sending to a receiver */
/* IPRO NOW only: the camera asks its receiver to change the pair's channel width, and the TX gain step
 * of the narrow widths: "IL-BW", version, MHz (20, 10 or 5), the step in quarter dB (signed, -48..+24,
 * or LINK_TXOFF_KEEP). The camera changes too once the receiver's MAC has acknowledged it. */
#define LINK_SETBW         "IL-BW"
#define LINK_SETBW_LEN     8u
#define LINK_TXOFF_KEEP    127

typedef struct {
    uint8_t  flags;
    uint16_t frame_id;
    uint8_t  frag_idx;
    uint8_t  frag_cnt;
    uint32_t frame_len;
    uint16_t width;
    uint16_t height;
} link_hdr_t;

/** Fragments for a JPEG of @p len bytes (0 when it cannot be sent: empty or over LINK_MAX_FRAGS). */
uint8_t link_frag_count(uint32_t len);

/** Header + fragment @p idx of @p jpeg into @p out (room for LINK_HDR_BYTES + LINK_MAX_PAYLOAD).
 *  Returns the datagram length, 0 on a bad index. */
size_t link_pack(const link_hdr_t *frame, uint8_t idx, const uint8_t *jpeg, uint8_t *out);

/** Parse and check a header. 0 = good; <0 = not ours or inconsistent. */
int link_hdr_parse(const uint8_t *pkt, size_t len, link_hdr_t *out);

/** True when the datagram is the receiver's hello (exactly LINK_HELLO_LEN bytes of LINK_HELLO). */
bool link_is_hello(const uint8_t *pkt, size_t len);

/** The camera's announcement with @p state (LINK_CAM_FREE / LINK_CAM_BUSY) and its @p channel into
 *  @p out (LINK_ANNOUNCE_LEN bytes). Returns LINK_ANNOUNCE_LEN. */
size_t link_announce_pack(uint8_t state, uint8_t channel, uint8_t *out);

/** 0 and *state, *channel set when @p pkt is a camera's announcement of this version; < 0 otherwise. */
int link_announce_parse(const uint8_t *pkt, size_t len, uint8_t *state, uint8_t *channel);

/** "IL-BW" asking for @p mhz and the TX step @p txoff into @p out (LINK_SETBW_LEN bytes); its length. */
size_t link_setbw_pack(uint8_t mhz, int8_t txoff, uint8_t *out);
/** 0 and the fields if @p pkt is a valid "IL-BW"; < 0 otherwise. */
int link_setbw_parse(const uint8_t *pkt, size_t len, uint8_t *mhz, int8_t *txoff);

typedef struct {
    uint8_t   *buf;          /* reassembly buffer (the JPEG decoder wants it 32-byte aligned) */
    uint32_t   cap;
    bool       active;       /* a frame is being collected */
    link_hdr_t cur;          /* its header */
    uint32_t   got_mask;
    uint8_t    got;
    /* counters */
    uint32_t   packets;      /* datagrams taken */
    uint32_t   bad;          /* not ours, inconsistent, or too big for buf */
    uint32_t   late;         /* belonged to an older frame */
    uint32_t   late_run;     /* late datagrams in a row */
    uint32_t   resyncs;      /* times a restarted sender was followed */
    uint32_t   dup;          /* fragment already had */
    uint32_t   frames;       /* completed */
    uint32_t   dropped;      /* abandoned unfinished */
} link_rx_t;

void link_rx_init(link_rx_t *rx, uint8_t *buf, uint32_t cap);

/** Feed one datagram. Returns 1 when it completed a frame: rx->buf holds rx->cur.frame_len bytes of
 *  JPEG, valid until the next call. 0 = taken, frame not complete yet; <0 = datagram rejected. */
int link_rx_feed(link_rx_t *rx, const uint8_t *pkt, size_t len);

#endif /* LINK_PROTO_H */
