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
 * @file link_config.h
 * @brief Image-link settings. Defaults here; link_local_config.h next to main.c (gitignored, copy
 *        link_local_config.h.example) may override any of them, and holds the LAN password.
 */
#ifndef LINK_CONFIG_H
#define LINK_CONFIG_H

#if defined(LINK_HAVE_LOCAL_CONFIG)
#include "link_local_config.h"
#endif

/* --- the pair's own network: the camera opens it, the receiver joins it ----------------------- */
#ifndef LINK_AP_SSID
#define LINK_AP_SSID    "IPRO6M-LINK"
#endif
#ifndef LINK_AP_PSK
#define LINK_AP_PSK     "ipro6m-link"   /* WPA2, 8..63 characters */
#endif
#ifndef LINK_AP_CHANNEL
#define LINK_AP_CHANNEL 6
#endif
#ifndef LINK_RX_IP
/* The receiver's fixed address on the camera's soft-AP. Not DHCP: on this Wi-Fi stack the soft-AP
 * often misses a station's DHCP requests, and each miss costs a deauthentication and a rejoin with a
 * growing back-off (seen: no address after 90 s). Outside the DHCP leases .100-.109, so a PC can still
 * join the soft-AP by DHCP. */
#define LINK_RX_IP      "192.168.4.2"
#endif

/* --- an existing network, for development with a PC (`link rx lan`, `link tx lan <ip>`) ------- */
#ifndef LINK_LAN_SSID
#define LINK_LAN_SSID   ""
#endif
#ifndef LINK_LAN_PSK
#define LINK_LAN_PSK    ""
#endif

/* --- IPRO NOW: no access point (`link tx now`, `link rx now <camera mac>`) ------------------- */
#ifndef LINK_NOW_CHANNEL
#define LINK_NOW_CHANNEL 0              /* camera: 1..11, or 0 = the least busy one when it starts */
#endif
#ifndef LINK_NOW_RATE
#define LINK_NOW_RATE    IPRO_NOW_RATE_MCS7  /* camera: the data rate, or the fastest with LINK_NOW_RATE_ADAPT */
#endif
#ifndef LINK_NOW_RATE_ADAPT
/* camera: step the data rate down (to HT MCS0 at the slowest) while fragments stay unacknowledged
 * after the MAC's retries, and back up while none do (link_rate.h). 0: always LINK_NOW_RATE */
#define LINK_NOW_RATE_ADAPT 1
#endif
#ifndef LINK_NOW_RX_RATE
/* receiver: the rate of its hellos, the only frames it sends: the most robust one */
#define LINK_NOW_RX_RATE IPRO_NOW_RATE_6M
#endif
#ifndef LINK_NOW_BW
/* both roles, and both the same: IPRO6's narrow IPRO_NOW_BW_5MHZ (a quarter of the rate, for range;
 * 28.7-30 fps measured) or _10MHZ, or the standard IPRO_NOW_BW_20MHZ */
#define LINK_NOW_BW      IPRO_NOW_BW_5MHZ
#endif
#ifndef LINK_BOOT_NOW
#define LINK_BOOT_NOW    1              /* the BOOT key starts the roles on IPRO NOW (0: on the soft-AP) */
#endif
/* LINK_NOW_CAM_MAC "aa:bb:cc:dd:ee:ff" (the camera board's address, which `link tx now` prints): the
 * receiver started by the BOOT key looks only for this camera instead of pairing. */
#define LINK_NOW_SEEK_MS 2000u          /* receiver: one search across the channels by address */
#define LINK_NOW_LISTEN_MS 400u         /* receiver: listening on one channel for announcements */
#define LINK_NOW_NEAR_RSSI (-45)        /* receiver: a free camera this strong is taken without listening on */
#define LINK_NOW_DATA_TIMEOUT_MS 3000u  /* receiver: the camera takes the hellos but sends nothing this long */
#define LINK_NOW_FIRST_HELLOS 5u        /* receiver: after finding the camera, this many hellos ... */
#define LINK_NOW_FIRST_HELLO_MS 200u    /* ... this far apart, then every LINK_HELLO_MS */
#define LINK_ANNOUNCE_MS 30u            /* camera: announcements this often while it has no receiver (each */
#define LINK_ANNOUNCE_COPIES 2u         /* camera frame, 33 ms), this many each time */
#define LINK_ANNOUNCE_BUSY_MS 500u      /* camera: and while it sends to one */
#define LINK_NOW_MISSES  3u             /* receiver: hellos in a row the camera did not take ... */
#define LINK_NOW_LOST_MS 3000u          /* ... and none taken for this long -> search again */
#ifndef LINK_NOW_RESENDS
#define LINK_NOW_RESENDS 2u             /* camera: rounds of sending again what was not acknowledged */
#endif
#ifndef LINK_AUTO_RECONNECT
/* IPRO NOW: a board keeps its pairing in flash (role, the other board, the camera's channel) and at
 * power-up starts that role by itself and goes back to that board; a paired camera serves only its
 * receiver. `link forget`, or BOOT held LINK_FORGET_HOLD_MS while a role runs, unpairs. 0: off */
#define LINK_AUTO_RECONNECT 1
#endif
#define LINK_FORGET_HOLD_MS 3000u       /* BOOT held this long while a role runs: forget the pairing */

/* --- picture ------------------------------------------------------------------------------------ */
#ifndef LINK_QUALITY
#define LINK_QUALITY    70              /* JPEG quality, 1..100 */
#endif
#ifndef LINK_CAM_VFLIP
/* Camera: 1 = the picture is drawn bottom-up on both LCDs (the board library's default, for a module
 * that sits upside down), 0 = top-down. Sent in every frame (LINK_FLAG_VFLIP), which the receiver
 * follows; `link flip <0|1>` on the camera changes it while running. */
#define LINK_CAM_VFLIP  0
#endif
#ifndef LINK_LCD_ROTATE
/* Receiver: 1 = turn its whole LCD round (180 degrees: the text and the picture), for a board that
 * is looked at the other way up; `link flip <0|1>` on the receiver changes it while running. */
#define LINK_LCD_ROTATE 1
#endif
#define LINK_JPEG_W     320u
#define LINK_JPEG_H     176u            /* 4:2:2 wants a multiple of 8: the middle 176 of the camera's 180 rows */
#define LINK_JPEG_CAP   (24u * 1024u)   /* a Q70 frame is 8-10 KB */

#endif /* LINK_CONFIG_H */
