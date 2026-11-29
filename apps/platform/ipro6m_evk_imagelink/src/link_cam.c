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
 * @file link_cam.c
 * @brief Camera: OV5640 frame -> MJPEG -> UDP datagrams to the receiver.
 *
 * The datagrams wait in lwIP's heap until the Wi-Fi sends them, and the link carries only a little more
 * than the camera makes. When a burst arrives faster than the link drains, the heap fills and sendto()
 * fails with ENOMEM. One missing datagram loses the whole frame. So before a frame is sent the camera
 * waits (up to ROOM_WAIT_MS) for room for all of it and otherwise skips the frame, instead of
 * starting a frame it cannot finish. Inside a frame it still waits for room (up to SEND_WAIT_MS).
 *
 * Over IPRO NOW (link_now.h) there is no such queue: ipro_now_send() waits for one of the few transmit
 * slots, so a slow channel holds the camera task back and the next frame it encodes is simply the
 * latest one.
 */

#include "link_roles.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>

#include <FreeRTOS.h>
#include <task.h>

#include "lwip/sockets.h"
#include "lwip/stats.h"

#include "ipro_now.h"

#include "evk.h"
#include "link_common.h"
#include "link_config.h"
#include "link_now.h"
#include "link_rate.h"
#include "link_wifi.h"

#define ROOM_WAIT_MS       25u   /* before a frame: less than a camera frame period (33 ms) */
#define SEND_WAIT_MS       300u  /* inside a frame: then give up on it */
#define DATAGRAM_OVERHEAD  96u   /* lwIP heap per datagram besides the payload: pbuf, UDP / IP / 802.11 room */
#define CFM_WAIT_MS        50u   /* IPRO NOW: the MAC's retries of one datagram take a few ms; then it is lost */
#define CFM_WAIT_AIRTIMES  4u    /* ... plus this many air times of the burst, at its rate and width */

/* IPRO NOW data rates the camera steps through (LINK_NOW_RATE_ADAPT), fastest first, with the 20 MHz
 * PHY rate in kbit/s. It starts at the first one not faster than LINK_NOW_RATE. */
static const struct {
    ipro_now_rate_t rate;
    uint32_t kbps;
    const char *name;
} s_ladder[] = {
    { IPRO_NOW_RATE_MCS7, 65000u, "MCS7" }, { IPRO_NOW_RATE_MCS5, 52000u, "MCS5" },
    { IPRO_NOW_RATE_MCS4, 39000u, "MCS4" }, { IPRO_NOW_RATE_MCS3, 26000u, "MCS3" },
    { IPRO_NOW_RATE_MCS2, 19500u, "MCS2" }, { IPRO_NOW_RATE_MCS1, 13000u, "MCS1" },
    { IPRO_NOW_RATE_MCS0, 6500u, "MCS0" },
};
#define LADDER_RUNGS (sizeof(s_ladder) / sizeof(s_ladder[0]))

static link_rate_t s_rate;
static uint8_t s_top;     /* the rung of LINK_NOW_RATE */
static bool s_on_ladder;  /* LINK_NOW_RATE is one of s_ladder's */
static bool s_adapt;      /* ... and LINK_NOW_RATE_ADAPT is on */
static uint8_t s_bw_mhz = 20;

static link_mode_t s_mode;
static volatile uint32_t s_peer_ip; /* AP / LAN: the receiver */
static uint8_t s_peer_mac[6];       /* NOW: the receiver */
static TaskHandle_t s_task;

static void on_frame(uint32_t addr, void *arg)
{
    BaseType_t woken = pdFALSE;

    (void)addr;
    (void)arg;
    if (s_task != NULL) {
        vTaskNotifyGiveFromISR(s_task, &woken);
        portYIELD_FROM_ISR(woken);
    }
}

/* Soft-AP mode: take the receivers' hellos waiting on the camera's socket. The latest one names the
 * receiver to send to; LINK_PEER_TIMEOUT_MS without one and the camera goes back to waiting. */
static void poll_hello(int s, uint32_t now)
{
    static uint32_t t_hello;
    uint8_t buf[LINK_HELLO_LEN + 8u];
    struct sockaddr_in from;
    socklen_t flen = sizeof(from);
    char ipa[16];
    int n;

    while ((n = lwip_recvfrom(s, buf, sizeof(buf), MSG_DONTWAIT, (struct sockaddr *)&from, &flen)) > 0) {
        if (link_is_hello(buf, (size_t)n)) {
            if (s_peer_ip != from.sin_addr.s_addr) {
                printf("[link] camera: receiver at %s\r\n", link_ip_str(from.sin_addr.s_addr, ipa));
            }
            s_peer_ip = from.sin_addr.s_addr;
            t_hello = now;
        }
        flen = sizeof(from);
    }
    if (s_peer_ip != 0 && now - t_hello > LINK_PEER_TIMEOUT_MS) {
        printf("[link] camera: no word from the receiver for %u ms, waiting\r\n", (unsigned)LINK_PEER_TIMEOUT_MS);
        s_peer_ip = 0;
    }
}

/* Free lwIP heap now, which is the room left in the TX queue. */
static uint32_t heap_room(void)
{
#if LWIP_STATS && MEM_STATS
    uint32_t avail = (uint32_t)lwip_stats.mem.avail, used = (uint32_t)lwip_stats.mem.used;
    return avail > used ? avail - used : 0u;
#else
    return UINT32_MAX;
#endif
}

/* Waits up to ROOM_WAIT_MS for room for a whole frame of @p len bytes. */
static bool wait_room(uint32_t len)
{
    uint32_t need = len + link_frag_count(len) * DATAGRAM_OVERHEAD, t0 = link_now_ms();

    while (heap_room() < need) {
        if (link_now_ms() - t0 >= ROOM_WAIT_MS) {
            return false;
        }
        vTaskDelay(1);
    }
    g_link_stat.wait_ms += link_now_ms() - t0;
    return true;
}

/* Sends every datagram of one frame; false when the TX queue stayed full for SEND_WAIT_MS or sendto failed
 * for another reason (the receiver then drops the incomplete frame). */
static bool send_frame(int s, const struct sockaddr_in *to, const link_hdr_t *h, const uint8_t *jpg, uint8_t *pkt)
{
    for (uint8_t i = 0, cnt = link_frag_count(h->frame_len); i < cnt; i++) {
        size_t n = link_pack(h, i, jpg, pkt);
        uint32_t t0 = link_now_ms();

        while (lwip_sendto(s, pkt, n, 0, (const struct sockaddr *)to, sizeof(*to)) < 0) {
            g_link_stat.last_errno = errno;
            if ((errno != ENOMEM && errno != ENOBUFS) || link_now_ms() - t0 >= SEND_WAIT_MS) {
                return false;
            }
            vTaskDelay(1);
        }
        g_link_stat.wait_ms += link_now_ms() - t0;
    }
    return true;
}

static void rate_start(void)
{
    ipro_now_stats_t st;

    s_top = 0;
    s_on_ladder = false;
    for (uint8_t i = 0; i < LADDER_RUNGS; i++) {
        if (s_ladder[i].rate == LINK_NOW_RATE) {
            s_top = i;
            s_on_ladder = true;
        }
    }
    s_adapt = s_on_ladder && LINK_NOW_RATE_ADAPT != 0;
    link_rate_init(&s_rate, (uint8_t)(LADDER_RUNGS - s_top), link_now_ms());
    ipro_now_get_stats(&st);
    s_bw_mhz = st.bandwidth_mhz != 0u ? st.bandwidth_mhz : 20u;
}

/* The rung the camera sends on now; s_top when it does not adapt */
static uint8_t rate_rung(void)
{
    return (uint8_t)(s_top + (s_adapt ? s_rate.rung : 0u));
}

/* One frame's first round went out: move along the ladder if its losses say so. */
static void rate_after_frame(unsigned sent, unsigned lost)
{
    uint8_t was = rate_rung();

    if (!s_adapt) {
        return;
    }
    (void)link_rate_frame(&s_rate, sent, lost, link_now_ms());
    if (rate_rung() != was && ipro_now_set_rate(s_ladder[rate_rung()].rate) == IPRO_NOW_OK) {
        printf("[link] camera: data rate %s -> %s (%u of the last %u fragments lost)\r\n",
               s_ladder[was].name, s_ladder[rate_rung()].name, (unsigned)s_rate.last_lost,
               (unsigned)s_rate.last_sent);
    }
}

static const char *rate_name(void)
{
    return s_on_ladder ? s_ladder[rate_rung()].name : "fixed";
}

/* How long a burst's confirmations may take: CFM_WAIT_MS, plus CFM_WAIT_AIRTIMES air times of its
 * fragments at the rate and width in use (at HT MCS0 on 5 MHz one fragment is on the air 7 ms). A rate
 * off the ladder is reckoned at 6 Mbps, the slowest. 36 bytes: the IPRO NOW header and the FCS. */
static uint32_t cfm_wait_ms(uint8_t frags)
{
    uint32_t kbps = s_on_ladder ? s_ladder[rate_rung()].kbps : 6000u;
    uint32_t air = link_rate_air_us(kbps, s_bw_mhz, LINK_HDR_BYTES + LINK_MAX_PAYLOAD + 36u);

    return CFM_WAIT_MS + (uint32_t)frags * air * CFM_WAIT_AIRTIMES / 1000u;
}

static unsigned bits_set(uint32_t v)
{
    unsigned n = 0;

    for (; v != 0u; v &= v - 1u) {
        n++;
    }
    return n;
}

/* IPRO NOW: every datagram of one frame, then once more each one the receiver's MAC did not acknowledge
 * after all its retries (up to LINK_NOW_RESENDS rounds); false when one is still missing, no slot came
 * free for SEND_WAIT_MS or the MAC refused (the receiver then drops the incomplete frame). The first
 * round's losses steer the data rate (LINK_NOW_RATE_ADAPT). */
static bool send_frame_now(const link_hdr_t *h, const uint8_t *jpg, uint8_t *pkt)
{
    uint8_t cnt = link_frag_count(h->frame_len);
    uint32_t todo = cnt >= 32u ? 0xFFFFFFFFu : (1u << cnt) - 1u;

    for (unsigned round = 0; todo != 0u; round++) {
        if (round > LINK_NOW_RESENDS) {
            return false;
        }
        link_now_burst_begin();
        for (uint8_t i = 0; i < cnt; i++) {
            uint32_t t0 = link_now_ms();
            int rc;

            if ((todo & (1u << i)) == 0u) {
                continue;
            }
            rc = link_now_burst_send(s_peer_mac, i, pkt, link_pack(h, i, jpg, pkt), SEND_WAIT_MS);
            g_link_stat.wait_ms += link_now_ms() - t0;
            if (rc != 0) {
                g_link_stat.last_errno = rc;
                (void)link_now_burst_wait(cfm_wait_ms(cnt)); /* let the ones out be confirmed before the next frame */
                return false;
            }
            g_link_stat.resent += round > 0u ? 1u : 0u;
        }
        todo = link_now_burst_wait(cfm_wait_ms(cnt));
        if (round == 0u) {
            rate_after_frame(cnt, bits_set(todo));
        }
    }
    return true;
}

static bool have_peer(uint32_t now)
{
    return s_mode == LINK_MODE_NOW ? link_now_cam_peer(s_peer_mac, now) : s_peer_ip != 0;
}

static void waiting_screen(void)
{
    uint8_t mac[6];
    char l1[32], l3[32], m[18];

    if (s_mode != LINK_MODE_NOW) {
        link_screen("CAMERA", "SOFT-AP " LINK_AP_SSID, "WAITING FOR THE RECEIVER", LINK_AP_IP);
        return;
    }
    /* the receiver needs this board's address: `link rx now <mac>` */
    snprintf(l1, sizeof(l1), "IPRO NOW CHANNEL %u", (unsigned)link_now_channel());
    (void)ipro_now_get_mac(mac);
    snprintf(l3, sizeof(l3), "MAC %s", link_mac_str(mac, m));
    link_screen("CAMERA", l1, "WAITING FOR THE RECEIVER", l3);
}

/* The blue LED tells a camera board without a screen what it is doing: a short blink every second while
 * it waits for the receiver, steady while it sends. Returns true while there is a receiver. */
static bool peer_state(bool *waiting, uint32_t now)
{
    static uint32_t t_blink;

    if (!have_peer(now)) {
        if (!*waiting) {
            waiting_screen();
            evk_led_set(false);
            *waiting = true;
        }
        if (now - t_blink >= 1000u) {
            evk_led_pulse(60);
            t_blink = now;
        }
        return false;
    }
    if (*waiting || !evk_led_get()) {
        if (*waiting) {
            ili9341_fill_screen(ILI9341_BLACK);
        }
        evk_led_set(true);
        *waiting = false;
    }
    return true;
}

static void report(uint32_t now)
{
    static uint32_t t_stat, t_print, sent_mark, bytes_mark;
    char text[48], ipa[16];

    if (now - t_stat >= LINK_STAT_PERIOD_MS) {
        uint32_t dt = now - t_stat, f = g_link_stat.frames - sent_mark;
        snprintf(text, sizeof(text), "TX %lu.%lu FPS %lu KB Q%u", (unsigned long)(f * 1000u / dt),
                 (unsigned long)(f * 10000u / dt % 10u),
                 (unsigned long)(f ? ((g_link_stat.bytes - bytes_mark) / f + 512u) / 1024u : 0u), g_link_quality);
        link_status(text, NULL);
        if (s_mode == LINK_MODE_NOW) {
            char m[18];
            snprintf(text, sizeof(text), "TO %s CH %u", link_mac_str(s_peer_mac, m), (unsigned)link_now_channel());
        } else {
            snprintf(text, sizeof(text), "TO %s:%u", link_ip_str(s_peer_ip, ipa), (unsigned)LINK_PORT);
        }
        link_status(NULL, text);
        t_stat = now;
        sent_mark = g_link_stat.frames;
        bytes_mark = g_link_stat.bytes;
    }
    if (now - t_print >= LINK_PRINT_PERIOD_MS) {
        printf("[link] tx: frames %lu, avg %lu B, max %lu B, skipped %lu, not sent %lu, encode errors %lu, "
               "Wi-Fi drops %lu\r\n",
               (unsigned long)g_link_stat.frames,
               (unsigned long)(g_link_stat.frames ? g_link_stat.bytes / g_link_stat.frames : 0u),
               (unsigned long)g_link_stat.max_len, (unsigned long)g_link_stat.skipped,
               (unsigned long)g_link_stat.not_sent, (unsigned long)g_link_stat.errors,
               (unsigned long)link_wifi_disconnects());
        if (s_mode == LINK_MODE_NOW) {
            ipro_now_stats_t st;
            ipro_now_get_stats(&st);
            printf("[link] tx now: datagrams %lu, acked %lu, not acked %lu, resent %lu, refused %lu, channel %u, "
                   "%u MHz, rate %s, gain rung %u\r\n",
                   (unsigned long)st.tx_frames, (unsigned long)st.tx_acked, (unsigned long)st.tx_failed,
                   (unsigned long)g_link_stat.resent, (unsigned long)st.tx_errors, (unsigned)st.channel,
                   (unsigned)st.bandwidth_mhz, rate_name(), (unsigned)st.gain_state);
        }
        t_print = now;
    }
}

static void cam_task(void *arg)
{
    static uint8_t pkt[LINK_HDR_BYTES + LINK_MAX_PAYLOAD] __attribute__((aligned(4)));
    uint8_t *raw = pvPortMalloc(LINK_JPEG_CAP + 32u), *jpg;
    struct sockaddr_in to, me;
    link_hdr_t h;
    uint16_t frame_id = 0;
    bool waiting = false;
    int s = -1, rc;
    bool udp = s_mode != LINK_MODE_NOW, sent, peer;

    (void)arg;
    memset(&me, 0, sizeof(me));
    me.sin_family = AF_INET;
    me.sin_port = htons(LINK_PORT); /* the receiver's hellos come to this port */
    me.sin_addr.s_addr = htonl(INADDR_ANY);
    if (udp) {
        s = lwip_socket(AF_INET, SOCK_DGRAM, 0);
    }
    if (raw == NULL || (udp && (s < 0 || lwip_bind(s, (struct sockaddr *)&me, sizeof(me)) != 0))) {
        printf("[link] camera: no memory or socket\r\n");
        link_screen("CAMERA", "NO MEMORY OR SOCKET", "", "RESET TO TRY AGAIN");
        s_task = NULL;
        link_task_end(s, raw);
        return;
    }
    jpg = (uint8_t *)(((uintptr_t)raw + 31u) & ~(uintptr_t)31u);
    memset(&to, 0, sizeof(to));
    to.sin_family = AF_INET;
    to.sin_port = htons(LINK_PORT);

    (void)evk_cam_set_format(EVK_CAM_FMT_YUYV); /* the encoder takes YUYV */
    link_set_vflip(LINK_CAM_VFLIP != 0);
    if (!evk_cam_is_running() && (rc = evk_cam_start()) != EVK_CAM_OK) {
        printf("[link] camera start failed (%d)\r\n", rc);
        link_screen("CAMERA", "CAMERA NOT FOUND", "IS SW_CAM ON CAM?", "RESET TO TRY AGAIN");
        s_task = NULL;
        link_task_end(s, raw);
        return;
    }
    ili9341_fill_screen(ILI9341_BLACK);
    evk_cam_set_frame_cb(on_frame, NULL);
    for (;;) {
        bool fresh = ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(500)) != 0; /* else: only look for hellos */
        const uint8_t *frame = evk_cam_frame();
        bool vflip;
        uint32_t len = 0, now = link_now_ms(), t0, t1;

        if (s_mode == LINK_MODE_AP) {
            poll_hello(s, now);
        }
        peer = peer_state(&waiting, now);
        if (s_mode == LINK_MODE_NOW) {
            link_now_cam_announce(peer, now); /* so that a receiver finds it; busy while it has one */
            if (link_now_cam_poll_bw(peer, s_peer_mac)) {
                rate_start(); /* another width: from the top of the ladder, and its air times */
                (void)ipro_now_set_rate(s_on_ladder ? s_ladder[rate_rung()].rate : LINK_NOW_RATE);
            }
        }
        if (!peer || !fresh || frame == NULL) {
            continue;
        }
        to.sin_addr.s_addr = s_peer_ip;
        evk_cam_get_flip(&vflip, NULL);
        t0 = link_now_us();
        rc = evk_jpeg_encode(frame + (EVK_CAM_H - LINK_JPEG_H) / 2u * EVK_CAM_W * 2u, LINK_JPEG_W, LINK_JPEG_H,
                             g_link_quality, jpg, LINK_JPEG_CAP, &len);
        t1 = link_now_us();
        if (rc != EVK_JPEG_OK) {
            g_link_stat.errors++;
            g_link_stat.last_err = rc;
            continue;
        }
        g_link_stat.work_us += t1 - t0;
        g_link_stat.work_max_us = t1 - t0 > g_link_stat.work_max_us ? t1 - t0 : g_link_stat.work_max_us;
        if (udp && !wait_room(len)) {
            g_link_stat.skipped++; /* the link is still busy with earlier frames: the next one will be fresher */
            report(link_now_ms());
            continue;
        }
        memset(&h, 0, sizeof(h));
        h.flags = vflip ? LINK_FLAG_VFLIP : 0u;
        h.frame_id = frame_id++;
        h.frame_len = len;
        h.width = LINK_JPEG_W;
        h.height = LINK_JPEG_H;
        t1 = link_now_us();
        sent = udp ? send_frame(s, &to, &h, jpg, pkt) : send_frame_now(&h, jpg, pkt);
        if (!sent) {
            g_link_stat.not_sent++;
        }
        g_link_stat.send_us += link_now_us() - t1;
        g_link_stat.frames++;
        g_link_stat.bytes += len;
        g_link_stat.max_len = len > g_link_stat.max_len ? len : g_link_stat.max_len;
        if (g_link_preview) {
            (void)evk_jpeg_show(jpg, len, LINK_JPEG_W, LINK_JPEG_H, 0,
                                (uint16_t)(LINK_PIC_Y + (180u - LINK_JPEG_H) / 2u), vflip);
        }
        report(link_now_ms());
    }
}

void link_set_vflip(bool vflip)
{
    bool mirror;

    evk_cam_get_flip(NULL, &mirror);
    evk_cam_set_flip(vflip, mirror); /* the next frame carries it to the receiver */
}

int link_cam_start(link_mode_t mode, uint32_t peer_ip)
{
    s_mode = mode;
    if (mode == LINK_MODE_NOW) {
        rate_start(); /* IPRO NOW is up: its width is known */
    }
    s_peer_ip = mode == LINK_MODE_LAN ? peer_ip : 0u; /* soft-AP / NOW: the receiver's hello names it */
    return xTaskCreate(cam_task, "link_tx", LINK_ROLE_STACK_WORDS, NULL, LINK_ROLE_PRIORITY, &s_task) == pdPASS ? 0
                                                                                                              : -3;
}
