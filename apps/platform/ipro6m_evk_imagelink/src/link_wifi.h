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
 * @file link_wifi.h
 * @brief Wi-Fi for the image link: bring the stack up, then either open the soft-AP (camera) or join
 *        an AP as a station (receiver, or either role on a LAN).
 */
#ifndef LINK_WIFI_H
#define LINK_WIFI_H

#include <stdbool.h>
#include <stdint.h>

#define LINK_AP_IP "192.168.4.1"

/** Start the Wi-Fi firmware and wait (up to @p timeout_ms) until the manager is ready. */
int link_wifi_init(uint32_t timeout_ms);

/** Soft-AP @p ssid / @p psk (WPA2, NULL = open) on @p channel at LINK_AP_IP with a DHCP server. */
int link_wifi_ap_start(const char *ssid, const char *psk, uint8_t channel);

/** Join @p ssid and wait for an address from DHCP (up to @p timeout_ms). On -2 (timed out) the
 *  station keeps trying in the background: link_wifi_wait_ip() waits on. */
int link_wifi_sta_connect(const char *ssid, const char *psk, uint32_t timeout_ms);

/** As link_wifi_sta_connect() with the fixed address @p ip (network order) instead of DHCP: mask
 *  255.255.255.0, gateway and DNS LINK_AP_IP. */
int link_wifi_sta_connect_static(const char *ssid, const char *psk, uint32_t ip, uint32_t timeout_ms);

/** Wait (up to @p timeout_ms) for the address of a join that is still going on. 0 = got one, -2 = not yet. */
int link_wifi_wait_ip(uint32_t timeout_ms);

/** Station associated and addressed since the last disconnect. */
bool link_wifi_joined(void);

/** This board's IPv4 address on the link (network order), 0 before one is set. */
uint32_t link_wifi_ip(void);

/** Station disconnects seen since start. */
uint32_t link_wifi_disconnects(void);

#endif /* LINK_WIFI_H */
