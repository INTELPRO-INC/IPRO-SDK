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

#include <generated/autoconf.h>
#include "br_bond_epoch.h"
#include "br_onboarding_codec.h"
#include "FreeRTOS.h"
#include "task.h"
#include "ipro_log.h"
#include <easyflash.h>

#define TAG "BR-BLE"

static uint16_t sEpoch;
static uint8_t sRecorded; /* enum br_bond_record */

uint16_t br_bond_epoch_get(void)
{
    taskENTER_CRITICAL();
    const uint16_t epoch = sEpoch;
    taskEXIT_CRITICAL();
    return epoch;
}

uint16_t br_bond_epoch_load(void)
{
    uint8_t record[BR_BOND_EPOCH_RECORD_SIZE + 1];
    size_t copied = 0, total = 0;
    uint16_t epoch = 0;
    enum br_bond_record recorded = BR_BOND_RECORD_UNKNOWN;
    const int error = ef_env_get_checked(BR_BOND_EPOCH_KEY, 0, record, sizeof(record), &copied, &total);
    if (error == EF_NO_ERR) {
        if (!br_bond_epoch_parse(record, copied == total ? copied : 0, &epoch, &recorded))
            IPRO_LOGW(TAG, "Bond epoch record invalid (size %u); counting from 0", (unsigned)total);
    } else if (error != EF_ENV_NOT_FOUND) {
        IPRO_LOGW(TAG, "Bond epoch unreadable error=%d; counting from 0", error);
    }
    taskENTER_CRITICAL();
    sEpoch = epoch; sRecorded = (uint8_t)recorded;
    taskEXIT_CRITICAL();
    return epoch;
}

int br_bond_epoch_settle(bool changed, bool bonded, bool *moved)
{
    const uint8_t now = bonded ? BR_BOND_RECORD_BONDED : BR_BOND_RECORD_UNBONDED;
    taskENTER_CRITICAL();
    const bool move = changed || br_bond_epoch_unseen_change((enum br_bond_record)sRecorded, bonded);
    const bool write = move || sRecorded != now;
    if (move) sEpoch = br_bond_epoch_next(sEpoch);
    sRecorded = now;
    taskEXIT_CRITICAL();
    if (moved) *moved = move;
    if (!write) return EF_NO_ERR;
    /* Two tasks may settle at once (a LAN factory reset during a BLE pairing):
     * the last writer stores whatever RAM holds after its write. */
    for (;;) {
        taskENTER_CRITICAL();
        const uint16_t epoch = sEpoch;
        const uint8_t recorded = sRecorded;
        taskEXIT_CRITICAL();
        uint8_t record[BR_BOND_EPOCH_RECORD_SIZE];
        br_bond_epoch_encode(epoch, recorded == BR_BOND_RECORD_BONDED, record);
        const int error = ef_env_set_checked(BR_BOND_EPOCH_KEY, record, sizeof(record));
        taskENTER_CRITICAL();
        const bool current = sEpoch == epoch && sRecorded == recorded;
        taskEXIT_CRITICAL();
        if (error != EF_NO_ERR || current) return error;
    }
}
