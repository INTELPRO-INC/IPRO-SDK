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
 * @file evk_info.c
 * @brief eFuse device word and MAC. See evk_info.h. The read path is the one
 *        apps/platform/ipro6_demo `efuse_devinfo` uses.
 */

#include "evk_info.h"

#include <string.h>

#ifndef EVK_INFO_HOST_TEST
#include "drv_ef_ctrl.h"
#include "ipro6.h"

/* drv_mfg_media.h pulls in more std_drv types than this file needs */
extern int mfg_media_read_macaddr(uint8_t mac[6], uint8_t reload);
#endif

#define W18_INDEX (0x18u / 4u)

void evk_info_decode(uint32_t word18, evk_info_t *out)
{
    out->word18 = word18;
    out->chip_rev = (uint8_t)((word18 >> 29) & 0x7u);
    out->flash_info = (uint8_t)((word18 >> 26) & 0x7u);
    out->psram_info = (uint8_t)((word18 >> 24) & 0x3u);
    out->device_info = (uint8_t)((word18 >> 22) & 0x3u);
}

const char *evk_info_package_name(uint8_t device_info)
{
    static const char *const names[4] = { "QFN40", "QFN40M", "QFN56", "?" };

    return names[device_info & 3u];
}

const char *evk_info_flash_name(uint8_t flash_info)
{
    static const char *const names[8] = { "none", "2MB", "4MB", "6MB", "8MB", "?", "?", "?" };

    return names[flash_info & 7u];
}

const char *evk_info_psram_name(uint8_t psram_info)
{
    static const char *const names[4] = { "none", "4MB", "8MB", "16MB" };

    return names[psram_info & 3u];
}

bool evk_info_is_ipro6m(const evk_info_t *info)
{
    return info->device_info == 2u;
}

#ifndef EVK_INFO_HOST_TEST
int evk_info_read(evk_info_t *out)
{
    volatile const uint32_t *shadow = (volatile const uint32_t *)(uintptr_t)EF_DATA_BASE;

    memset(out, 0, sizeof(*out));
    EF_Ctrl_Load_Efuse_R0();
    evk_info_decode(shadow[W18_INDEX], out);
    out->mac_valid = mfg_media_read_macaddr(out->mac, 1) == 0;
    return 0;
}
#endif
