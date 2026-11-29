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

/* Host test of the sniffer record encoder: cc -I../src proto_host.c ../src/sniffer_proto.c */
#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "sniffer_proto.h"

static int failures;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); failures++; } } while (0)

static void test_crc_check_value(void)
{
    /* CRC-16/CCITT-FALSE catalogue check value */
    CHECK(sniffer_crc16(0xFFFF, (const uint8_t *)"123456789", 9) == 0x29B1);
}

static void test_frame_record(void)
{
    const uint8_t psdu[] = { 0x41, 0x88, 0x07, 0xCD, 0xAB, 0xFF, 0xFF, 0x01, 0x00, 0x99, 0x2E, 0x77 };
    const sniffer_frame_t f = {
        .seq = 0x01020304u, .timestamp_us = 0x1122334455667788ull, .channel = 15,
        .rssi = -42, .lqi = 200, .flags = SNIFFER_FLAG_FCS_OK, .psdu_len = sizeof(psdu), .psdu = psdu,
    };
    uint8_t out[SNIFFER_MAX_RECORD];
    size_t n = sniffer_encode_frame(&f, out, sizeof(out));
    CHECK(n == SNIFFER_HDR_SIZE + SNIFFER_FRAME_META_SIZE + sizeof(psdu) + SNIFFER_CRC_SIZE);
    CHECK(out[0] == 0xA5 && out[1] == 0x15 && out[2] == SNIFFER_REC_FRAME);
    CHECK(out[3] == SNIFFER_FRAME_META_SIZE + sizeof(psdu) && out[4] == 0);
    CHECK(out[5] == 0x04 && out[8] == 0x01);             /* seq LE */
    CHECK(out[9] == 0x88 && out[16] == 0x11);            /* timestamp LE */
    CHECK(out[17] == 15 && (int8_t)out[18] == -42 && out[19] == 200 && out[20] == SNIFFER_FLAG_FCS_OK);
    CHECK(memcmp(&out[21], psdu, sizeof(psdu)) == 0);
    uint16_t crc = sniffer_crc16(0xFFFF, &out[2], n - 4);
    CHECK(out[n - 2] == (uint8_t)crc && out[n - 1] == (uint8_t)(crc >> 8));
    /* print the record so the Workbench host test can use the same bytes */
    printf("frame:");
    for (size_t i = 0; i < n; i++) printf("%02x", out[i]);
    printf("\n");
}

static void test_status_record(void)
{
    const sniffer_status_t st = { .running = 1, .channel = 26, .options = SNIFFER_OPT_BAD_FCS,
                                  .now_us = 1000000ull, .frames = 7, .dropped = 2, .bad_fcs = 1 };
    uint8_t out[64];
    size_t n = sniffer_encode_status(&st, out, sizeof(out));
    CHECK(n == SNIFFER_HDR_SIZE + SNIFFER_STATUS_SIZE + SNIFFER_CRC_SIZE);
    CHECK(out[2] == SNIFFER_REC_STATUS && out[5] == SNIFFER_PROTO_VERSION && out[6] == 1 && out[7] == 26);
    CHECK(out[9] == 0x40 && out[10] == 0x42 && out[11] == 0x0F); /* 1000000 LE */
    CHECK(out[17] == 7 && out[21] == 2 && out[25] == 1);
    printf("status:");
    for (size_t i = 0; i < n; i++) printf("%02x", out[i]);
    printf("\n");
}

static void test_estimated_flag(void)
{
    const uint8_t psdu[] = { 0x02, 0x00, 0x42, 0x11, 0x22 };
    const sniffer_frame_t f = { .seq = 1, .channel = 11, .flags = SNIFFER_FLAG_TS_ESTIMATED, .psdu_len = sizeof(psdu), .psdu = psdu };
    uint8_t out[64];
    CHECK(sniffer_encode_frame(&f, out, sizeof(out)) > 0 && out[20] == 0x08);
}

static void test_limits(void)
{
    uint8_t big[SNIFFER_MAX_RECORD];
    uint8_t psdu[255] = { 0 };
    sniffer_frame_t f = { .psdu_len = 255, .psdu = psdu };
    CHECK(sniffer_encode_frame(&f, big, sizeof(big)) == SNIFFER_MAX_RECORD);
    CHECK(sniffer_encode_frame(&f, big, sizeof(big) - 1) == 0);
    f.psdu = NULL;
    CHECK(sniffer_encode_frame(&f, big, sizeof(big)) == 0);
    sniffer_status_t st = { 0 };
    CHECK(sniffer_encode_status(&st, big, 30) == 0);
}

int main(void)
{
    test_crc_check_value();
    test_frame_record();
    test_status_record();
    test_estimated_flag();
    test_limits();
    printf(failures ? "SOME TESTS FAILED\n" : "ALL TESTS PASSED\n");
    return failures ? 1 : 0;
}
