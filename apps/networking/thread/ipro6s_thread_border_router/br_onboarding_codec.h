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

#ifndef BR_ONBOARDING_CODEC_H
#define BR_ONBOARDING_CODEC_H
/* Pure parts of BR onboarding v2 (docs/thread/ipro6s_br_onboarding_v2.md):
 * the factory record, the GET_INFO/SETUP_STATE/WIFI_SCAN bodies, the Thread
 * channel choice and the Wi-Fi failure reason. No RTOS, flash, radio or log
 * access, so tests/test_br_onboarding.c covers all of it on the host. */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <ipro_matter_wifi_scan.h>

/* Factory record (spec 1.1): magic "IPBF", version 1, setup id, passkey,
 * serial, CRC-32/ISO-HDLC of bytes 0..31 at offset 32. All little endian. */
#define BR_FACTORY_RECORD_SIZE 36u
struct br_factory_record {
    uint16_t setup_id;
    uint32_t passkey;
    char serial[17]; /* Printable ASCII, NUL terminated (may be empty). */
};
uint32_t br_crc32(const uint8_t *data, size_t size);
/* True only if magic, version, CRC, setup id (1..0xFFFE) and passkey
 * (<= 999999) all check. Reserved bytes are ignored. Output cleared on failure. */
bool br_factory_record_parse(const uint8_t *record, size_t size, struct br_factory_record *out);

/* Advertising (spec 2.1): "IPRO BR XXXX" alone in the scan response; manufacturer
 * data in the advertising PDU itself (3 + 18 + 10 = 31 bytes):
 * [0xFF 0xFF][ver 1][setup id LE][flags][bond epoch LE]. Old decoders read the
 * first 4 bytes after the company ID unchanged. */
#define BR_ADV_NAME_SIZE 13u /* 12 characters + NUL */
#define BR_ADV_MANUFACTURER_SIZE 8u
enum { BR_ADV_PAIRING = 1, BR_ADV_BONDED = 2, BR_ADV_WIFI = 4, BR_ADV_THREAD = 8, BR_ADV_REKEY = 0x10 };
void br_adv_name(uint16_t setup_id, char out[BR_ADV_NAME_SIZE]);
void br_adv_manufacturer(uint16_t setup_id, uint8_t flags, uint16_t epoch, uint8_t out[BR_ADV_MANUFACTURER_SIZE]);
/* The data advertises a window the bonded phone may pair in (any phone while
 * unbonded): PAIRING, plus BONDED|REKEY when bonded. False for NULL. */
bool br_adv_window_advertised(const uint8_t data[BR_ADV_MANUFACTURER_SIZE], bool bonded);

/* Bond epoch (spec 2.1): moves on with every bond change (bond stored, removed
 * or overwritten, factory reset) and survives factory reset. Wraps past 0xFFFF
 * to 1; 0 means never changed. Stored as [version 2][epoch LE][bonded]: the
 * bond state at that epoch, so a boot whose bond store disagrees catches the
 * changes no callback sees. Version 1 ([1][epoch LE]) leaves the bond unknown. */
#define BR_BOND_EPOCH_RECORD_SIZE 4u
enum br_bond_record { BR_BOND_RECORD_UNKNOWN, BR_BOND_RECORD_UNBONDED, BR_BOND_RECORD_BONDED };
uint16_t br_bond_epoch_next(uint16_t epoch);
void br_bond_epoch_encode(uint16_t epoch, bool bonded, uint8_t out[BR_BOND_EPOCH_RECORD_SIZE]);
/* False (*epoch 0, *recorded UNKNOWN) for anything but a whole version 2 or
 * version 1 record. recorded is optional. */
bool br_bond_epoch_parse(const uint8_t *record, size_t size, uint16_t *epoch, enum br_bond_record *recorded);
/* The bond store (stored: a bond is held) disagrees with the record: the bond
 * changed unseen (the Host dropped it at load over its key config flags or a
 * key length, a corrupt bt/keys record, a bump lost to a reboot). An unknown
 * record counts only when no bond is held. */
bool br_bond_epoch_unseen_change(enum br_bond_record recorded, bool stored);

/* Pairing windows (spec 2.2). FIRST admits any phone while unbonded, TAKEOVER
 * any phone even while bonded, REKEY only the bonded phone (its identity
 * address equals the stored bond's), which then replaces its own keys. */
enum br_pairing_window { BR_WINDOW_NONE, BR_WINDOW_FIRST, BR_WINDOW_TAKEOVER, BR_WINDOW_REKEY };
/* Window opened by itself at boot, counted from power-on: auto_s without a
 * bond; with one, takeover_s when set, else rekey_s. *left_ms (optional) gets
 * the milliseconds still left at uptime_ms; BR_WINDOW_NONE and 0 for none. */
enum br_pairing_window br_pairing_boot_window(bool bonded, uint32_t auto_s, uint32_t takeover_s, uint32_t rekey_s,
                                              uint32_t uptime_ms, uint32_t *left_ms);
/* A pairing is admitted: a window is open with time left (left_ticks > 0),
 * fewer than max_attempts attempts were made in it, and the BR is unbonded,
 * the window is a takeover one, or it is a re-key one and owner is set. */
bool br_pairing_admits(enum br_pairing_window kind, bool bonded, bool owner, unsigned attempts,
                       unsigned max_attempts, int32_t left_ticks);
/* Advertised PAIRING/BONDED/REKEY: admits is br_pairing_admits() for the bonded
 * phone. A re-key window shows PAIRING|BONDED|REKEY, so current apps take their
 * normal BOND path and never remove a bond. */
uint8_t br_adv_pairing_flags(enum br_pairing_window kind, bool admits, bool bonded);
/* After a failed pairing: a failure during key distribution makes the Host drop
 * the bond it was re-keying. True when the BR was bonded and the store is now
 * empty; *window_ms (optional) then gets the first-pairing window, auto_s
 * (0 = none), else 0. */
bool br_pairing_bond_lost(bool was_bonded, bool stored, uint32_t auto_s, uint32_t *window_ms);

/* GET_INFO body (spec 3.1). Strings are cut to 48 and 32 bytes. */
#define BR_INFO_VERSION 1u
#define BR_PROTOCOL_REVISION 2u
enum {
    BR_CAP_WIFI_SCAN = 1u << 0, BR_CAP_WIFI_APPLY = 1u << 1, BR_CAP_SETUP_STATE = 1u << 2,
    BR_CAP_THREAD_CHANNEL_SELECT = 1u << 3, BR_CAP_FACTORY_PAIRING = 1u << 4,
    BR_CAP_LAN_UNSUPPORTED_REPLY = 1u << 5,
};
size_t br_info_encode(uint32_t capabilities, uint16_t setup_id, const char *version,
                      const char *profile, uint8_t *out, size_t capacity);

/* SETUP_STATE body (spec 3.2), 24 bytes. Never carries a secret. */
#define BR_SETUP_STATE_VERSION 1u
#define BR_SETUP_STATE_SIZE 24u
/* Optional tail after the 24 bytes (spec 3.2): [ssid_len][ssid] of the network
 * the BR uses or tries, present only when ssid_len > 0. Never a passphrase. */
#define BR_SETUP_SSID_MAX 32u
#define BR_SETUP_STATE_MAX (BR_SETUP_STATE_SIZE + 1u + BR_SETUP_SSID_MAX)
enum { BR_SETUP_PAIRING = 1, BR_SETUP_BONDED = 2, BR_SETUP_STORAGE_UNCERTAIN = 4,
       BR_SETUP_RESET_PENDING = 8, BR_SETUP_REBOOT_PENDING = 16 };
enum br_wifi_state { BR_WIFI_NOT_CONFIGURED, BR_WIFI_CONNECTING, BR_WIFI_CONNECTED,
                     BR_WIFI_FAILED, BR_WIFI_TESTING, BR_WIFI_SAVED_IDLE };
enum br_wifi_reason { BR_WIFI_REASON_NONE, BR_WIFI_REASON_WRONG_KEY, BR_WIFI_REASON_NOT_FOUND,
                      BR_WIFI_REASON_TIMEOUT, BR_WIFI_REASON_NO_IP, BR_WIFI_REASON_REJECTED,
                      BR_WIFI_REASON_UNSUPPORTED_SECURITY, BR_WIFI_REASON_INTERNAL };
enum br_thread_state { BR_THREAD_NOT_CONFIGURED, BR_THREAD_DISABLED, BR_THREAD_DETACHED,
                       BR_THREAD_CHILD, BR_THREAD_ROUTER, BR_THREAD_LEADER, BR_THREAD_UNAVAILABLE };
enum br_rcp_state { BR_RCP_UNKNOWN, BR_RCP_OK, BR_RCP_NOT_RESPONDING, BR_RCP_INCOMPATIBLE,
                    BR_RCP_RECOVERING };
enum br_op_kind { BR_OP_NONE, BR_OP_WIFI_APPLY, BR_OP_THREAD_CREATE };
enum br_op_state { BR_OP_IDLE, BR_OP_RUNNING, BR_OP_SUCCEEDED, BR_OP_FAILED };
struct br_setup_state {
    uint8_t flags, wifi_state, wifi_reason;
    int8_t wifi_rssi;
    uint8_t wifi_channel;
    uint8_t ipv4[4]; /* Network order. */
    uint8_t thread_state, thread_channel, rcp_state, lan_state;
    uint8_t op_kind, op_state, op_result, op_seq;
    uint32_t uptime_s;
    uint8_t ssid_len; /* 0..BR_SETUP_SSID_MAX; 0 = no tail. */
    uint8_t ssid[BR_SETUP_SSID_MAX];
};
size_t br_setup_state_encode(const struct br_setup_state *state, uint8_t *out, size_t capacity);

/* WIFI_SCAN body (spec 3.3): [count] then [ssid_len][ssid][rssi][channel]
 * [security] per network. Hidden networks dropped, the strongest BSS kept per
 * SSID, strongest first, never more than BR_WIFI_SCAN_BODY_MAX bytes. */
#define BR_WIFI_SCAN_BODY_MAX 511u
enum br_wifi_security { BR_SEC_OPEN, BR_SEC_WPA2_PSK, BR_SEC_WPA3_SAE, BR_SEC_WPA2_WPA3,
                        BR_SEC_WPA_WPA2_PSK, BR_SEC_ENTERPRISE, BR_SEC_OTHER };
uint8_t br_wifi_security(uint8_t auth);
size_t br_wifi_scan_list(const ipro_wifi_scan_snapshot *scan, uint8_t *out, size_t capacity);

/* Thread channel for a new network (spec 3.5): 15, 20, 25, 26, then the rest
 * of 11..26, skipping channels whose centre is within 12 MHz of the Wi-Fi
 * centre. wifi_channel 0 = unknown; mask is OpenThread's (bit n = channel n),
 * 0 = all. Returns 0 when no channel is allowed. */
uint8_t br_thread_channel(uint8_t wifi_channel, uint32_t supported_mask);

/* Wi-Fi failure reason from what the SDK exposes (it reports no WRONG_KEY):
 * result = IPRO_WIFI_CONNECT_* worker outcome (BR_WIFI_RESULT_UNKNOWN when only
 * codes are known), max_state = highest supplicant state seen (fhost_vif_raw_state
 * numbering, BR_WIFI_RAW_UNKNOWN when not observed), status/reason = last
 * 802.11 codes from the Wi-Fi manager (0xFFFF = none since the connect). */
#define BR_WIFI_RESULT_UNKNOWN 0xFFu
enum { BR_WIFI_RAW_UNKNOWN = -1, BR_WIFI_RAW_SCANNING = 3, BR_WIFI_RAW_AUTHENTICATING = 4,
       BR_WIFI_RAW_ASSOCIATING = 5, BR_WIFI_RAW_ASSOCIATED = 6, BR_WIFI_RAW_COMPLETED = 9 };
struct br_wifi_attempt {
    uint32_t result;
    int max_state;
    uint16_t status, reason;
    bool sae; /* The profile asked for WPA3-SAE. */
};
uint8_t br_wifi_failure_reason(const struct br_wifi_attempt *attempt);

#endif
