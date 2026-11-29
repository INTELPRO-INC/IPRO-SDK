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
 * @file link_app.h
 * @brief IPRO6M EVK image link: one board films and sends JPEG frames over Wi-Fi, the other shows them.
 *
 * Both boards run the same firmware. At start the LCD offers the roles on the BOOT key: short press
 * = receiver, long press = camera, both over IPRO NOW (LINK_BOOT_NOW; the receiver pairs with the
 * nearest camera by itself). With LINK_BOOT_NOW 0 the key starts them on the soft-AP instead: the
 * receiver joins the soft-AP LINK_AP_SSID, says hello to LINK_AP_IP and shows what arrives; the camera
 * opens the soft-AP and sends to the receiver that said hello. The camera is the AP
 * because on this Wi-Fi stack AP -> station carries five to ten times what station -> AP does (rw_iperf
 * UDP between two EVKs, 2026-11-26: 2.5-3.6 Mbit/s against 0.28-0.75). The `link` shell command does the
 * same and adds the LAN mode used for development with a PC (tools/wifi/imagelink) and IPRO NOW, which
 * needs no access point at all (link_now.h).
 */
#ifndef LINK_APP_H
#define LINK_APP_H

#include <stdbool.h>
#include <stdint.h>

#include "link_common.h"

/** Board up, start screen, waits for the BOOT key. Call once from a task. */
void link_app_init(void);

/** Receiver: AP: join the camera's soft-AP (keeps looking until it appears); LAN: join LINK_LAN_SSID;
 *  NOW: IPRO NOW, looking for the camera @p cam, or pairing with the nearest free one (@p cam NULL).
 *  Then show frames. */
int link_app_start_rx(link_mode_t mode, const uint8_t cam[6]);

/** Camera: AP: open the soft-AP and send to the receiver that says hello; LAN: join LINK_LAN_SSID and
 *  send to @p peer_ip (network order); NOW: IPRO NOW on LINK_NOW_CHANNEL, to the receiver that says hello. */
int link_app_start_tx(link_mode_t mode, uint32_t peer_ip);

#endif /* LINK_APP_H */
