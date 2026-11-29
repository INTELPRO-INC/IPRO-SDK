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
 * @file link_roles.h
 * @brief The two roles' tasks. link_app.c brings Wi-Fi up for a role, then starts it here.
 */
#ifndef LINK_ROLES_H
#define LINK_ROLES_H

#include <stdbool.h>
#include <stdint.h>

#include "link_common.h"

/** Receiver: shows the frames that arrive. AP / LAN: waits for the join first; NOW: brings IPRO NOW up
 *  and looks for the camera @p cam, or pairs with the nearest free one when @p cam is NULL. */
int link_recv_start(link_mode_t mode, const uint8_t cam[6]);

/** Camera: films and sends. AP: on its own soft-AP, to the receiver that says hello; LAN: to @p peer_ip
 *  (network order); NOW: IPRO NOW already up (link_now_cam_up()), to the receiver that says hello. */
int link_cam_start(link_mode_t mode, uint32_t peer_ip);

/** Camera: draw the picture bottom-up (@p vflip) or top-down on both LCDs, from the next frame on. */
void link_set_vflip(bool vflip);

#endif /* LINK_ROLES_H */
