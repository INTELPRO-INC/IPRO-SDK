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
 * @file ot_rx_watchdog.h
 * @brief Receiver watchdog: recover an 802.15.4 radio that still transmits
 *        but no longer receives anything.
 *
 * Field failure (2026-11-22, bench repro 2026-11-23): a battery-powered
 * sleepy end device kept sending MLE Parent Requests (heard by every parent
 * at -37 dBm) but never acknowledged their Parent Responses and never
 * received an ACK itself. Detached, the device does no deep sleep, so the
 * wake path that re-initialises the radio never runs again, and OpenThread
 * only re-applies addresses and channel: the device stayed deaf until its
 * battery was pulled.
 *
 * The watchdog compares the MAC transmit count with what proves the device
 * can be reached (unicast frames addressed to it + its transmissions that got
 * their ACK; broadcasts do not count) over a window. A window with enough
 * transmissions and none of that is "deaf":
 *  - first deaf window: full radio re-initialisation (RF calibration, MAC
 *    reset, 802.15.4 PA setup) in the OpenThread task;
 *  - still deaf after OT_RXWD_REBOOT_WINDOWS consecutive windows, if the
 *    radio did receive earlier in this boot (it worked, then died): reboot
 *    through ot_rx_watchdog_reboot(). The margin keeps a short parent outage
 *    (a gateway restart) from rebooting a healthy tag: then nothing can be
 *    heard either, and only a reboot after a long outage is cheap enough;
 *  - never received since boot (out of range, no network yet): a reboot
 *    would not help, so only a radio re-initialisation every
 *    OT_RXWD_RETRY_WINDOWS deaf windows.
 *
 * ot_rxwd_step() is the pure decision logic (host tested); the rest is the
 * OpenThread glue. Built with CONFIG_OT_RX_WATCHDOG.
 */
#ifndef OT_RX_WATCHDOG_H
#define OT_RX_WATCHDOG_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#ifndef CONFIG_OT_RX_WATCHDOG_WINDOW_S
#define CONFIG_OT_RX_WATCHDOG_WINDOW_S 60
#endif
#ifndef CONFIG_OT_RX_WATCHDOG_MIN_TX
#define CONFIG_OT_RX_WATCHDOG_MIN_TX 4
#endif
#ifndef CONFIG_OT_RX_WATCHDOG_REBOOT_WINDOWS
#define CONFIG_OT_RX_WATCHDOG_REBOOT_WINDOWS 5
#endif
#ifndef CONFIG_OT_RX_WATCHDOG_RETRY_WINDOWS
#define CONFIG_OT_RX_WATCHDOG_RETRY_WINDOWS 5
#endif

typedef enum {
    OT_RXWD_NONE = 0,
    OT_RXWD_RADIO_RESET, /* re-initialise the radio */
    OT_RXWD_REBOOT,      /* the re-initialisation did not bring reception back */
} ot_rxwd_action_t;

typedef struct {
    uint32_t window_ms;     /* length of one observation window */
    uint32_t min_tx;        /* transmissions a window needs to be judged */
    uint32_t reboot_windows;/* consecutive deaf windows before a reboot (>= 2) */
    uint32_t retry_windows; /* never received since boot: reset every N deaf windows */
} ot_rxwd_cfg_t;

typedef struct {
    bool     started;
    bool     rx_seen;       /* something was received since boot */
    uint32_t win_start_ms;
    uint32_t tx0;           /* counters at the start of the window */
    uint32_t rx0;
    uint32_t deaf_windows;  /* consecutive deaf windows (a quiet window breaks the run) */
    uint32_t resets;        /* radio re-initialisations decided */
    uint32_t reboots;       /* reboots decided */
} ot_rxwd_state_t;

/**
 * One observation. @p tx counts transmitted frames, @p rx everything that
 * proves reception; both are free-running (a decrease restarts the window).
 * Wrap-safe in @p now_ms.
 */
ot_rxwd_action_t ot_rxwd_step(ot_rxwd_state_t *s, const ot_rxwd_cfg_t *cfg,
                              uint32_t tx, uint32_t rx, uint32_t now_ms);

/* ---- OpenThread glue (ot_rx_watchdog.c) ---- */

typedef struct {
    bool     rx_seen;
    uint32_t deaf_windows;
    uint32_t resets;
    uint32_t reboots;
    uint32_t radio_recoveries; /* re-initialisations the radio task completed */
} ot_rx_watchdog_info_t;

/**
 * Sample the MAC counters and act. Call about once a second from any task
 * (not an ISR); it reads the counters without the OpenThread lock and hands
 * a re-initialisation to the OpenThread task.
 */
void ot_rx_watchdog_tick(uint32_t now_ms);

void ot_rx_watchdog_get(ot_rx_watchdog_info_t *out);

/**
 * Reboot policy, called from the ticking task. Weak default: log and
 * hal_reboot(). An application overrides it to record the reason or to defer
 * the reboot (return without rebooting; the watchdog asks again next window).
 */
void ot_rx_watchdog_reboot(void);

#ifdef __cplusplus
}
#endif

#endif /* OT_RX_WATCHDOG_H */
