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
 * @file ipro_now.h
 * @brief IPRO NOW: connectionless data link between IPRO6 boards over Wi-Fi, with no access point and
 *        no association.
 *
 * Each board runs its station interface unconnected and keeps it on one channel (remain on channel).
 * Data goes out as unicast 802.11 vendor action frames, which the MAC acknowledges and retries, so
 * delivery to a peer in range is reliable without a protocol of its own. Broadcasts
 * (ipro_now_broadcast_mac) reach every board that takes them, unacknowledged: for finding boards. Up to IPRO_NOW_MAX_DATA_LEN
 * bytes per frame; between two IPRO6M EVKs about 24 Mbit/s at HT MCS7 with 4 frames in flight on a
 * quiet 20 MHz channel, 7.3 Mbit/s on the 5 MHz channel IPRO_NOW_CONFIG_DEFAULT() picks (2026-11-27).
 *
 *   1. Start Wi-Fi (the station interface "wl1" must exist; do not connect it to an AP).
 *   2. ipro_now_init(&cfg): channel, data rate, frames in flight, receiver gain.
 *   3. ipro_now_add_peer(mac) for every board to send to (and, unless accept_any, to accept from).
 *   4. ipro_now_register_recv_cb() / ipro_now_register_send_cb(), then ipro_now_send().
 *
 * Both ends must use the same channel. ipro_now_survey() measures how busy each channel is; channel 0
 * in the configuration picks the least busy one. The other end finds it with ipro_now_seek(); two
 * ends that each survey on their own can pick different channels.
 *
 * Callbacks run in Wi-Fi tasks: copy what you need and return, never block in them.
 */

#ifndef IPRO_NOW_H
#define IPRO_NOW_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Largest payload of one ipro_now_send(). The receiving MAC uploads a frame into one host buffer of
 * 1522 bytes (an Ethernet frame and its LLC header) and drops longer ones: 32 bytes of header plus
 * this plus the FCS stay within it.
 */
#define IPRO_NOW_MAX_DATA_LEN 1480u
/** Peers a board can send to */
#define IPRO_NOW_MAX_PEERS 8u
/** Channels ipro_now_survey() measures: 1 to 11 */
#define IPRO_NOW_SURVEY_CHANNELS 11u

/** ff:ff:ff:ff:ff:ff: ipro_now_send() to every board on the channel (see ipro_now_set_rx_broadcast()) */
extern const uint8_t ipro_now_broadcast_mac[6];

enum {
    IPRO_NOW_OK = 0,
    IPRO_NOW_ERR_ARG = -1,       /**< invalid argument */
    IPRO_NOW_ERR_STATE = -2,     /**< not initialised, or already */
    IPRO_NOW_ERR_NO_MEM = -3,    /**< out of memory */
    IPRO_NOW_ERR_WIFI = -4,      /**< the Wi-Fi stack refused (not started, channel not allowed) */
    IPRO_NOW_ERR_TIMEOUT = -5,   /**< no free transmit slot in time */
    IPRO_NOW_ERR_FULL = -6,      /**< peer table full */
    IPRO_NOW_ERR_NOT_FOUND = -7, /**< not a peer */
    IPRO_NOW_ERR_SEND = -8,      /**< the MAC did not take the frame (e.g. during a channel change) */
};

/** Data rate of the frames. 6 Mbps is the most robust, HT MCS7 (65 Mbps) the fastest. */
typedef enum {
    IPRO_NOW_RATE_6M = 0,
    IPRO_NOW_RATE_9M,
    IPRO_NOW_RATE_12M,
    IPRO_NOW_RATE_18M,
    IPRO_NOW_RATE_24M,
    IPRO_NOW_RATE_36M,
    IPRO_NOW_RATE_48M,
    IPRO_NOW_RATE_54M,
    IPRO_NOW_RATE_MCS0,
    IPRO_NOW_RATE_MCS1,
    IPRO_NOW_RATE_MCS2,
    IPRO_NOW_RATE_MCS3,
    IPRO_NOW_RATE_MCS4,
    IPRO_NOW_RATE_MCS5,
    IPRO_NOW_RATE_MCS6,
    IPRO_NOW_RATE_MCS7,
    IPRO_NOW_RATE_COUNT
} ipro_now_rate_t;

/**
 * Receiver gain. The front end is tuned for an access point some distance away: unassociated it stays
 * at its highest gain, and a peer at arm's length then overloads it (high rates fail). AUTO moves the
 * gain the way an associated station does, driven by the peers' signal strength.
 */
typedef enum {
    IPRO_NOW_GAIN_AUTO = 0, /**< follow the peers' RSSI (default) */
    IPRO_NOW_GAIN_HIGH,     /**< highest gain: peers far away */
    IPRO_NOW_GAIN_LOW,      /**< low gain: peers within a few metres */
} ipro_now_gain_t;

/**
 * Channel width. 10 and 5 MHz are IPRO6's private narrowband channel: the radio's clocks run at a
 * half or a quarter, so every rate (and the data rate) is halved or quartered and each frame takes 2
 * or 4 times as long, in a channel 2 or 4 times narrower: less noise in it, for more range on the
 * same power. Not 802.11: only IPRO6 boards at the same width hear each other, so all ends of a link
 * must use the same one, and other Wi-Fi devices do not see these frames (they do see the energy).
 */
typedef enum {
    IPRO_NOW_BW_20MHZ = 0, /**< standard 20 MHz channel (a zero-filled configuration) */
    IPRO_NOW_BW_10MHZ,     /**< half-clocked */
    IPRO_NOW_BW_5MHZ,      /**< quarter-clocked */
    IPRO_NOW_BW_COUNT
} ipro_now_bw_t;

typedef struct {
    /** 1..13 (what the country setting allows), or 0: survey 1..11 and take the least busy */
    uint8_t channel;
    /** rate of data frames; hello frames always go at 6 Mbps */
    ipro_now_rate_t rate;
    /** frames handed to the MAC before the first is confirmed; 0 = as many as the build allows */
    uint8_t max_inflight;
    ipro_now_gain_t gain;
    /** deliver frames from boards that are not peers too */
    bool accept_any;
    /** a hello to every peer this often (ms) keeps the link measured while no data flows; 0 = off */
    uint16_t hello_ms;
    /** channel width (IPRO_NOW_CONFIG_DEFAULT(): 5 MHz; zero: 20 MHz); the survey of channel 0 and
     *  ipro_now_seek() run at it too */
    ipro_now_bw_t bandwidth;
} ipro_now_config_t;

#define IPRO_NOW_CONFIG_DEFAULT()                                                                    \
    {                                                                                                \
        .channel = 1, .rate = IPRO_NOW_RATE_MCS7, .max_inflight = 0, .gain = IPRO_NOW_GAIN_AUTO,     \
        .accept_any = false, .hello_ms = 200, .bandwidth = IPRO_NOW_BW_5MHZ                          \
    }

/** What came with a received frame */
typedef struct {
    uint8_t src[6];
    int8_t rssi; /**< dBm */
    uint8_t channel; /**< the channel it was received on */
    bool broadcast;  /**< sent to ipro_now_broadcast_mac, not to this board */
} ipro_now_recv_info_t;

/** A data frame from a peer (or anyone, with accept_any). Runs in the Wi-Fi receive task. */
typedef void (*ipro_now_recv_cb_t)(const ipro_now_recv_info_t *info, const uint8_t *data, size_t len, void *arg);
/** A frame from ipro_now_send() is done: acked = the peer's MAC acknowledged it (after retries). */
typedef void (*ipro_now_send_cb_t)(const uint8_t dst[6], bool acked, void *arg);

typedef struct {
    uint32_t tx_frames;   /**< data frames handed to the MAC */
    uint32_t tx_bytes;    /**< their payload */
    uint32_t tx_acked;    /**< acknowledged by the peer */
    uint32_t tx_failed;   /**< confirmed without an acknowledgement */
    uint32_t tx_errors;   /**< refused before reaching the MAC */
    uint32_t rx_frames;   /**< data frames delivered */
    uint32_t rx_bytes;    /**< their payload */
    uint32_t rx_dups;     /**< retransmissions of a frame already delivered, dropped */
    uint32_t rx_filtered; /**< from boards that are not peers, dropped */
    uint32_t rx_hellos;
    uint32_t tx_broadcasts; /**< broadcast data frames sent (not in tx_frames) */
    uint32_t rx_broadcasts; /**< broadcast data frames delivered (also in rx_frames) */
    uint32_t roc_rearms;  /**< times the channel was claimed again */
    uint32_t roc_errors;
    uint8_t channel;
    uint8_t gain_state; /**< receiver gain rung now: 0 = highest (HG) .. 3 = low (LG) */
    uint8_t bandwidth_mhz; /**< channel width the radio runs now: 20, 10 or 5 */
} ipro_now_stats_t;

typedef struct {
    int8_t rssi;         /**< smoothed, dBm; 0 = nothing heard yet */
    uint32_t rx_frames;  /**< data and hello frames heard */
    uint32_t last_rx_ms; /**< tick time of the last one */
    uint8_t channel;     /**< the channel its last hello said it is on; 0 = none yet */
} ipro_now_peer_info_t;

/** Start on a running, unconnected Wi-Fi station. */
int ipro_now_init(const ipro_now_config_t *cfg);
/** Stop: frames in flight are waited for (up to 500 ms), the channel is released. */
int ipro_now_deinit(void);

int ipro_now_add_peer(const uint8_t mac[6]);
int ipro_now_del_peer(const uint8_t mac[6]);
int ipro_now_get_peer_info(const uint8_t mac[6], ipro_now_peer_info_t *info);

int ipro_now_register_recv_cb(ipro_now_recv_cb_t cb, void *arg);
int ipro_now_register_send_cb(ipro_now_send_cb_t cb, void *arg);

/**
 * Send len bytes (1..IPRO_NOW_MAX_DATA_LEN) to a peer. Returns once the MAC has the frame, after
 * waiting up to timeout_ms for a free slot; the send callback reports the outcome.
 *
 * dst = ipro_now_broadcast_mac: to every board on the channel that takes broadcasts, no peer needed.
 * Sent once at 6 Mbps with no acknowledgement and no retries, so it can be lost; the send callback
 * reports acked = the MAC sent it. Meant for small, repeated messages (announcing a board), not data.
 */
int ipro_now_send(const uint8_t dst[6], const void *data, size_t len, uint32_t timeout_ms);

/**
 * Take broadcast frames, from any board, peer or not (info->broadcast is set). Off by default.
 * IPRO NOW broadcasts carry the BSSID 00:00:00:00:00:00, which is what the MAC of a station that has
 * never joined an access point filters group-addressed frames on, so no other network's broadcasts
 * come up with them. A station that joined an access point since it started keeps that BSSID (leaving
 * does not clear it) and cannot take them until reset: IPRO_NOW_ERR_WIFI.
 */
int ipro_now_set_rx_broadcast(bool on);

/** Move to another channel (the peers have to move too). */
int ipro_now_set_channel(uint8_t channel);
int ipro_now_get_channel(void);
/**
 * Share of time each of channels 1..11 is busy (percent, busy[0] = channel 1), dwell_ms on each.
 * The link is off its channel meanwhile and comes back to it at the end.
 */
int ipro_now_survey(uint8_t busy[IPRO_NOW_SURVEY_CHANNELS], uint16_t dwell_ms);
/**
 * Find the channel peer is on and stay there: hellos to it across the channels until its MAC
 * acknowledges one (only a board on that channel can). Use it on one end while the other end sits
 * on a channel it chose (configured, or channel 0 = least busy). Returns the channel, or
 * IPRO_NOW_ERR_TIMEOUT (back on the old channel), IPRO_NOW_ERR_NOT_FOUND if peer is not a peer.
 * A sweep of the channels takes about half a second.
 */
int ipro_now_seek(const uint8_t peer[6], uint32_t timeout_ms);

int ipro_now_set_rate(ipro_now_rate_t rate);
int ipro_now_set_gain(ipro_now_gain_t gain);

/**
 * Change the channel width on the current channel (the peers have to change too: until they do,
 * nothing gets through either way, so tell them first). The radio is reprogrammed with the MAC
 * idle; frames handed over meanwhile fail with IPRO_NOW_ERR_SEND. ipro_now_deinit() asks for
 * 20 MHz again, which the radio takes at its next channel change (a connection, a scan).
 */
int ipro_now_set_bandwidth(ipro_now_bw_t bw);
/** The configured width, or IPRO_NOW_ERR_STATE if not initialised */
int ipro_now_get_bandwidth(void);

/**
 * The digital TX gain step at a narrow width, in quarter dB (-48..+24). ipro_now_init() sets -6 at
 * 10 MHz and 0 at 5 MHz (CONFIG_IPRO_NOW_TX_OFFSET_10 / _5), which by the RSSI measured at another
 * board puts out what 20 MHz does. The RF code's own steps, -12 and -24, assume the narrowband
 * resampling raises the output by 3 dB per halving, and came out about 1.5 and 5 dB below 20 MHz.
 * Not yet checked with a power meter; at 5 MHz the power density is 6 dB above 20 MHz's, so check the
 * market's limit (for example EN 300 328) in a product. Takes effect at once if the radio runs that
 * width; ipro_now_init() sets the defaults again.
 */
int ipro_now_set_tx_offset(ipro_now_bw_t bw, int8_t qdb);
/** The step for @p bw (10 or 5 MHz) in quarter dB; 0 for 20 MHz. */
int8_t ipro_now_get_tx_offset(ipro_now_bw_t bw);

/** This board's address, the one its peers add */
int ipro_now_get_mac(uint8_t mac[6]);
void ipro_now_get_stats(ipro_now_stats_t *stats);
void ipro_now_reset_stats(void);

#ifdef __cplusplus
}
#endif

#endif /* IPRO_NOW_H */
