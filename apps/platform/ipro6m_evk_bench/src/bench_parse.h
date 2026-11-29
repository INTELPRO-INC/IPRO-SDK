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
 * @file bench_parse.h
 * @brief The power states of `bench pwr` and the parsing of its arguments.
 *
 * Pure C with no SDK includes, so test_host/ checks it on the PC.
 *
 *   bench pwr <state> [seconds]
 *
 * state: idle | cpu | rx | ps | dtim1 .. dtim10 | pds | hbn. seconds: 1 .. 3600, default 30.
 */
#ifndef BENCH_PARSE_H
#define BENCH_PARSE_H

#include <stdbool.h>
#include <stdint.h>

#define BENCH_PWR_DEFAULT_S 30u
#define BENCH_PWR_MIN_S     1u
#define BENCH_PWR_MAX_S     3600u
#define BENCH_DTIM_MAX      10u

typedef enum {
    BENCH_PWR_IDLE = 0, /* Wi-Fi not connected, CPU waits for interrupts (WFI) */
    BENCH_PWR_CPU,      /* Wi-Fi not connected, CPU runs a busy loop at full clock */
    BENCH_PWR_RX,       /* connected, power save off: the receiver is always on */
    BENCH_PWR_PS,       /* connected, Wi-Fi power save, CPU idle (no PDS) */
    BENCH_PWR_DTIM,     /* connected, DTIM standby: PDS between the beacons it listens to */
    BENCH_PWR_PDS,      /* Wi-Fi not connected, PDS with a timer wake, then a restart (Wi-Fi was powered down) */
    BENCH_PWR_HBN,      /* Wi-Fi off, hibernate: the chip restarts when the time is up */
    BENCH_PWR_COUNT
} bench_pwr_mode_t;

/** What the power state needs from the Wi-Fi link before it starts. */
typedef enum {
    BENCH_LINK_DOWN = 0, /* not connected: the state disconnects first if needed */
    BENCH_LINK_UP,       /* connected with an IP address: the state refuses to start otherwise */
} bench_link_need_t;

typedef struct {
    bench_pwr_mode_t mode;
    uint32_t seconds;
    uint32_t dtim; /* BENCH_PWR_DTIM: beacons per wake, 1 .. BENCH_DTIM_MAX; 0 for the others */
} bench_pwr_req_t;

/**
 * Parse the words after `pwr`: argv[0] = state, argv[1] = seconds (optional).
 * Returns 0 and fills *out, or -1 with *err set to a one-line reason.
 */
int bench_pwr_parse(int argc, char *const argv[], bench_pwr_req_t *out, const char **err);

/** "idle", "cpu", ..., for DTIM the name without the number ("dtim"). */
const char *bench_pwr_mode_name(bench_pwr_mode_t mode);

/** Formats the state as typed, e.g. "dtim10" or "pds". Returns buf. */
const char *bench_pwr_req_name(const bench_pwr_req_t *req, char *buf, uint32_t size);

/** One line describing the state, for `bench pwr` without arguments and the start line. */
const char *bench_pwr_mode_help(bench_pwr_mode_t mode);

bench_link_need_t bench_pwr_link_need(bench_pwr_mode_t mode);

/** One DTIM wake period in ms: dtim beacons of 102.4 ms (100 TU), rounded down. */
uint32_t bench_dtim_period_ms(uint32_t dtim);

/** Split a hold of total_s seconds into standby chunks of at most chunk_s (keep-alive between). */
uint32_t bench_chunk_count(uint32_t total_s, uint32_t chunk_s);

#endif /* BENCH_PARSE_H */
