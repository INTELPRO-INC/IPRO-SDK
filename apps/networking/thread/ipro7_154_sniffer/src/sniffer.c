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
 * @file sniffer.c
 * @brief IPRO7 802.15.4 sniffer
 *
 * The radio runs promiscuous with auto-ACK off, so it never transmits. Its
 * interrupt copies each frame into a fixed ring; a task turns ring slots into
 * records (sniffer_proto.h) and writes them to the console UART. When the
 * ring is full the frame is counted as dropped: the sequence number still
 * advances, so the host sees the gap as well.
 */
#include "sniffer.h"
#include "sniffer_proto.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "FreeRTOS.h"
#include "task.h"

#include "hal_uart.h"
#include "ieee802154.h"
#include "ieee802154_hal.h"
#ifdef CONFIG_NEWLIBC_CONSOLE_GUARD
#include "console_guard.h"
#endif
#ifdef CONFIG_SHELL
#include "shell.h"
#endif

/* App Kconfig is documentation only: defaults live here. */
#ifndef CONFIG_SNIFFER_DEFAULT_CHANNEL
#define CONFIG_SNIFFER_DEFAULT_CHANNEL 15
#endif
#ifndef CONFIG_SNIFFER_RING_SLOTS
#define CONFIG_SNIFFER_RING_SLOTS 32
#endif
#ifndef CONFIG_SNIFFER_TASK_PRIORITY
#define CONFIG_SNIFFER_TASK_PRIORITY 4
#endif

#define SNIFFER_STATUS_PERIOD_MS 1000u
#define SNIFFER_TASK_STACK_WORDS 768u
/* The callback runs in the RX interrupt right after the frame: its end of SFD is at most one air
 * time (4.3 ms at 250K) plus the interrupt latency old. Older means the radio's time was stale. */
#define SNIFFER_TS_MAX_AGE_US    20000u

/* Radio helpers outside the public driver API (same externs as the Thread apps). */
extern void rf_set_bz_mode(uint8_t mode);
extern void rf_set_pwr_offset_zb(int8_t tx_pwr_os[16]);
extern void rf_optimize_by_channel(uint32_t channel_mhz);
extern void lmac154_enableRxPromiscuousMode(uint8_t enhanced_mode, uint8_t ignore_mpdu);
extern int board_get_debug_uart_index(void);

typedef struct {
    uint32_t seq;
    uint32_t run; /* the `sniff start` this frame belongs to */
    uint64_t timestamp_us;
    uint8_t channel;
    int8_t rssi;
    uint8_t lqi;
    uint8_t flags;
    uint8_t psdu_len;
    uint8_t psdu[IEEE802154_PSDU_BUF_SIZE];
} ring_slot_t;

typedef struct {
    volatile bool running;
    volatile uint8_t channel;
    volatile uint8_t options; /* SNIFFER_OPT_* */
    volatile uint32_t run; /* incremented by each start */
    volatile uint32_t seq;
    volatile uint32_t sent;
    volatile uint32_t dropped;   /* ring full: counted by the radio interrupt */
    volatile uint32_t tx_failed; /* UART write gave up: counted by the task */
    volatile uint32_t bad_fcs;
    volatile uint16_t head; /* written by the radio interrupt */
    volatile uint16_t tail; /* written by the sender task */
    volatile bool status_due;
    TaskHandle_t task;
} sniffer_state_t;

static ring_slot_t s_ring[CONFIG_SNIFFER_RING_SLOTS];
static sniffer_state_t s_sn = {
    .channel = CONFIG_SNIFFER_DEFAULT_CHANNEL,
    .options = SNIFFER_OPT_BAD_FCS,
};
static uint8_t s_tx_buf[SNIFFER_MAX_RECORD];

#define COMPILER_BARRIER() __asm__ volatile("" ::: "memory")

static bool channel_valid(uint8_t ch)
{
    return ch >= IEEE802154_CHANNEL_MIN && ch <= IEEE802154_CHANNEL_MAX;
}

/* ------------------------------------------------------------------------ */
/* Radio interrupt side                                                      */
/* ------------------------------------------------------------------------ */

/* RX timestamps are 32-bit microseconds on the MAC clock (wrap after 71 min);
 * widen them against the 64-bit reading of the same clock. A stale one (see
 * SNIFFER_TS_MAX_AGE_US) is replaced by now minus the frame's air time, flagged. */
static uint64_t frame_timestamp(const ieee802154_frame_t *frame, uint8_t *flags)
{
    const uint64_t now = ieee802154_hal_get_time_us();
    const uint32_t age = (uint32_t)now - frame->info.rx.timestamp;

    if (age > SNIFFER_TS_MAX_AGE_US) {
        *flags |= SNIFFER_FLAG_TS_ESTIMATED;
        return now - ieee802154_data_rate_air_us(frame->info.rx.data_rate, frame->length);
    }
    return now - age;
}

static void ring_push(const ieee802154_frame_t *frame, bool fcs_ok)
{
    const uint32_t seq = s_sn.seq++;
    const uint16_t head = s_sn.head;
    const uint16_t next = (uint16_t)((head + 1u) % CONFIG_SNIFFER_RING_SLOTS);

    if (!fcs_ok) {
        s_sn.bad_fcs++;
    }
    if (next == s_sn.tail) {
        s_sn.dropped++;
        return;
    }
    ring_slot_t *slot = &s_ring[head];
    uint8_t len = frame->length;
    if (len > sizeof(slot->psdu)) {
        len = sizeof(slot->psdu);
    }
    uint8_t flags = (uint8_t)((fcs_ok ? SNIFFER_FLAG_FCS_OK : 0u) |
                              (((uint8_t)frame->info.rx.data_rate << SNIFFER_FLAG_RATE_SHIFT) &
                               SNIFFER_FLAG_RATE_MASK));
    slot->seq = seq;
    slot->run = s_sn.run;
    slot->timestamp_us = frame_timestamp(frame, &flags);
    slot->channel = s_sn.channel;
    slot->rssi = frame->info.rx.rssi;
    slot->lqi = frame->info.rx.lqi;
    slot->flags = flags;
    slot->psdu_len = len;
    memcpy(slot->psdu, frame->psdu, len);
    COMPILER_BARRIER(); /* slot contents before the new head */
    s_sn.head = next;

    BaseType_t woken = pdFALSE;
    if (s_sn.task) {
        vTaskNotifyGiveFromISR(s_sn.task, &woken);
    }
    portYIELD_FROM_ISR(woken);
}

static void on_radio_event(ieee802154_event_type_t event, ieee802154_frame_t *frame, void *ctx)
{
    (void)ctx;
    if (event == IEEE802154_EVENT_RX_DONE && frame && s_sn.running) {
        ring_push(frame, true);
    }
}

static void on_bad_fcs(const ieee802154_frame_t *frame)
{
    if (frame && s_sn.running && (s_sn.options & SNIFFER_OPT_BAD_FCS)) {
        ring_push(frame, false);
    }
}

/* ------------------------------------------------------------------------ */
/* Sender task                                                               */
/* ------------------------------------------------------------------------ */

/* True when the whole record went out (polled UART0; 0 = SUCCESS). */
static bool uart_send(const uint8_t *data, size_t len)
{
#ifdef CONFIG_NEWLIBC_CONSOLE_GUARD
    /* a whole record between two printf lines, never inside one */
    enum console_guard_token token = newlibc_console_enter();
    if (token == CONSOLE_GUARD_DROP) {
        return false;
    }
#endif
    const int rc = uart_write(board_get_debug_uart_index(), data, (uint32_t)len);
#ifdef CONFIG_NEWLIBC_CONSOLE_GUARD
    newlibc_console_leave(token);
#endif
    return rc == 0;
}

static bool send_status(void)
{
    const sniffer_status_t st = {
        .running = s_sn.running ? 1u : 0u,
        .channel = s_sn.channel,
        .options = s_sn.options,
        .now_us = ieee802154_hal_get_time_us(),
        .frames = s_sn.sent,
        .dropped = s_sn.dropped + s_sn.tx_failed,
        .bad_fcs = s_sn.bad_fcs,
    };
    const size_t n = sniffer_encode_status(&st, s_tx_buf, sizeof(s_tx_buf));
    return n && uart_send(s_tx_buf, n);
}

static void drain_ring(void)
{
    while (s_sn.tail != s_sn.head) {
        COMPILER_BARRIER(); /* head before the slot it publishes */
        const ring_slot_t *slot = &s_ring[s_sn.tail];
        const bool stale = slot->run != s_sn.run; /* queued before the last start */
        const sniffer_frame_t rec = {
            .seq = slot->seq,
            .timestamp_us = slot->timestamp_us,
            .channel = slot->channel,
            .rssi = slot->rssi,
            .lqi = slot->lqi,
            .flags = slot->flags,
            .psdu_len = slot->psdu_len,
            .psdu = slot->psdu,
        };
        const size_t n = stale ? 0u : sniffer_encode_frame(&rec, s_tx_buf, sizeof(s_tx_buf));
        COMPILER_BARRIER(); /* slot read before it is handed back */
        s_sn.tail = (uint16_t)((s_sn.tail + 1u) % CONFIG_SNIFFER_RING_SLOTS);
        if (n) {
            if (uart_send(s_tx_buf, n)) {
                s_sn.sent++;
            } else {
                s_sn.tx_failed++; /* the host sees the gap in the sequence numbers too */
            }
        }
    }
}

static void sniffer_task(void *arg)
{
    (void)arg;
    TickType_t last_status = xTaskGetTickCount();

    for (;;) {
        (void)ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(SNIFFER_STATUS_PERIOD_MS));
        /* A start's STATUS goes out before the frames of that run. */
        if (s_sn.status_due) {
            s_sn.status_due = false;
            last_status = xTaskGetTickCount();
            if (!send_status()) {
                s_sn.status_due = true; /* the host waits for it: again on the next round */
            }
        }
        drain_ring();
        const TickType_t now = xTaskGetTickCount();
        if (s_sn.running && (now - last_status) >= pdMS_TO_TICKS(SNIFFER_STATUS_PERIOD_MS)) {
            last_status = now;
            (void)send_status();
        }
    }
}

static void request_status(void)
{
    s_sn.status_due = true;
    if (s_sn.task) {
        xTaskNotifyGive(s_sn.task);
    }
}

/* ------------------------------------------------------------------------ */
/* Control                                                                   */
/* ------------------------------------------------------------------------ */

static void apply_rx_mode(void)
{
    /* standard: the MAC re-arms RX after each frame; enhanced: the PHY
     * stays in continuous RX (no gap after a frame) */
    lmac154_enableRxPromiscuousMode((s_sn.options & SNIFFER_OPT_CONT_RX) ? 1u : 0u, 0u);
}

static void tune(uint8_t channel)
{
    (void)ieee802154_set_channel(channel);
    rf_optimize_by_channel(2405u + 5u * (uint32_t)(channel - IEEE802154_CHANNEL_MIN));
    s_sn.channel = channel;
}

int sniffer_set_channel(uint8_t channel)
{
    if (!channel_valid(channel)) {
        return -1;
    }
    tune(channel);
    if (s_sn.running) {
        (void)ieee802154_receive();
    }
    request_status();
    return 0;
}

int sniffer_start(uint8_t channel)
{
    if (channel && !channel_valid(channel)) {
        return -1;
    }
    if (s_sn.running) {
        sniffer_stop();
    }
    /* Frames still queued from an earlier run are discarded by the task. */
    taskENTER_CRITICAL();
    s_sn.run++;
    s_sn.seq = 0;
    s_sn.sent = 0;
    s_sn.dropped = 0;
    s_sn.tx_failed = 0;
    s_sn.bad_fcs = 0;
    taskEXIT_CRITICAL();

    tune(channel ? channel : s_sn.channel);
    apply_rx_mode();
    (void)ieee802154_set_rx_multi_rate((s_sn.options & SNIFFER_OPT_MULTI_RATE) != 0u);
    (void)ieee802154_hal_set_rx_bad_fcs_observer(on_bad_fcs);
    s_sn.running = true;
    (void)ieee802154_enable();
    (void)ieee802154_receive();
    request_status();
    return 0;
}

void sniffer_stop(void)
{
    s_sn.running = false;
    (void)ieee802154_sleep();
    request_status();
}

int sniffer_init(void)
{
    int8_t zero_offsets[16] = { 0 };

    /* Demodulator in 802.15.4 mode BEFORE ieee802154_init(), else RX stays deaf. */
    rf_set_bz_mode(1 /* ZB_ONLY */);
    rf_set_pwr_offset_zb(zero_offsets);

    /* auto_ack false on purpose: a sniffer must never answer a frame. */
    const ieee802154_config_t cfg = {
        .channel = s_sn.channel,
        .tx_power = 0,
        .pan_id = 0xFFFF,
        .short_addr = 0xFFFE,
        .promiscuous = true,
        .auto_ack = false,
        .cca_mode = IEEE802154_CCA_MODE_CARRIER_AND_ENERGY,
        .cca_threshold = -75,
    };
    ieee802154_error_t err = ieee802154_init(&cfg);
    if (err != IEEE802154_OK && err != IEEE802154_ERROR_ALREADY_INITIALIZED) {
        printf("[sniff] radio init failed: %d\r\n", (int)err);
        return -1;
    }
    (void)ieee802154_register_callback(on_radio_event, NULL);
    tune(s_sn.channel);
    (void)ieee802154_sleep(); /* stopped until `sniff start` */

    if (xTaskCreate(sniffer_task, "sniff", SNIFFER_TASK_STACK_WORDS, NULL,
                    CONFIG_SNIFFER_TASK_PRIORITY, &s_sn.task) != pdPASS) {
        printf("[sniff] task create failed\r\n");
        return -1;
    }
    return 0;
}

/* ------------------------------------------------------------------------ */
/* Shell                                                                     */
/* ------------------------------------------------------------------------ */
#ifdef CONFIG_SHELL

static bool parse_on_off(const char *s, bool *out)
{
    if (!strcmp(s, "on") || !strcmp(s, "1")) {
        *out = true;
        return true;
    }
    if (!strcmp(s, "off") || !strcmp(s, "0")) {
        *out = false;
        return true;
    }
    return false;
}

static void set_option(uint8_t opt, bool on)
{
    s_sn.options = (uint8_t)(on ? (s_sn.options | opt) : (s_sn.options & ~opt));
}

static void print_status(void)
{
    printf("sniff: %s ch %u frames %lu dropped %lu bad_fcs %lu fcs-errors %s multirate %s rx %s\r\n",
           s_sn.running ? "running" : "stopped", (unsigned)s_sn.channel,
           (unsigned long)s_sn.sent, (unsigned long)(s_sn.dropped + s_sn.tx_failed), (unsigned long)s_sn.bad_fcs,
           (s_sn.options & SNIFFER_OPT_BAD_FCS) ? "on" : "off",
           (s_sn.options & SNIFFER_OPT_MULTI_RATE) ? "on" : "off",
           (s_sn.options & SNIFFER_OPT_CONT_RX) ? "cont" : "std");
}

static void print_usage(void)
{
    printf("usage: sniff start [11-26] | stop | ch <11-26> | status\r\n"
           "       sniff badfcs on|off | multirate on|off | rx std|cont\r\n");
}

static int cmd_sniff(int argc, char **argv)
{
    if (argc < 2) {
        print_usage();
        return 0;
    }
    const char *sub = argv[1];
    const char *arg = argc >= 3 ? argv[2] : NULL;
    bool on = false;
    int rc = 0;

    if (!strcmp(sub, "start")) {
        rc = sniffer_start(arg ? (uint8_t)atoi(arg) : 0u);
    } else if (!strcmp(sub, "stop")) {
        sniffer_stop();
    } else if (!strcmp(sub, "ch") && arg) {
        rc = sniffer_set_channel((uint8_t)atoi(arg));
    } else if (!strcmp(sub, "status")) {
        request_status();
    } else if (!strcmp(sub, "badfcs") && arg && parse_on_off(arg, &on)) {
        set_option(SNIFFER_OPT_BAD_FCS, on);
        request_status();
    } else if (!strcmp(sub, "multirate") && arg && parse_on_off(arg, &on)) {
        set_option(SNIFFER_OPT_MULTI_RATE, on);
        (void)ieee802154_set_rx_multi_rate(on);
        request_status();
    } else if (!strcmp(sub, "rx") && arg && (!strcmp(arg, "std") || !strcmp(arg, "cont"))) {
        set_option(SNIFFER_OPT_CONT_RX, !strcmp(arg, "cont"));
        if (s_sn.running) {
            apply_rx_mode();
            (void)ieee802154_receive();
        }
        request_status();
    } else {
        print_usage();
        return -1;
    }
    if (rc != 0) {
        printf("sniff: channel must be 11-26\r\n");
        return -1;
    }
    print_status();
    return 0;
}
SHELL_CMD_EXPORT_ALIAS(cmd_sniff, sniff, 802.15.4 sniffer: start stop ch status badfcs multirate rx);

#endif /* CONFIG_SHELL */
