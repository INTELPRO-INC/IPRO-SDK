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
#include "br_factory_record.h"
#include "br_onboarding_codec.h"
#include "br_wifi_profile.h"
#include "hal_flash.h"
#include "ipro_log.h"

static struct br_factory_record sRecord;
static bool sValid;

bool br_factory_record_load(void)
{
#ifdef CONFIG_THREAD_BR_BLE_FACTORY_PAIRING
    /* The same serial-flash read EasyFlash uses (ef_port_read), not an XIP pointer. */
    uint8_t bytes[BR_FACTORY_RECORD_SIZE];
    sValid = flash_read(BR_FACTORY_RECORD_ADDRESS, bytes, sizeof(bytes)) == 0 &&
             br_factory_record_parse(bytes, sizeof(bytes), &sRecord);
    br_wifi_profile_wipe(bytes, sizeof(bytes));
    if (sValid) IPRO_LOGI("BR-BLE", "factory record: setup id %04X serial '%s'", sRecord.setup_id, sRecord.serial);
    else IPRO_LOGW("BR-BLE", "no factory record");
#endif
    return sValid;
}

uint16_t br_factory_setup_id(void) { return sValid ? sRecord.setup_id : 0; }

bool br_factory_passkey(uint32_t *passkey)
{
    if (passkey) *passkey = sValid ? sRecord.passkey : 0;
    return sValid;
}
