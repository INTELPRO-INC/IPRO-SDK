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
 * @file link_recv.c
 * @brief Receiver: datagrams -> frames -> LCD, with the network and the screen in separate tasks.
 *
 * The Wi-Fi delivers in bursts (one aggregate can hold the datagrams of several frames) and a frame takes
 * about 20 ms to decode and draw. With one task doing both, the datagrams of the next frames waited in the
 * socket while a frame was drawn and the picture fell behind (20 datagrams, about three frames, seen
 * waiting). Here the network task keeps the socket empty and assembles into one of five buffers, and
 * complete frames wait for the screen in a queue of three. After a stall the Wi-Fi often hands over two
 * or three frames within a few ms, so all are shown; a waiting frame is skipped only when a newer one is
 * also waiting and it has waited more than STALE_MS, so the picture never runs far behind the camera.
 * (Showing only the newest frame cut the screen to 17 fps of 25 received; a queue of two still skipped
 * 3 fps, every one of them on a full queue.)
 *
 * Over IPRO NOW (link_now.h) there is no socket: the datagrams are assembled in IPRO NOW's receive
 * callback, in the Wi-Fi receive task, which only copies them into the buffer and queues a complete frame.
 */

#include "link_roles.h"

#include <stdio.h>
#include <string.h>

#include <FreeRTOS.h>
#include <task.h>

#include "lwip/inet.h"
#include "lwip/sockets.h"

#include "ipro_now.h"

#include "evk.h"
#include "link_common.h"
#include "link_config.h"
#include "link_now.h"
#include "link_wifi.h"

#define QUEUE_MAX    3u
#define RX_BUFS      (QUEUE_MAX + 2u) /* one filling, QUEUE_MAX waiting, one on the screen */
#define STALE_MS     50u  /* a waiting frame older than this gives way to a newer one */
#define NET_PRIORITY (LINK_ROLE_PRIORITY + 1)

static link_mode_t s_mode;
static TaskHandle_t s_show_task;
static link_rx_t s_rx;
static uint8_t *s_buf[RX_BUFS];
static void *s_raw[RX_BUFS];
static link_hdr_t s_hdr[RX_BUFS];     /* the complete frame each buffer holds */
static uint32_t s_from[RX_BUFS];      /* sender's address */
static uint32_t s_first_us[RX_BUFS];  /* when its first datagram arrived */
static uint32_t s_done_ms[RX_BUFS];   /* when it completed */
static int s_queue[QUEUE_MAX];        /* complete frames waiting for the screen, oldest first */
static volatile unsigned s_queued;
static int s_showing = -1;            /* buffer the screen task is decoding */
static unsigned s_fill;               /* buffer being assembled (network side only) */

/* Removes the oldest waiting frame. Inside a critical section. */
static int pop_oldest(void)
{
    int b = s_queue[0];

    for (unsigned i = 1; i < s_queued; i++) {
        s_queue[i - 1] = s_queue[i];
    }
    s_queued--;
    return b;
}

static void drop_oldest(void)
{
    (void)pop_oldest();
    g_link_stat.skipped++;
}

static bool in_use(unsigned b)
{
    if ((int)b == s_showing) {
        return true;
    }
    for (unsigned i = 0; i < s_queued; i++) {
        if (s_queue[i] == (int)b) {
            return true;
        }
    }
    return false;
}

static void free_bufs(void)
{
    for (unsigned i = 0; i < RX_BUFS; i++) {
        vPortFree(s_raw[i]);
        s_raw[i] = NULL;
    }
}

static bool alloc_bufs(void)
{
    for (unsigned i = 0; i < RX_BUFS; i++) {
        s_raw[i] = pvPortMalloc(LINK_JPEG_CAP + 32u);
        if (s_raw[i] == NULL) {
            free_bufs();
            return false;
        }
        s_buf[i] = (uint8_t *)(((uintptr_t)s_raw[i] + 31u) & ~(uintptr_t)31u); /* the decoder's DMA wants 32 */
    }
    return true;
}

/* A frame completed in buffer @p fill: queue it for the screen and return the buffer to fill from now on
 * (neither waiting nor on the screen). */
static unsigned publish(unsigned fill, uint32_t from)
{
    unsigned next = 0;

    s_hdr[fill] = s_rx.cur;
    s_from[fill] = from;
    s_done_ms[fill] = link_now_ms();
    taskENTER_CRITICAL();
    if (s_queued == QUEUE_MAX) {
        drop_oldest(); /* the screen is two frames behind: keep the newer ones */
    }
    s_queue[s_queued++] = (int)fill;
    while (in_use(next)) {
        next++;
    }
    taskEXIT_CRITICAL();
    xTaskNotifyGive(s_show_task);
    return next;
}

/* The next frame for the screen, or -1. Skips a waiting frame that has gone stale behind a newer one.
 * The time is read under the lock: read before it, a frame the network task completed in between would
 * look older than "now" and be dropped as stale. */
static int take_next(void)
{
    int b = -1;

    taskENTER_CRITICAL();
    uint32_t now = link_now_ms();
    while (s_queued > 1u && (int32_t)(now - s_done_ms[s_queue[0]]) > (int32_t)STALE_MS) {
        drop_oldest();
        g_link_stat.stale++;
    }
    if (s_queued > 0u) {
        b = pop_oldest();
    }
    s_showing = b;
    taskEXIT_CRITICAL();
    return b;
}

/* One datagram from the network: the UDP task, or IPRO NOW's receive callback. */
static void feed(const uint8_t *pkt, size_t n, uint32_t from)
{
    uint32_t t_pkt = link_now_us(), dup = s_rx.dup;
    int rc = link_rx_feed(&s_rx, pkt, n);

    if (rc >= 0 && s_rx.dup == dup && s_rx.got == 1) {
        s_first_us[s_fill] = t_pkt; /* first datagram of the frame now in this buffer */
    }
    if (rc == 1) {
        s_fill = publish(s_fill, from);
        s_rx.buf = s_buf[s_fill];
    }
}

static void feed_now(const uint8_t *pkt, size_t len)
{
    feed(pkt, len, 0);
}

static void rx_setup(void)
{
    s_fill = 0;
    link_rx_init(&s_rx, s_buf[s_fill], LINK_JPEG_CAP);
    g_link_stat.rx = &s_rx;
}

static void net_task(void *arg)
{
    static uint8_t pkt[LINK_HDR_BYTES + LINK_MAX_PAYLOAD + 64] __attribute__((aligned(4)));
    int s = (int)(intptr_t)arg;
    struct sockaddr_in from, cam;
    socklen_t flen;
    uint32_t t_hello = link_now_ms() - LINK_HELLO_MS;

    memset(&cam, 0, sizeof(cam));
    cam.sin_family = AF_INET;
    cam.sin_port = htons(LINK_PORT);
    cam.sin_addr.s_addr = inet_addr(LINK_AP_IP);
    rx_setup();
    for (;;) {
        flen = sizeof(from);
        int n = lwip_recvfrom(s, pkt, sizeof(pkt), 0, (struct sockaddr *)&from, &flen);
        uint32_t now = link_now_ms();

        if (s_mode == LINK_MODE_AP && now - t_hello >= LINK_HELLO_MS) { /* tells the camera (the AP) where to send */
            (void)lwip_sendto(s, LINK_HELLO, LINK_HELLO_LEN, 0, (struct sockaddr *)&cam, sizeof(cam));
            t_hello = now;
        }
        if (n > 0) {
            feed(pkt, (size_t)n, from.sin_addr.s_addr);
        }
    }
}

/* Decodes buffer @p b to the panel and counts it. */
static void show(unsigned b)
{
    const link_hdr_t *h = &s_hdr[b];
    uint32_t t0 = link_now_us(), us;
    int rc;

    if (h->width == 0 || h->width > LINK_JPEG_W || h->height == 0 || h->height > 180u || (h->width % 16u) != 0 ||
        (h->height % 8u) != 0) {
        g_link_stat.errors++;
        return;
    }
    rc = evk_jpeg_show(s_buf[b], h->frame_len, h->width, h->height, (uint16_t)((LINK_JPEG_W - h->width) / 2u),
                       (uint16_t)(LINK_PIC_Y + (180u - h->height) / 2u), (h->flags & LINK_FLAG_VFLIP) != 0);
    g_link_stat.last_err = rc;
    if (rc != EVK_JPEG_OK) {
        g_link_stat.errors++;
        return;
    }
    us = link_now_us();
    g_link_stat.work_us += us - t0;
    g_link_stat.work_max_us = us - t0 > g_link_stat.work_max_us ? us - t0 : g_link_stat.work_max_us;
    g_link_stat.age_us += us - s_first_us[b];
    g_link_stat.age_max_us = us - s_first_us[b] > g_link_stat.age_max_us ? us - s_first_us[b] : g_link_stat.age_max_us;
    g_link_stat.frames++;
    g_link_stat.bytes += h->frame_len;
    g_link_stat.max_len = h->frame_len > g_link_stat.max_len ? h->frame_len : g_link_stat.max_len;
}

/* What the waiting screen says, and the sender for the status bar. */
static void waiting_screen(void)
{
    char ipa[16], m[18], l1[32], l3[32];

    if (s_mode == LINK_MODE_NOW) {
        uint8_t cam[6];
        bool have = link_now_rx_camera(cam), linked = link_now_rx_linked();
        if (!have && link_now_rx_stuck()) {
            link_screen("RECEIVER", "CANNOT PAIR", "RESET THIS BOARD", "OR GIVE THE CAMERA ADDRESS");
            return;
        }
        if (linked) {
            snprintf(l1, sizeof(l1), "IPRO NOW CHANNEL %u", (unsigned)link_now_channel());
        } else {
            snprintf(l1, sizeof(l1), "IPRO NOW");
        }
        if (have) {
            snprintf(l3, sizeof(l3), "CAMERA %s", link_mac_str(cam, m));
        } else {
            snprintf(l3, sizeof(l3), "PAIRS WITH THE NEAREST ONE");
        }
        link_screen("RECEIVER", l1,
                    linked ? "WAITING FOR THE CAMERA" : (have ? "LOOKING FOR THE CAMERA" : "LOOKING FOR A CAMERA"), l3);
        return;
    }
    link_screen("RECEIVER", s_mode == LINK_MODE_LAN ? "WAITING ON THE LAN" : "WI-FI " LINK_AP_SSID,
                "WAITING FOR THE CAMERA", link_ip_str(link_wifi_ip(), ipa));
}

/* What the IPRO NOW waiting screen shows: it is drawn again when this changes */
static unsigned now_state(void)
{
    uint8_t cam[6];

    if (s_mode != LINK_MODE_NOW) {
        return 0u;
    }
    return (link_now_rx_linked() ? 1u : 0u) | (link_now_rx_camera(cam) ? 2u : 0u) | (link_now_rx_stuck() ? 4u : 0u);
}

static void print_line(void)
{
    printf("[link] rx: shown %lu, skipped %lu, lost %lu, late %lu, bad %lu, errors %lu, resyncs %lu\r\n",
           (unsigned long)g_link_stat.frames, (unsigned long)g_link_stat.skipped, (unsigned long)s_rx.dropped,
           (unsigned long)s_rx.late, (unsigned long)s_rx.bad, (unsigned long)g_link_stat.errors,
           (unsigned long)s_rx.resyncs);
    if (s_mode == LINK_MODE_NOW) {
        ipro_now_stats_t st;
        ipro_now_peer_info_t pi;
        uint8_t cam[6];
        ipro_now_get_stats(&st);
        if (!link_now_rx_camera(cam) || ipro_now_get_peer_info(cam, &pi) != IPRO_NOW_OK) {
            pi.rssi = 0;
        }
        printf("[link] rx now: datagrams %lu, dups %lu, channel %u, %u MHz, gain rung %u, camera rssi %d dBm, %s\r\n",
               (unsigned long)st.rx_frames, (unsigned long)st.rx_dups, (unsigned)st.channel,
               (unsigned)st.bandwidth_mhz, (unsigned)st.gain_state, pi.rssi,
               link_now_rx_linked() ? "linked" : "looking");
    }
}

/* AP / LAN: wait for the join, then start the network task. */
static bool udp_start(int s)
{
    char text[48], ipa[16];

    if (!link_wifi_joined()) { /* the camera may start after this board: the station keeps looking */
        printf("[link] receiver: looking for the camera's soft-AP %s\r\n", LINK_AP_SSID);
        link_screen("RECEIVER", "LOOKING FOR " LINK_AP_SSID, "IS THE CAMERA ON?", "");
        while (!link_wifi_joined()) {
            (void)link_wifi_wait_ip(1000);
        }
    }
    link_ip_str(link_wifi_ip(), ipa);
    printf("[link] receiver on %s, UDP port %u (%s)\r\n", ipa, (unsigned)LINK_PORT,
           s_mode == LINK_MODE_LAN ? "LAN" : "camera's soft-AP " LINK_AP_SSID);
    snprintf(text, sizeof(text), "%s:%u", ipa, (unsigned)LINK_PORT);
    link_screen("RECEIVER", s_mode == LINK_MODE_LAN ? "ON THE LAN" : "WI-FI " LINK_AP_SSID, "WAITING FOR THE CAMERA",
                text);
    if (xTaskCreate(net_task, "link_net", LINK_ROLE_STACK_WORDS, (void *)(intptr_t)s, NET_PRIORITY, NULL) != pdPASS) {
        printf("[link] receiver: no memory for the network task\r\n");
        link_screen("RECEIVER", "NO MEMORY", "", "RESET TO TRY AGAIN");
        return false;
    }
    return true;
}

static void show_task(void *arg)
{
    int s = (int)(intptr_t)arg;
    uint32_t t_stat = link_now_ms(), t_print = link_now_ms(), t_last = 0, shown_mark = 0, bytes_mark = 0,
             from_ip = 0;
    bool idle = true;
    unsigned shown_state = 0;
    char text[48], ipa[16], m[18];

    if (s_mode != LINK_MODE_NOW && !udp_start(s)) {
        free_bufs();
        link_task_end(s, NULL);
        return;
    }
    if (s_mode == LINK_MODE_NOW) {
        waiting_screen();
    }
    for (;;) {
        int b;
        uint32_t now;

        if (s_queued == 0u) { /* one wake can stand for several frames: block only on an empty queue */
            (void)ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(LINK_STAT_PERIOD_MS));
        }
        if (link_lcd_rotate_apply() && idle) { /* `link flip`: between frames, never in the middle of one */
            waiting_screen();
        }
        b = take_next();
        now = link_now_ms();
        if (b >= 0) {
            if (idle) { /* the first frame after a pause: clear the waiting screen */
                ili9341_fill_screen(ILI9341_BLACK);
                idle = false;
            }
            show((unsigned)b);
            from_ip = s_from[b];
            t_last = now;
            taskENTER_CRITICAL();
            s_showing = -1;
            taskEXIT_CRITICAL();
        }
        if (now - t_print >= LINK_PRINT_PERIOD_MS) {
            print_line();
            t_print = now;
        }
        if (now - t_stat >= LINK_STAT_PERIOD_MS) {
            uint32_t dt = now - t_stat, f = g_link_stat.frames - shown_mark, lost = s_rx.dropped;
            if (!idle && now - t_last > LINK_IDLE_AFTER_MS) {
                idle = true;
                waiting_screen();
            } else if (idle && shown_state != now_state()) {
                waiting_screen(); /* found the camera, lost it, or cannot pair */
            } else if (!idle) {
                snprintf(text, sizeof(text), "RX %lu.%lu FPS %lu KB", (unsigned long)(f * 1000u / dt),
                         (unsigned long)(f * 10000u / dt % 10u),
                         (unsigned long)(f ? ((g_link_stat.bytes - bytes_mark) / f + 512u) / 1024u : 0u));
                link_status(text, NULL);
                uint8_t cam[6] = { 0 };
                (void)link_now_rx_camera(cam);
                snprintf(text, sizeof(text), "FROM %s  LOST %lu OF %lu",
                         s_mode == LINK_MODE_NOW ? link_mac_str(cam, m) : link_ip_str(from_ip, ipa),
                         (unsigned long)lost, (unsigned long)(lost + s_rx.frames));
                link_status(NULL, text);
            }
            shown_state = now_state();
            t_stat = now;
            shown_mark = g_link_stat.frames;
            bytes_mark = g_link_stat.bytes;
        }
    }
}

int link_recv_start(link_mode_t mode, const uint8_t cam[6])
{
    struct sockaddr_in me;
    struct timeval tv = { 0, 100 * 1000 }; /* the network task wakes at least this often to say hello */
    int s = -1, rc;

    s_mode = mode;
    if (mode == LINK_MODE_NOW) {
        if (!alloc_bufs()) {
            link_screen("RECEIVER", "NO MEMORY", "", "RESET TO TRY AGAIN");
            return -3;
        }
        rx_setup();
        if (xTaskCreate(show_task, "link_rx", LINK_ROLE_STACK_WORDS, (void *)(intptr_t)-1, LINK_ROLE_PRIORITY,
                        &s_show_task) != pdPASS) {
            free_bufs();
            return -3;
        }
        rc = link_now_rx_up(cam, feed_now); /* cam NULL: pair. Frames may arrive from here on: the screen task is there */
        if (rc != 0) {
            printf("[link] receiver: IPRO NOW failed (%d)\r\n", rc);
            link_screen("RECEIVER", "IPRO NOW FAILED", "", "RESET TO TRY AGAIN");
        }
        return rc;
    }
    s = lwip_socket(AF_INET, SOCK_DGRAM, 0);
    memset(&me, 0, sizeof(me));
    me.sin_family = AF_INET;
    me.sin_port = htons(LINK_PORT);
    me.sin_addr.s_addr = htonl(INADDR_ANY);
    if (s < 0 || lwip_bind(s, (struct sockaddr *)&me, sizeof(me)) != 0 || !alloc_bufs()) {
        printf("[link] receiver: no memory or socket\r\n");
        link_screen("RECEIVER", "NO MEMORY OR SOCKET", "", "RESET TO TRY AGAIN");
        if (s >= 0) {
            (void)lwip_close(s);
        }
        return -3;
    }
    (void)lwip_setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    if (xTaskCreate(show_task, "link_rx", LINK_ROLE_STACK_WORDS, (void *)(intptr_t)s, LINK_ROLE_PRIORITY,
                    &s_show_task) != pdPASS) {
        free_bufs();
        (void)lwip_close(s);
        return -3;
    }
    return 0;
}
