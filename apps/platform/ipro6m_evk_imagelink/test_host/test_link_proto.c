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

/*
 * Host test for the image-link datagram format and reassembly (src/link_proto.c).
 *
 *   sh apps/platform/ipro6m_evk_imagelink/test_host/run.sh
 */
#include <stdio.h>
#include <string.h>

#include "link_proto.h"

static int s_fail, s_run;

#define CHECK(c, ...)                      \
    do {                                   \
        s_run++;                           \
        if (!(c)) {                        \
            printf("FAIL %d: ", __LINE__); \
            printf(__VA_ARGS__);           \
            printf("\n");                  \
            s_fail++;                      \
        }                                  \
    } while (0)

static uint8_t s_jpeg[20000];
static uint8_t s_pkt[LINK_MAX_FRAGS][LINK_HDR_BYTES + LINK_MAX_PAYLOAD];
static size_t s_len[LINK_MAX_FRAGS];
static uint8_t s_buf[32768];

/* Split s_jpeg[0..len) as frame @p id into s_pkt[]; returns the fragment count. */
static uint8_t make_frame(uint16_t id, uint32_t len)
{
    link_hdr_t h = { .flags = LINK_FLAG_VFLIP, .frame_id = id, .frame_len = len, .width = 320, .height = 176 };
    h.frag_cnt = link_frag_count(len);
    for (uint8_t i = 0; i < h.frag_cnt; i++) {
        s_len[i] = link_pack(&h, i, s_jpeg, s_pkt[i]);
    }
    return h.frag_cnt;
}

static void test_counts(void)
{
    CHECK(link_frag_count(0) == 0, "empty frame");
    CHECK(link_frag_count(1) == 1, "1 byte");
    CHECK(link_frag_count(LINK_MAX_PAYLOAD) == 1, "exactly one payload");
    CHECK(link_frag_count(LINK_MAX_PAYLOAD + 1) == 2, "one byte more");
    CHECK(link_frag_count(LINK_MAX_PAYLOAD * LINK_MAX_FRAGS) == LINK_MAX_FRAGS, "largest frame");
    CHECK(link_frag_count(LINK_MAX_PAYLOAD * LINK_MAX_FRAGS + 1) == 0, "too big");
}

static void test_header(void)
{
    link_hdr_t h = { .flags = 1, .frame_id = 0xBEEF, .frag_idx = 2, .frag_cnt = 7, .frame_len = 9000,
                     .width = 320, .height = 176 }, p;
    uint8_t pkt[LINK_HDR_BYTES + LINK_MAX_PAYLOAD];
    size_t n = link_pack(&h, 2, s_jpeg, pkt);

    CHECK(n == LINK_HDR_BYTES + LINK_MAX_PAYLOAD, "middle fragment full size (%u)", (unsigned)n);
    CHECK(pkt[0] == 0x49 && pkt[1] == 0x4C && pkt[2] == 1, "magic and version, big-endian");
    CHECK(pkt[4] == 0xBE && pkt[5] == 0xEF && pkt[8] == 0 && pkt[10] == 0x23 && pkt[11] == 0x28, "id, length");
    CHECK(link_hdr_parse(pkt, n, &p) == 0, "parses");
    CHECK(p.frame_id == 0xBEEF && p.frag_idx == 2 && p.frag_cnt == 7 && p.frame_len == 9000 && p.width == 320 &&
          p.height == 176 && p.flags == 1, "round trip");
    CHECK(memcmp(pkt + LINK_HDR_BYTES, s_jpeg + 2 * LINK_MAX_PAYLOAD, LINK_MAX_PAYLOAD) == 0, "payload slice");
    CHECK(link_pack(&h, 7, s_jpeg, pkt) == 0, "index past the count");

    n = link_pack(&h, 6, s_jpeg, pkt);
    CHECK(n == LINK_HDR_BYTES + (9000 - 6 * LINK_MAX_PAYLOAD), "last fragment carries the rest (%u)", (unsigned)n);

    pkt[0] = 0;
    CHECK(link_hdr_parse(pkt, n, &p) < 0, "bad magic");
    pkt[0] = 0x49;
    CHECK(link_hdr_parse(pkt, LINK_HDR_BYTES - 1, &p) < 0, "short datagram");
    CHECK(link_hdr_parse(pkt, n - 1, &p) < 0, "payload length does not match the fragment");
}

static void test_in_order(void)
{
    link_rx_t rx;
    uint8_t n;
    int r = 0;

    for (unsigned i = 0; i < sizeof(s_jpeg); i++) {
        s_jpeg[i] = (uint8_t)(i * 7 + 3);
    }
    link_rx_init(&rx, s_buf, sizeof(s_buf));
    n = make_frame(1, 9000);
    for (uint8_t i = 0; i < n; i++) {
        r = link_rx_feed(&rx, s_pkt[i], s_len[i]);
        CHECK(r == (i + 1 == n ? 1 : 0), "fragment %u returns %d", i, r);
    }
    CHECK(rx.cur.frame_len == 9000 && memcmp(s_buf, s_jpeg, 9000) == 0, "frame rebuilt");
    CHECK(rx.cur.width == 320 && rx.cur.height == 176 && (rx.cur.flags & LINK_FLAG_VFLIP), "frame header kept");
    CHECK(rx.frames == 1 && rx.dropped == 0 && rx.packets == n, "counters");
}

static void test_out_of_order_and_dup(void)
{
    link_rx_t rx;
    uint8_t n;
    int r;

    link_rx_init(&rx, s_buf, sizeof(s_buf));
    n = make_frame(5, 6000); /* 5 fragments */
    CHECK(link_rx_feed(&rx, s_pkt[3], s_len[3]) == 0, "3");
    CHECK(link_rx_feed(&rx, s_pkt[0], s_len[0]) == 0, "0");
    CHECK(link_rx_feed(&rx, s_pkt[3], s_len[3]) == 0 && rx.dup == 1, "duplicate counted, ignored");
    CHECK(link_rx_feed(&rx, s_pkt[4], s_len[4]) == 0, "4");
    CHECK(link_rx_feed(&rx, s_pkt[2], s_len[2]) == 0, "2");
    r = link_rx_feed(&rx, s_pkt[1], s_len[1]);
    CHECK(r == 1 && memcmp(s_buf, s_jpeg, 6000) == 0, "any order completes the frame (%d of %u)", r, n);
}

static void test_loss_and_late(void)
{
    link_rx_t rx;
    uint8_t n;

    link_rx_init(&rx, s_buf, sizeof(s_buf));
    n = make_frame(10, 9000);
    for (uint8_t i = 0; i + 1 < n; i++) { /* the last fragment is lost */
        (void)link_rx_feed(&rx, s_pkt[i], s_len[i]);
    }
    uint8_t keep_len_idx = (uint8_t)(n - 1);
    static uint8_t late[LINK_HDR_BYTES + LINK_MAX_PAYLOAD];
    size_t late_len = s_len[keep_len_idx];
    memcpy(late, s_pkt[keep_len_idx], late_len);

    n = make_frame(11, 3000); /* the next frame starts: frame 10 is abandoned */
    CHECK(link_rx_feed(&rx, s_pkt[0], s_len[0]) == 0 && rx.dropped == 1, "newer id drops the unfinished frame");
    CHECK(link_rx_feed(&rx, late, late_len) < 0 && rx.late == 1, "the lost fragment arriving late is ignored");
    CHECK(link_rx_feed(&rx, s_pkt[1], s_len[1]) == 0, "frame 11 continues");
    CHECK(link_rx_feed(&rx, s_pkt[2], s_len[2]) == 1 && memcmp(s_buf, s_jpeg, 3000) == 0, "frame 11 completes");
    (void)n;
}

static void test_wrap_and_limits(void)
{
    link_rx_t rx;
    uint8_t n;
    uint8_t small[1000];

    link_rx_init(&rx, s_buf, sizeof(s_buf));
    n = make_frame(0xFFFF, 1000);
    CHECK(n == 1 && link_rx_feed(&rx, s_pkt[0], s_len[0]) == 1, "frame 0xFFFF");
    n = make_frame(0x0000, 1000);
    CHECK(link_rx_feed(&rx, s_pkt[0], s_len[0]) == 1, "id wraps to 0: newer, not late");

    link_rx_init(&rx, small, sizeof(small));
    n = make_frame(3, 2000); /* does not fit a 1000-byte buffer */
    CHECK(link_rx_feed(&rx, s_pkt[0], s_len[0]) < 0 && rx.bad == 1, "frame larger than the buffer rejected");
    (void)n;
}

/* The sender restarted: its ids begin again far below the last one shown. After a burst of "late"
 * datagrams the receiver must follow the new stream instead of ignoring it until the ids catch up. */
static void test_sender_restart(void)
{
    link_rx_t rx;
    int shown = 0;

    link_rx_init(&rx, s_buf, sizeof(s_buf));
    (void)make_frame(5000, 1000);
    CHECK(link_rx_feed(&rx, s_pkt[0], s_len[0]) == 1, "frame 5000 shown");
    for (uint16_t id = 0; id < 40 && shown == 0; id++) {
        (void)make_frame(id, 1000);
        shown = link_rx_feed(&rx, s_pkt[0], s_len[0]) == 1;
    }
    CHECK(shown, "a restarted sender is followed within a burst of late datagrams (late %u)", (unsigned)rx.late);
    CHECK(rx.late <= LINK_RESYNC_LATE, "no more than LINK_RESYNC_LATE ignored (%u)", (unsigned)rx.late);
}

/* The same restart while a frame is half collected: the resync must still come after LINK_RESYNC_LATE
 * late datagrams (not twice that) and count once. */
static void test_sender_restart_mid_frame(void)
{
    link_rx_t rx;
    int shown = 0;
    uint16_t id;

    link_rx_init(&rx, s_buf, sizeof(s_buf));
    (void)make_frame(4999, 1000);
    CHECK(link_rx_feed(&rx, s_pkt[0], s_len[0]) == 1, "frame 4999 shown");
    (void)make_frame(5000, 3000);
    CHECK(link_rx_feed(&rx, s_pkt[0], s_len[0]) == 0 && rx.active, "frame 5000 half collected");
    for (id = 0; id < 40 && shown == 0; id++) {
        (void)make_frame(id, 1000);
        shown = link_rx_feed(&rx, s_pkt[0], s_len[0]) == 1;
    }
    CHECK(shown, "a restarted sender is followed from mid-frame");
    CHECK(id <= LINK_RESYNC_LATE, "followed within LINK_RESYNC_LATE datagrams (took %u)", (unsigned)id);
    CHECK(rx.resyncs == 1, "one resync counted (%u)", (unsigned)rx.resyncs);
    CHECK(rx.dropped == 1, "the half frame counted as dropped once (%u)", (unsigned)rx.dropped);
}

/* The receiver's hello: exactly the 8 bytes, and never mistaken for a frame datagram (or the reverse). */
static void test_hello(void)
{
    link_rx_t rx;
    uint8_t hello[LINK_HELLO_LEN + 1];

    memcpy(hello, LINK_HELLO, LINK_HELLO_LEN);
    CHECK(link_is_hello(hello, LINK_HELLO_LEN), "hello recognised");
    CHECK(!link_is_hello(hello, LINK_HELLO_LEN - 1), "short hello rejected");
    CHECK(!link_is_hello(hello, LINK_HELLO_LEN + 1), "long hello rejected");
    hello[3] ^= 1;
    CHECK(!link_is_hello(hello, LINK_HELLO_LEN), "altered hello rejected");
    CHECK(!link_is_hello(NULL, LINK_HELLO_LEN), "NULL rejected");
    (void)make_frame(1, 1000);
    CHECK(!link_is_hello(s_pkt[0], s_len[0]), "a frame datagram is not a hello");
    link_rx_init(&rx, s_buf, sizeof(s_buf));
    CHECK(link_rx_feed(&rx, (const uint8_t *)LINK_HELLO, LINK_HELLO_LEN) < 0 && rx.bad == 1,
          "a hello fed to the reassembler is rejected as bad");
}

static void test_announce(void)
{
    uint8_t a[LINK_ANNOUNCE_LEN + 1], st = 9, ch = 0;

    CHECK(link_announce_pack(LINK_CAM_BUSY, 11, a) == LINK_ANNOUNCE_LEN, "announce length");
    CHECK(link_announce_parse(a, LINK_ANNOUNCE_LEN, &st, &ch) == 0 && st == LINK_CAM_BUSY && ch == 11,
          "busy announce parsed with its channel");
    (void)link_announce_pack(LINK_CAM_FREE, 3, a);
    CHECK(link_announce_parse(a, LINK_ANNOUNCE_LEN, &st, &ch) == 0 && st == LINK_CAM_FREE && ch == 3,
          "free announce parsed with its channel");
    CHECK(link_announce_parse(a, LINK_ANNOUNCE_LEN - 1, &st, &ch) < 0, "short announce rejected");
    CHECK(link_announce_parse(a, LINK_ANNOUNCE_LEN + 1, &st, &ch) < 0, "long announce rejected");
    CHECK(link_announce_parse(NULL, LINK_ANNOUNCE_LEN, &st, &ch) < 0, "NULL rejected");
    a[7] = 2;
    CHECK(link_announce_parse(a, LINK_ANNOUNCE_LEN, &st, &ch) < 0, "unknown state rejected");
    a[7] = 0;
    a[8] = 0;
    CHECK(link_announce_parse(a, LINK_ANNOUNCE_LEN, &st, &ch) < 0, "channel 0 rejected");
    a[8] = 15;
    CHECK(link_announce_parse(a, LINK_ANNOUNCE_LEN, &st, &ch) < 0, "channel 15 rejected");
    a[8] = 3;
    a[6] = LINK_VERSION + 1;
    CHECK(link_announce_parse(a, LINK_ANNOUNCE_LEN, &st, &ch) < 0, "other version rejected");
    CHECK(link_announce_parse((const uint8_t *)LINK_HELLO, LINK_HELLO_LEN, &st, &ch) < 0, "a hello is not an announce");
    (void)link_announce_pack(LINK_CAM_FREE, 1, a);
    CHECK(!link_is_hello(a, LINK_ANNOUNCE_LEN), "an announce is not a hello");
}

static void test_setbw(void)
{
    uint8_t p[LINK_SETBW_LEN], mhz = 0;
    int8_t off = 0;

    CHECK(link_setbw_pack(5, 0, p) == LINK_SETBW_LEN, "setbw length");
    CHECK(link_setbw_parse(p, sizeof(p), &mhz, &off) == 0 && mhz == 5 && off == 0, "setbw 5 MHz, step 0");
    (void)link_setbw_pack(10, -24, p);
    CHECK(link_setbw_parse(p, sizeof(p), &mhz, &off) == 0 && mhz == 10 && off == -24, "negative step");
    (void)link_setbw_pack(20, LINK_TXOFF_KEEP, p);
    CHECK(link_setbw_parse(p, sizeof(p), &mhz, &off) == 0 && mhz == 20 && off == LINK_TXOFF_KEEP, "keep");
    CHECK(link_setbw_parse(p, sizeof(p), NULL, NULL) == 0, "fields optional");
    CHECK(link_setbw_parse(p, sizeof(p) - 1u, &mhz, &off) == -1 && link_setbw_parse(NULL, 8, &mhz, &off) == -1,
          "short or missing");
    CHECK(link_is_hello(p, sizeof(p)) == false, "not a hello though 8 bytes");
    (void)link_setbw_pack(40, 0, p);
    CHECK(link_setbw_parse(p, sizeof(p), &mhz, &off) == -2, "40 MHz refused");
    (void)link_setbw_pack(5, 25, p);
    CHECK(link_setbw_parse(p, sizeof(p), &mhz, &off) == -2, "step over +24 refused");
    (void)link_setbw_pack(5, -49, p);
    CHECK(link_setbw_parse(p, sizeof(p), &mhz, &off) == -2, "step under -48 refused");
    (void)link_setbw_pack(5, 0, p);
    p[5] = 2;
    CHECK(link_setbw_parse(p, sizeof(p), &mhz, &off) == -2, "other version refused");
    p[5] = LINK_VERSION;
    p[0] = 'X';
    CHECK(link_setbw_parse(p, sizeof(p), &mhz, &off) == -1, "other magic refused");
}

int main(void)
{
    test_counts();
    test_header();
    test_in_order();
    test_out_of_order_and_dup();
    test_loss_and_late();
    test_wrap_and_limits();
    test_sender_restart();
    test_sender_restart_mid_frame();
    test_hello();
    test_announce();
    test_setbw();
    printf("%s: link_proto %d checks, %d failed\n", s_fail ? "FAILED" : "OK", s_run, s_fail);
    return s_fail != 0;
}
