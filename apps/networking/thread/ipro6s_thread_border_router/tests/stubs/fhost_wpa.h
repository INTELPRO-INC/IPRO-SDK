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
/* Same numbering as ipro_fhost/include/fhost_wpa.h. */
enum fhost_wpa_state { FHOST_WPA_STATE_STOPPED, FHOST_WPA_STATE_NOT_CONNECTED, FHOST_WPA_STATE_CONNECTED };
enum fhost_vif_raw_state {
    FHOST_VIF_DISCONNECTED = 0, FHOST_VIF_INACTIVE, FHOST_VIF_INTERFACE_DISABLED, FHOST_VIF_SCANNING,
    FHOST_VIF_AUTHENTICATING, FHOST_VIF_ASSOCIATING, FHOST_VIF_ASSOCIATED, FHOST_VIF_4WAY_HANDSHAKE,
    FHOST_VIF_GROUP_HANDSHAKE, FHOST_VIF_COMPLETED
};
enum fhost_wpa_state fhost_wpa_get_state(int fhost_vif_idx);
