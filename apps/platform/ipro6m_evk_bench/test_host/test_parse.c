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

/* Host test for src/bench_parse.c: sh test_host/run.sh */
#include <stdio.h>
#include <string.h>

#include "bench_parse.h"

static int s_fail;
static int s_checks;

#define CHECK(cond)                                                       \
    do {                                                                  \
        s_checks++;                                                       \
        if (!(cond)) {                                                    \
            s_fail++;                                                     \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);        \
        }                                                                 \
    } while (0)

static int parse(const char *a0, const char *a1, bench_pwr_req_t *req, const char **err)
{
    char *argv[2] = { (char *)a0, (char *)a1 };

    return bench_pwr_parse(a1 != NULL ? 2 : 1, argv, req, err);
}

static void test_states(void)
{
    static const struct { const char *word; bench_pwr_mode_t mode; uint32_t dtim; } ok[] = {
        { "idle", BENCH_PWR_IDLE, 0 }, { "cpu", BENCH_PWR_CPU, 0 },  { "rx", BENCH_PWR_RX, 0 },
        { "ps", BENCH_PWR_PS, 0 },     { "dtim1", BENCH_PWR_DTIM, 1 }, { "dtim3", BENCH_PWR_DTIM, 3 },
        { "dtim10", BENCH_PWR_DTIM, 10 }, { "pds", BENCH_PWR_PDS, 0 }, { "hbn", BENCH_PWR_HBN, 0 },
    };
    for (unsigned i = 0; i < sizeof(ok) / sizeof(ok[0]); i++) {
        bench_pwr_req_t req;
        const char *err = "x";
        char name[16];

        CHECK(parse(ok[i].word, NULL, &req, &err) == 0);
        CHECK(err == NULL);
        CHECK(req.mode == ok[i].mode);
        CHECK(req.dtim == ok[i].dtim);
        CHECK(req.seconds == BENCH_PWR_DEFAULT_S);
        CHECK(strcmp(bench_pwr_req_name(&req, name, sizeof(name)), ok[i].word) == 0);
    }
}

static void test_bad_states(void)
{
    static const char *bad[] = { "", "dtim", "dtim0", "dtim11", "dtim-1", "dtim1x", "DTIM1",
                                 "sleep", "idle ", "hbn1", "dtim01x" };
    for (unsigned i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
        bench_pwr_req_t req = { .mode = BENCH_PWR_RX, .seconds = 7, .dtim = 9 };
        const char *err = NULL;

        CHECK(parse(bad[i], NULL, &req, &err) == -1);
        CHECK(err != NULL);
        CHECK(req.mode == BENCH_PWR_RX && req.seconds == 7 && req.dtim == 9); /* untouched */
    }
}

static void test_seconds(void)
{
    bench_pwr_req_t req;
    const char *err;

    CHECK(parse("idle", "1", &req, &err) == 0 && req.seconds == 1);
    CHECK(parse("dtim10", "3600", &req, &err) == 0 && req.seconds == 3600 && req.dtim == 10);
    CHECK(parse("idle", "0", &req, &err) == -1);
    CHECK(parse("idle", "3601", &req, &err) == -1);
    CHECK(parse("idle", "-5", &req, &err) == -1);
    CHECK(parse("idle", "10s", &req, &err) == -1);
    CHECK(parse("idle", "", &req, &err) == -1);
    CHECK(parse("idle", "99999999999", &req, &err) == -1);
}

static void test_arg_count(void)
{
    char *three[3] = { "idle", "5", "x" };
    bench_pwr_req_t req;
    const char *err = NULL;

    CHECK(bench_pwr_parse(3, three, &req, &err) == -1 && err != NULL);
    CHECK(bench_pwr_parse(0, three, &req, &err) == -1);
    CHECK(bench_pwr_parse(1, NULL, &req, &err) == -1);
    CHECK(bench_pwr_parse(1, three, NULL, &err) == -1);
    CHECK(bench_pwr_parse(1, three, &req, NULL) == 0); /* err is optional */
}

static void test_links_and_math(void)
{
    CHECK(bench_pwr_link_need(BENCH_PWR_IDLE) == BENCH_LINK_DOWN);
    CHECK(bench_pwr_link_need(BENCH_PWR_CPU) == BENCH_LINK_DOWN);
    CHECK(bench_pwr_link_need(BENCH_PWR_PDS) == BENCH_LINK_DOWN);
    CHECK(bench_pwr_link_need(BENCH_PWR_HBN) == BENCH_LINK_DOWN);
    CHECK(bench_pwr_link_need(BENCH_PWR_RX) == BENCH_LINK_UP);
    CHECK(bench_pwr_link_need(BENCH_PWR_PS) == BENCH_LINK_UP);
    CHECK(bench_pwr_link_need(BENCH_PWR_DTIM) == BENCH_LINK_UP);
    CHECK(strcmp(bench_pwr_mode_name(BENCH_PWR_COUNT), "?") == 0);
    CHECK(strcmp(bench_pwr_mode_help(BENCH_PWR_COUNT), "") == 0);
    for (int m = 0; m < BENCH_PWR_COUNT; m++) {
        CHECK(strlen(bench_pwr_mode_help((bench_pwr_mode_t)m)) > 10);
    }
    CHECK(bench_dtim_period_ms(1) == 102);
    CHECK(bench_dtim_period_ms(3) == 307);
    CHECK(bench_dtim_period_ms(10) == 1024);
    CHECK(bench_chunk_count(0, 15) == 0);
    CHECK(bench_chunk_count(15, 15) == 1);
    CHECK(bench_chunk_count(16, 15) == 2);
    CHECK(bench_chunk_count(30, 15) == 2);
    CHECK(bench_chunk_count(5, 0) == 1);
}

int main(void)
{
    test_states();
    test_bad_states();
    test_seconds();
    test_arg_count();
    test_links_and_math();
    printf("bench_parse: %d checks, %d failed\n", s_checks, s_fail);
    return s_fail ? 1 : 0;
}
