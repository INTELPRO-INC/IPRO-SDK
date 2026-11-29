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
 * @file link_common.h
 * @brief What the image link's role modules share: timing, statistics, the LCD text helpers and the
 *        settings the shell changes.
 */
#ifndef LINK_COMMON_H
#define LINK_COMMON_H

#include <stdbool.h>
#include <stdint.h>

#include "link_proto.h"

/** How the two boards reach each other */
typedef enum {
    LINK_MODE_AP = 0, /* camera's soft-AP, UDP */
    LINK_MODE_LAN,    /* an existing network, UDP (development with a PC) */
    LINK_MODE_NOW,    /* IPRO NOW: no access point (link_now.h) */
} link_mode_t;

#define LINK_ROLE_STACK_WORDS 1024u
#define LINK_ROLE_PRIORITY    10
#define LINK_STAT_PERIOD_MS   500u     /* LCD status bars */
#define LINK_PRINT_PERIOD_MS  5000u    /* console line */
#define LINK_IDLE_AFTER_MS    2000u    /* receiver: no frame for this long -> "waiting" screen */
#define LINK_PIC_Y            30u      /* the 320x180 picture area sits under a 30-row status bar */

/** Totals for `link stat`. Written by the role's tasks; read without locking (32-bit fields). */
typedef struct {
    uint32_t frames;       /* camera: sent; receiver: shown */
    uint32_t bytes, max_len;
    uint32_t errors;       /* encode / decode failures */
    int      last_err;
    uint32_t skipped;      /* camera: no room in the TX queue for a whole frame; receiver: not shown (see stale) */
    uint32_t stale;        /* receiver: of those, waited longer than STALE_MS (the rest: the queue was full) */
    uint32_t not_sent;     /* camera: given up part-way (TX queue full for LINK_SEND_WAIT_MS) */
    uint32_t wait_ms;      /* camera: time spent waiting for room in the TX queue */
    uint32_t resent;       /* camera, IPRO NOW: datagrams sent again because the receiver did not acknowledge them */
    int      last_errno;
    uint64_t work_us;      /* camera: encode; receiver: decode + panel */
    uint32_t work_max_us;
    uint64_t send_us;      /* camera: handing the datagrams to lwIP */
    uint64_t age_us;       /* receiver: a frame's first datagram -> its last band on the panel */
    uint32_t age_max_us;
    const link_rx_t *rx;   /* receiver: reassembly counters */
} link_stat_t;

extern link_stat_t g_link_stat;
extern volatile uint8_t g_link_quality; /* camera JPEG quality, `link q` */
extern volatile bool g_link_preview;    /* camera also shows what it sends, `link preview` */
extern volatile bool g_link_lcd_rotate; /* receiver: whole LCD turned round (asked for), `link flip` */

uint32_t link_now_ms(void);
uint32_t link_now_us(void);
const char *link_ip_str(uint32_t ip, char *out); /* @p out: 16 bytes */

/** Full-screen message: a yellow title and three lines. */
void link_screen(const char *title, const char *l1, const char *l2, const char *l3);
/** The status bars above (@p top) and below (@p bottom) the picture; NULL leaves one as it is. */
void link_status(const char *top, const char *bottom);

/** Turns the LCD round as g_link_lcd_rotate asks, if it is not yet; true when it did (the caller draws
 *  the screen again). From the task that draws, between frames. */
bool link_lcd_rotate_apply(void);

/** A role task that cannot go on: closes @p sock (if >= 0), frees @p raw, deletes the calling task. */
void link_task_end(int sock, void *raw);

#endif /* LINK_COMMON_H */
