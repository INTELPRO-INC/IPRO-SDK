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
 * @file link_now_rx.c
 * @brief The image link over IPRO NOW, receiver side: finding the camera (pairing), its hellos, its
 *        datagrams. See link_now.h.
 *
 * Without an address the receiver pairs: it takes broadcasts and listens LINK_NOW_LISTEN_MS on each
 * channel for the cameras' announcements (LINK_ANNOUNCE), then takes the strongest camera that has
 * no receiver; one stronger than LINK_NOW_NEAR_RSSI (next to it) ends the sweep there. A camera that is sending to another receiver is never taken: the camera serves the
 * board that said hello first and keeps saying it. Once it has a camera, the receiver says hello
 * every LINK_HELLO_MS. After LINK_NOW_MISSES hellos in a row that the camera's MAC did not acknowledge
 * it looks again: first for that camera by seek (it may have moved channel), then, if it was not given
 * an address, by listening, which finds that camera too or another one. A camera whose MAC takes the
 * hellos but which sends nothing for LINK_NOW_DATA_TIMEOUT_MS is serving another receiver (two picked
 * it at once): a receiver that paired by itself forgets it and listens for a free one.
 */

#include "link_now.h"

#include <stdio.h>
#include <string.h>

#include <FreeRTOS.h>
#include <task.h>

#include "ipro_now.h"
#include "link_common.h"
#include "link_config.h"
#include "link_pair.h"
#include "link_proto.h"

#define RX_TASK_STACK_WORDS 768u
#define LISTEN_STEP_MS      50u  /* how often a sweep looks at what it heard */
#define RX_DATA_FRESH_MS    500u /* a datagram from the camera this recent: the receiver is on its channel */
#define RX_BW_FALLBACK_MS   6000u /* after a width change, nothing from the camera this long: change back */

static uint8_t s_cam[6];           /* the camera; written by the receiver task under a critical section */
static volatile bool s_have_cam;
static bool s_fixed;               /* given by address: only that camera */
static link_now_feed_t s_feed;
static volatile bool s_linked;
static volatile uint32_t s_misses; /* hellos in a row the camera's MAC did not acknowledge */
static volatile uint32_t s_data_ms; /* when the camera's last datagram came */
static volatile uint32_t s_ack_ms;  /* when the camera's MAC last took a hello */
static volatile bool s_stuck;       /* cannot take broadcasts: cannot pair */
static TaskHandle_t s_rx_task;
static volatile uint8_t s_bw_req_mhz; /* the camera's "IL-BW", for the receiver task; 0 = none */
static volatile int8_t s_bw_req_off;

/* what one sweep heard, under a critical section */
static struct {
    bool listening;
    bool any;           /* a free camera was heard */
    uint8_t mac[6];     /* the strongest of them */
    int8_t rssi;
    uint8_t ch;
    bool known;         /* our camera was heard (in any state) */
    uint8_t known_ch;
    uint32_t heard;     /* announcements heard */
    uint8_t first_ch;   /* the channel tuned to when the first one came */
    uint32_t first_ms;  /* and when, since the sweep began */
    uint32_t t0;
} s_cand;

/* Wi-Fi receive task. The channel is the one the camera says it is on: a near camera is heard on the
 * channels next to its own too. */
static void note_announce(const ipro_now_recv_info_t *info, uint8_t state, uint8_t channel)
{
    taskENTER_CRITICAL();
    if (s_cand.listening) {
        if (s_cand.heard++ == 0u) {
            s_cand.first_ch = info->channel;
            s_cand.first_ms = link_now_ms() - s_cand.t0;
        }
        if (s_have_cam && memcmp(info->src, s_cam, 6) == 0) {
            s_cand.known = true;
            s_cand.known_ch = channel;
        } else if (state == LINK_CAM_FREE && (!s_cand.any || info->rssi > s_cand.rssi)) {
            s_cand.any = true;
            memcpy(s_cand.mac, info->src, 6);
            s_cand.rssi = info->rssi;
            s_cand.ch = channel;
        }
    }
    taskEXIT_CRITICAL();
}

static void rx_data(const ipro_now_recv_info_t *info, const uint8_t *data, size_t len, void *arg)
{
    uint8_t state, channel;

    (void)arg;
    if (info->broadcast) {
        if (link_announce_parse(data, len, &state, &channel) == 0) {
            note_announce(info, state, channel);
        }
        return;
    }
    s_data_ms = link_now_ms();
    {
        uint8_t mhz;
        int8_t off;
        if (link_setbw_parse(data, len, &mhz, &off) == 0) {
            /* from the camera: the receiver task changes (not here, in the Wi-Fi task) */
            s_bw_req_off = off;
            s_bw_req_mhz = mhz;
            if (s_rx_task != NULL) {
                (void)xTaskNotifyGive(s_rx_task);
            }
            return;
        }
    }
    if (s_feed != NULL) {
        s_feed(data, len); /* unicast comes only from a peer, and the camera is the only one */
    }
}

static void count_miss(bool missed)
{
    taskENTER_CRITICAL();
    s_misses = missed ? s_misses + 1u : 0u;
    taskEXIT_CRITICAL();
}

/* The receiver sends nothing but hellos: every confirmation is a hello's. */
static void rx_sent(const uint8_t dst[6], bool acked, void *arg)
{
    (void)dst;
    (void)arg;
    if (acked) {
        s_ack_ms = link_now_ms();
    }
    count_miss(!acked);
}

/* Heard our camera, or a free one next to this board: no need to listen on */
static bool sweep_done(void)
{
    return s_cand.known || (s_cand.any && s_cand.rssi >= LINK_NOW_NEAR_RSSI);
}

/* Listens on each channel for the cameras' announcements. Returns the channel of the camera to use
 * (its address in @p mac): ours as soon as it is heard, else the strongest free one; 0 = none. */
static uint8_t listen_sweep(uint8_t mac[6])
{
    /* the channels a camera chooses from (LINK_NOW_CHANNEL, or the least busy of 1..11) */
    static const uint8_t order[] = { 1, 6, 11, 2, 3, 4, 5, 7, 8, 9, 10 };
    static bool told;
    uint8_t ch = 0;

    taskENTER_CRITICAL();
    memset(&s_cand, 0, sizeof(s_cand));
    s_cand.t0 = link_now_ms();
    s_cand.listening = true;
    taskEXIT_CRITICAL();
    if (ipro_now_set_rx_broadcast(true) != IPRO_NOW_OK) {
        if (!told) {
            printf("[link] receiver: cannot take announcements (joined an access point since reset?): reset it, "
                   "or give the camera's address\r\n");
            told = true;
        }
        s_stuck = true;
        s_cand.listening = false;
        vTaskDelay(pdMS_TO_TICKS(1000));
        return 0;
    }
    for (unsigned i = 0; i < sizeof(order) && !sweep_done(); i++) {
        if (ipro_now_set_channel(order[i]) != IPRO_NOW_OK) {
            continue;
        }
        for (uint32_t t = 0; t < LINK_NOW_LISTEN_MS && !sweep_done(); t += LISTEN_STEP_MS) {
            vTaskDelay(pdMS_TO_TICKS(LISTEN_STEP_MS));
        }
    }
    (void)ipro_now_set_rx_broadcast(false);
    if (s_cand.heard != 0u) {
        printf("[link] receiver: listened %lu ms, %lu announcements, the first on channel %u after %lu ms\r\n",
               (unsigned long)(link_now_ms() - s_cand.t0), (unsigned long)s_cand.heard, (unsigned)s_cand.first_ch,
               (unsigned long)s_cand.first_ms);
    }
    taskENTER_CRITICAL();
    s_cand.listening = false;
    if (s_cand.known) {
        memcpy(mac, s_cam, 6);
        ch = s_cand.known_ch;
    } else if (s_cand.any) {
        memcpy(mac, s_cand.mac, 6);
        ch = s_cand.ch;
    }
    taskEXIT_CRITICAL();
    return ch;
}

#if LINK_AUTO_RECONNECT
/* The camera sends to this receiver (a datagram came since the link): keep the pairing, and the
 * camera's channel, for the next power-up. Writes the flash only when something changed. */
static void remember_camera(const uint8_t cam[6])
{
    link_pair_t p = { LINK_PAIR_RECEIVER, link_now_channel(), { 0 } };
    link_pair_t was;
    bool had = link_pair_load(&was);
    char m[18];

    memcpy(p.peer, cam, 6);
    if (had && link_pair_equal(&was, &p)) {
        return;
    }
    /* before the write: the console can lose what is printed while the flash is busy */
    printf("[link] receiver: paired with camera %s on channel %u, kept across power cycles\r\n",
           link_mac_str(cam, m), (unsigned)p.channel);
    if (link_pair_save(&p) != 0) {
        printf("[link] receiver: could not store the pairing\r\n");
    }
}
#endif

/* Makes @p mac the camera (the only peer). */
static bool use_camera(const uint8_t mac[6])
{
    char m[18];

    if (s_have_cam && memcmp(mac, s_cam, 6) == 0) {
        return true;
    }
    if (s_have_cam) {
        (void)ipro_now_del_peer(s_cam);
    }
    if (ipro_now_add_peer(mac) != IPRO_NOW_OK) {
        s_have_cam = false;
        return false;
    }
    taskENTER_CRITICAL();
    memcpy(s_cam, mac, 6);
    s_have_cam = true;
    taskEXIT_CRITICAL();
    printf("[link] receiver: paired with camera %s\r\n", link_mac_str(mac, m));
    return true;
}

/* Finds a camera and stays on its channel: the channel, or 0. */
static int find_camera(void)
{
    uint8_t mac[6];
    int ch = 0;

    if (s_have_cam) {
        ch = ipro_now_seek(s_cam, LINK_NOW_SEEK_MS); /* the camera we had: quickest */
    }
    if (ch <= 0 && !s_fixed) {
        ch = listen_sweep(mac);
        if (ch > 0 && (ipro_now_set_channel((uint8_t)ch) != IPRO_NOW_OK || !use_camera(mac))) {
            ch = 0;
        }
    }
    return ch;
}

/* The camera's datagrams arrive: this board is on its channel, whatever the hellos say. At the edge of
 * range a paired camera sends on the strength of the IPRO NOW hellos alone (link_now.c), and the
 * receiver must not then search away from it. */
static bool data_fresh(void)
{
    return s_have_cam && (int32_t)(link_now_ms() - s_data_ms) < (int32_t)RX_DATA_FRESH_MS;
}

/* The camera's width change, then a check that the camera is still heard: if neither a datagram nor
 * an acknowledged hello comes for RX_BW_FALLBACK_MS, the change did not happen on the camera's side
 * (it did not get the acknowledgement) and this board goes back. */
static void bw_service(void)
{
    static uint8_t prev_mhz;
    static uint32_t t_change;
    uint8_t mhz = s_bw_req_mhz;
    int8_t off = s_bw_req_off;
    ipro_now_stats_t st;
    uint32_t now = link_now_ms();

    if (mhz != 0u) {
        s_bw_req_mhz = 0;
        ipro_now_get_stats(&st);
        printf("[link] receiver: the camera asks for %u MHz\r\n", (unsigned)mhz);
        if (st.bandwidth_mhz != mhz) {
            prev_mhz = st.bandwidth_mhz;
            t_change = now | 1u;
        }
        (void)link_now_apply_bw(mhz, off);
        return;
    }
    if (t_change == 0u) {
        return;
    }
    if ((int32_t)(s_data_ms - t_change) > 0 || (int32_t)(s_ack_ms - t_change) > 0) {
        t_change = 0; /* the camera is there at the new width */
    } else if ((int32_t)(now - t_change) >= (int32_t)RX_BW_FALLBACK_MS) {
        printf("[link] receiver: nothing from the camera at the new width for %u ms: back to %u MHz\r\n",
               (unsigned)RX_BW_FALLBACK_MS, (unsigned)prev_mhz);
        t_change = 0;
        (void)link_now_apply_bw(prev_mhz, LINK_TXOFF_KEEP);
    }
}

static void rx_task(void *arg)
{
    uint8_t cam[6];
    char m[18];
    int ch;
    unsigned since_link = 0; /* hellos since the camera was found */
    uint32_t link_ms = 0;
    bool stored = false;     /* this link's pairing is stored */

    (void)arg;
    for (;;) {
        bw_service();
        if (!s_linked) {
            ch = data_fresh() ? (int)link_now_channel() : find_camera();
            if (ch <= 0) {
                /* no camera yet: it may still be starting. The pause also keeps a seek that is
                 * refused at once from spinning */
                vTaskDelay(pdMS_TO_TICKS(100));
                continue;
            }
            (void)link_now_rx_camera(cam);
            printf("[link] receiver: camera %s on channel %d\r\n", link_mac_str(cam, m), ch);
            s_misses = 0;
            s_data_ms = link_now_ms();
            s_ack_ms = link_now_ms();
            s_linked = true;
            since_link = 0;
            link_ms = link_now_ms();
            stored = false;
        }
#if LINK_AUTO_RECONNECT
        if (!stored && (int32_t)(s_data_ms - link_ms) > 0) {
            remember_camera(s_cam);
            stored = true;
        }
#else
        (void)stored;
        (void)link_ms;
#endif
        if (ipro_now_send(s_cam, (const uint8_t *)LINK_HELLO, LINK_HELLO_LEN, 100) != IPRO_NOW_OK) {
            count_miss(true); /* never reached the MAC: no confirmation will count it */
        }
        /* the first few quickly: the camera's receiver gain is still settling and can miss one, and
         * the picture starts only when a hello gets through */
        /* a width change from the camera ends the wait early */
        (void)ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(since_link++ < LINK_NOW_FIRST_HELLOS ? LINK_NOW_FIRST_HELLO_MS
                                                                                          : LINK_HELLO_MS));
        /* gone: several hellos in a row not taken, and none for a while (the first hellos come fast,
         * and some are missed while the camera's receiver gain settles) */
        if (s_misses >= LINK_NOW_MISSES && (int32_t)(link_now_ms() - s_ack_ms) >= (int32_t)LINK_NOW_LOST_MS &&
            (int32_t)(link_now_ms() - s_data_ms) >= (int32_t)LINK_NOW_LOST_MS) {
            printf("[link] receiver: camera %s gone from channel %u, looking again\r\n", link_mac_str(s_cam, m),
                   (unsigned)link_now_channel());
            s_linked = false;
        } else if ((int32_t)(link_now_ms() - s_data_ms) >= (int32_t)LINK_NOW_DATA_TIMEOUT_MS) {
            printf("[link] receiver: camera %s takes the hellos but sends nothing (another receiver has it?), "
                   "looking again\r\n", link_mac_str(s_cam, m));
            s_linked = false;
            if (!s_fixed) {
                (void)ipro_now_del_peer(s_cam); /* forget it: listen for a free camera */
                s_have_cam = false;
            }
        }
    }
}

int link_now_rx_up(const uint8_t cam[6], link_now_feed_t feed)
{
    ipro_now_config_t cfg = IPRO_NOW_CONFIG_DEFAULT();
    int rc;

    s_fixed = cam != NULL;
    s_have_cam = cam != NULL;
    if (cam != NULL) {
        memcpy(s_cam, cam, 6);
    }
    s_feed = feed;
    /* any channel to start on: seek and listening move to the camera's (0 would survey for nothing) */
    cfg.channel = link_now_start_channel() != 0u ? link_now_start_channel()
                                                 : (LINK_NOW_CHANNEL != 0 ? LINK_NOW_CHANNEL : 1u);
    cfg.rate = LINK_NOW_RX_RATE; /* it sends nothing but hellos */
    cfg.bandwidth = LINK_NOW_BW;
    (void)ipro_now_register_recv_cb(rx_data, NULL);
    (void)ipro_now_register_send_cb(rx_sent, NULL);
    rc = ipro_now_init(&cfg);
    if (rc == IPRO_NOW_OK && s_have_cam) {
        rc = ipro_now_add_peer(s_cam);
    }
    if (rc == IPRO_NOW_OK &&
        xTaskCreate(rx_task, "link_now", RX_TASK_STACK_WORDS, NULL, LINK_ROLE_PRIORITY, &s_rx_task) != pdPASS) {
        rc = IPRO_NOW_ERR_NO_MEM;
    }
    return rc;
}

bool link_now_rx_linked(void)
{
    return s_linked;
}

bool link_now_rx_camera(uint8_t mac[6])
{
    bool have;

    taskENTER_CRITICAL();
    have = s_have_cam;
    if (have) {
        memcpy(mac, s_cam, 6);
    }
    taskEXIT_CRITICAL();
    return have;
}

bool link_now_rx_pairing(void)
{
    return !s_fixed;
}

bool link_now_rx_stuck(void)
{
    return s_stuck;
}
