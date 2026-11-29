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
 * @file bench_wifi.h
 * @brief Wi-Fi station for the bench firmware: start, join, leave, link report.
 */
#ifndef BENCH_WIFI_H
#define BENCH_WIFI_H

#include <stdbool.h>
#include <stdint.h>

#define BENCH_JOIN_TIMEOUT_MS  30000u
#define BENCH_LEAVE_TIMEOUT_MS 5000u
/* Association listen interval: covers the longest DTIM skip `bench pwr dtim<n>` offers, so the AP
 * keeps our buffered frames for as long as we may sleep. Set before every join. */
#define BENCH_LISTEN_INTERVAL  10u

/** Register the Wi-Fi event handler. Call once the event loop exists, before bench_wifi_start(). */
int bench_wifi_init(void);

/** Start the Wi-Fi firmware task. The stack is ready when bench_wifi_ready() turns true. */
void bench_wifi_start(void);

bool bench_wifi_ready(void);

/** True while associated with an IPv4 address. */
bool bench_wifi_has_ip(void);

/**
 * Join an access point with DHCP and wait for the address. psk NULL or "" = open network.
 * Returns 0 with an IP address, -1 if the stack is not ready, -2 if the connect was refused,
 * -3 on timeout (the connect attempt is then cancelled).
 */
int bench_wifi_join(const char *ssid, const char *psk, uint32_t timeout_ms);

/** Disconnect and wait for the disconnect event. Returns 0, or -1 on timeout. */
int bench_wifi_leave(uint32_t timeout_ms);

/** Disconnect events seen since boot: a change during a power state means the link dropped. */
uint32_t bench_wifi_disconnects(void);

/** Prints "bench: link up ssid <s> ch <n> rssi <r> dBm ip <a> gw <g>" or "bench: link down". */
void bench_wifi_print_link(void);

/** Prints the station MAC address as "xx:xx:xx:xx:xx:xx" into buf (at least 18 bytes). */
void bench_wifi_mac_text(char *buf, uint32_t size);

#endif /* BENCH_WIFI_H */
