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

/*
 * MQTT wake path of the SDIO bridge (CONFIG_IF_WIFI_LPKA_MQTT).
 *
 * One task: wait for the device lwIP address, set the clock by SNTP,
 * connect to AWS IoT Core as the thing in cloud_aws_dev_creds.h,
 * subscribe to <prefix>/<thing>/wake, then receive. A wake message
 * {"id":n,"t_pub_ms":ms} pulses SDIO DAT1 during an "LPKA MQTT" sleep
 * (otherwise the pad stays SDIO) and is answered on <prefix>/<thing>/status
 * with "wake <id> <rx_ms> <age_ms> d1 <rx_to_d1_ms>" or "... awake".
 * A repeated id or a message older than LPKA_MQTT_MAX_AGE_MS is dropped.
 *
 * LPKA_LPFW: during the sleep the task parks in DTIM PDS for one keepalive
 * period plus LPKA_MQTT_PARK_EXTRA_MS (coreMQTT then sends PINGREQ); a
 * frame from TCP port 8883 ends the park early through the watch task.
 */
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>

#include <FreeRTOS.h>
#include <task.h>

#include <lwip/netif.h>
#include <lwip/pbuf.h>
#include <lwip/prot/ip.h>
#include <lwip/prot/ip4.h>
#include <lwip/prot/tcp.h>
#include <lwip/prot/udp.h>
#ifdef CONFIG_IF_WIFI_LPKA_LPFW
#include <lwip/priv/tcp_priv.h>
#include <lwip/tcpip.h>
#endif
#include <net_pkt_filter.h>

#include "shell.h"
#include "ipro_cloud_backoff.h"
#include "ipro_cloud_err.h"
#include "ipro_cloud_mqtt.h"
#include "ipro_cloud_time.h"
#include "cloud_aws_root_ca.h"
#include "lpka.h"
#ifdef CONFIG_IF_WIFI_LPKA_LPFW
#include "lp_demo.h"   /* ipro6_demo lowpower */
#endif

#if __has_include("cloud_aws_dev_creds.h")
#include "cloud_aws_dev_creds.h"
#define LPKA_MQTT_HAVE_CREDS 1
#endif

#ifdef CONFIG_IF_WIFI_LPKA_LPFW
#define LPKA_MQTT_STACK_WORDS   1152
#else
#define LPKA_MQTT_STACK_WORDS   1536
#endif
#define LPKA_MQTT_PRIORITY      (tskIDLE_PRIORITY + 3)
#define LPKA_MQTT_SLICE_MS      1000
#define LPKA_MQTT_TIME_WAIT_MS  30000
#define LPKA_MQTT_BACKOFF_MS    2000
#define LPKA_MQTT_BACKOFF_MAX   60000
#define LPKA_MQTT_MAX_AGE_MS    30000
#define LPKA_MQTT_RX_BUF        512
#define LPKA_MQTT_TOPIC_MAX     96
#define LPKA_MQTT_PARK_EXTRA_MS 2000
#define LPKA_MQTT_WATCH_WORDS   384
#define LPKA_MQTT_STOP_RETRY_MS 300
#ifdef CONFIG_IF_WIFI_LPKA_PARK_DELAY
#define LPKA_MQTT_PARK_DELAY_MS CONFIG_IF_WIFI_LPKA_PARK_DELAY
#else
#define LPKA_MQTT_PARK_DELAY_MS 3000   /* lets the host finish its suspend */
#endif
#define LPKA_MQTT_ACK_TX_MS     20     /* lets a flushed ACK leave before a park */
#define LPKA_MQTT_SLEEP_SLICE_MS 100   /* process slice while the host sleeps */
#define LPKA_MQTT_KA_WAIT_MS    1500   /* awake for the broker's answer after a keepalive */

/* Frames by source port: kept on the device, and also sent to the host. */
struct lpka_route {
    uint8_t  proto;
    uint16_t src_port;
    bool     host;
};

static const struct lpka_route s_routes[] = {
    { IP_PROTO_TCP, 8883, false },   /* the MQTT connection */
    { IP_PROTO_UDP, 53,   true  },   /* DNS replies: both stacks ask */
    { IP_PROTO_UDP, 123,  true  },   /* SNTP replies */
};

static struct {
    TaskHandle_t task;
    volatile bool up;
    uint32_t connects;
    uint32_t wakes;
    uint32_t pulses;
    uint32_t drops;
    uint32_t last_id;
    volatile uint16_t extra_port;     /* TCP source port kept on the device, 0 = none */
    volatile bool paused;             /* no connection until resumed */
    int      last_err;
    bool     reply_pending;
    char     reply[64];
    char     topic_wake[LPKA_MQTT_TOPIC_MAX];
    char     topic_status[LPKA_MQTT_TOPIC_MAX];
#ifdef CONFIG_IF_WIFI_LPKA_LPFW
    TaskHandle_t watch;
    volatile bool parked;
    volatile bool rx_pending;
    TickType_t sleep_tick;
    uint32_t parks;
    uint32_t ack_flushes;
    TickType_t ka_wait_tick;
    uint32_t ka_data0;
    volatile uint32_t rx_data;
    uint32_t park_rx;
#endif
} s_mq;

#ifdef CONFIG_IF_WIFI_LPKA_LPFW
/*
 * Ends the park on request of the RX path (lp_tickless_stop blocks).
 * A stop sent while the park is still starting can be lost, so it is
 * repeated until the MQTT task has left the park.
 */
static void watch_task(void *arg)
{
    (void)arg;
    for (;;) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        while (s_mq.parked && s_mq.rx_pending) {
            (void)lp_tickless_stop();
            vTaskDelay(pdMS_TO_TICKS(LPKA_MQTT_STOP_RETRY_MS));
        }
    }
}

/* Sends every pending delayed ACK now; returns how many pcbs had one. */
static int ack_flush(void)
{
    struct tcp_pcb *pcb;
    int n = 0;

    LOCK_TCPIP_CORE();
    for (pcb = tcp_active_pcbs; pcb != NULL; pcb = pcb->next) {
        if (pcb->flags & TF_ACK_DELAY) {
            tcp_ack_now(pcb);
            tcp_output(pcb);
            n++;
        }
    }
    UNLOCK_TCPIP_CORE();
    return n;
}

/* Parks unless a broker frame came in since the last process call. */
static void park_once(void)
{
    uint8_t itv = lpka_mqtt_itv();
    uint32_t park_ms = CONFIG_IF_WIFI_LPKA_MQTT_KEEPALIVE * 1000u + LPKA_MQTT_PARK_EXTRA_MS;
    bool mqtt_ka = true;
    int rc;

    if (s_mq.ka_wait_tick) {
        if (s_mq.rx_data == s_mq.ka_data0 &&
            xTaskGetTickCount() - s_mq.ka_wait_tick < pdMS_TO_TICKS(LPKA_MQTT_KA_WAIT_MS)) {
            return;
        }
        s_mq.ka_wait_tick = 0;
    }
#if defined(CONFIG_IF_WIFI_LPKA_HOST_KA) && CONFIG_IF_WIFI_LPKA_HOST_KA > 0
    uint32_t host_ms = lpka_host_ka_left_ms();

    if (host_ms == 0) {
        (void)lpka_host_ka_wake();
        return;
    }
    if (host_ms < park_ms) {
        park_ms = host_ms;
        mqtt_ka = false;
    }
#endif
    s_mq.parked = true;
    if (s_mq.rx_pending) {
        s_mq.parked = false;
        return;
    }
    if (ack_flush() > 0) {
        s_mq.ack_flushes++;
        vTaskDelay(pdMS_TO_TICKS(LPKA_MQTT_ACK_TX_MS));
    }
    rc = lp_tickless_park(park_ms, itv * 1024u / 10u);
    s_mq.parked = false;
    s_mq.parks++;
    if (rc == 1) {
        s_mq.park_rx++;
    } else if (mqtt_ka) {
        /* keepalive due: the next process sends PINGREQ */
        s_mq.ka_data0 = s_mq.rx_data;
        s_mq.ka_wait_tick = xTaskGetTickCount() | 1;
    }
}
#endif

int lpka_mqtt_route(const void *pkt)
{
    const struct pbuf *p = pkt;
    const struct ip_hdr *ip;
    const uint16_t *ports;

    if (!npf_is_ip4(p) || p->len < NPF_ETH_HDR_LEN + NPF_IP4_HDR_LEN + 4) {
        return LPKA_ROUTE_NONE;
    }
    ip = (const struct ip_hdr *)((const uint8_t *)p->payload + NPF_ETH_HDR_LEN);
    ports = (const uint16_t *)((const uint8_t *)ip + NPF_IP4_HDR_LEN);
    if (s_mq.extra_port && IPH_PROTO(ip) == IP_PROTO_TCP &&
        ports[0] == lwip_htons(s_mq.extra_port)) {
        return LPKA_ROUTE_DEVICE;
    }
    for (size_t i = 0; i < sizeof(s_routes) / sizeof(s_routes[0]); i++) {
        if (IPH_PROTO(ip) == s_routes[i].proto && ports[0] == lwip_htons(s_routes[i].src_port)) {
#ifdef CONFIG_IF_WIFI_LPKA_LPFW
            if (!s_routes[i].host) {
                if (IPH_PROTO(ip) == IP_PROTO_TCP && p->len >= NPF_ETH_HDR_LEN + NPF_IP4_HDR_LEN + 13) {
                    const uint8_t *t = (const uint8_t *)ports;

                    if (lwip_ntohs(IPH_LEN(ip)) > NPF_IP4_HDR_LEN + (t[12] >> 4) * 4u) {
                        s_mq.rx_data++;
                    }
                }
                s_mq.rx_pending = true;
                if (s_mq.parked && s_mq.watch) {
                    xTaskNotifyGive(s_mq.watch);
                }
            }
#endif
            return s_routes[i].host ? LPKA_ROUTE_BOTH : LPKA_ROUTE_DEVICE;
        }
    }
    return LPKA_ROUTE_NONE;
}

static uint64_t now_ms(void)
{
    struct timeval tv;

    gettimeofday(&tv, NULL);
    return (uint64_t)tv.tv_sec * 1000 + tv.tv_usec / 1000;
}

/* Value of "key":<number> in a flat JSON object, or false. */
static bool json_u64(const char *s, size_t len, const char *key, uint64_t *out)
{
    char buf[LPKA_MQTT_RX_BUF];
    char *p;

    if (len >= sizeof(buf)) {
        return false;
    }
    memcpy(buf, s, len);
    buf[len] = '\0';
    p = strstr(buf, key);
    if (!p) {
        return false;
    }
    p = strchr(p + strlen(key), ':');
    if (!p) {
        return false;
    }
    for (p++; *p == ' '; p++) {
    }
    if (*p < '0' || *p > '9') {
        return false;
    }
    for (*out = 0; *p >= '0' && *p <= '9'; p++) {
        *out = *out * 10 + (uint64_t)(*p - '0');
    }
    return true;
}

static void on_message(void *ctx, const char *topic, size_t topic_len,
                       const uint8_t *payload, size_t payload_len)
{
    uint64_t rx = now_ms();
    uint64_t id, t_pub, edge;
    long age;
    long d1_ms = -1;

    (void)ctx;
    if (topic_len != strlen(s_mq.topic_wake) || memcmp(topic, s_mq.topic_wake, topic_len) ||
        !json_u64((const char *)payload, payload_len, "\"id\"", &id) ||
        !json_u64((const char *)payload, payload_len, "\"t_pub_ms\"", &t_pub)) {
        s_mq.drops++;
        printf("[LPKA] mqtt drop: not a wake\r\n");
        return;
    }
    age = (long)(int64_t)(rx - t_pub);
    if (id == s_mq.last_id || age > LPKA_MQTT_MAX_AGE_MS) {
        s_mq.drops++;
        printf("[LPKA] mqtt drop id %lu age %ld ms\r\n", (unsigned long)id, age);
        return;
    }
    s_mq.last_id = (uint32_t)id;
    edge = now_ms();
    if (lpka_mqtt_wake()) {
        d1_ms = (long)(edge - rx);
        s_mq.pulses++;
    }
    s_mq.wakes++;
    printf("[LPKA] mqtt wake id %lu age %ld ms, rx->D1 %ld ms\r\n", (unsigned long)id, age,
           d1_ms);
    snprintf(s_mq.reply, sizeof(s_mq.reply), d1_ms < 0 ? "wake %lu %lu%03u %ld awake" :
             "wake %lu %lu%03u %ld d1 %ld",
             (unsigned long)id, (unsigned long)(rx / 1000), (unsigned)(rx % 1000), age,
             d1_ms);
    s_mq.reply_pending = true;
}

bool lpka_mqtt_up(void)
{
    return s_mq.up && !s_mq.paused;
}

static bool have_address(void)
{
    return netif_default && !ip4_addr_isany_val(*netif_ip4_addr(netif_default));
}

#ifdef LPKA_MQTT_HAVE_CREDS
static int session(void)
{
    static const ipro_cloud_mqtt_cfg_t cfg = {
        .tls = {
            .host = CLOUD_AWS_DEV_ENDPOINT,
            .port = 8883,
            .ca = (const uint8_t *)cloud_aws_root_ca1,
            .ca_len = sizeof(cloud_aws_root_ca1),
            .client_cert = (const uint8_t *)cloud_aws_dev_cert,
            .client_cert_len = sizeof(cloud_aws_dev_cert),
            .client_key = (const uint8_t *)cloud_aws_dev_key,
            .client_key_len = sizeof(cloud_aws_dev_key),
        },
        .client_id = CLOUD_AWS_DEV_THING,
        .keepalive_s = CONFIG_IF_WIFI_LPKA_MQTT_KEEPALIVE,
        .buffer_size = LPKA_MQTT_RX_BUF,
        .on_message = on_message,
    };
    ipro_cloud_mqtt_t *m = NULL;
    char line[48];
    int ret;

    ret = ipro_cloud_mqtt_connect(&m, &cfg);
    if (ret == IPRO_CLOUD_OK) {
        ret = ipro_cloud_mqtt_subscribe(m, s_mq.topic_wake, 1);
    }
    if (ret == IPRO_CLOUD_OK) {
        s_mq.connects++;
        snprintf(line, sizeof(line), "armed %lu", (unsigned long)s_mq.connects);
        ret = ipro_cloud_mqtt_publish(m, s_mq.topic_status, line, strlen(line), 0);
    }
    if (ret == IPRO_CLOUD_OK) {
        s_mq.up = true;
        printf("[LPKA] mqtt up (%lu), heap %u min %u\r\n", (unsigned long)s_mq.connects,
               (unsigned)xPortGetFreeHeapSize(), (unsigned)xPortGetMinimumEverFreeHeapSize());
    }
    while (ret == IPRO_CLOUD_OK && !s_mq.paused) {
#ifdef CONFIG_IF_WIFI_LPKA_LPFW
        if (!lpka_mqtt_sleeping()) {
            s_mq.sleep_tick = 0;
        } else if (!s_mq.sleep_tick) {
            s_mq.sleep_tick = xTaskGetTickCount() | 1;
        } else if (!s_mq.reply_pending &&
                   xTaskGetTickCount() - s_mq.sleep_tick >= pdMS_TO_TICKS(LPKA_MQTT_PARK_DELAY_MS)) {
            park_once();
        }
        s_mq.rx_pending = false;
        ret = ipro_cloud_mqtt_process(m, s_mq.sleep_tick ? LPKA_MQTT_SLEEP_SLICE_MS
                                                         : LPKA_MQTT_SLICE_MS);
#else
        ret = ipro_cloud_mqtt_process(m, LPKA_MQTT_SLICE_MS);
#endif
        lpka_mqtt_host_back();
#if defined(CONFIG_IF_WIFI_LPKA_WAKE_RETRY) && CONFIG_IF_WIFI_LPKA_WAKE_RETRY > 0
        lpka_wake_check();
#endif
#if defined(CONFIG_IF_WIFI_LPKA_HOLD) && CONFIG_IF_WIFI_LPKA_HOLD > 0
        lpka_hold_expire();
#endif
        if (ret == IPRO_CLOUD_OK && s_mq.reply_pending) {
            s_mq.reply_pending = false;
            ret = ipro_cloud_mqtt_publish(m, s_mq.topic_status, s_mq.reply,
                                          strlen(s_mq.reply), 0);
        }
    }
    s_mq.up = false;
    ipro_cloud_mqtt_disconnect(m);
    return ret;
}
#endif

static void mqtt_task(void *arg)
{
    ipro_cloud_backoff_t bo;

    (void)arg;
    ipro_cloud_backoff_init(&bo, LPKA_MQTT_BACKOFF_MS, LPKA_MQTT_BACKOFF_MAX);
    for (;;) {
        uint32_t delay;

        while (!have_address() || s_mq.paused) {
            vTaskDelay(pdMS_TO_TICKS(500));
        }
        if (!ipro_cloud_time_is_set()) {
            ipro_cloud_time_start(NULL, NULL);
            s_mq.last_err = ipro_cloud_time_wait(LPKA_MQTT_TIME_WAIT_MS);
            if (s_mq.last_err) {
                printf("[LPKA] mqtt: clock not set (%d)\r\n", s_mq.last_err);
                continue;
            }
        }
#ifdef LPKA_MQTT_HAVE_CREDS
        s_mq.last_err = session();
#else
        s_mq.last_err = IPRO_CLOUD_ERR_STATE;
        printf("[LPKA] mqtt: built without cloud_aws_dev_creds.h\r\n");
#endif
        if (s_mq.connects && s_mq.last_err == IPRO_CLOUD_ERR_CLOSED) {
            ipro_cloud_backoff_reset(&bo);
        }
        delay = ipro_cloud_backoff_next(&bo, xTaskGetTickCount());
        printf("[LPKA] mqtt down (%d), retry in %lu ms\r\n", s_mq.last_err,
               (unsigned long)delay);
        vTaskDelay(pdMS_TO_TICKS(delay));
    }
}

void lpka_mqtt_start(void)
{
    if (s_mq.task) {
        return;
    }
#ifdef LPKA_MQTT_HAVE_CREDS
    snprintf(s_mq.topic_wake, sizeof(s_mq.topic_wake), "%s/%s/wake",
             CONFIG_IF_WIFI_LPKA_MQTT_PREFIX, CLOUD_AWS_DEV_THING);
    snprintf(s_mq.topic_status, sizeof(s_mq.topic_status), "%s/%s/status",
             CONFIG_IF_WIFI_LPKA_MQTT_PREFIX, CLOUD_AWS_DEV_THING);
#endif
    if (xTaskCreate(mqtt_task, "lpka_mq", LPKA_MQTT_STACK_WORDS, NULL,
                    LPKA_MQTT_PRIORITY, &s_mq.task) != pdPASS) {
        printf("[LPKA] mqtt: no task\r\n");
    }
#ifdef CONFIG_IF_WIFI_LPKA_LPFW
    if (xTaskCreate(watch_task, "lpka_mw", LPKA_MQTT_WATCH_WORDS, NULL,
                    LPKA_MQTT_PRIORITY + 1, &s_mq.watch) != pdPASS) {
        printf("[LPKA] mqtt: no watch task\r\n");
    }
#endif
}

static void cmd_lpkam(int argc, char **argv)
{
    if (argc > 2 && !strcmp(argv[1], "port")) {
        s_mq.extra_port = (uint16_t)atoi(argv[2]);
    } else if (argc > 1 && !strcmp(argv[1], "pause")) {
        s_mq.paused = true;
    } else if (argc > 1 && !strcmp(argv[1], "resume")) {
        s_mq.paused = false;
    }
    printf("[LPKA] mqtt %s%s connects %lu wakes %lu pulses %lu drops %lu last_id %lu err %d\r\n"
           "heap %u min %u stack_free %lu port %u\r\n"
           "usage: lpkam [port <tcp src port kept on the device, 0 = none> | pause | resume]\r\n",
           s_mq.up ? "up" : "down", s_mq.paused ? " paused" : "",
           (unsigned long)s_mq.connects,
           (unsigned long)s_mq.wakes, (unsigned long)s_mq.pulses, (unsigned long)s_mq.drops,
           (unsigned long)s_mq.last_id, s_mq.last_err,
           (unsigned)xPortGetFreeHeapSize(), (unsigned)xPortGetMinimumEverFreeHeapSize(),
           s_mq.task ? (unsigned long)uxTaskGetStackHighWaterMark(s_mq.task) * 4 : 0UL,
           s_mq.extra_port);
#ifdef CONFIG_IF_WIFI_LPKA_LPFW
    printf("[LPKA] parks %lu ended by rx %lu, ack flushes %lu%s\r\n", (unsigned long)s_mq.parks,
           (unsigned long)s_mq.park_rx, (unsigned long)s_mq.ack_flushes,
           s_mq.parked ? " (parked)" : "");
#endif
}
SHELL_CMD_EXPORT_ALIAS(cmd_lpkam, lpkam, MQTT wake path state);
