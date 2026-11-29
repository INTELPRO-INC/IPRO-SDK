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
 * @file link_wifi.c
 * @brief Wi-Fi bring-up, soft-AP and station for the image link. See link_wifi.h.
 *
 * The start-up sequence is the one apps/networking/ipro6_tls_upload_bench uses on the same board:
 * firmware task -> CODE_WIFI_ON_INIT_DONE -> wifi_mgmr_init() -> CODE_WIFI_ON_MGMR_DONE.
 */

#include "link_wifi.h"

#include <stdio.h>
#include <string.h>

#include <FreeRTOS.h>
#include <semphr.h>
#include <task.h>

#include "ipro_event.h"
#include "ipro_fw_api.h"
#include "lwip/inet.h"
#include "lwip/ip4_addr.h"
#include "lwip/netif.h"
#include "wifi_mgmr.h"
#include "wifi_mgmr_ext.h"

IPRO_EVENT_DECLARE_BASE(WIFI_EVENT);

/* MAC HW ISR from the MAC stack; on IPRO6 board_init() does not install it. */
extern void interrupt0_handler(void);

#define WIFI_STACK_SIZE  1536
#define TASK_PRIORITY_FW 30

TaskHandle_t wifi_task_handler = NULL;

/* The manager knows CN / JP / US / EU only; "US" is channels 1-11, Taiwan's 2.4 GHz band. */
static wifi_conf_t s_conf = { .country_code = "US" };
static SemaphoreHandle_t s_ready, s_got_ip;
static volatile uint32_t s_disconnects;
static volatile bool s_joined; /* station: associated and addressed since the last disconnect */
static bool s_up;              /* the manager is ready */
static volatile bool s_static;  /* station has a fixed address: no GOT_IP comes, CONNECTED is the join */

int hal_wifi_start_firmware_task(void)
{
    Interrupt_Handler_Register(WIFI_IRQn, interrupt0_handler);
    xTaskCreate(wifi_main, (char *)"fw", WIFI_STACK_SIZE, NULL, TASK_PRIORITY_FW, &wifi_task_handler);
    return 0;
}

static void wifi_event_handler(const ipro_event_t *event, void *user_data)
{
    (void)user_data;
    if (event->event_base != WIFI_EVENT) {
        return;
    }
    switch (event->event_id) {
        case CODE_WIFI_ON_INIT_DONE:
            wifi_mgmr_init(&s_conf);
            break;
        case CODE_WIFI_ON_MGMR_DONE:
            xSemaphoreGive(s_ready);
            break;
        case CODE_WIFI_ON_CONNECTED:
            if (s_static) {
                s_joined = true;
                xSemaphoreGive(s_got_ip);
            }
            break;
        case CODE_WIFI_ON_GOT_IP:
            s_joined = true;
            xSemaphoreGive(s_got_ip);
            break;
        case CODE_WIFI_ON_DISCONNECT:
            s_joined = false;
            s_disconnects++;
            break;
        default:
            break;
    }
}

int link_wifi_init(uint32_t timeout_ms)
{
    if (s_ready == NULL) {
        s_ready = xSemaphoreCreateBinary();
        s_got_ip = xSemaphoreCreateBinary();
        if (s_ready == NULL || s_got_ip == NULL ||
            ipro_event_handler_register(WIFI_EVENT, IPRO_EVENT_ANY_ID, wifi_event_handler, NULL) != IPRO_OK) {
            return -1;
        }
        hal_wifi_start_firmware_task();
    }
    /* the manager's ready event comes once: remember it for the next caller (`inow init`) */
    if (!s_up) {
        s_up = xSemaphoreTake(s_ready, pdMS_TO_TICKS(timeout_ms)) == pdTRUE;
    }
    return s_up ? 0 : -2;
}

int link_wifi_ap_start(const char *ssid, const char *psk, uint8_t channel)
{
    wifi_mgmr_ap_params_t cfg;

    memset(&cfg, 0, sizeof(cfg));
    cfg.ssid = (char *)ssid;
    cfg.key = (char *)psk;
    cfg.channel = channel;
    cfg.use_ipcfg = true;
    cfg.use_dhcpd = true;
    cfg.ap_ipaddr = inet_addr(LINK_AP_IP);
    cfg.ap_mask = inet_addr("255.255.255.0");
    cfg.start = 100; /* leases 192.168.4.100 .. 109 */
    cfg.limit = 10;
    return wifi_mgmr_ap_start(&cfg);
}

static int sta_connect(const char *ssid, const char *psk, uint32_t static_ip, uint32_t timeout_ms)
{
    int rc;

    (void)xSemaphoreTake(s_got_ip, 0);
    s_static = static_ip != 0;
    if (static_ip != 0) {
        /* gateway and DNS: the AP, which is x.x.x.1 on the camera's soft-AP */
        uint32_t ap = inet_addr(LINK_AP_IP);
        wifi_mgmr_sta_ip_set(static_ip, inet_addr("255.255.255.0"), ap, ap);
    }
    wifi_mgmr_sta_autoconnect_enable(); /* a lost auth / assoc exchange retries instead of giving up */
    rc = wifi_sta_connect((char *)ssid, (psk != NULL && psk[0] != '\0') ? (char *)psk : NULL, NULL, NULL, 1, 0, 0,
                          static_ip == 0 ? 1 : 0);
    if (rc != 0) {
        return rc;
    }
    return xSemaphoreTake(s_got_ip, pdMS_TO_TICKS(timeout_ms)) == pdTRUE ? 0 : -2;
}

int link_wifi_sta_connect(const char *ssid, const char *psk, uint32_t timeout_ms)
{
    return sta_connect(ssid, psk, 0, timeout_ms);
}

int link_wifi_sta_connect_static(const char *ssid, const char *psk, uint32_t ip, uint32_t timeout_ms)
{
    return ip != 0 ? sta_connect(ssid, psk, ip, timeout_ms) : -1;
}

bool link_wifi_joined(void)
{
    return s_joined;
}

int link_wifi_wait_ip(uint32_t timeout_ms)
{
    return xSemaphoreTake(s_got_ip, pdMS_TO_TICKS(timeout_ms)) == pdTRUE ? 0 : -2;
}

uint32_t link_wifi_ip(void)
{
    struct netif *n;

    NETIF_FOREACH(n) {
        if (netif_is_up(n) && !ip4_addr_isany_val(*netif_ip4_addr(n)) && !ip4_addr_isloopback(netif_ip4_addr(n))) {
            return ip4_addr_get_u32(netif_ip4_addr(n));
        }
    }
    return 0;
}

uint32_t link_wifi_disconnects(void)
{
    return s_disconnects;
}
