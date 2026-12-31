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

/* Host tests for ot_rxwd_step() (ot_rx_watchdog_core.c). Run: sh run.sh */
#include <stdio.h>
#include <string.h>

#include "ot_rx_watchdog.h"

static int s_fail;
static int s_run;

#define CHECK(cond)                                                        \
    do {                                                                   \
        s_run++;                                                           \
        if (!(cond)) {                                                     \
            s_fail++;                                                      \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);         \
        }                                                                  \
    } while (0)

static const ot_rxwd_cfg_t CFG = { .window_ms = 60000u, .min_tx = 4u, .reboot_windows = 5u,
                                   .retry_windows = 5u };

/* Advance one second at a time; tx grows by tx_per_s, rx by rx_per_s. */
typedef struct {
    ot_rxwd_state_t st;
    uint32_t now, tx, rx;
} sim_t;

static ot_rxwd_action_t run_s(sim_t *m, uint32_t seconds, uint32_t tx_per_s, uint32_t rx_per_s,
                              ot_rxwd_action_t *first_action, uint32_t *at_s)
{
    ot_rxwd_action_t last = OT_RXWD_NONE;
    for (uint32_t i = 0; i < seconds; i++) {
        m->now += 1000u;
        m->tx += tx_per_s;
        m->rx += rx_per_s;
        ot_rxwd_action_t a = ot_rxwd_step(&m->st, &CFG, m->tx, m->rx, m->now);
        if (a != OT_RXWD_NONE) {
            if (first_action && *first_action == OT_RXWD_NONE) {
                *first_action = a;
                if (at_s) *at_s = i + 1u;
            }
            last = a;
        }
    }
    return last;
}

static void sim_init(sim_t *m, uint32_t now)
{
    memset(m, 0, sizeof(*m));
    m->now = now;
    (void)ot_rxwd_step(&m->st, &CFG, 0, 0, m->now);
}

static void test_healthy_never_acts(void)
{
    sim_t m;
    ot_rxwd_action_t first = OT_RXWD_NONE;
    sim_init(&m, 0);
    run_s(&m, 3600, 1, 1, &first, NULL);
    CHECK(first == OT_RXWD_NONE);
    CHECK(m.st.resets == 0 && m.st.reboots == 0);
}

static void test_quiet_radio_is_not_judged(void)
{
    sim_t m;
    ot_rxwd_action_t first = OT_RXWD_NONE;
    sim_init(&m, 0);
    run_s(&m, 10, 1, 1, NULL, NULL);       /* worked */
    run_s(&m, 600, 0, 0, &first, NULL);    /* then idle: no tx, no rx */
    CHECK(first == OT_RXWD_NONE);
    /* 3 transmissions a minute is below min_tx */
    for (int w = 0; w < 5; w++) {
        run_s(&m, 3, 1, 0, &first, NULL);
        run_s(&m, 57, 0, 0, &first, NULL);
    }
    CHECK(first == OT_RXWD_NONE);
}

static void test_worked_then_deaf_resets_then_reboots(void)
{
    sim_t m;
    ot_rxwd_action_t first = OT_RXWD_NONE;
    uint32_t at = 0;
    sim_init(&m, 0);
    run_s(&m, 30, 1, 1, NULL, NULL);       /* worked */
    run_s(&m, 61, 1, 0, &first, &at);      /* deaf */
    CHECK(first == OT_RXWD_RADIO_RESET);
    CHECK(at >= 60 && at <= 61);
    CHECK(m.st.resets == 1);
    first = OT_RXWD_NONE;
    run_s(&m, 60 * 3, 1, 0, &first, &at);  /* deaf windows 2..4: no reboot yet (parent outage margin) */
    CHECK(first == OT_RXWD_NONE);
    run_s(&m, 61, 1, 0, &first, &at);      /* window 5 */
    CHECK(first == OT_RXWD_REBOOT);
    CHECK(m.st.reboots == 1);
    /* a deferred reboot is asked for again next window */
    first = OT_RXWD_NONE;
    run_s(&m, 61, 1, 0, &first, NULL);
    CHECK(first == OT_RXWD_REBOOT);
}

static void test_quiet_window_breaks_the_run(void)
{
    sim_t m;
    ot_rxwd_action_t first = OT_RXWD_NONE;
    sim_init(&m, 0);
    run_s(&m, 30, 1, 1, NULL, NULL);
    run_s(&m, 61, 1, 0, &first, NULL);     /* deaf window 1: reset */
    CHECK(first == OT_RXWD_RADIO_RESET);
    run_s(&m, 60 * 3, 1, 0, NULL, NULL);   /* deaf 2..4 */
    run_s(&m, 60, 0, 0, NULL, NULL);       /* quiet window: nothing to judge */
    CHECK(m.st.deaf_windows == 0);
    first = OT_RXWD_NONE;
    run_s(&m, 61, 1, 0, &first, NULL);     /* a new run starts with a reset, not a reboot */
    CHECK(first == OT_RXWD_RADIO_RESET);
}

static void test_reboot_windows_floor(void)
{
    static const ot_rxwd_cfg_t c1 = { .window_ms = 60000u, .min_tx = 4u, .reboot_windows = 1u,
                                      .retry_windows = 5u };
    ot_rxwd_state_t st = {0};
    uint32_t now = 0, tx = 0, rx = 0, resets = 0, reboots = 0;
    (void)ot_rxwd_step(&st, &c1, tx, rx, now);
    now += 1000u; tx++; rx++;
    (void)ot_rxwd_step(&st, &c1, tx, rx, now);   /* rx seen */
    for (int i = 0; i < 125; i++) {
        now += 1000u; tx++;
        ot_rxwd_action_t a = ot_rxwd_step(&st, &c1, tx, rx, now);
        if (a == OT_RXWD_RADIO_RESET) resets++;
        if (a == OT_RXWD_REBOOT) reboots++;
    }
    CHECK(resets == 1);    /* window 1 is always a re-initialisation */
    CHECK(reboots == 1);   /* reboot_windows < 2 acts as 2 */
}

static void test_reset_that_helps_clears_the_count(void)
{
    sim_t m;
    ot_rxwd_action_t first = OT_RXWD_NONE;
    sim_init(&m, 0);
    run_s(&m, 30, 1, 1, NULL, NULL);
    run_s(&m, 61, 1, 0, &first, NULL);
    CHECK(first == OT_RXWD_RADIO_RESET);
    run_s(&m, 5, 1, 1, NULL, NULL);        /* reception is back */
    CHECK(m.st.deaf_windows == 0);
    first = OT_RXWD_NONE;
    run_s(&m, 61, 1, 0, &first, NULL);     /* deaf again later: reset first, not reboot */
    CHECK(first == OT_RXWD_RADIO_RESET);
}

static void test_never_received_never_reboots(void)
{
    sim_t m;
    ot_rxwd_action_t first = OT_RXWD_NONE;
    sim_init(&m, 0);
    uint32_t resets_seen = 0, reboots_seen = 0;
    for (int w = 0; w < 12; w++) {
        ot_rxwd_action_t a = run_s(&m, 60, 1, 0, &first, NULL);
        if (a == OT_RXWD_RADIO_RESET) resets_seen++;
        if (a == OT_RXWD_REBOOT) reboots_seen++;
    }
    CHECK(reboots_seen == 0);
    CHECK(first == OT_RXWD_RADIO_RESET);   /* window 1 */
    CHECK(resets_seen == 3);               /* windows 1, 6, 11 */
}

static void test_counter_reset_restarts_window(void)
{
    sim_t m;
    ot_rxwd_action_t first = OT_RXWD_NONE;
    sim_init(&m, 0);
    run_s(&m, 30, 1, 1, NULL, NULL);
    run_s(&m, 30, 1, 0, NULL, NULL);
    m.tx = 0;                              /* `ot counters mac reset` */
    m.rx = 0;
    run_s(&m, 40, 1, 0, &first, NULL);     /* 40 s into the new window */
    CHECK(first == OT_RXWD_NONE);
}

static void test_time_wrap(void)
{
    sim_t m;
    ot_rxwd_action_t first = OT_RXWD_NONE;
    sim_init(&m, 0xFFFF0000u);             /* ~65 s before the wrap */
    run_s(&m, 10, 1, 1, NULL, NULL);
    run_s(&m, 61, 1, 0, &first, NULL);
    CHECK(first == OT_RXWD_RADIO_RESET);
}

static void test_counter_wrap(void)
{
    sim_t m;
    ot_rxwd_action_t first = OT_RXWD_NONE;
    memset(&m, 0, sizeof(m));
    m.tx = 0xFFFFFFF0u;
    m.rx = 0xFFFFFFF0u;
    (void)ot_rxwd_step(&m.st, &CFG, m.tx, m.rx, m.now);
    run_s(&m, 30, 1, 1, NULL, NULL);       /* both counters wrap past 0 */
    CHECK(m.st.rx_seen);
    run_s(&m, 61, 1, 0, &first, NULL);
    CHECK(first == OT_RXWD_RADIO_RESET);
}

int main(void)
{
    test_healthy_never_acts();
    test_quiet_radio_is_not_judged();
    test_worked_then_deaf_resets_then_reboots();
    test_reset_that_helps_clears_the_count();
    test_quiet_window_breaks_the_run();
    test_reboot_windows_floor();
    test_never_received_never_reboots();
    test_counter_reset_restarts_window();
    test_time_wrap();
    test_counter_wrap();
    printf("%s: %d checks, %d failed\n", s_fail ? "FAIL" : "PASS", s_run, s_fail);
    return s_fail ? 1 : 0;
}
