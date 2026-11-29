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
 * @file link_pair_store.c
 * @brief The stored pairing in EasyFlash. See link_pair.h.
 *
 * The first call (link_pair_load() at power-up, before any role runs) starts EasyFlash; after that its
 * own mutex serialises the camera task, the receiver task and the shell. A write that has to erase a
 * sector holds the flash for some tens of ms: it happens once per pairing, not per frame.
 */

#include "link_pair.h"

#include <stdio.h>
#include <string.h>

#include "easyflash.h"

#define LINK_PAIR_KEY "ilink_pair"

static bool ready(void)
{
    static int8_t state; /* 0 untried, 1 up, -1 failed */

    if (state == 0) {
        state = easyflash_init() == EF_NO_ERR ? 1 : -1;
        if (state < 0) {
            printf("[link] pairing store: EasyFlash did not start, pairings are not kept\r\n");
        }
    }
    return state > 0;
}

bool link_pair_load(link_pair_t *p)
{
    uint8_t rec[LINK_PAIR_REC_LEN];
    size_t stored = 0;

    if (p == NULL || !ready()) {
        return false;
    }
    memset(rec, 0, sizeof(rec));
    (void)ef_get_env_blob(LINK_PAIR_KEY, rec, sizeof(rec), &stored);
    return stored == sizeof(rec) && link_pair_decode(rec, stored, p);
}

int link_pair_save(const link_pair_t *p)
{
    uint8_t rec[LINK_PAIR_REC_LEN];
    link_pair_t cur;

    if (link_pair_encode(p, rec) == 0u || !ready()) {
        return -1;
    }
    if (link_pair_load(&cur) && link_pair_equal(&cur, p)) {
        return 0; /* already there: no flash write */
    }
    return ef_set_env_blob(LINK_PAIR_KEY, rec, sizeof(rec)) == EF_NO_ERR ? 0 : -1;
}

int link_pair_forget(void)
{
    link_pair_t cur;

    if (!ready()) {
        return -1;
    }
    if (!link_pair_load(&cur)) {
        return 0; /* nothing stored */
    }
    return ef_del_env(LINK_PAIR_KEY) == EF_NO_ERR ? 0 : -1;
}
