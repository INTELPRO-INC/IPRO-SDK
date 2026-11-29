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
 * @file bench_pwr.c
 * @brief `bench pwr` states, run one at a time by the bench task while the shell waits.
 *
 * A state runs in its own task, not in the shell's: the DTIM standby (lp_tickless_park) is woken
 * through task notifications, which the shell's task may use for its own input. The shell command
 * blocks until the state ends, so nothing typed during a measurement disturbs it (the UART is off
 * in PDS anyway: typing does not wake the chip).
 */
#include "bench_pwr.h"

#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#include <FreeRTOS.h>
#include <queue.h>
#include <semphr.h>
#include <task.h>

#include "drv_uart.h"
#include "hal_lp.h"
#include "hal_pm.h"
#include "hal_sys.h"
#include "wifi_mgmr_ext.h"

#include "lp_demo.h"

#include "bench_wifi.h"

extern int net_al_sta_arp_announce(void);

#define BENCH_TASK_STACK_WORDS 1024u
#define BENCH_TASK_PRIORITY    4u   /* below the event loop (5): Wi-Fi events still run */
#define BENCH_DONE_SLACK_MS    60000u

typedef struct {
    bench_pwr_req_t req;
} bench_job_t;

static QueueHandle_t s_jobs;
static SemaphoreHandle_t s_done;
static volatile bool s_busy;
static volatile int s_rc;
static volatile uint32_t s_pds_wakes;
static volatile uint32_t s_cpu_sink;

/* Every full-firmware PDS wake (DTIM standby and pds): count only, never block. */
static int on_pds_wake(int reason, void *arg)
{
    (void)reason;
    (void)arg;
    s_pds_wakes++;
    return 0;
}

void bench_pwr_board_init(void)
{
    lp_demo_app_init();
    (void)hal_lp_register_wakeup_hook(on_pds_wake, NULL);
}

/* Wait for the UART to send the last line before the clocks stop (bounded, best effort). */
static void uart_drain(void)
{
    for (uint32_t spin = 0; spin < 200000u; spin++) {
        if (UART_GetTxFifoCount(UART0_ID) >= 32 && !UART_GetTxBusBusyStatus(UART0_ID)) {
            break;
        }
    }
    vTaskDelay(pdMS_TO_TICKS(5));
}

static uint32_t now_ms(void)
{
    return (uint32_t)(xTaskGetTickCount() * portTICK_PERIOD_MS);
}

static void hold_ms(uint32_t ms)
{
    vTaskDelay(pdMS_TO_TICKS(ms));
}

/* Integer work that the compiler cannot drop, until the deadline: the CPU never idles. */
static void cpu_busy_ms(uint32_t ms)
{
    TickType_t end = xTaskGetTickCount() + pdMS_TO_TICKS(ms);
    uint32_t x = 0x12345678u;

    while ((int32_t)(end - xTaskGetTickCount()) > 0) {
        for (int i = 0; i < 1000; i++) {
            x = x * 1664525u + 1013904223u;
            x ^= x >> 13;
        }
        s_cpu_sink = x;
    }
}

/* DTIM standby in chunks of BENCH_KEEPALIVE_S, an ARP announcement between them.
 * lp_tickless_park() returns 1 when a disconnect disarmed it, and returns 0 without sleeping when the
 * station has no route or the AP refused power save: no PDS wake at all means it never slept. */
static int dtim_standby_ms(uint32_t dtim, uint32_t ms, char *detail, size_t size)
{
    uint32_t chunks = bench_chunk_count((ms + 999u) / 1000u, BENCH_KEEPALIVE_S);
    uint32_t left = ms, parks = 0, wakes_before = s_pds_wakes, wakes;
    const char *why = "";
    int rc = 0;

    lp_demo_set_dtim_num((uint8_t)dtim);
    for (uint32_t c = 0; c < chunks && left > 0u; c++) {
        uint32_t chunk = left > BENCH_KEEPALIVE_S * 1000u ? BENCH_KEEPALIVE_S * 1000u : left;
        int park;

        if (!bench_wifi_has_ip()) {
            rc = -1;
            why = " link lost";
            break;
        }
        park = lp_tickless_park(chunk, bench_dtim_period_ms(dtim));
        if (park != 0) {
            rc = -1;
            why = park < 0 ? " standby busy" : " link lost";
            break;
        }
        parks++;
        left -= chunk;
        if (left > 0u) {
            (void)net_al_sta_arp_announce();
        }
    }
    lp_demo_set_dtim_num(BENCH_LISTEN_INTERVAL);
    wakes = s_pds_wakes - wakes_before;
    if (rc == 0 && wakes == 0u) {
        rc = -1;
        why = " never entered standby (no route, or the AP refused power save)";
    }
    snprintf(detail, size, "pds_wakes %lu parks %lu%s", (unsigned long)wakes, (unsigned long)parks, why);
    return rc;
}

static int pds_sleep_ms(uint32_t ms, char *detail, size_t size)
{
    uint32_t wakes_before = s_pds_wakes;

    lp_demo_sleep(ms, 1u);
    snprintf(detail, size, "pds_wakes %lu", (unsigned long)(s_pds_wakes - wakes_before));
    return 0;
}

static void hibernate_ms(uint32_t ms)
{
    uart_drain();
    pm_hbn_mode_enter(PM_HBN_LEVEL_1, (uint32_t)HAL_LP_US_TO_RTC_CNT((uint64_t)ms * 1000ull));
    /* HBN does not return: the chip restarts on the RTC wake. */
    printf("bench: pwr hbn did not enter hibernate\r\n");
}

static int run_state(const bench_pwr_req_t *req)
{
    char name[12], detail[96] = "";
    uint32_t ms = req->seconds * 1000u;
    uint32_t t0, drops = bench_wifi_disconnects();
    int rc = 0;

    bench_pwr_req_name(req, name, sizeof(name));
    printf("bench: pwr %s start hold %lu s\r\n", name, (unsigned long)req->seconds);
    uart_drain();
    t0 = now_ms();
    switch (req->mode) {
        case BENCH_PWR_IDLE:
            hold_ms(ms);
            break;
        case BENCH_PWR_CPU:
            cpu_busy_ms(ms);
            break;
        case BENCH_PWR_RX:
            (void)wifi_mgmr_sta_ps_exit();
            hold_ms(ms);
            break;
        case BENCH_PWR_PS:
            rc = wifi_mgmr_sta_ps_enter() == 0 ? 0 : -1;
            if (rc == 0) {
                hold_ms(ms);
                (void)wifi_mgmr_sta_ps_exit();
            } else {
                snprintf(detail, sizeof(detail), "power save refused");
            }
            break;
        case BENCH_PWR_DTIM:
            rc = dtim_standby_ms(req->dtim, ms, detail, sizeof(detail));
            break;
        case BENCH_PWR_PDS:
            rc = pds_sleep_ms(ms, detail, sizeof(detail));
            break;
        case BENCH_PWR_HBN:
            hibernate_ms(ms);
            return -1;
        default:
            return -1;
    }
    if (bench_pwr_link_need(req->mode) == BENCH_LINK_UP && bench_wifi_disconnects() != drops && rc == 0) {
        rc = -1; /* autoconnect may have joined again: the hold was not in this state throughout */
        snprintf(detail, sizeof(detail), "link lost during the hold");
    }
    printf("bench: pwr %s end %lu ms %s\r\n", name, (unsigned long)(now_ms() - t0), rc == 0 ? "ok" : "fail");
    if (detail[0]) {
        printf("bench: pwr %s %s\r\n", name, detail);
    }
    if (req->mode == BENCH_PWR_PDS) {
        /* PDS powered the radio down, and without an association there is no state to restore it from:
         * a scan after this never completes. A restart brings Wi-Fi back. */
        printf("bench: pwr pds restarts the chip to bring Wi-Fi back\r\n");
        uart_drain();
        hal_reboot();
    }
    return rc;
}

static void bench_task(void *arg)
{
    bench_job_t job;

    (void)arg;
    for (;;) {
        if (xQueueReceive(s_jobs, &job, portMAX_DELAY) == pdTRUE) {
            s_rc = run_state(&job.req);
            s_busy = false; /* only here: a shell call that timed out must not let a second job queue up */
            xSemaphoreGive(s_done);
        }
    }
}

int bench_pwr_init(void)
{
    s_jobs = xQueueCreate(1, sizeof(bench_job_t));
    s_done = xSemaphoreCreateBinary();
    if (s_jobs == NULL || s_done == NULL) {
        return -1;
    }
    return xTaskCreate(bench_task, "bench", BENCH_TASK_STACK_WORDS, NULL, BENCH_TASK_PRIORITY, NULL) == pdPASS ? 0
                                                                                                             : -1;
}

/* Bring the link to what the state needs. Returns 0, or -1 (message printed). */
static int prepare_link(const bench_pwr_req_t *req)
{
    char name[12];

    bench_pwr_req_name(req, name, sizeof(name));
    if (bench_pwr_link_need(req->mode) == BENCH_LINK_UP) {
        if (!bench_wifi_has_ip()) {
            printf("bench: pwr %s needs a Wi-Fi link: bench join <ssid> [password]\r\n", name);
            return -1;
        }
        return 0;
    }
    if (bench_wifi_has_ip()) {
        printf("bench: pwr %s disconnects from the network first\r\n", name);
        if (bench_wifi_leave(BENCH_LEAVE_TIMEOUT_MS) != 0) {
            printf("bench: pwr %s could not disconnect\r\n", name);
            return -1;
        }
    }
    return 0;
}

int bench_pwr_run(const bench_pwr_req_t *req)
{
    bench_job_t job = { .req = *req };

    if (s_busy) {
        return -2;
    }
    s_busy = true;
    if (prepare_link(req) != 0) {
        s_busy = false;
        return -1;
    }
    (void)xSemaphoreTake(s_done, 0); /* a give left over from an earlier timed-out call */
    if (xQueueSend(s_jobs, &job, 0) != pdTRUE) {
        s_busy = false;
        return -2;
    }
    if (xSemaphoreTake(s_done, pdMS_TO_TICKS(req->seconds * 1000u + BENCH_DONE_SLACK_MS)) != pdTRUE) {
        return -3; /* s_busy stays set until the task really finishes */
    }
    return s_rc;
}

void bench_pwr_print_states(void)
{
    printf("bench pwr <state> [seconds]   (seconds 1..3600, default %u)\r\n", (unsigned)BENCH_PWR_DEFAULT_S);
    for (int m = 0; m < BENCH_PWR_COUNT; m++) {
        const char *name = bench_pwr_mode_name((bench_pwr_mode_t)m);

        printf("  %-7s %s\r\n", m == BENCH_PWR_DTIM ? "dtim<n>" : name, bench_pwr_mode_help((bench_pwr_mode_t)m));
    }
}
