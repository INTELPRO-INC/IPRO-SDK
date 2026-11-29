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
 * @file link_now.h
 * @brief The image link over IPRO NOW (components/wireless/ipro_now): no access point, no association,
 *        the frames go straight from the camera to the receiver as unicast Wi-Fi action frames.
 *
 * Camera: holds a channel (LINK_NOW_CHANNEL; 0 = the least busy of 1..11 at start), broadcasts
 * LINK_ANNOUNCE (every LINK_ANNOUNCE_MS while it has no receiver, LINK_ANNOUNCE_BUSY_MS while it
 * sends) and takes a hello from any board; it sends to the board whose LINK_HELLO it heard last, until
 * LINK_PEER_TIMEOUT_MS passes without one.
 *
 * Receiver: pairs by itself (`link rx now`): it listens on every channel for announcements and takes
 * the strongest camera that has no receiver. Or it is given the camera's address (`link rx now <mac>`,
 * LINK_NOW_CAM_MAC) and finds that camera's channel with ipro_now_seek(). It says LINK_HELLO every
 * LINK_HELLO_MS and looks again after LINK_NOW_MISSES hellos in a row that the camera's MAC did not
 * acknowledge (link_now_rx.c).
 *
 * The datagrams are the same as on UDP (link_proto.h): 16-byte header + up to 1400 bytes of JPEG.
 */
#ifndef LINK_NOW_H
#define LINK_NOW_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/** One datagram from the camera; runs in the Wi-Fi receive task: no blocking. */
typedef void (*link_now_feed_t)(const uint8_t *pkt, size_t len);

/** Both roles: the channel to come up on instead of LINK_NOW_CHANNEL (the stored pairing's); 0 = none.
 *  Call before link_now_cam_up() / link_now_rx_up(). */
void link_now_set_start_channel(uint8_t ch);
/** The channel set by link_now_set_start_channel(), 0 = none. */
uint8_t link_now_start_channel(void);

/** Camera: IPRO NOW up on its channel (Wi-Fi already started). Returns the channel, or < 0. */
int link_now_cam_up(void);

/** Camera: serve only @p rx (its paired receiver), and announce itself busy so that no other receiver
 *  pairs with it; NULL: any receiver again. With LINK_AUTO_RECONNECT the camera binds itself to the
 *  first receiver it gets and stores the pairing. */
void link_now_cam_bind(const uint8_t rx[6]);

/** Camera: the receiver to send to now (copied to @p mac). false while there is none: no hello yet,
 *  or none for LINK_PEER_TIMEOUT_MS. Call from the camera task: it adds and drops the peer. */
bool link_now_cam_peer(uint8_t mac[6], uint32_t now_ms);

/** Both roles: change this board's channel width to @p mhz (20, 10, 5) and, unless LINK_TXOFF_KEEP,
 *  the TX gain step of the narrow widths to @p txoff (quarter dB). 0, or < 0. Not from a Wi-Fi task. */
int link_now_apply_bw(uint8_t mhz, int8_t txoff);

/** Camera: ask for the pair's width (and TX step) to change; the camera task does it between frames
 *  (link_now_cam_poll_bw()). Any task. */
void link_now_cam_request_bw(uint8_t mhz, int8_t txoff);

/** Camera task, between frames: a requested change goes first to the receiver (@p peer, if @p have_peer)
 *  as "IL-BW", up to 5 tries; once its MAC has acknowledged one, this board changes too. Without a
 *  receiver it changes at once. True when this board's width or step changed. */
bool link_now_cam_poll_bw(bool have_peer, const uint8_t peer[6]);

/** Camera: one announcement when it is due (@p busy: sending to a receiver). Call often, between frames. */
void link_now_cam_announce(bool busy, uint32_t now_ms);

/** Camera: one datagram to @p dst, waiting up to @p timeout_ms for a free transmit slot. 0 = the MAC has it. */
int link_now_send(const uint8_t dst[6], const uint8_t *pkt, size_t len, uint32_t timeout_ms);

/**
 * Camera: the datagrams of one frame, and which of them the receiver's MAC acknowledged. Between
 * link_now_burst_begin() and link_now_burst_wait() send only with link_now_burst_send(), from one task.
 * The confirmations come back in the order the datagrams went out (one MAC queue), which is how each
 * is matched to its fragment. link_now_burst_begin() first waits (up to 200 ms) for confirmations an
 * earlier burst stopped waiting for, so none is matched to a fragment of the new one.
 */
void link_now_burst_begin(void);
/** One datagram, fragment @p idx (< LINK_MAX_FRAGS) of the frame; as link_now_send(). */
int link_now_burst_send(const uint8_t dst[6], uint8_t idx, const uint8_t *pkt, size_t len, uint32_t timeout_ms);
/** Waits (up to @p timeout_ms) until every datagram sent since link_now_burst_begin() is confirmed.
 *  Returns the fragments (bit = index) not acknowledged, or not confirmed in time. */
uint32_t link_now_burst_wait(uint32_t timeout_ms);

/** Receiver: IPRO NOW up, and a task that finds the camera and says hello. @p cam: the camera's
 *  address, or NULL to pair with the strongest free camera heard. @p feed gets the camera's datagrams. */
int link_now_rx_up(const uint8_t cam[6], link_now_feed_t feed);

/** Receiver: on the camera's channel, and its MAC took the last hellos. */
bool link_now_rx_linked(void);

/** Receiver: the camera (copied to @p mac); false while it has none yet. */
bool link_now_rx_camera(uint8_t mac[6]);

/** Receiver: pairs by itself (no address given). */
bool link_now_rx_pairing(void);

/** Receiver: cannot pair, because the MAC does not take broadcasts (it joined an access point since
 *  reset). Reset it, or give the camera's address. */
bool link_now_rx_stuck(void);

/** The channel IPRO NOW is on, 0 when it is not up. */
uint8_t link_now_channel(void);

/** "aa:bb:cc:dd:ee:ff" into @p out (18 bytes). */
const char *link_mac_str(const uint8_t mac[6], char *out);

/** Parses "aa:bb:cc:dd:ee:ff". 0 = good. */
int link_mac_parse(const char *s, uint8_t mac[6]);

#endif /* LINK_NOW_H */
