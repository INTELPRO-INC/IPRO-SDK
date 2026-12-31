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
#include <stdint.h>

/* Controller initialization before scheduler; host starts after Wi-Fi RF init. */
int br_ble_controller_prepare(void);
int br_ble_management_start(void);
int br_ble_management_ready(void);
/* SETUP_STATE flags: a pairing window is open now, and a bond exists. */
void br_ble_management_pairing(bool *window, bool *bonded);
/* Status panel: seconds left in the open pairing / re-key window, 0 if none. */
uint32_t br_ble_management_window_left_s(void);
/* Called only right before hal_reboot(): after the reboot response has been
 * delivered, or once a committed factory reset makes the reboot unconditional. */
void br_ble_management_quiesce(void);
/* LAN BLE_REKEY_OPEN (opcode 12): opens a re-key window for the bonded phone
 * (a first-pairing window when unbonded) for THREAD_BR_BLE_REKEY_LAN_WINDOW_S,
 * then returns once the Host took advertising data carrying it (at most about
 * 1 s; at once while connected). False while the Host is not up. */
bool br_ble_management_rekey_open(void);
