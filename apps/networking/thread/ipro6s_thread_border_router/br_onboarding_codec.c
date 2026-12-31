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

#include "br_onboarding_codec.h"
#include <ipro_matter_wifi_connect.h>
#include <string.h>

static uint16_t read16(const uint8_t *p) { return (uint16_t)(p[0] | (p[1] << 8)); }
static uint32_t read32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
static void write16(uint8_t *p, uint16_t value) { p[0] = (uint8_t)value; p[1] = (uint8_t)(value >> 8); }
static void write32(uint8_t *p, uint32_t value)
{
    write16(p, (uint16_t)value); write16(p + 2, (uint16_t)(value >> 16));
}

/* CRC-32/ISO-HDLC (zlib crc32): reflected 0x04C11DB7, init and xorout ~0.
 * Bitwise: it only ever runs over 32 bytes once per boot. */
uint32_t br_crc32(const uint8_t *data, size_t size)
{
    uint32_t crc = 0xFFFFFFFFu;
    while (size--) {
        crc ^= *data++;
        for (unsigned bit = 0; bit < 8; ++bit) crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1u)));
    }
    return ~crc;
}

bool br_factory_record_parse(const uint8_t *record, size_t size, struct br_factory_record *out)
{
    if (!out) return false;
    memset(out, 0, sizeof(*out));
    if (!record || size < BR_FACTORY_RECORD_SIZE || memcmp(record, "IPBF", 4) || record[4] != 1 ||
        br_crc32(record, 32) != read32(record + 32)) return false;
    const uint16_t setup_id = read16(record + 8);
    const uint32_t passkey = read32(record + 12);
    if (setup_id == 0 || setup_id == 0xFFFF || passkey > 999999u) return false;
    out->setup_id = setup_id;
    out->passkey = passkey;
    for (unsigned i = 0; i < 16 && record[16 + i]; ++i) {
        const uint8_t ch = record[16 + i];
        out->serial[i] = ch >= 0x20 && ch <= 0x7e ? (char)ch : '?';
    }
    return true;
}

void br_adv_name(uint16_t setup_id, char out[BR_ADV_NAME_SIZE])
{
    static const char hex[] = "0123456789ABCDEF";
    memcpy(out, "IPRO BR ", 8);
    for (unsigned i = 0; i < 4; ++i) out[8 + i] = hex[(setup_id >> (12 - 4 * i)) & 0xF];
    out[12] = 0;
}

void br_adv_manufacturer(uint16_t setup_id, uint8_t flags, uint16_t epoch, uint8_t out[BR_ADV_MANUFACTURER_SIZE])
{
    out[0] = 0xFF; out[1] = 0xFF; /* Company ID 0xFFFF: Bluetooth SIG testing ID. */
    out[2] = 1;
    write16(out + 3, setup_id);
    out[5] = flags;
    write16(out + 6, epoch);
}

bool br_adv_window_advertised(const uint8_t data[BR_ADV_MANUFACTURER_SIZE], bool bonded)
{
    const uint8_t need = bonded ? BR_ADV_PAIRING | BR_ADV_BONDED | BR_ADV_REKEY : BR_ADV_PAIRING;
    return data && data[0] == 0xFF && data[1] == 0xFF && data[2] == 1 && (data[5] & need) == need;
}

uint16_t br_bond_epoch_next(uint16_t epoch) { return epoch == 0xFFFF ? 1 : (uint16_t)(epoch + 1); }

void br_bond_epoch_encode(uint16_t epoch, bool bonded, uint8_t out[BR_BOND_EPOCH_RECORD_SIZE])
{
    out[0] = 2;
    write16(out + 1, epoch);
    out[3] = bonded;
}

bool br_bond_epoch_parse(const uint8_t *record, size_t size, uint16_t *epoch, enum br_bond_record *recorded)
{
    if (recorded) *recorded = BR_BOND_RECORD_UNKNOWN;
    if (!epoch) return false;
    *epoch = 0;
    const bool v2 = record && size == BR_BOND_EPOCH_RECORD_SIZE && record[0] == 2 && record[3] <= 1;
    if (!v2 && (!record || size != BR_BOND_EPOCH_RECORD_SIZE - 1 || record[0] != 1)) return false;
    *epoch = read16(record + 1);
    if (v2 && recorded) *recorded = record[3] ? BR_BOND_RECORD_BONDED : BR_BOND_RECORD_UNBONDED;
    return true;
}

bool br_bond_epoch_unseen_change(enum br_bond_record recorded, bool stored)
{
    return recorded == BR_BOND_RECORD_UNKNOWN ? !stored : (recorded == BR_BOND_RECORD_BONDED) != stored;
}

enum br_pairing_window br_pairing_boot_window(bool bonded, uint32_t auto_s, uint32_t takeover_s, uint32_t rekey_s,
                                              uint32_t uptime_ms, uint32_t *left_ms)
{
    const enum br_pairing_window kind = !bonded ? BR_WINDOW_FIRST : takeover_s ? BR_WINDOW_TAKEOVER : BR_WINDOW_REKEY;
    const uint32_t window_ms = (!bonded ? auto_s : takeover_s ? takeover_s : rekey_s) * 1000u;
    const uint32_t left = window_ms > uptime_ms ? window_ms - uptime_ms : 0;
    if (left_ms) *left_ms = left;
    return left ? kind : BR_WINDOW_NONE;
}

bool br_pairing_admits(enum br_pairing_window kind, bool bonded, bool owner, unsigned attempts,
                       unsigned max_attempts, int32_t left_ticks)
{
    return kind != BR_WINDOW_NONE && attempts < max_attempts && left_ticks > 0 &&
           (!bonded || kind == BR_WINDOW_TAKEOVER || (kind == BR_WINDOW_REKEY && owner));
}

uint8_t br_adv_pairing_flags(enum br_pairing_window kind, bool admits, bool bonded)
{
    return (admits ? BR_ADV_PAIRING : 0) | (bonded ? BR_ADV_BONDED : 0) |
           (admits && bonded && kind == BR_WINDOW_REKEY ? BR_ADV_REKEY : 0);
}

bool br_pairing_bond_lost(bool was_bonded, bool stored, uint32_t auto_s, uint32_t *window_ms)
{
    const bool lost = was_bonded && !stored;
    if (window_ms) *window_ms = lost ? auto_s * 1000u : 0;
    return lost;
}

static size_t put_string(uint8_t *out, const char *text, size_t limit)
{
    size_t length = text ? strlen(text) : 0;
    if (length > limit) length = limit;
    out[0] = (uint8_t)length;
    if (length) memcpy(out + 1, text, length);
    return 1 + length;
}

size_t br_info_encode(uint32_t capabilities, uint16_t setup_id, const char *version,
                      const char *profile, uint8_t *out, size_t capacity)
{
    if (!out || capacity < 8 + 1 + 48 + 1 + 32) return 0;
    out[0] = BR_INFO_VERSION;
    out[1] = BR_PROTOCOL_REVISION;
    write32(out + 2, capabilities);
    write16(out + 6, setup_id);
    size_t length = 8 + put_string(out + 8, version, 48);
    return length + put_string(out + length, profile, 32);
}

size_t br_setup_state_encode(const struct br_setup_state *s, uint8_t *out, size_t capacity)
{
    if (!s || !out || s->ssid_len > BR_SETUP_SSID_MAX) return 0;
    const size_t size = BR_SETUP_STATE_SIZE + (s->ssid_len ? 1u + s->ssid_len : 0u);
    if (capacity < size) return 0;
    memset(out, 0, BR_SETUP_STATE_SIZE);
    out[0] = BR_SETUP_STATE_VERSION;
    out[1] = s->flags; out[2] = s->wifi_state; out[3] = s->wifi_reason;
    out[4] = (uint8_t)s->wifi_rssi; out[5] = s->wifi_channel;
    memcpy(out + 6, s->ipv4, 4);
    out[10] = s->thread_state; out[11] = s->thread_channel;
    out[12] = s->rcp_state; out[13] = s->lan_state;
    out[14] = s->op_kind; out[15] = s->op_state; out[16] = s->op_result; out[17] = s->op_seq;
    write32(out + 18, s->uptime_s); /* 22..23 reserved, zero. */
    if (s->ssid_len) {
        out[BR_SETUP_STATE_SIZE] = s->ssid_len;
        memcpy(out + BR_SETUP_STATE_SIZE + 1, s->ssid, s->ssid_len);
    }
    return size;
}

/* SDK scan auth (ipro_matter_wifi_scan.h) to the protocol's security values.
 * WPA-only PSK is reported with the WPA/WPA2 mixed value: same key handling. */
uint8_t br_wifi_security(uint8_t auth)
{
    static const uint8_t map[] = {BR_SEC_OPEN, BR_SEC_OTHER, BR_SEC_WPA_WPA2_PSK, BR_SEC_WPA2_PSK,
                                  BR_SEC_WPA_WPA2_PSK, BR_SEC_ENTERPRISE, BR_SEC_WPA3_SAE, BR_SEC_WPA2_WPA3};
    return auth < sizeof(map) ? map[auth] : BR_SEC_OTHER;
}

static bool same_ssid(const ipro_wifi_scan_entry *a, const ipro_wifi_scan_entry *b)
{
    return a->ssid_length == b->ssid_length && memcmp(a->ssid, b->ssid, a->ssid_length) == 0;
}

size_t br_wifi_scan_list(const ipro_wifi_scan_snapshot *scan, uint8_t *out, size_t capacity)
{
    if (!scan || !out || !capacity) return 0;
    const size_t limit = capacity < BR_WIFI_SCAN_BODY_MAX ? capacity : BR_WIFI_SCAN_BODY_MAX;
    const unsigned count = scan->count < IPRO_WIFI_SCAN_CAPACITY ? scan->count : IPRO_WIFI_SCAN_CAPACITY;
    uint8_t order[IPRO_WIFI_SCAN_CAPACITY];
    unsigned kept = 0;
    for (unsigned i = 0; i < count; ++i) {
        const ipro_wifi_scan_entry *e = &scan->entries[i];
        if (!e->ssid_length || e->ssid_length > sizeof(e->ssid)) continue;
        unsigned j = 0;
        while (j < kept && !same_ssid(&scan->entries[order[j]], e)) ++j;
        if (j == kept) order[kept++] = (uint8_t)i;
        else if (e->rssi > scan->entries[order[j]].rssi) order[j] = (uint8_t)i;
    }
    for (unsigned i = 1; i < kept; ++i) { /* Stable: equal RSSI keeps scan order. */
        const uint8_t item = order[i];
        unsigned j = i;
        for (; j && scan->entries[order[j - 1]].rssi < scan->entries[item].rssi; --j) order[j] = order[j - 1];
        order[j] = item;
    }
    size_t used = 1;
    out[0] = 0;
    for (unsigned i = 0; i < kept; ++i) {
        const ipro_wifi_scan_entry *e = &scan->entries[order[i]];
        if (used + 4u + e->ssid_length > limit) break;
        out[used++] = e->ssid_length;
        memcpy(out + used, e->ssid, e->ssid_length);
        used += e->ssid_length;
        out[used++] = (uint8_t)e->rssi;
        out[used++] = e->channel;
        out[used++] = br_wifi_security(e->auth);
        ++out[0];
    }
    return used;
}

uint8_t br_thread_channel(uint8_t wifi_channel, uint32_t supported_mask)
{
    static const uint8_t preferred[] = {15, 20, 25, 26};
    /* Spec centre formula; channel 14 is the 2484 MHz exception. */
    const int wifi_mhz = wifi_channel == 14 ? 2484 : 2412 + 5 * (wifi_channel - 1);
    if (!supported_mask) supported_mask = 0x07FFF800u; /* 11..26 */
    for (unsigned i = 0; i < sizeof(preferred) + 16; ++i) {
        const uint8_t channel = i < sizeof(preferred) ? preferred[i] : (uint8_t)(11 + i - sizeof(preferred));
        if (!(supported_mask & (1u << channel))) continue;
        const int distance = 2405 + 5 * (channel - 11) - wifi_mhz;
        if (wifi_channel >= 1 && wifi_channel <= 14 && distance >= -12 && distance <= 12) continue;
        return channel;
    }
    return 0;
}

/* Mapping, first match wins:
 * - worker preparation/task failure: INTERNAL;
 * - the worker saw WPA CONNECTED (only classified when IPv4 never came): NO_IP;
 * - reason 14 MIC failure, 15/16 4-way/group handshake timeout, 23 802.1X
 *   failure, or association accepted without the key handshake completing: WRONG_KEY;
 * - never got past scanning (or the manager's not-found code 12 with no
 *   reason when the state is unknown): NOT_FOUND;
 * - RSN/cipher/AKM/group rejections (reasons 18..22, 24; status 40..46, 77):
 *   UNSUPPORTED_SECURITY;
 * - a WPA3-SAE profile stuck in authentication (no confirm from the AP): WRONG_KEY;
 * - any other AP status code: REJECTED; otherwise TIMEOUT. */
uint8_t br_wifi_failure_reason(const struct br_wifi_attempt *a)
{
    if (!a) return BR_WIFI_REASON_INTERNAL;
    const bool known = a->max_state != BR_WIFI_RAW_UNKNOWN;
    const bool status = a->status != 0 && a->status != 0xFFFF;
    const uint16_t reason = a->reason == 0xFFFF ? 0 : a->reason;
    if (a->result == IPRO_WIFI_CONNECT_PREPARATION_FAILED || a->result == IPRO_WIFI_CONNECT_PREPARATION_TIMEOUT ||
        a->result == IPRO_WIFI_CONNECT_TASK_FAILED) return BR_WIFI_REASON_INTERNAL;
    if (a->result == IPRO_WIFI_CONNECT_CONNECTED) return BR_WIFI_REASON_NO_IP;
    if (reason == 14 || reason == 15 || reason == 16 || reason == 23 ||
        (known && a->max_state >= BR_WIFI_RAW_ASSOCIATED && a->max_state < BR_WIFI_RAW_COMPLETED))
        return BR_WIFI_REASON_WRONG_KEY;
    if (known ? a->max_state <= BR_WIFI_RAW_SCANNING : a->status == 12 && !reason)
        return BR_WIFI_REASON_NOT_FOUND;
    if ((reason >= 18 && reason <= 22) || reason == 24 || (status && a->status >= 40 && a->status <= 46) ||
        a->status == 77) return BR_WIFI_REASON_UNSUPPORTED_SECURITY;
    if (a->sae && known && a->max_state == BR_WIFI_RAW_AUTHENTICATING) return BR_WIFI_REASON_WRONG_KEY;
    return status ? BR_WIFI_REASON_REJECTED : BR_WIFI_REASON_TIMEOUT;
}
