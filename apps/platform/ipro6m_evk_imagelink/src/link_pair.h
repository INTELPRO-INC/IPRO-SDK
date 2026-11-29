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
 * @file link_pair.h
 * @brief The IPRO NOW pairing a board keeps across power cycles: its role, the board it is paired
 *        with and the camera's channel. A board that has one starts that role by itself at power-up
 *        and goes back to that board (LINK_AUTO_RECONNECT).
 *
 * Kept in EasyFlash (key "ilink_pair", the 24 KB at 0x1F8000 the no-boot2 layout leaves free), so it
 * also survives flashing new firmware. The record format is in link_pair.c (host-tested); the flash
 * side is link_pair_store.c.
 */
#ifndef LINK_PAIR_H
#define LINK_PAIR_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/** Bytes of a stored record: "ILP", version, role, channel, the peer's address */
#define LINK_PAIR_REC_LEN 12u

typedef enum {
    LINK_PAIR_CAMERA = 1,   /**< this board is the camera; peer = its receiver */
    LINK_PAIR_RECEIVER = 2, /**< this board is the receiver; peer = its camera */
} link_pair_role_t;

typedef struct {
    link_pair_role_t role;
    uint8_t channel; /**< the camera's channel, 1..13 */
    uint8_t peer[6]; /**< the other board */
} link_pair_t;

/** Writes the record for p into out; 0 if p is not a valid pairing, else LINK_PAIR_REC_LEN. */
size_t link_pair_encode(const link_pair_t *p, uint8_t out[LINK_PAIR_REC_LEN]);
/** True and *p filled if rec is a valid record of this version. */
bool link_pair_decode(const uint8_t *rec, size_t len, link_pair_t *p);
bool link_pair_equal(const link_pair_t *a, const link_pair_t *b);
/** "camera" / "receiver" */
const char *link_pair_role_name(link_pair_role_t role);

/* ---- flash (link_pair_store.c) ---------------------------------------------------------------- */

/** The stored pairing; false if there is none (or the flash store cannot start). */
bool link_pair_load(link_pair_t *p);
/** Stores p; writes the flash only when it differs from what is stored. 0, or -1. */
int link_pair_save(const link_pair_t *p);
/** Removes the stored pairing. 0, or -1. */
int link_pair_forget(void);

#endif /* LINK_PAIR_H */
