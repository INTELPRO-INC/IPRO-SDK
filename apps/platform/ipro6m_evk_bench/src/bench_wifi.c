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
 * @file bench_wifi.c
 * @brief Wi-Fi station for the bench firmware (DHCP, WPA2/WPA3 or open).
 *
 * The SDK's own Wi-Fi shell commands (wifi_scan, wifi_sta_connect, wifi_state, ...) stay available;
 * the link state here follows the Wi-Fi events, so it is right whichever command made the link.
 */
#include "bench_wifi.h"

#include <stdio.h>
#include <string.h>

#include <generated/autoconf.h>

#include "wifi_mgmr_ext.h"
#include "wifi_mgmr.h"
#include "ipro_fw_api.h"

#include <FreeRTOS.h>
#include <semphr.h>
#include <task.h>

#include "ipro_event.h"
#include "lwip/ip4_addr.h"

#include "lp_demo.h"

IPRO_EVENT_DECLARE_BASE(WIFI_EVENT);

/* MAC HW ISR from the MAC stack; on IPRO6 board_init() does not install it. */
extern void interrupt0_handler(void);
extern int wifi_mgmr_sta_autoconnect_enable(void);
extern int wifi_mgmr_sta_autoconnect_disable(void);

#define WIFI_STACK_SIZE  (1536)
#define TASK_PRIORITY_FW (30)

#ifndef CONFIG_BENCH_COUNTRY_CODE
#define CONFIG_BENCH_COUNTRY_CODE "US"
#endif

TaskHandle_t wifi_task_handler = NULL;

static wifi_conf_t s_conf = {
    .country_code = CONFIG_BENCH_COUNTRY_CODE,
};

static SemaphoreHandle_t s_got_ip;
static SemaphoreHandle_t s_link_down;
static volatile bool s_ready;
static volatile bool s_has_ip;
static volatile uint32_t s_disconnects;

int hal_wifi_start_firmware_task(void)
{
    /* Interrupt_Handler_Register writes the vector table slot and enables the line. */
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
            /* Sets the association listen interval too, so it must come before any connect. */
            lp_demo_set_dtim_num(BENCH_LISTEN_INTERVAL);
            s_ready = true;
            printf("bench: wifi ready\r\n");
            break;
        case CODE_WIFI_ON_SCAN_DONE:
            wifi_mgmr_sta_scanlist(); /* prints the `wifi_scan` results */
            break;
        case CODE_WIFI_ON_GOT_IP:
            s_has_ip = true;
            xSemaphoreGive(s_got_ip);
            break;
        case CODE_WIFI_ON_DISCONNECT:
            s_disconnects++;
            s_has_ip = false;
            lp_tickless_on_disconnect(); /* an armed standby must not keep cycling on a dead link */
            xSemaphoreGive(s_link_down);
            break;
        default:
            break;
    }
}

int bench_wifi_init(void)
{
    s_got_ip = xSemaphoreCreateBinary();
    s_link_down = xSemaphoreCreateBinary();
    if (s_got_ip == NULL || s_link_down == NULL) {
        return -1;
    }
    return ipro_event_handler_register(WIFI_EVENT, IPRO_EVENT_ANY_ID, wifi_event_handler, NULL) == IPRO_OK ? 0
                                                                                                          : -1;
}

void bench_wifi_start(void)
{
    hal_wifi_start_firmware_task();
}

bool bench_wifi_ready(void)
{
    return s_ready;
}

bool bench_wifi_has_ip(void)
{
    return s_has_ip;
}

uint32_t bench_wifi_disconnects(void)
{
    return s_disconnects;
}

int bench_wifi_join(const char *ssid, const char *psk, uint32_t timeout_ms)
{
    int rc;

    if (!s_ready) {
        return -1;
    }
    if (s_has_ip) {
        (void)bench_wifi_leave(BENCH_LEAVE_TIMEOUT_MS);
    }
    (void)xSemaphoreTake(s_got_ip, 0);
    /* A `bench pwr dtim<n>` run lowers the listen interval to n: restore it for this association. */
    lp_demo_set_dtim_num(BENCH_LISTEN_INTERVAL);
    /* Without it one lost auth/assoc exchange ends the attempt. */
    wifi_mgmr_sta_autoconnect_enable();
    rc = wifi_sta_connect(ssid, (psk != NULL && psk[0] != '\0') ? psk : NULL, NULL, NULL, 1, 0, 0, 1);
    if (rc != 0) {
        wifi_mgmr_sta_autoconnect_disable();
        return -2;
    }
    if (xSemaphoreTake(s_got_ip, pdMS_TO_TICKS(timeout_ms)) != pdTRUE) {
        wifi_mgmr_sta_autoconnect_disable();
        (void)wifi_sta_disconnect();
        return -3;
    }
    return 0;
}

int bench_wifi_leave(uint32_t timeout_ms)
{
    (void)xSemaphoreTake(s_link_down, 0);
    wifi_mgmr_sta_autoconnect_disable(); /* or the station joins again right away */
    if (!s_has_ip && wifi_mgmr_sta_state_get() == 0) {
        return 0;
    }
    (void)wifi_sta_disconnect();
    if (xSemaphoreTake(s_link_down, pdMS_TO_TICKS(timeout_ms)) != pdTRUE) {
        return -1;
    }
    s_has_ip = false;
    return 0;
}

static void ip_text(uint32_t addr, char *buf, size_t size)
{
    ip4_addr_t ip;

    ip4_addr_set_u32(&ip, addr);
    if (ip4addr_ntoa_r(&ip, buf, (int)size) == NULL) {
        snprintf(buf, size, "?");
    }
}

void bench_wifi_print_link(void)
{
    wifi_mgmr_connect_ind_stat_info_t info;
    uint32_t addr = 0, mask = 0, gw = 0, dns = 0;
    int rssi = 0, channel = 0;
    char ip[IP4ADDR_STRLEN_MAX], gwt[IP4ADDR_STRLEN_MAX];

    if (!s_has_ip || wifi_sta_ip4_addr_get(&addr, &mask, &gw, &dns) != 0 || addr == 0) {
        printf("bench: link down\r\n");
        return;
    }
    memset(&info, 0, sizeof(info));
    (void)wifi_mgmr_sta_connect_ind_stat_get(&info);
    info.ssid[sizeof(info.ssid) - 1] = '\0';
    (void)wifi_mgmr_sta_rssi_get(&rssi);
    (void)wifi_mgmr_sta_channel_get(&channel);
    ip_text(addr, ip, sizeof(ip));
    ip_text(gw, gwt, sizeof(gwt));
    printf("bench: link up ssid %s ch %d rssi %d dBm ip %s gw %s\r\n", info.ssid, channel, rssi, ip, gwt);
}

void bench_wifi_mac_text(char *buf, uint32_t size)
{
    uint8_t mac[6] = { 0 };

    (void)wifi_mgmr_sta_mac_get(mac);
    snprintf(buf, size, "%02x:%02x:%02x:%02x:%02x:%02x", mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
}
