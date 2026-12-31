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
 * @file ot_rx_watchdog.c
 * @brief OpenThread glue of the receiver watchdog - see ot_rx_watchdog.h.
 */
#include <generated/autoconf.h>

#include "ot_rx_watchdog.h"

#include <openthread/instance.h>
#include <openthread/link.h>

#include "hal_sys.h"   /* hal_reboot */
#include "ipro_log.h"

#define LOG_TAG "RXWD"

/* openthread_port: OT instance once the stack is up, else NULL */
extern otInstance *otrGetInstanceIfReady(void);
/* ot_radio_ieee802154.c */
extern void ot_radio_request_recovery(void);
extern uint32_t ot_radio_recovery_count(void);

static ot_rxwd_state_t s_state;
static const ot_rxwd_cfg_t s_cfg = {
    .window_ms     = (uint32_t)CONFIG_OT_RX_WATCHDOG_WINDOW_S * 1000u,
    .min_tx        = (uint32_t)CONFIG_OT_RX_WATCHDOG_MIN_TX,
    .reboot_windows = (uint32_t)CONFIG_OT_RX_WATCHDOG_REBOOT_WINDOWS,
    .retry_windows = (uint32_t)CONFIG_OT_RX_WATCHDOG_RETRY_WINDOWS,
};

__attribute__((weak)) void ot_rx_watchdog_reboot(void)
{
    IPRO_LOGE(LOG_TAG, "radio still deaf after a re-initialisation - rebooting");
    hal_reboot();
}

void ot_rx_watchdog_tick(uint32_t now_ms)
{
    otInstance *inst = otrGetInstanceIfReady();
    if (inst == NULL) {
        return;
    }
    /* Plain 32-bit fields, read without the OpenThread lock: a wedged
     * OpenThread task must not stop the watchdog. */
    const otMacCounters *c = otLinkGetCounters(inst);
    if (c == NULL) {
        return;
    }
    uint32_t tx = c->mTxTotal;
    /* Proof that the device can be reached: unicast frames addressed to it
     * and ACKs to its own frames. Broadcasts do not count - a receiver that
     * still takes the odd MLE Announce but no unicast or ACK is just as cut
     * off (bench 2026-11-23). */
    uint32_t rx = c->mRxUnicast + c->mTxAcked;
    uint32_t sent = tx - s_state.tx0; /* in the window being judged */

    switch (ot_rxwd_step(&s_state, &s_cfg, tx, rx, now_ms)) {
    case OT_RXWD_RADIO_RESET:
        IPRO_LOGW(LOG_TAG, "%lu frames sent, no unicast frame or ACK received for %u s - re-initialising the radio (#%lu)",
                  (unsigned long)sent, (unsigned)CONFIG_OT_RX_WATCHDOG_WINDOW_S,
                  (unsigned long)s_state.resets);
        ot_radio_request_recovery();
        break;
    case OT_RXWD_REBOOT:
        IPRO_LOGE(LOG_TAG, "%lu frames sent, still no unicast frame or ACK after the re-initialisation",
                  (unsigned long)sent);
        ot_rx_watchdog_reboot();
        break;
    default:
        break;
    }
}

void ot_rx_watchdog_get(ot_rx_watchdog_info_t *out)
{
    if (out == NULL) {
        return;
    }
    out->rx_seen          = s_state.rx_seen;
    out->deaf_windows     = s_state.deaf_windows;
    out->resets           = s_state.resets;
    out->reboots          = s_state.reboots;
    out->radio_recoveries = ot_radio_recovery_count();
}
