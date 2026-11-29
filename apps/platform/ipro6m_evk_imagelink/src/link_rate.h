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
 * @file link_rate.h
 * @brief The camera's IPRO NOW data rate, chosen from how many fragments the receiver's MAC did not
 *        acknowledge (LINK_NOW_RATE_ADAPT). No RTOS, no Wi-Fi: host-tested (test_host/).
 *
 * A ladder of rates, fastest first. Each frame's first round reports how many fragments went out and
 * how many were still not acknowledged after the MAC's own retries. Over a window of at least
 * LINK_RATE_WINDOW fragments:
 *  - more than 1 in 10 lost: one rung slower at once;
 *  - none lost, and LINK_RATE_HOLD_MS (doubling after each failed try, up to LINK_RATE_HOLD_MAX_MS)
 *    spent on this rung: try one rung faster. A try that loses more than 1 in 10 before it has lasted
 *    LINK_RATE_HOLD_MS falls back and the next try waits twice as long; one that lasts resets the wait.
 */
#ifndef LINK_RATE_H
#define LINK_RATE_H

#include <stdbool.h>
#include <stdint.h>

#define LINK_RATE_WINDOW      32u    /* fragments per decision (about five frames of 8 KB): fewer and the
                                        * odd fragment the MAC's retries miss moves the rate */
#define LINK_RATE_HOLD_MS     1000u
#define LINK_RATE_HOLD_MAX_MS 8000u

typedef struct {
    uint8_t rung;       /* 0 = fastest */
    uint8_t rungs;
    uint16_t sent, lost; /* this window */
    uint16_t last_sent, last_lost; /* the window the last decision was made on */
    uint32_t since_ms;   /* on this rung since */
    uint32_t hold_ms;    /* clean time on a rung before trying the next faster one */
    bool trying;         /* this rung is a try upwards that has not lasted LINK_RATE_HOLD_MS yet */
} link_rate_t;

/** Air time in us of @p bytes at @p phy_kbps (the 20 MHz rate) on a @p bw_mhz channel, preamble
 *  included: how long a frame takes, for timeouts that have to stretch at low rates and narrow widths. */
uint32_t link_rate_air_us(uint32_t phy_kbps, uint8_t bw_mhz, uint32_t bytes);

/** Start on the fastest of @p rungs (>= 1) rungs. */
void link_rate_init(link_rate_t *r, uint8_t rungs, uint32_t now_ms);
/** One frame's first round: @p sent fragments, @p lost of them not acknowledged. Returns the rung to
 *  use from now on (the same one, or a neighbour). */
uint8_t link_rate_frame(link_rate_t *r, unsigned sent, unsigned lost, uint32_t now_ms);

#endif /* LINK_RATE_H */
