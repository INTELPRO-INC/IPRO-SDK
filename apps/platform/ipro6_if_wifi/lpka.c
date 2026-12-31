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
 * Host-sleep keepalive for the SDIO bridge (CONFIG_IF_WIFI_LPKA).
 *
 * Host -> RNM USER_EXT "LPKA SLEEP <ip> <port> <wake_s> [itv]":
 *   host marked absent, TCP session to <ip>:<port> from the device
 *   lwIP (frames from or to <port> stay local), "HI" / "ECHO",
 *   "REQ <wake_s>", Wi-Fi power save with listen interval <itv>.
 * Server "wakeup" (or "WAKE"): power save off, SDIO DAT1 (GPIO15)
 * driven low LPKA_D1_PULSE_MS, pad back to SDIO, session closed.
 * The host comes back with a new HELLO; the association is kept.
 *
 * Host -> "LPKA MQTT [itv]" (CONFIG_IF_WIFI_LPKA_MQTT, MQTT session up):
 *   host marked absent and Wi-Fi power save as above, no TCP session;
 *   an MQTT wake message pulses DAT1 (lpka_mqtt.c).
 */
#include <errno.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <FreeRTOS.h>
#include <task.h>
#include <semphr.h>

#include <lwip/pbuf.h>
#include <lwip/sockets.h>
#include <lwip/inet.h>

#include "shell.h"
#include "hal_gpio.h"
#include <wifi_mgmr_ext.h>
#include <net_pkt_filter.h>
#include "sdio_port.h"
#include "sdiowifi_mgmr.h"
#ifdef CONFIG_IF_WIFI_LPKA_MQTT
#include "sdiowifi_mgmr_type.h"
#endif
#ifdef CONFIG_IF_WIFI_LPKA_LPFW
#include "lp_demo.h"   /* ipro6_demo lowpower */
#endif
#include "lpka.h"

#ifdef CONFIG_IF_WIFI_LPKA_MARK
#include "drv_uart.h"
#include "hal_mtimer.h"
#endif

#define LPKA_D1_PIN         15
#define LPKA_D1_PULSE_MS    10
#define LPKA_RX_TMO_MS      2000
#define LPKA_HELLO_TRIES    3
#define LPKA_RSP_DELAY_MS   50
#define LPKA_DEF_ITV        10
#ifdef CONFIG_IF_WIFI_LPKA_LPFW
#define LPKA_TASK_WORDS     384
#else
#define LPKA_TASK_WORDS     1024
#endif

enum lpka_state {
    LPKA_IDLE,
    LPKA_ARMED,
    LPKA_ASLEEP,
};

struct lpka_req {
    uint32_t ip;
    uint16_t port;
    uint32_t wake_s;
    uint8_t itv;
};

static volatile enum lpka_state s_state = LPKA_IDLE;
static struct lpka_req s_req;
static TaskHandle_t s_task;
static uint32_t s_wakes;
static uint32_t s_fails;
#if defined(CONFIG_IF_WIFI_LPKA_HOST_KA) && CONFIG_IF_WIFI_LPKA_HOST_KA > 0
static TickType_t s_sleep_tick;
static uint32_t s_ka_wakes;
#endif
#if defined(CONFIG_IF_WIFI_LPKA_WAKE_RETRY) && CONFIG_IF_WIFI_LPKA_WAKE_RETRY > 0
#define LPKA_WAKE_RETRY_MS 1000
static TickType_t s_wake_tick;
static uint32_t s_wake_tries;
static uint32_t s_wake_resends;
#endif

static const char *state_name(enum lpka_state st)
{
    static const char *const names[] = { "idle", "armed", "asleep" };

    return names[st];
}

bool lpka_frame_is_local(const void *pkt)
{
    if (s_state == LPKA_IDLE) {
        return false;
    }
    return npf_is_tcp4_port((const struct pbuf *)pkt, s_req.port);
}

#ifdef CONFIG_IF_WIFI_LPKA_MARK
#define LPKA_MARK_FALL      0x01
#define LPKA_MARK_RISE      0x02
#define LPKA_MARK_CADENCE   0x04
#define LPKA_MARK_TX_FIFO   32
#define LPKA_MARK_DRAIN_MS  100
#define LPKA_MARK_WITNESS_N  100
#define LPKA_MARK_WITNESS_MS 10

static uint32_t s_mark_late;

static bool mark_tx_idle(void)
{
    return !UART_GetTxBusBusyStatus(UART0_ID) &&
           UART_GetTxFifoCount(UART0_ID) >= LPKA_MARK_TX_FIFO;
}

/*
 * Sends <b> on the console UART, then drives D1 to <lvl> (lvl < 0: no
 * D1 change); returns the mtimer us at the send. The byte starts within
 * one bit time when the TX path was idle; else s_mark_late counts it.
 */
static uint64_t mark_edge(uint8_t b, int lvl)
{
    TickType_t t0 = xTaskGetTickCount();
    uint64_t us;

    while (!mark_tx_idle() && xTaskGetTickCount() - t0 < pdMS_TO_TICKS(LPKA_MARK_DRAIN_MS)) {
    }
    taskENTER_CRITICAL();
    if (!mark_tx_idle()) {
        s_mark_late++;
    }
    us = mtimer_get_time_us();
    UART_SendData(UART0_ID, &b, 1);
    if (lvl == 0) {
        gpio_set_mode(LPKA_D1_PIN, GPIO_OUTPUT_PP_MODE);
    }
    if (lvl >= 0) {
        gpio_write(LPKA_D1_PIN, lvl);
    }
    taskEXIT_CRITICAL();
    return us;
}

/* <n> 0x04 bytes, one per <ms>, each followed by "C<mtimer us>". */
static void mark_cadence(int n, int ms)
{
    TickType_t next = xTaskGetTickCount();

    for (int i = 0; i < n; i++) {
        vTaskDelayUntil(&next, pdMS_TO_TICKS(ms));
        printf("C%llu\r\n", (unsigned long long)mark_edge(LPKA_MARK_CADENCE, -1));
    }
}
#endif

static void d1_pulse(void)
{
#ifdef CONFIG_IF_WIFI_LPKA_MARK
    uint64_t fall, rise;

    /* gpio_set_mode() drives the pad low at once: that is the edge. */
    fall = mark_edge(LPKA_MARK_FALL, 0);
    vTaskDelay(pdMS_TO_TICKS(LPKA_D1_PULSE_MS));
    rise = mark_edge(LPKA_MARK_RISE, 1);
    sdio_gpio_init();
    printf("F%llu R%llu late %lu\r\n", (unsigned long long)fall, (unsigned long long)rise,
           (unsigned long)s_mark_late);
    mark_cadence(LPKA_MARK_WITNESS_N, LPKA_MARK_WITNESS_MS);
    return;
#else
    gpio_set_mode(LPKA_D1_PIN, GPIO_OUTPUT_PP_MODE);
    gpio_write(LPKA_D1_PIN, 0);
    vTaskDelay(pdMS_TO_TICKS(LPKA_D1_PULSE_MS));
    gpio_write(LPKA_D1_PIN, 1);
#endif
    sdio_gpio_init();
}

static int send_line(int fd, const char *s)
{
    size_t n = strlen(s);

    return send(fd, s, n, 0) == (int)n ? 0 : -1;
}

/*
 * Reads until the stream holds <tok>; 0 = found, -1 = closed, error or
 * <tries> receive timeouts (tries < 0: no limit).
 */
static int wait_token(int fd, const char *tok, int tries)
{
    char buf[96];
    size_t len = 0;

    for (;;) {
        int r = recv(fd, buf + len, sizeof(buf) - 1 - len, 0);

        if (r < 0 && (errno == EAGAIN || errno == EWOULDBLOCK) && tries) {
            if (tries > 0) {
                tries--;
            }
            continue;
        }
        if (r <= 0) {
            return -1;
        }
        len += r;
        buf[len] = '\0';
        if (strstr(buf, tok)) {
            return 0;
        }
        if (len > sizeof(buf) / 2) {
            memmove(buf, buf + len - 16, 16);
            len = 16;
        }
    }
}

static int lpka_open(const struct lpka_req *rq)
{
    struct sockaddr_in peer = { 0 };
    struct timeval tmo = { LPKA_RX_TMO_MS / 1000, 0 };
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    const char *step = "socket";

    if (fd < 0) {
        goto fail;
    }
    peer.sin_family = AF_INET;
    peer.sin_port = htons(rq->port);
    peer.sin_addr.s_addr = rq->ip;
    step = "connect";
    if (connect(fd, (struct sockaddr *)&peer, sizeof(peer))) {
        goto fail;
    }
    step = "hello";
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tmo, sizeof(tmo));
    if (send_line(fd, "HI\n") || wait_token(fd, "ECHO", LPKA_HELLO_TRIES)) {
        goto fail;
    }
    return fd;

fail:
    printf("[LPKA] %s failed, errno %d\r\n", step, errno);
    if (fd >= 0) {
        closesocket(fd);
    }
    return -1;
}

#ifdef CONFIG_IF_WIFI_LPKA_MQTT
static uint8_t s_mqtt_itv0;

#ifdef CONFIG_IF_WIFI_LPKA_LPFW
/* Suspends (hold) or resumes the 1 ms sdiowifi keep-ready poll, which
 * otherwise keeps the idle task out of tickless PDS. */
static void keep_ready_hold(bool hold)
{
    static TaskHandle_t t;

    if (!t) {
        t = xTaskGetHandle("smid_keepready");
    }
    if (!t) {
        return;
    }
    if (hold) {
        vTaskSuspend(t);
    } else {
        vTaskResume(t);
    }
}

extern volatile uint32_t g_sdu_softrec_ms;
extern int ipro_sdu_self_reenum(void);

/* PDS resets the SDU block and the SDIO pads: reset the block and run the
 * bring-up again (softrec off: the host is asleep and cannot answer). */
static void sdu_reinit(void)
{
    uint32_t ms = g_sdu_softrec_ms;

    g_sdu_softrec_ms = 0;
    (void)ipro_sdu_self_reenum();
    g_sdu_softrec_ms = ms;
}
#endif

/*
 * Port 0 = MQTT mode, lpka_mqtt.c ends the sleep. With LPKA_LPFW the
 * MQTT task parks in DTIM PDS (static PS) itself; otherwise power save.
 */
static void mqtt_sleep(void)
{
    s_mqtt_itv0 = wifi_mgmr_sta_get_listen_itv();
#ifdef CONFIG_IF_WIFI_LPKA_LPFW
    lp_demo_set_dtim_num(s_req.itv);
    keep_ready_hold(true);
#else
    wifi_mgmr_sta_set_listen_itv(s_req.itv);
    wifi_mgmr_sta_ps_enter();
#endif
#if defined(CONFIG_IF_WIFI_LPKA_HOLD) && CONFIG_IF_WIFI_LPKA_HOLD > 0
    lpka_hold_arm();
#endif
#if defined(CONFIG_IF_WIFI_LPKA_HOST_KA) && CONFIG_IF_WIFI_LPKA_HOST_KA > 0
    s_sleep_tick = xTaskGetTickCount();
#endif
    s_state = LPKA_ASLEEP;
    printf("[LPKA] asleep (mqtt), itv %u\r\n", s_req.itv);
}

static bool mqtt_asleep(void)
{
    return s_state == LPKA_ASLEEP && !s_req.port;
}

bool lpka_mqtt_sleeping(void)
{
    return mqtt_asleep();
}

uint8_t lpka_mqtt_itv(void)
{
    return s_req.itv;
}

static void mqtt_sleep_end(void)
{
#ifdef CONFIG_IF_WIFI_LPKA_LPFW
    keep_ready_hold(false);
#else
    wifi_mgmr_sta_ps_exit();
#endif
    wifi_mgmr_sta_set_listen_itv(s_mqtt_itv0);
    s_state = LPKA_IDLE;
}

bool lpka_mqtt_wake(void)
{
    if (!mqtt_asleep()) {
        return false;
    }
#ifdef CONFIG_IF_WIFI_LPKA_LPFW
    sdu_reinit();
#endif
    d1_pulse();
    mqtt_sleep_end();
    s_wakes++;
#if defined(CONFIG_IF_WIFI_LPKA_WAKE_RETRY) && CONFIG_IF_WIFI_LPKA_WAKE_RETRY > 0
    s_wake_tick = xTaskGetTickCount() | 1;
    s_wake_tries = 0;
#endif
    return true;
}

#if defined(CONFIG_IF_WIFI_LPKA_WAKE_RETRY) && CONFIG_IF_WIFI_LPKA_WAKE_RETRY > 0
void lpka_wake_check(void)
{
    if (!s_wake_tick) {
        return;
    }
    if (g_sdiowifi_mgmr.trcver.host_present) {
        s_wake_tick = 0;
        return;
    }
    if (xTaskGetTickCount() - s_wake_tick < pdMS_TO_TICKS(LPKA_WAKE_RETRY_MS)) {
        return;
    }
    if (s_wake_tries >= CONFIG_IF_WIFI_LPKA_WAKE_RETRY) {
        s_wake_tick = 0;
        printf("[LPKA] host not back after %lu D1 resends\r\n", (unsigned long)s_wake_tries);
        return;
    }
    d1_pulse();
    s_wake_tries++;
    s_wake_resends++;
    s_wake_tick = xTaskGetTickCount() | 1;
    printf("[LPKA] host not back, D1 again (%lu, total %lu)\r\n",
           (unsigned long)s_wake_tries, (unsigned long)s_wake_resends);
}
#endif

#if defined(CONFIG_IF_WIFI_LPKA_HOST_KA) && CONFIG_IF_WIFI_LPKA_HOST_KA > 0
uint32_t lpka_host_ka_left_ms(void)
{
    const TickType_t ka = pdMS_TO_TICKS(CONFIG_IF_WIFI_LPKA_HOST_KA * 1000u);
    TickType_t gone;

    if (!mqtt_asleep()) {
        return UINT32_MAX;
    }
    gone = xTaskGetTickCount() - s_sleep_tick;
    return gone >= ka ? 0 : (uint32_t)(ka - gone) * portTICK_PERIOD_MS;
}

bool lpka_host_ka_wake(void)
{
    if (!lpka_mqtt_wake()) {
        return false;
    }
    s_ka_wakes++;
    printf("[LPKA] host ka wake %lu\r\n", (unsigned long)s_ka_wakes);
    return true;
}
#endif

bool lpka_mqtt_host_back(void)
{
    if (!mqtt_asleep() || !g_sdiowifi_mgmr.trcver.host_present) {
        return false;
    }
    mqtt_sleep_end();
    printf("[LPKA] host back without a wake, power save off\r\n");
    return true;
}
#endif

static void lpka_task(void *arg)
{
    for (;;) {
        char line[24];
        int fd;
        uint8_t itv0;

        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        /* lets the USER_EXT reply reach the host first */
        vTaskDelay(pdMS_TO_TICKS(LPKA_RSP_DELAY_MS));
        sdiowifi_mgmr_ps_prepare();
#ifdef CONFIG_IF_WIFI_LPKA_MQTT
        if (!s_req.port) {
            mqtt_sleep();
            continue;
        }
#endif
        fd = lpka_open(&s_req);
        snprintf(line, sizeof(line), "REQ %lu\n", (unsigned long)s_req.wake_s);
        if (fd < 0 || send_line(fd, line)) {
            printf("[LPKA] session failed, waking host\r\n");
            s_fails++;
            if (fd >= 0) {
                closesocket(fd);
            }
            s_state = LPKA_IDLE;
            d1_pulse();
            continue;
        }
        itv0 = wifi_mgmr_sta_get_listen_itv();
        wifi_mgmr_sta_set_listen_itv(s_req.itv);
        wifi_mgmr_sta_ps_enter();
        s_state = LPKA_ASLEEP;
        printf("[LPKA] asleep, REQ %lu itv %u\r\n",
               (unsigned long)s_req.wake_s, s_req.itv);

        /* "wakeup" from wake_server1.py, "WAKE" from other servers */
        int rc = wait_token(fd, "wake", -1);

        wifi_mgmr_sta_ps_exit();
        wifi_mgmr_sta_set_listen_itv(itv0);
        closesocket(fd);
        s_state = LPKA_IDLE;
        d1_pulse();
        s_wakes++;
        printf("[LPKA] wake %lu (%s), D1 pulsed\r\n", (unsigned long)s_wakes,
               rc ? "session lost" : "server");
    }
}

static int lpka_arm(uint32_t ip, uint16_t port, uint32_t wake_s, uint8_t itv)
{
    if (s_state != LPKA_IDLE || !port || !wake_s) {
        return -1;
    }
    if (!s_task &&
        xTaskCreate(lpka_task, "lpka", LPKA_TASK_WORDS, NULL, 15, &s_task) != pdPASS) {
        return -1;
    }
    s_req.ip = ip;
    s_req.port = port;
    s_req.wake_s = wake_s;
    s_req.itv = itv ? itv : LPKA_DEF_ITV;
    s_state = LPKA_ARMED;
    xTaskNotifyGive(s_task);
    return 0;
}

#ifdef CONFIG_IF_WIFI_LPKA_MQTT
static int lpka_arm_mqtt(uint8_t itv)
{
    if (s_state != LPKA_IDLE || !lpka_mqtt_up()) {
        return -1;
    }
    if (!s_task &&
        xTaskCreate(lpka_task, "lpka", LPKA_TASK_WORDS, NULL, 15, &s_task) != pdPASS) {
        return -1;
    }
    memset(&s_req, 0, sizeof(s_req));
    s_req.itv = itv ? itv : LPKA_DEF_ITV;
    s_state = LPKA_ARMED;
    xTaskNotifyGive(s_task);
    return 0;
}
#endif

/* "SLEEP <ip> <port> <wake_s> [itv]"; returns 0 when armed. */
static int lpka_parse_arm(int argc, char **argv)
{
    ip4_addr_t ip;

    if (argc < 4 || !ip4addr_aton(argv[1], &ip)) {
        return -1;
    }
    return lpka_arm(ip.addr, (uint16_t)atoi(argv[2]),
                    (uint32_t)strtoul(argv[3], NULL, 0),
                    argc > 4 ? (uint8_t)atoi(argv[4]) : 0);
}

static int split(char *s, char **argv, int max)
{
    int argc = 0;

    for (char *t = strtok(s, " "); t && argc < max; t = strtok(NULL, " ")) {
        argv[argc++] = t;
    }
    return argc;
}

int lpka_user_ext(const uint8_t *pld, size_t len, char *rsp, size_t rsp_sz)
{
    char cmd[64];
    char *argv[6];
    int argc;

    if (len < 5 || memcmp(pld, "LPKA ", 5) != 0) {
        return 0;
    }
    len -= 5;
    if (len >= sizeof(cmd)) {
        len = sizeof(cmd) - 1;
    }
    memcpy(cmd, pld + 5, len);
    cmd[len] = '\0';
    argc = split(cmd, argv, 6);
    if (argc && !strcmp(argv[0], "SLEEP")) {
        snprintf(rsp, rsp_sz, lpka_parse_arm(argc, argv) ? "LPKA ERR" : "LPKA OK");
#ifdef CONFIG_IF_WIFI_LPKA_MQTT
    } else if (argc && !strcmp(argv[0], "MQTT")) {
        snprintf(rsp, rsp_sz, lpka_arm_mqtt(argc > 1 ? (uint8_t)atoi(argv[1]) : 0) ?
                 "LPKA ERR" : "LPKA OK");
#endif
    } else {
#if defined(CONFIG_IF_WIFI_LPKA_HOST_KA) && CONFIG_IF_WIFI_LPKA_HOST_KA > 0
        snprintf(rsp, rsp_sz, "LPKA %s %lu %lu %lu", state_name(s_state),
                 (unsigned long)s_wakes, (unsigned long)s_fails, (unsigned long)s_ka_wakes);
#else
        snprintf(rsp, rsp_sz, "LPKA %s %lu %lu", state_name(s_state),
                 (unsigned long)s_wakes, (unsigned long)s_fails);
#endif
    }
    return 1;
}

static void cmd_lpka(int argc, char **argv)
{
    if (argc > 1 && !strcmp(argv[1], "sleep")) {
        printf("[LPKA] %s\r\n", lpka_parse_arm(argc - 1, argv + 1) ? "ERR" : "OK");
#ifdef CONFIG_IF_WIFI_LPKA_MQTT
    } else if (argc > 1 && !strcmp(argv[1], "mqtt")) {
        printf("[LPKA] %s\r\n",
               lpka_arm_mqtt(argc > 2 ? (uint8_t)atoi(argv[2]) : 0) ? "ERR" : "OK");
#endif
    } else if (argc > 1 && !strcmp(argv[1], "pulse")) {
        d1_pulse();
        printf("[LPKA] D1 pulsed\r\n");
    } else {
        printf("[LPKA] %s wakes %lu fails %lu\r\n"
               "usage: lpka [sleep <ip> <port> <wake_s> [itv] | pulse]\r\n",
               state_name(s_state), (unsigned long)s_wakes,
               (unsigned long)s_fails);
    }
}
SHELL_CMD_EXPORT_ALIAS(cmd_lpka, lpka, host-sleep keepalive);

#ifdef CONFIG_IF_WIFI_LPKA_MARK
static int cmd_lpkamark(int argc, char **argv)
{
    int n = argc > 1 ? atoi(argv[1]) : 0;
    int ms = argc > 2 ? atoi(argv[2]) : 20;
    if (ms < 2) {
        ms = 2;
    }
    vTaskDelay(pdMS_TO_TICKS(200));
    mark_cadence(n, ms);
    printf("\r\n[LPKA] mark n %d ms %d late %lu\r\n", n, ms, (unsigned long)s_mark_late);
    return 0;
}
SHELL_CMD_EXPORT_ALIAS(cmd_lpkamark, lpkamark, console marker cadence);
#endif
