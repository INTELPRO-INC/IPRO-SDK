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

/* Host tests of the IPRO NOW protocol core (src/ipro_now_frame.c): sh test_host/run.sh */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ipro_now_frame.h"

static int failures;

#define CHECK(cond)                                                                                  \
    do {                                                                                             \
        if (!(cond)) {                                                                               \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);                                   \
            failures++;                                                                              \
        }                                                                                            \
    } while (0)

static const uint8_t A[6] = { 0xc2, 0x74, 0x15, 0x00, 0x01, 0x13 };
static const uint8_t B[6] = { 0xc2, 0x74, 0x15, 0x00, 0x01, 0x3d };

static void test_build_parse_round_trip(void)
{
    uint8_t buf[INOW_FRAME_MAX], data[IPRO_NOW_MAX_DATA_LEN];
    inow_frame_t f;
    size_t n;

    for (size_t i = 0; i < sizeof(data); i++) {
        data[i] = (uint8_t)(i * 7u);
    }
    n = inow_frame_build(buf, sizeof(buf), B, A, INOW_TYPE_DATA, 0xBEEF, data, sizeof(data));
    CHECK(n == INOW_HDR_LEN + sizeof(data));
    CHECK(buf[0] == INOW_FC_ACTION && buf[1] == 0);
    CHECK(memcmp(&buf[4], B, 6) == 0 && memcmp(&buf[10], A, 6) == 0 && memcmp(&buf[16], A, 6) == 0);
    CHECK(buf[24] == INOW_CATEGORY && memcmp(&buf[25], inow_oui, 3) == 0 && buf[28] == INOW_PROTO);
    CHECK(buf[29] == ((INOW_VERSION << 4) | INOW_TYPE_DATA));
    CHECK(buf[30] == 0xEF && buf[31] == 0xBE);

    CHECK(inow_frame_parse(buf, n, &f) == 0);
    CHECK(memcmp(f.dst, B, 6) == 0 && memcmp(f.src, A, 6) == 0);
    CHECK(f.type == INOW_TYPE_DATA && f.seq == 0xBEEF && !f.retry);
    CHECK(f.len == sizeof(data) && memcmp(f.data, data, sizeof(data)) == 0);

    buf[1] |= INOW_FC1_RETRY;
    CHECK(inow_frame_parse(buf, n, &f) == 0 && f.retry);

    /* a hello carries no payload */
    n = inow_frame_build(buf, sizeof(buf), B, A, INOW_TYPE_HELLO, 1, NULL, 0);
    CHECK(n == INOW_HDR_LEN);
    CHECK(inow_frame_parse(buf, n, &f) == 0 && f.type == INOW_TYPE_HELLO && f.len == 0);
}

static void test_build_limits(void)
{
    uint8_t buf[INOW_FRAME_MAX + 8], data[IPRO_NOW_MAX_DATA_LEN + 1] = { 0 };

    CHECK(inow_frame_build(buf, sizeof(buf), B, A, INOW_TYPE_DATA, 0, data, sizeof(data)) == 0);
    CHECK(inow_frame_build(buf, INOW_HDR_LEN + 9, B, A, INOW_TYPE_DATA, 0, data, 10) == 0);
    CHECK(inow_frame_build(buf, INOW_HDR_LEN + 10, B, A, INOW_TYPE_DATA, 0, data, 10) == INOW_HDR_LEN + 10);
    CHECK(inow_frame_build(NULL, sizeof(buf), B, A, INOW_TYPE_DATA, 0, data, 10) == 0);
    CHECK(inow_frame_build(buf, sizeof(buf), B, A, INOW_TYPE_DATA, 0, NULL, 10) == 0);
}

static void test_parse_rejects(void)
{
    uint8_t buf[INOW_FRAME_MAX], bad[INOW_FRAME_MAX];
    inow_frame_t f;
    size_t n = inow_frame_build(buf, sizeof(buf), B, A, INOW_TYPE_DATA, 5, "abc", 3);

    CHECK(inow_frame_parse(buf, INOW_HDR_LEN - 1, &f) < 0); /* short */
    CHECK(inow_frame_parse(NULL, n, &f) < 0);
    struct {
        size_t at;
        uint8_t val;
    } cases[] = {
        { 0, 0x80 },                      /* beacon, not an action frame */
        { 24, 4 },                        /* public action, not vendor specific */
        { 26, 0x00 },                     /* another OUI */
        { 28, 0x41 },                     /* another protocol under our OUI */
        { 29, (2u << 4) | INOW_TYPE_DATA }, /* version 2 */
        { 29, (INOW_VERSION << 4) | 7u }, /* unknown type */
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        memcpy(bad, buf, n);
        bad[cases[i].at] = cases[i].val;
        CHECK(inow_frame_parse(bad, n, &f) < 0);
    }
    /* longer than the largest payload */
    uint8_t big[INOW_FRAME_MAX + 1];
    memcpy(big, buf, INOW_HDR_LEN);
    CHECK(inow_frame_parse(big, sizeof(big), &f) < 0);
}

static void test_table_peers(void)
{
    inow_table_t t;
    uint8_t mac[6] = { 2, 0, 0, 0, 0, 0 };

    inow_table_init(&t);
    CHECK(inow_table_peer_count(&t) == 0);
    CHECK(inow_table_add_peer(&t, A, 100) == IPRO_NOW_OK);
    CHECK(inow_table_add_peer(&t, A, 7) == IPRO_NOW_OK); /* again: no second entry, seq kept */
    CHECK(inow_table_peer_count(&t) == 1);
    CHECK(inow_table_find(&t, A) != NULL && inow_table_find(&t, A)->tx_seq == 100);
    CHECK(inow_table_find(&t, B) == NULL);
    for (unsigned i = 1; i < IPRO_NOW_MAX_PEERS; i++) {
        mac[5] = (uint8_t)i;
        CHECK(inow_table_add_peer(&t, mac, 0) == IPRO_NOW_OK);
    }
    CHECK(inow_table_peer_count(&t) == IPRO_NOW_MAX_PEERS);
    CHECK(inow_table_add_peer(&t, B, 0) == IPRO_NOW_ERR_FULL);
    CHECK(inow_table_del_peer(&t, B) == IPRO_NOW_ERR_NOT_FOUND);
    CHECK(inow_table_del_peer(&t, A) == IPRO_NOW_OK);
    CHECK(inow_table_find(&t, A) == NULL);
    CHECK(inow_table_add_peer(&t, B, 0) == IPRO_NOW_OK);
}

static void test_table_track_non_peers(void)
{
    inow_table_t t;
    uint8_t mac[6] = { 2, 0, 0, 0, 0, 0 };
    inow_sta_t *s;

    inow_table_init(&t);
    CHECK(inow_table_add_peer(&t, A, 0) == IPRO_NOW_OK);
    /* fill every remaining entry with non-peers heard at times 1, 2, ... */
    for (unsigned i = 0; i < INOW_TABLE_SIZE - 1u; i++) {
        mac[5] = (uint8_t)i;
        s = inow_table_track(&t, mac);
        CHECK(s != NULL && !s->peer);
        if (s != NULL) {
            (void)inow_sta_rx(s, 0, false, -40, 1000u + i);
        }
    }
    /* tracking one that is already there returns its entry */
    mac[5] = 3;
    s = inow_table_track(&t, mac);
    CHECK(s != NULL && s->rx_frames == 1);
    /* a new one evicts the least recently heard non-peer (mac ..:00), never the peer */
    s = inow_table_track(&t, B);
    CHECK(s != NULL && memcmp(s->mac, B, 6) == 0 && s->rx_frames == 0);
    mac[5] = 0;
    CHECK(inow_table_find(&t, mac) == NULL);
    CHECK(inow_table_find(&t, A) != NULL && inow_table_find(&t, A)->peer);
    /* adding a tracked non-peer as a peer promotes it */
    mac[5] = 5;
    CHECK(inow_table_add_peer(&t, mac, 0) == IPRO_NOW_OK);
    CHECK(inow_table_find(&t, mac)->peer && inow_table_peer_count(&t) == 2);
    /* deleting a peer that was never one */
    mac[5] = 6;
    CHECK(inow_table_del_peer(&t, mac) == IPRO_NOW_ERR_NOT_FOUND);
}

static void test_duplicates(void)
{
    inow_table_t t;
    inow_sta_t *s;

    inow_table_init(&t);
    CHECK(inow_table_add_peer(&t, A, 0) == IPRO_NOW_OK);
    s = inow_table_find(&t, A);
    CHECK(inow_sta_rx(s, 10, false, -30, 1));
    CHECK(!inow_sta_rx(s, 10, true, -30, 2));  /* the MAC's retransmission: dropped */
    CHECK(inow_sta_rx(s, 11, true, -30, 3));   /* retransmission of a frame not yet received: kept */
    CHECK(inow_sta_rx(s, 11, false, -30, 4));  /* same number without the retry bit: a new frame */
    CHECK(inow_sta_rx(s, 0xFFFF, false, -30, 5));
    CHECK(inow_sta_rx(s, 0, false, -30, 6));   /* wrap */
    CHECK(!inow_sta_rx(s, 0, true, -30, 7));
    CHECK(s->rx_frames == 7 && s->last_rx_ms == 7);
}

static void test_rssi(void)
{
    inow_sta_t s;

    memset(&s, 0, sizeof(s));
    CHECK(inow_sta_rssi(&s) == 0);
    (void)inow_sta_rx(&s, 1, false, -40, 0);
    CHECK(inow_sta_rssi(&s) == -40);
    for (int i = 0; i < 200; i++) {
        (void)inow_sta_rx(&s, (uint16_t)(i + 2), false, -60, 0);
    }
    CHECK(inow_sta_rssi(&s) == -60);
    (void)inow_sta_rx(&s, 500, false, -20, 0);
    CHECK(inow_sta_rssi(&s) > -60 && inow_sta_rssi(&s) < -50); /* smoothed: one frame moves it a little */
}

static void test_pick_channel(void)
{
    uint8_t busy[IPRO_NOW_SURVEY_CHANNELS];

    memset(busy, 50, sizeof(busy));
    CHECK(inow_pick_channel(busy) == 1);
    busy[0] = 60;
    CHECK(inow_pick_channel(busy) == 6);
    busy[5] = 60;
    CHECK(inow_pick_channel(busy) == 11);
    busy[10] = 60;
    CHECK(inow_pick_channel(busy) == 2);
    busy[8] = 3;
    CHECK(inow_pick_channel(busy) == 9);
    memset(busy, 95, sizeof(busy));
    busy[10] = 35;
    busy[0] = 35;
    CHECK(inow_pick_channel(busy) == 1);
}

static void test_rates(void)
{
    uint8_t fmt, idx;
    ipro_now_rate_t r;

    CHECK(inow_rate_hw(IPRO_NOW_RATE_6M, &fmt, &idx) && fmt == 0 && idx == 4);
    CHECK(inow_rate_hw(IPRO_NOW_RATE_54M, &fmt, &idx) && fmt == 0 && idx == 11);
    CHECK(inow_rate_hw(IPRO_NOW_RATE_MCS0, &fmt, &idx) && fmt == 2 && idx == 0);
    CHECK(inow_rate_hw(IPRO_NOW_RATE_MCS7, &fmt, &idx) && fmt == 2 && idx == 7);
    CHECK(!inow_rate_hw(IPRO_NOW_RATE_COUNT, &fmt, &idx));
    CHECK(inow_rate_parse("54m", &r) && r == IPRO_NOW_RATE_54M);
    CHECK(inow_rate_parse("mcs7", &r) && r == IPRO_NOW_RATE_MCS7);
    CHECK(!inow_rate_parse("11m", &r) && !inow_rate_parse("mcs8", &r) && !inow_rate_parse(NULL, &r));
    for (int i = 0; i < IPRO_NOW_RATE_COUNT; i++) {
        CHECK(inow_rate_parse(inow_rate_name((ipro_now_rate_t)i), &r) && r == (ipro_now_rate_t)i);
    }
    CHECK(strcmp(inow_rate_name(IPRO_NOW_RATE_COUNT), "?") == 0);
}

static void test_hello_channel(void)
{
    uint8_t buf[INOW_FRAME_MAX], ch = 3, bad[2] = { 0, 15 };
    inow_frame_t f;
    inow_sta_t s;
    size_t n;

    memset(&s, 0, sizeof(s));
    n = inow_frame_build(buf, sizeof(buf), B, A, INOW_TYPE_HELLO, 5, &ch, 1);
    CHECK(n == INOW_HDR_LEN + 1u && inow_frame_parse(buf, n, &f) == 0 && f.type == INOW_TYPE_HELLO);
    inow_sta_hello(&s, f.data, f.len);
    CHECK(s.hello_channel == 3 && s.hellos == 1);
    /* an old peer's empty hello, or a value that is no channel, changes nothing */
    inow_sta_hello(&s, NULL, 0);
    inow_sta_hello(&s, f.data, 0);
    inow_sta_hello(&s, &bad[0], 1);
    inow_sta_hello(&s, &bad[1], 1);
    CHECK(s.hello_channel == 3 && s.hellos == 1);
    ch = 14;
    inow_sta_hello(&s, &ch, 1);
    CHECK(s.hello_channel == 14 && s.hellos == 2);
}

static void test_bandwidth(void)
{
    ipro_now_bw_t bw = IPRO_NOW_BW_COUNT;

    CHECK(inow_bw_mhz(IPRO_NOW_BW_20MHZ) == 20 && inow_bw_mhz(IPRO_NOW_BW_10MHZ) == 10);
    CHECK(inow_bw_mhz(IPRO_NOW_BW_5MHZ) == 5 && inow_bw_mhz(IPRO_NOW_BW_COUNT) == 0);
    CHECK(inow_bw_parse("20", &bw) && bw == IPRO_NOW_BW_20MHZ);
    CHECK(inow_bw_parse("10m", &bw) && bw == IPRO_NOW_BW_10MHZ);
    CHECK(inow_bw_parse("5mhz", &bw) && bw == IPRO_NOW_BW_5MHZ);
    bw = IPRO_NOW_BW_COUNT;
    CHECK(!inow_bw_parse("40", &bw) && !inow_bw_parse("0", &bw) && !inow_bw_parse("", &bw));
    CHECK(!inow_bw_parse("-5", &bw) && !inow_bw_parse(" 5", &bw) && !inow_bw_parse("5k", &bw));
    CHECK(!inow_bw_parse("10mhzz", &bw) && !inow_bw_parse("99999999999999999999", &bw));
    CHECK(!inow_bw_parse(NULL, &bw) && bw == IPRO_NOW_BW_COUNT);
    for (int i = 0; i < IPRO_NOW_BW_COUNT; i++) {
        char s[8];
        snprintf(s, sizeof(s), "%u", (unsigned)inow_bw_mhz((ipro_now_bw_t)i));
        CHECK(inow_bw_parse(s, &bw) && bw == (ipro_now_bw_t)i);
    }
}

static void test_mac_parse(void)
{
    uint8_t m[6];

    CHECK(inow_mac_parse("c2:74:15:00:01:3d", m) && memcmp(m, B, 6) == 0);
    CHECK(inow_mac_parse("C2:74:15:00:01:3D", m) && memcmp(m, B, 6) == 0);
    CHECK(!inow_mac_parse("c2:74:15:00:01", m));
    CHECK(!inow_mac_parse("c2:74:15:00:01:3d:00", m));
    CHECK(!inow_mac_parse("c2-74-15-00-01-3d", m));
    CHECK(!inow_mac_parse("g2:74:15:00:01:3d", m));
    CHECK(!inow_mac_parse(NULL, m));
}

static void test_broadcast(void)
{
    static const uint8_t BC[6] = { 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF };
    static const uint8_t MC[6] = { 0x01, 0x00, 0x5E, 0x00, 0x00, 0x01 };
    uint8_t buf[INOW_FRAME_MAX], msg[4] = { 1, 2, 3, 4 };
    inow_frame_t f;
    inow_sta_t s;
    size_t n;

    CHECK(inow_mac_is_broadcast(BC));
    CHECK(!inow_mac_is_broadcast(MC) && !inow_mac_is_broadcast(A) && !inow_mac_is_broadcast(NULL));

    /* A1 broadcast, A2 the sender, A3 zero (the BSSID of an unconnected station) */
    n = inow_frame_build(buf, sizeof(buf), BC, A, INOW_TYPE_DATA, 7, msg, sizeof(msg));
    CHECK(n == INOW_HDR_LEN + sizeof(msg));
    CHECK(memcmp(&buf[4], BC, 6) == 0 && memcmp(&buf[10], A, 6) == 0);
    for (int i = 16; i < 22; i++) {
        CHECK(buf[i] == 0x00);
    }
    CHECK(inow_frame_parse(buf, n, &f) == 0 && inow_mac_is_broadcast(f.dst) && memcmp(f.src, A, 6) == 0);
    CHECK(f.seq == 7 && f.len == sizeof(msg) && memcmp(f.data, msg, sizeof(msg)) == 0);

    /* a broadcast in between does not hide the retransmission of a unicast frame */
    memset(&s, 0, sizeof(s));
    CHECK(inow_sta_rx(&s, 100, false, -20, 1));
    inow_sta_heard(&s, -30, 2);
    CHECK(s.rx_frames == 2 && s.last_rx_ms == 2 && s.rx_seq == 100);
    CHECK(!inow_sta_rx(&s, 100, true, -20, 3));
    /* the first frame heard sets the RSSI */
    memset(&s, 0, sizeof(s));
    inow_sta_heard(&s, -40, 5);
    CHECK(s.rssi_valid && inow_sta_rssi(&s) == -40 && !s.rx_seq_valid);
}

int main(void)
{
    test_build_parse_round_trip();
    test_build_limits();
    test_parse_rejects();
    test_table_peers();
    test_table_track_non_peers();
    test_duplicates();
    test_rssi();
    test_pick_channel();
    test_rates();
    test_bandwidth();
    test_hello_channel();
    test_mac_parse();
    test_broadcast();
    if (failures != 0) {
        printf("test_frame: %d failure(s)\n", failures);
        return 1;
    }
    printf("test_frame: all passed\n");
    return 0;
}
