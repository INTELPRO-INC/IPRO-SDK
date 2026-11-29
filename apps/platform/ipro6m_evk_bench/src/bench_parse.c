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
 * @file bench_parse.c
 * @brief `bench pwr` state names and argument checks (pure C, host-tested).
 */
#include "bench_parse.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    const char *name;
    const char *help;
    bench_link_need_t link;
} mode_info_t;

static const mode_info_t s_modes[BENCH_PWR_COUNT] = {
    [BENCH_PWR_IDLE] = { "idle", "Wi-Fi not connected, CPU idle (waits for interrupts)", BENCH_LINK_DOWN },
    [BENCH_PWR_CPU] = { "cpu", "Wi-Fi not connected, CPU busy loop at 240 MHz", BENCH_LINK_DOWN },
    [BENCH_PWR_RX] = { "rx", "connected, power save off: receiver always on", BENCH_LINK_UP },
    [BENCH_PWR_PS] = { "ps", "connected, Wi-Fi power save, CPU idle (no PDS)", BENCH_LINK_UP },
    [BENCH_PWR_DTIM] = { "dtim", "connected, DTIM standby: PDS, wakes every <n> beacons (n = 1..10)",
                         BENCH_LINK_UP },
    [BENCH_PWR_PDS] = { "pds", "Wi-Fi not connected, PDS sleep, timer wake, then the chip restarts", BENCH_LINK_DOWN },
    [BENCH_PWR_HBN] = { "hbn", "hibernate, the chip restarts after the time", BENCH_LINK_DOWN },
};

/* Accepts a decimal number with no sign, no spaces and no trailing characters. */
static int parse_uint(const char *text, uint32_t *out)
{
    char *end = NULL;
    unsigned long v;

    if (text == NULL || text[0] < '0' || text[0] > '9') {
        return -1;
    }
    v = strtoul(text, &end, 10);
    if (end == NULL || *end != '\0' || v > 0xFFFFFFFFul) {
        return -1;
    }
    *out = (uint32_t)v;
    return 0;
}

/* "dtim<n>": n = 1 .. BENCH_DTIM_MAX. Returns 0 and sets *dtim, or -1. */
static int parse_dtim(const char *word, uint32_t *dtim)
{
    uint32_t n;

    if (strncmp(word, "dtim", 4) != 0 || parse_uint(word + 4, &n) != 0) {
        return -1;
    }
    if (n < 1u || n > BENCH_DTIM_MAX) {
        return -1;
    }
    *dtim = n;
    return 0;
}

static int parse_mode(const char *word, bench_pwr_req_t *req)
{
    for (int m = 0; m < BENCH_PWR_COUNT; m++) {
        if (m != BENCH_PWR_DTIM && strcmp(word, s_modes[m].name) == 0) {
            req->mode = (bench_pwr_mode_t)m;
            return 0;
        }
    }
    if (parse_dtim(word, &req->dtim) == 0) {
        req->mode = BENCH_PWR_DTIM;
        return 0;
    }
    return -1;
}

int bench_pwr_parse(int argc, char *const argv[], bench_pwr_req_t *out, const char **err)
{
    bench_pwr_req_t req = { .mode = BENCH_PWR_IDLE, .seconds = BENCH_PWR_DEFAULT_S, .dtim = 0u };
    const char *dummy;

    if (err == NULL) {
        err = &dummy;
    }
    if (out == NULL || argc < 1 || argv == NULL || argv[0] == NULL) {
        *err = "missing state";
        return -1;
    }
    if (argc > 2) {
        *err = "too many arguments";
        return -1;
    }
    if (parse_mode(argv[0], &req) != 0) {
        *err = "unknown state (idle, cpu, rx, ps, dtim1..dtim10, pds, hbn)";
        return -1;
    }
    if (argc == 2) {
        if (parse_uint(argv[1], &req.seconds) != 0 || req.seconds < BENCH_PWR_MIN_S ||
            req.seconds > BENCH_PWR_MAX_S) {
            *err = "seconds must be 1..3600";
            return -1;
        }
    }
    *out = req;
    *err = NULL;
    return 0;
}

const char *bench_pwr_mode_name(bench_pwr_mode_t mode)
{
    return (mode >= 0 && mode < BENCH_PWR_COUNT) ? s_modes[mode].name : "?";
}

const char *bench_pwr_req_name(const bench_pwr_req_t *req, char *buf, uint32_t size)
{
    if (buf == NULL || size == 0u) {
        return "";
    }
    if (req == NULL) {
        buf[0] = '\0';
    } else if (req->mode == BENCH_PWR_DTIM) {
        snprintf(buf, size, "dtim%lu", (unsigned long)req->dtim);
    } else {
        snprintf(buf, size, "%s", bench_pwr_mode_name(req->mode));
    }
    return buf;
}

const char *bench_pwr_mode_help(bench_pwr_mode_t mode)
{
    return (mode >= 0 && mode < BENCH_PWR_COUNT) ? s_modes[mode].help : "";
}

bench_link_need_t bench_pwr_link_need(bench_pwr_mode_t mode)
{
    return (mode >= 0 && mode < BENCH_PWR_COUNT) ? s_modes[mode].link : BENCH_LINK_DOWN;
}

uint32_t bench_dtim_period_ms(uint32_t dtim)
{
    /* 1 TU = 1.024 ms, beacon interval 100 TU = 102.4 ms */
    return (dtim * 1024u) / 10u;
}

uint32_t bench_chunk_count(uint32_t total_s, uint32_t chunk_s)
{
    if (total_s == 0u) {
        return 0u;
    }
    if (chunk_s == 0u) {
        return 1u;
    }
    return (total_s + chunk_s - 1u) / chunk_s;
}
