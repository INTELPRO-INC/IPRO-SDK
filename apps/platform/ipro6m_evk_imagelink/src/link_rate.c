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
 * @file link_rate.c
 * @brief The camera's data-rate ladder. See link_rate.h.
 */

#include "link_rate.h"

#include <string.h>

static void new_window(link_rate_t *r)
{
    r->sent = 0;
    r->lost = 0;
}

static void move(link_rate_t *r, uint8_t rung, uint32_t now_ms)
{
    r->rung = rung;
    r->since_ms = now_ms;
    new_window(r);
}

uint32_t link_rate_air_us(uint32_t phy_kbps, uint8_t bw_mhz, uint32_t bytes)
{
    uint32_t scale;

    if (phy_kbps == 0u || bw_mhz == 0u) {
        return 0;
    }
    scale = 20u / bw_mhz != 0u ? 20u / bw_mhz : 1u; /* 1, 2, 4: everything takes that much longer */
    /* 36 us of HT-mixed preamble at 20 MHz, then the bits (bytes * 8 / kbps is in ms) */
    return scale * (36u + (uint32_t)(((uint64_t)bytes * 8000u + phy_kbps - 1u) / phy_kbps));
}

void link_rate_init(link_rate_t *r, uint8_t rungs, uint32_t now_ms)
{
    memset(r, 0, sizeof(*r));
    r->rungs = rungs != 0u ? rungs : 1u;
    r->hold_ms = LINK_RATE_HOLD_MS;
    r->since_ms = now_ms;
}

uint8_t link_rate_frame(link_rate_t *r, unsigned sent, unsigned lost, uint32_t now_ms)
{
    if (sent == 0u) {
        return r->rung;
    }
    lost = lost > sent ? sent : lost;
    /* saturate rather than wrap: a window ends long before 65535 */
    r->sent = (uint16_t)(r->sent + sent > 0xFFFFu ? 0xFFFFu : r->sent + sent);
    r->lost = (uint16_t)(r->lost + lost > 0xFFFFu ? 0xFFFFu : r->lost + lost);
    if (r->sent < LINK_RATE_WINDOW) {
        return r->rung;
    }
    r->last_sent = r->sent;
    r->last_lost = r->lost;
    if ((uint32_t)r->lost * 10u > r->sent) {
        if (r->trying) {
            /* the faster rung did not hold: wait longer before the next try */
            r->hold_ms = r->hold_ms * 2u > LINK_RATE_HOLD_MAX_MS ? LINK_RATE_HOLD_MAX_MS : r->hold_ms * 2u;
            r->trying = false;
        }
        move(r, (uint8_t)(r->rung + 1u < r->rungs ? r->rung + 1u : r->rung), now_ms);
        return r->rung;
    }
    if (r->trying && now_ms - r->since_ms >= LINK_RATE_HOLD_MS) {
        /* it held for a while, not just one window: the next try needs no longer wait */
        r->trying = false;
        r->hold_ms = LINK_RATE_HOLD_MS;
    }
    if (!r->trying && r->lost == 0u && r->rung > 0u && now_ms - r->since_ms >= r->hold_ms) {
        move(r, (uint8_t)(r->rung - 1u), now_ms);
        r->trying = true;
        return r->rung;
    }
    new_window(r);
    return r->rung;
}
