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
 * @file evk_keys.c
 * @brief Key polling, debounce and short / long press events. See evk_keys.h.
 */

#include "evk_keys.h"

#ifndef EVK_KEYS_HOST_TEST
#include <stdio.h>

#include <FreeRTOS.h>
#include <queue.h>
#include <task.h>
#include <timers.h>

#include "evk_port.h"
#include "platform_common.h"
#endif

void evk_key_sm_arm(evk_key_sm_t *sm, bool raw_down)
{
    *sm = (evk_key_sm_t){ .wait_release = raw_down };
}

evk_key_event_t evk_key_sm_step(evk_key_sm_t *sm, bool raw_down, uint32_t now_ms)
{
    evk_key_event_t ev = EVK_KEY_EV_NONE;

    if (sm->wait_release) {
        /* a press that began before we looked: no SHORT / LONG for it, only wait for the release */
        sm->agree = raw_down ? 0 : (uint8_t)(sm->agree + 1u);
        if (sm->agree >= EVK_KEY_DEBOUNCE) {
            sm->agree = 0;
            sm->wait_release = false;
        }
        return EVK_KEY_EV_NONE;
    }

    if (raw_down == sm->down) {
        sm->agree = 0;
        if (sm->down && !sm->long_sent && now_ms - sm->since_ms >= EVK_KEY_LONG_MS) {
            sm->long_sent = true;
            ev = EVK_KEY_EV_LONG;
        }
        return ev;
    }
    if (++sm->agree < EVK_KEY_DEBOUNCE) {
        return EVK_KEY_EV_NONE;
    }
    sm->agree = 0;
    sm->down = raw_down;
    if (raw_down) {
        sm->since_ms = now_ms;
        sm->long_sent = false;
    } else if (!sm->long_sent) {
        ev = EVK_KEY_EV_SHORT;
    }
    return ev;
}

const char *evk_key_name(evk_key_t key)
{
    return key == EVK_KEY_USER ? "USER" : (key == EVK_KEY_BOOT ? "BOOT" : "?");
}

#ifndef EVK_KEYS_HOST_TEST

typedef struct {
    uint8_t key;
    uint8_t ev;
} key_msg_t;

static evk_key_sm_t s_sm[EVK_KEY_COUNT];
static QueueHandle_t s_queue;
static TimerHandle_t s_timer;

static bool raw_down(evk_key_t key)
{
    /* USER pulls the pad low when pressed; BOOT drives it high */
    return key == EVK_KEY_USER ? !evk_pad_read(EVK_KEY_USER_PIN) : evk_pad_read(EVK_KEY_BOOT_PIN);
}

static void poll(TimerHandle_t t)
{
    uint32_t now = (uint32_t)(xTaskGetTickCount() * portTICK_PERIOD_MS);

    (void)t;
    for (int k = 0; k < EVK_KEY_COUNT; k++) {
        evk_key_event_t ev = evk_key_sm_step(&s_sm[k], raw_down((evk_key_t)k), now);
        if (ev != EVK_KEY_EV_NONE) {
            key_msg_t m = { (uint8_t)k, (uint8_t)ev };
            (void)xQueueSend(s_queue, &m, 0); /* full queue: the event is dropped, never blocks the timer */
        }
    }
}

int evk_keys_init(void)
{
    if (s_timer != NULL) {
        return 0;
    }
    evk_pad_in(EVK_KEY_USER_PIN, 1, 0);  /* board has a 10 k pull-up as well */
    evk_pad_in(EVK_KEY_BOOT_PIN, 0, 1);  /* and a 20 k pull-down here */
    platform_delay_us(100);              /* let the pulls settle; also safe before the scheduler runs */
    for (int k = 0; k < EVK_KEY_COUNT; k++) {
        bool down = raw_down((evk_key_t)k);
        evk_key_sm_arm(&s_sm[k], down);
        if (down) {
            printf("[evk] %s key reads pressed at start: ignored until it is released\r\n", evk_key_name((evk_key_t)k));
        }
    }
    s_queue = xQueueCreate(8, sizeof(key_msg_t));
    s_timer = xTimerCreate("evk_keys", pdMS_TO_TICKS(EVK_KEY_POLL_MS), pdTRUE, NULL, poll);
    if (s_queue == NULL || s_timer == NULL || xTimerStart(s_timer, 0) != pdPASS) {
        return -1;
    }
    return 0;
}

bool evk_key_is_blocked(evk_key_t key)
{
    return key < EVK_KEY_COUNT && s_sm[key].wait_release;
}

bool evk_key_is_down(evk_key_t key)
{
    return key < EVK_KEY_COUNT && s_sm[key].down;
}

evk_key_event_t evk_key_get_event(evk_key_t *key, uint32_t timeout_ms)
{
    key_msg_t m;

    if (s_queue == NULL || xQueueReceive(s_queue, &m, pdMS_TO_TICKS(timeout_ms)) != pdTRUE) {
        return EVK_KEY_EV_NONE;
    }
    if (key != NULL) {
        *key = (evk_key_t)m.key;
    }
    return (evk_key_event_t)m.ev;
}

#endif /* !EVK_KEYS_HOST_TEST */
