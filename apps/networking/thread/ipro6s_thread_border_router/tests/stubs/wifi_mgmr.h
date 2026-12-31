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
#include <stdint.h>
typedef struct { uint16_t status_code, reason_code; } wifi_mgmr_connect_ind_stat_info_t;
typedef struct { char ssid[32]; uint8_t ssid_len; } wifi_mgmr_sta_connect_params_t;
typedef struct {
    wifi_mgmr_connect_ind_stat_info_t wifi_mgmr_stat_info;
    uint8_t disable_autoreconnect;
    wifi_mgmr_sta_connect_params_t sta_connect_param;
} wifi_mgmr_t;
extern wifi_mgmr_t wifiMgmr;
