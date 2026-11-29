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

/* Host test for the stored pairing's record format (src/link_pair.c). */
#include <stdio.h>
#include <string.h>

#include "link_pair.h"

static int failures;

#define CHECK(c)                                                                                     \
    do {                                                                                             \
        if (!(c)) {                                                                                  \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c);                                      \
            failures++;                                                                              \
        }                                                                                            \
    } while (0)

static const uint8_t CAM[6] = { 0xC2, 0x74, 0x15, 0x00, 0x01, 0x3D };
static const uint8_t RX[6] = { 0xC2, 0x74, 0x15, 0x00, 0x01, 0x13 };

static void test_round_trip(void)
{
    link_pair_t p = { LINK_PAIR_RECEIVER, 3, { 0 } }, q;
    uint8_t rec[LINK_PAIR_REC_LEN];

    memcpy(p.peer, CAM, 6);
    CHECK(link_pair_encode(&p, rec) == LINK_PAIR_REC_LEN);
    CHECK(rec[0] == 'I' && rec[1] == 'L' && rec[2] == 'P' && rec[3] == 1 && rec[4] == 2 && rec[5] == 3);
    CHECK(memcmp(&rec[6], CAM, 6) == 0);
    memset(&q, 0, sizeof(q));
    CHECK(link_pair_decode(rec, sizeof(rec), &q) && link_pair_equal(&p, &q));

    p.role = LINK_PAIR_CAMERA;
    p.channel = 13;
    memcpy(p.peer, RX, 6);
    CHECK(link_pair_encode(&p, rec) == LINK_PAIR_REC_LEN && link_pair_decode(rec, sizeof(rec), &q));
    CHECK(q.role == LINK_PAIR_CAMERA && q.channel == 13 && memcmp(q.peer, RX, 6) == 0);
}

static void test_encode_rejects(void)
{
    link_pair_t p = { LINK_PAIR_CAMERA, 1, { 0 } };
    uint8_t rec[LINK_PAIR_REC_LEN];

    CHECK(link_pair_encode(&p, rec) == 0); /* zero address */
    memcpy(p.peer, RX, 6);
    p.peer[0] |= 1u;
    CHECK(link_pair_encode(&p, rec) == 0); /* group address */
    memcpy(p.peer, RX, 6);
    p.channel = 0;
    CHECK(link_pair_encode(&p, rec) == 0);
    p.channel = 14;
    CHECK(link_pair_encode(&p, rec) == 0);
    p.channel = 6;
    p.role = (link_pair_role_t)0;
    CHECK(link_pair_encode(&p, rec) == 0);
    p.role = (link_pair_role_t)3;
    CHECK(link_pair_encode(&p, rec) == 0);
    p.role = LINK_PAIR_RECEIVER;
    CHECK(link_pair_encode(NULL, rec) == 0 && link_pair_encode(&p, NULL) == 0);
    CHECK(link_pair_encode(&p, rec) == LINK_PAIR_REC_LEN);
}

static void test_decode_rejects(void)
{
    link_pair_t p = { LINK_PAIR_RECEIVER, 6, { 0 } }, q;
    uint8_t rec[LINK_PAIR_REC_LEN], bad[LINK_PAIR_REC_LEN];

    memcpy(p.peer, CAM, 6);
    (void)link_pair_encode(&p, rec);
    CHECK(!link_pair_decode(rec, sizeof(rec) - 1u, &q) && !link_pair_decode(NULL, sizeof(rec), &q));
    CHECK(!link_pair_decode(rec, sizeof(rec), NULL));
    for (size_t i = 0; i < 6; i++) { /* magic, version, role, channel */
        memcpy(bad, rec, sizeof(bad));
        bad[i] ^= 0xFFu;
        CHECK(!link_pair_decode(bad, sizeof(bad), &q));
    }
    memset(bad, 0xFF, sizeof(bad)); /* erased flash */
    CHECK(!link_pair_decode(bad, sizeof(bad), &q));
    memcpy(bad, rec, sizeof(bad));
    memset(&bad[6], 0, 6);
    CHECK(!link_pair_decode(bad, sizeof(bad), &q));
}

static void test_equal_and_names(void)
{
    link_pair_t a = { LINK_PAIR_RECEIVER, 6, { 0 } }, b;

    memcpy(a.peer, CAM, 6);
    b = a;
    CHECK(link_pair_equal(&a, &b));
    b.channel = 7;
    CHECK(!link_pair_equal(&a, &b));
    b = a;
    b.peer[5] ^= 1u;
    CHECK(!link_pair_equal(&a, &b));
    b = a;
    b.role = LINK_PAIR_CAMERA;
    CHECK(!link_pair_equal(&a, &b));
    CHECK(strcmp(link_pair_role_name(LINK_PAIR_CAMERA), "camera") == 0);
    CHECK(strcmp(link_pair_role_name(LINK_PAIR_RECEIVER), "receiver") == 0);
    CHECK(strcmp(link_pair_role_name((link_pair_role_t)0), "?") == 0);
}

int main(void)
{
    test_round_trip();
    test_encode_rejects();
    test_decode_rejects();
    test_equal_and_names();
    if (failures != 0) {
        printf("link_pair_test: %d failure(s)\n", failures);
        return 1;
    }
    printf("link_pair_test: all passed\n");
    return 0;
}
