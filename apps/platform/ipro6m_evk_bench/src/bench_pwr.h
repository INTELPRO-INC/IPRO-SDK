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
 * @file bench_pwr.h
 * @brief The power states of `bench pwr`, held for a set time so a meter can average them.
 *
 * Every state prints one start line and one end line (the PC tool cuts its capture on them):
 *   bench: pwr <state> start hold <s> s
 *   bench: pwr <state> end <ms> ms [details]
 * hbn has no end line: the chip restarts and prints its banner with "boot reason". pds prints its end
 * line and then restarts the chip (the radio was powered down and cannot be brought back in place).
 */
#ifndef BENCH_PWR_H
#define BENCH_PWR_H

#include <stdint.h>

#include "bench_parse.h"

/* DTIM standby: longest stretch without a frame from us, then an ARP announcement keeps the
 * association (some APs drop a silent station after ~20 s). */
#define BENCH_KEEPALIVE_S 15u

/** Board-level low-power set-up: stage lp_fw and hook the PDS wakes. Call once in main(). */
void bench_pwr_board_init(void);

/** Create the bench task. Call once the scheduler runs. Returns 0 or -1. */
int bench_pwr_init(void);

/**
 * Run one state and wait until it ends (the caller is the shell). Returns 0, -1 if the Wi-Fi link
 * is not what the state needs, -2 if another state is running, -3 if the task did not answer.
 */
int bench_pwr_run(const bench_pwr_req_t *req);

/** Lists the states, one per line. */
void bench_pwr_print_states(void);

#endif /* BENCH_PWR_H */
