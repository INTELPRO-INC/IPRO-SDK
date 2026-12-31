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

/* Per-unit factory record (label QR), read once from the LAST 4 KiB sector of
 * the 'factory' partition before BLE starts. The firmware never writes or
 * erases it; factory reset does not touch it. Only
 * CONFIG_THREAD_BR_BLE_FACTORY_PAIRING builds read it. The start of the
 * partition stays free: the Wi-Fi driver falls back to an RF TLV there when
 * the image's RF-param slot is empty (macsw rwnx_platform.c). */
#define BR_FACTORY_RECORD_ADDRESS 0x1F7000u /* partition.toml 'factory' 0x1F0000 + 0x8000 - 4 KiB */

/* Task context, once at boot. Returns true when a valid record is in use. */
bool br_factory_record_load(void);
/* Setup id of the record in use, 0 when none. */
uint16_t br_factory_setup_id(void);
/* The record's passkey for app_passkey. Never log or persist it. */
bool br_factory_passkey(uint32_t *passkey);
