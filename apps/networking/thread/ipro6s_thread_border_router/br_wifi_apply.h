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

#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "br_wifi_profile.h"
#include "br_onboarding_codec.h"

/* WIFI_APPLY (spec 3.4), WIFI_SCAN (3.3) and the Wi-Fi half of SETUP_STATE.
 * Every call holds the single management mutex (br_management.c), which
 * serializes this state between the BLE worker and the LAN session. Task
 * context, no OT or lwIP lock held. Credentials are never logged.
 *
 * No reboot after a successful apply: the LAN listener is bound to the IPv6
 * any-address (dual stack) once the STA netif exists, not to an association;
 * the OpenThread infrastructure link (br_infra.c) binds the STA netif index,
 * which never changes, and follows each new association through the WPA link
 * epoch; mDNS follows that link. Hence a new network is used at once. */

/* Starts the background test of an already validated profile. Returns a
 * response status; on OK *op_seq is the new operation number. */
uint8_t br_wifi_apply_start(const struct br_wifi_profile *profile, uint8_t *op_seq);
/* Steps the operation (BLE worker, every <=100 ms). Returns the tested
 * profile once it must be committed; the caller stores it and reports the
 * store status with br_wifi_apply_committed(): BUSY is retried on the next
 * steps, any other failure ends the apply and restores the saved network. */
const struct br_wifi_profile *br_wifi_apply_process(void);
/* Unlocked hint for the BLE worker, which also owns every write of this
 * state: false when process() has nothing to do now. */
bool br_wifi_apply_pending(void);
void br_wifi_apply_committed(uint8_t status);
/* Unlocked hint: an apply, or the reconnect after a failed one, runs (the WPA
 * connect's temporary heap). The LAN TLS worker starts only after it. */
bool br_wifi_apply_busy(void);
/* Fills the wifi_* and op_* fields. saved: a boot profile exists. */
void br_wifi_apply_state(struct br_setup_state *state, bool saved);
/* Current Wi-Fi channel, 0 when not associated. */
uint8_t br_wifi_apply_channel(void);
/* Synchronous WIFI_SCAN (at most 8 s). response[0] is the status, then the
 * list; capacity >= 512. Returns the response length. */
size_t br_wifi_scan_run(uint8_t *response);
