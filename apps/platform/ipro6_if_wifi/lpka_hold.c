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
 * Unicast host frames during an "LPKA MQTT" sleep (IF_WIFI_LPKA_HOLD > 0).
 * The bridge would drop them; the ones younger than LPKA_HOLD_MS are kept
 * as they are and passed up when the host reports ready.
 */
#include <stdio.h>

#include <FreeRTOS.h>
#include <task.h>
#include <lwip/pbuf.h>

#include "net_wifi_transceiver.h"
#include "lpka.h"

#define LPKA_HOLD_N     CONFIG_IF_WIFI_LPKA_HOLD
#define LPKA_HOLD_MS    3000
#define LPKA_HOLD_UP_TRIES 50   /* 2 ms apart: upload buffers drain */

extern int ipro_dual_stack_peer_input(void *pkt, void *arg);

struct hold_ent {
    struct pbuf *p;
    TickType_t   t;
};

static struct {
    struct hold_ent q[LPKA_HOLD_N];
    uint8_t      n;
    bool         armed;
    uint32_t     held;
    uint32_t     sent;
    uint32_t     dropped;
} s_hold;

static bool is_old(const struct hold_ent *e, TickType_t now)
{
    return now - e->t >= pdMS_TO_TICKS(LPKA_HOLD_MS);
}

/* Moves the entries older than LPKA_HOLD_MS (all if every) to out. */
static uint8_t take_out(struct hold_ent *out, bool every)
{
    TickType_t now = xTaskGetTickCount();
    uint8_t n = 0, k = 0;

    taskENTER_CRITICAL();
    for (uint8_t i = 0; i < s_hold.n; i++) {
        if (every || is_old(&s_hold.q[i], now)) {
            out[n++] = s_hold.q[i];
        } else {
            s_hold.q[k++] = s_hold.q[i];
        }
    }
    s_hold.n = k;
    taskEXIT_CRITICAL();
    return n;
}

void lpka_hold_expire(void)
{
    struct hold_ent q[LPKA_HOLD_N];
    uint8_t n = take_out(q, false);

    for (uint8_t i = 0; i < n; i++) {
        pbuf_free(q[i].p);
    }
    s_hold.dropped += n;
}

void lpka_hold_arm(void)
{
    s_hold.armed = true;
}

bool lpka_hold_take(void *pkt)
{
    bool kept = false;

    if (!s_hold.armed || (((const uint8_t *)((struct pbuf *)pkt)->payload)[0] & 1)) {
        return false;
    }
    lpka_hold_expire();
    taskENTER_CRITICAL();
    if (s_hold.n < LPKA_HOLD_N) {
        s_hold.q[s_hold.n].p = pkt;
        s_hold.q[s_hold.n].t = xTaskGetTickCount();
        s_hold.n++;
        s_hold.held++;
        kept = true;
    } else {
        s_hold.dropped++;
    }
    taskEXIT_CRITICAL();
    return kept;
}

/* Passes one frame up; retries while the upload buffers are in use. */
static bool pass_up(struct pbuf *p)
{
    for (int i = 0; i < LPKA_HOLD_UP_TRIES; i++) {
        int r = ipro_dual_stack_peer_input(p, NULL);

        if (r == 0) {
            return true;
        }
        if (r == IPRO_MSG_ERR_HOST_NOT_READY) {
            break;
        }
        vTaskDelay(pdMS_TO_TICKS(2));
    }
    return false;
}

void lpka_hold_release(void)
{
    struct hold_ent q[LPKA_HOLD_N];
    uint8_t n, ok = 0;

    s_hold.armed = false;
    lpka_hold_expire();
    n = take_out(q, true);
    for (uint8_t i = 0; i < n; i++) {
        if (pass_up(q[i].p)) {
            ok++;
        } else {
            pbuf_free(q[i].p);
        }
    }
    s_hold.sent += ok;
    s_hold.dropped += n - ok;
    if (n) {
        printf("[LPKA] hold: %u frames up, %u lost (total held %lu sent %lu dropped %lu)\r\n",
               ok, n - ok, (unsigned long)s_hold.held, (unsigned long)s_hold.sent,
               (unsigned long)s_hold.dropped);
    }
}
