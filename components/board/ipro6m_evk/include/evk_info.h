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
 * @file evk_info.h
 * @brief What the chip says about itself: the eFuse device word (0x18) and the MAC address.
 *
 * eFuse 0x18 (ef_wifi_mac_high): [31:29] chip revision, [28:26] flash_info (0 none, 1 2 MB, 2 4 MB,
 * 3 6 MB, 4 8 MB), [25:24] psram_info (0 none, 1 4 MB, 2 8 MB, 3 16 MB), [23:22] device_info
 * (0 QFN40, 1 QFN40M, 2 QFN56), [21:16] MAC CRC, [15:0] MAC[47:32]. An IPRO6M EVK is QFN56 with
 * 4 MB flash; a sample whose device_info was never burned reads QFN40 (tracker/ipro6#75).
 * Read only: the burn tool is ipro6_demo's `efuse_devinfo`.
 */
#ifndef EVK_INFO_H
#define EVK_INFO_H

#include <stdbool.h>
#include <stdint.h>

typedef struct {
    uint32_t word18;
    uint8_t  chip_rev;
    uint8_t  flash_info;
    uint8_t  psram_info;
    uint8_t  device_info;
    uint8_t  mac[6];
    bool     mac_valid;   /* a programmed eFuse MAC; otherwise Wi-Fi makes up a random one */
} evk_info_t;

/** Decode the 0x18 word (pure; the MAC fields are left untouched). */
void evk_info_decode(uint32_t word18, evk_info_t *out);

/** Reload the eFuse shadow, decode 0x18 and read the MAC. Returns 0. */
int evk_info_read(evk_info_t *out);

const char *evk_info_package_name(uint8_t device_info);  /* "QFN40", "QFN40M", "QFN56", "?" */
const char *evk_info_flash_name(uint8_t flash_info);     /* "none", "2MB", "4MB", ... */
const char *evk_info_psram_name(uint8_t psram_info);     /* "none", "4MB", "8MB", "16MB" */

/** device_info says QFN56 (the IPRO6M package). */
bool evk_info_is_ipro6m(const evk_info_t *info);

#endif /* EVK_INFO_H */
