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
 * @file ot_rx_watchdog_core.c
 * @brief Decision logic of the receiver watchdog - see ot_rx_watchdog.h.
 *
 * No platform dependencies: host tested by test_host/run.sh.
 */
#include "ot_rx_watchdog.h"

static void window_restart(ot_rxwd_state_t *s, uint32_t tx, uint32_t rx, uint32_t now_ms)
{
    s->win_start_ms = now_ms;
    s->tx0 = tx;
    s->rx0 = rx;
}

ot_rxwd_action_t ot_rxwd_step(ot_rxwd_state_t *s, const ot_rxwd_cfg_t *cfg,
                              uint32_t tx, uint32_t rx, uint32_t now_ms)
{
    if (s == 0 || cfg == 0) {
        return OT_RXWD_NONE;
    }
    if (!s->started) {
        s->started = true;
        window_restart(s, tx, rx, now_ms);
        return OT_RXWD_NONE;
    }
    /* counters were reset (or wrapped): nothing to compare against */
    if (tx < s->tx0 || rx < s->rx0) {
        window_restart(s, tx, rx, now_ms);
        return OT_RXWD_NONE;
    }
    if (rx != s->rx0) {
        s->rx_seen = true;
        s->deaf_windows = 0u;
        window_restart(s, tx, rx, now_ms);
        return OT_RXWD_NONE;
    }
    if ((uint32_t)(now_ms - s->win_start_ms) < cfg->window_ms) {
        return OT_RXWD_NONE;
    }

    uint32_t sent = tx - s->tx0;
    window_restart(s, tx, rx, now_ms);
    if (sent < cfg->min_tx) {
        s->deaf_windows = 0u; /* too quiet to tell: the run of deaf windows ends */
        return OT_RXWD_NONE;
    }

    s->deaf_windows++;
    if (s->rx_seen) {
        /* it worked earlier in this boot, then stopped */
        uint32_t reboot_at = (cfg->reboot_windows >= 2u) ? cfg->reboot_windows : 2u;
        if (s->deaf_windows == 1u) {
            s->resets++;
            return OT_RXWD_RADIO_RESET;
        }
        if (s->deaf_windows >= reboot_at) {
            s->reboots++;
            return OT_RXWD_REBOOT;
        }
        return OT_RXWD_NONE;
    }
    /* nothing received since boot: out of range or no network yet */
    uint32_t every = (cfg->retry_windows != 0u) ? cfg->retry_windows : 1u;
    if (((s->deaf_windows - 1u) % every) == 0u) {
        s->resets++;
        return OT_RXWD_RADIO_RESET;
    }
    return OT_RXWD_NONE;
}
