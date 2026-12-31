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

/* Bond epoch (onboarding v2 spec 2.1), advertised next to the BONDED flag so
 * the app can tell a fresh "unbonded" from a stale one. Its own EasyFlash key,
 * which factory reset does not erase; the record also keeps whether a bond was
 * held. Task context only; never from an IRQ. */
#define BR_BOND_EPOCH_KEY "br-epoch-v1"

/* Once at boot, before advertising starts: 0 when absent or unreadable. */
uint16_t br_bond_epoch_load(void);
uint16_t br_bond_epoch_get(void);
/* Records whether a bond is held now. The epoch moves on (br_bond_epoch_next)
 * when changed (a bond change the caller saw) or when the record disagrees
 * (br_bond_epoch_unseen_change: call it once the Host loaded its bonds). Only
 * a changed record is written, with a checked write; *moved (optional) says
 * whether the epoch moved. Returns the EasyFlash result; the advertised value
 * moves on even when the write fails, and the next write stores the newer one. */
int br_bond_epoch_settle(bool changed, bool bonded, bool *moved);
