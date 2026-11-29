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
 * @file evk_keys.h
 * @brief The IPRO6M EVK's two keys: SW3 USER (GPIO21) and SW1 BOOT (GPIO2), with debounce and
 *        short / long press events.
 *
 * A 10 ms FreeRTOS timer samples both pads; a press is accepted after 3 stable samples (30 ms).
 * SHORT is reported on release when the key was held less than EVK_KEY_LONG_MS; LONG is reported
 * once, while the key is still held, when it reaches EVK_KEY_LONG_MS (nothing more on its release).
 *
 * A key that already reads pressed when the library starts (held through boot, or stuck low on
 * the board) is blocked: it reports nothing until it has been released once. evk_key_is_blocked()
 * tells an app to fall back to the other key.
 *
 * BOOT is also the download strap: holding it through a reset enters the ROM download mode.
 */
#ifndef EVK_KEYS_H
#define EVK_KEYS_H

#include <stdbool.h>
#include <stdint.h>

#define EVK_KEY_POLL_MS     10u
#define EVK_KEY_DEBOUNCE    3u     /* stable samples */
#define EVK_KEY_LONG_MS     800u

typedef enum {
    EVK_KEY_USER = 0,
    EVK_KEY_BOOT = 1,
    EVK_KEY_COUNT
} evk_key_t;

typedef enum {
    EVK_KEY_EV_NONE = 0,
    EVK_KEY_EV_SHORT,
    EVK_KEY_EV_LONG,
} evk_key_event_t;

/** Pads as inputs, start the poll timer and the event queue. Called by evk_begin(). */
int evk_keys_init(void);

/** Debounced state right now. */
bool evk_key_is_down(evk_key_t key);

/** Next event within @p timeout_ms (0 = do not wait). Returns EVK_KEY_EV_NONE on timeout. */
evk_key_event_t evk_key_get_event(evk_key_t *key, uint32_t timeout_ms);

/** True while a key that was down at evk_keys_init() has not been released yet (no events from it). */
bool evk_key_is_blocked(evk_key_t key);

/** Name for logs: "USER" / "BOOT". */
const char *evk_key_name(evk_key_t key);

/* ---- the per-key state machine, exposed for the host tests ---- */
typedef struct {
    bool     down;        /* debounced state */
    uint8_t  agree;       /* consecutive raw samples that differ from `down` */
    uint32_t since_ms;    /* when `down` last became true */
    bool     long_sent;
    bool     wait_release; /* down at start: ignored until a debounced release */
} evk_key_sm_t;

/** Start state from the first raw sample: a key already down waits for its release. */
void evk_key_sm_arm(evk_key_sm_t *sm, bool raw_down);

/** Feed one raw sample (true = pressed) taken at @p now_ms; returns the event it completes. */
evk_key_event_t evk_key_sm_step(evk_key_sm_t *sm, bool raw_down, uint32_t now_ms);

#endif /* EVK_KEYS_H */
