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

#ifndef LPKA_H
#define LPKA_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* True for frames of the keepalive session while one is active. */
bool lpka_frame_is_local(const void *pkt);

/* Handles a USER_EXT payload starting with "LPKA "; 1 = handled. */
int lpka_user_ext(const uint8_t *pld, size_t len, char *rsp, size_t rsp_sz);

#ifdef CONFIG_IF_WIFI_LPKA_MQTT
enum lpka_route_to {
    LPKA_ROUTE_NONE,      /* the bridge decides */
    LPKA_ROUTE_DEVICE,    /* device lwIP only */
    LPKA_ROUTE_BOTH,      /* device lwIP and the host */
};

/* Where an STA RX frame of the MQTT wake path goes. */
int lpka_mqtt_route(const void *pkt);

/* Starts the MQTT wake task once; call when the device lwIP has an address. */
void lpka_mqtt_start(void);

/* True while the MQTT session is up and not paused. */
bool lpka_mqtt_up(void);

/* Ends an "LPKA MQTT" sleep with a DAT1 pulse; false = no such sleep. */
bool lpka_mqtt_wake(void);

/* Ends an "LPKA MQTT" sleep the host left by itself (no pulse). */
bool lpka_mqtt_host_back(void);

#if defined(CONFIG_IF_WIFI_LPKA_HOLD) && CONFIG_IF_WIFI_LPKA_HOLD > 0
/* Starts holding host frames (at an "LPKA MQTT" sleep). */
void lpka_hold_arm(void);

/* Keeps a host frame the bridge could not pass up; true = kept. */
bool lpka_hold_take(void *pkt);

/* Passes the held frames up (the host is back). */
void lpka_hold_release(void);

/* Drops the held frames older than the hold time. */
void lpka_hold_expire(void);
#endif

#if defined(CONFIG_IF_WIFI_LPKA_HOST_KA) && CONFIG_IF_WIFI_LPKA_HOST_KA > 0
/* ms until the host keepalive wake; UINT32_MAX when not asleep. */
uint32_t lpka_host_ka_left_ms(void);

/* Ends an "LPKA MQTT" sleep for the host keepalive (DAT1 pulse). */
bool lpka_host_ka_wake(void);
#endif

#if defined(CONFIG_IF_WIFI_LPKA_WAKE_RETRY) && CONFIG_IF_WIFI_LPKA_WAKE_RETRY > 0
/* Pulses DAT1 again while the host has not come back from a wake. */
void lpka_wake_check(void);
#endif

/* True during an "LPKA MQTT" sleep; lpka_mqtt_itv() = its DTIM count. */
bool lpka_mqtt_sleeping(void);
uint8_t lpka_mqtt_itv(void);
#endif

#endif
