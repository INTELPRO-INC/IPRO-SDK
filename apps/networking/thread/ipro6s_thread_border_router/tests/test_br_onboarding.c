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

/* Host tests of br_onboarding_codec.c (onboarding v2): factory record with the
 * spec 1.1 test vector, advertising data and flags, the bond epoch, GET_INFO
 * and SETUP_STATE encoding, WIFI_SCAN list building, Thread channel choice,
 * Wi-Fi failure reasons, the pairing and re-key windows, the bond lost by a
 * failed re-key, and the LAN/BLE opcode allowlists (br_ble_protocol.c). */
#include "br_onboarding_codec.h"
#include "br_ble_protocol.h"
#include <ipro_matter_wifi_connect.h>
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Spec 1.1: setup_id 0x3F7A, passkey 482913, serial "IPRO-BR-0001". */
static const uint8_t kRecord[32] = {
    0x49, 0x50, 0x42, 0x46, 0x01, 0x00, 0x00, 0x00, 0x7A, 0x3F, 0x00, 0x00, 0x61, 0x5E, 0x07, 0x00,
    0x49, 0x50, 0x52, 0x4F, 0x2D, 0x42, 0x52, 0x2D, 0x30, 0x30, 0x30, 0x31, 0x00, 0x00, 0x00, 0x00};
#define VECTOR_CRC 0xF36CED0Eu /* zlib.crc32 of kRecord (python3 -c 'import zlib; ...'). */

static void seal(uint8_t *record)
{
    const uint32_t crc = br_crc32(record, 32);
    for (unsigned i = 0; i < 4; ++i) record[32 + i] = (uint8_t)(crc >> (8 * i));
}

static void cleared(const struct br_factory_record *r)
{
    const uint8_t *p = (const uint8_t *)r;
    for (size_t i = 0; i < sizeof(*r); ++i) assert(p[i] == 0);
}

static void test_factory_record(void)
{
    assert(br_crc32((const uint8_t *)"123456789", 9) == 0xCBF43926u); /* CRC-32/ISO-HDLC check value */
    assert(br_crc32(kRecord, sizeof(kRecord)) == VECTOR_CRC);
    uint8_t sector[4096];
    memset(sector, 0xFF, sizeof(sector));
    memcpy(sector, kRecord, sizeof(kRecord));
    seal(sector);
    assert(sector[32] == 0x0E && sector[33] == 0xED && sector[34] == 0x6C && sector[35] == 0xF3);
    struct br_factory_record r;
    assert(br_factory_record_parse(sector, sizeof(sector), &r));
    assert(r.setup_id == 0x3F7A && r.passkey == 482913 && strcmp(r.serial, "IPRO-BR-0001") == 0);
    assert(br_factory_record_parse(sector, BR_FACTORY_RECORD_SIZE, &r));
    assert(!br_factory_record_parse(sector, BR_FACTORY_RECORD_SIZE - 1, &r)); cleared(&r);
    assert(!br_factory_record_parse(NULL, 36, &r)); cleared(&r);
    assert(!br_factory_record_parse(sector, 36, NULL));
    /* Any single corrupted byte, data or CRC, is rejected. */
    for (unsigned i = 0; i < BR_FACTORY_RECORD_SIZE; ++i) {
        uint8_t bad[36];
        memcpy(bad, sector, sizeof(bad));
        bad[i] ^= 0x01;
        assert(!br_factory_record_parse(bad, sizeof(bad), &r)); cleared(&r);
    }
    /* Erased flash (no record) is not valid. */
    uint8_t erased[36];
    memset(erased, 0xFF, sizeof(erased));
    assert(!br_factory_record_parse(erased, sizeof(erased), &r));
    /* Field checks even with a correct CRC. */
    struct { unsigned at; uint8_t value[4]; bool valid; } cases[] = {
        {0, {'I', 'P', 'B', 'G'}, false},       /* magic */
        {4, {2, 0, 0, 0}, false},                /* version 2 (also clears reserved 5..7) */
        {8, {0, 0, 0, 0}, false},                /* setup id 0 */
        {8, {0xFF, 0xFF, 0, 0}, false},          /* setup id 0xFFFF */
        {8, {0x01, 0x00, 0, 0}, true},           /* setup id 1 */
        {8, {0xFE, 0xFF, 0, 0}, true},           /* setup id 0xFFFE */
        {12, {0x40, 0x42, 0x0F, 0x00}, false},   /* passkey 1000000 */
        {12, {0x3F, 0x42, 0x0F, 0x00}, true},    /* passkey 999999 */
        {12, {0, 0, 0, 0}, true},                /* passkey 0 */
        {10, {0xAA, 0xBB, 0, 0}, true},          /* reserved bytes are not checked */
    };
    for (size_t c = 0; c < sizeof(cases) / sizeof(cases[0]); ++c) {
        uint8_t record[36];
        memcpy(record, kRecord, 32);
        memcpy(record + cases[c].at, cases[c].value, cases[c].at == 10 ? 2 : 4);
        seal(record);
        assert(br_factory_record_parse(record, sizeof(record), &r) == cases[c].valid);
        if (!cases[c].valid) cleared(&r);
    }
    /* Serial: optional, cut at NUL, non-printable bytes masked, always terminated. */
    uint8_t record[36];
    memcpy(record, kRecord, 32);
    memset(record + 16, 0, 16);
    seal(record);
    assert(br_factory_record_parse(record, sizeof(record), &r) && r.serial[0] == 0);
    memset(record + 16, 'A', 16); record[17] = 0x07;
    seal(record);
    assert(br_factory_record_parse(record, sizeof(record), &r));
    assert(strlen(r.serial) == 16 && r.serial[1] == '?' && r.serial[15] == 'A');
}

static void test_advertising(void)
{
    char name[BR_ADV_NAME_SIZE];
    br_adv_name(0x3F7A, name);
    assert(strcmp(name, "IPRO BR 3F7A") == 0 && strlen(name) == 12);
    br_adv_name(0x00A1, name);
    assert(strcmp(name, "IPRO BR 00A1") == 0);
    /* Manufacturer data: [company 0xFFFF][ver 1][setup id LE][flags][bond epoch LE]. */
    assert(BR_ADV_PAIRING == 0x01 && BR_ADV_BONDED == 0x02 && BR_ADV_WIFI == 0x04 && BR_ADV_THREAD == 0x08 &&
           BR_ADV_REKEY == 0x10);
    uint8_t data[BR_ADV_MANUFACTURER_SIZE + 1];
    memset(data, 0xA5, sizeof(data));
    br_adv_manufacturer(0x3F7A, BR_ADV_PAIRING | BR_ADV_THREAD, 0x1234, data);
    const uint8_t golden[] = {0xFF, 0xFF, 1, 0x7A, 0x3F, 0x09, 0x34, 0x12};
    assert(BR_ADV_MANUFACTURER_SIZE == sizeof(golden));
    assert(memcmp(data, golden, sizeof(golden)) == 0 && data[sizeof(golden)] == 0xA5);
    br_adv_manufacturer(0x00A1, BR_ADV_PAIRING | BR_ADV_BONDED | BR_ADV_REKEY, 0xFFFF, data);
    const uint8_t rekey[] = {0xFF, 0xFF, 1, 0xA1, 0x00, 0x13, 0xFF, 0xFF};
    assert(memcmp(data, rekey, sizeof(rekey)) == 0);
    /* Old decoders read [ver][id][flags], the first 4 bytes after the company ID, unchanged. */
    assert(data[2] == 1 && data[3] == 0xA1 && data[4] == 0x00 && data[5] == 0x13);
    /* ADV_IND: Flags AD (3) + UUID128 AD (18) + manufacturer AD (2 + 8) = 31, the legacy maximum. */
    assert(3 + 18 + 2 + BR_ADV_MANUFACTURER_SIZE == 31);
    /* Scan response: the name alone, labelled (2 + 12) or legacy (2 + 15). */
    assert(2 + (BR_ADV_NAME_SIZE - 1) == 14 && 2 + 15 <= 31);
}

static void test_adv_flags(void)
{
    /* PAIRING while the window admits a phone (in a re-key window, the bonded
     * one), REKEY on top only in a re-key window of a bonded BR, BONDED as is. */
    assert(br_adv_pairing_flags(BR_WINDOW_NONE, false, false) == 0);
    assert(br_adv_pairing_flags(BR_WINDOW_NONE, false, true) == BR_ADV_BONDED);
    assert(br_adv_pairing_flags(BR_WINDOW_FIRST, true, false) == BR_ADV_PAIRING);
    assert(br_adv_pairing_flags(BR_WINDOW_FIRST, false, false) == 0);           /* attempts used up */
    assert(br_adv_pairing_flags(BR_WINDOW_TAKEOVER, true, true) == (BR_ADV_PAIRING | BR_ADV_BONDED));
    assert(br_adv_pairing_flags(BR_WINDOW_REKEY, true, true) == (BR_ADV_PAIRING | BR_ADV_BONDED | BR_ADV_REKEY));
    assert(br_adv_pairing_flags(BR_WINDOW_REKEY, false, true) == BR_ADV_BONDED); /* over or used up */
    assert(br_adv_pairing_flags(BR_WINDOW_REKEY, true, false) == BR_ADV_PAIRING); /* bond gone */
    /* Never REKEY without PAIRING and BONDED: current apps then take the BOND path. */
    for (unsigned kind = BR_WINDOW_NONE; kind <= BR_WINDOW_REKEY; ++kind)
        for (unsigned admits = 0; admits < 2; ++admits)
            for (unsigned bonded = 0; bonded < 2; ++bonded) {
                const uint8_t flags = br_adv_pairing_flags((enum br_pairing_window)kind, admits, bonded);
                assert(!(flags & ~(BR_ADV_PAIRING | BR_ADV_BONDED | BR_ADV_REKEY)));
                assert(!(flags & BR_ADV_REKEY) || (flags & (BR_ADV_PAIRING | BR_ADV_BONDED)) ==
                                                      (BR_ADV_PAIRING | BR_ADV_BONDED));
            }
}

static void test_bond_epoch(void)
{
    /* Moves on with every bond change; wraps past 0xFFFF to 1, never back to 0. */
    assert(br_bond_epoch_next(0) == 1 && br_bond_epoch_next(1) == 2);
    assert(br_bond_epoch_next(0xFFFE) == 0xFFFF && br_bond_epoch_next(0xFFFF) == 1);
    for (uint32_t e = 0; e <= 0xFFFF; ++e) assert(br_bond_epoch_next((uint16_t)e) != 0);
    /* Stored record: [version 2][epoch LE][bonded], whether a bond was held at that epoch. */
    uint8_t record[BR_BOND_EPOCH_RECORD_SIZE + 1];
    memset(record, 0xA5, sizeof(record));
    br_bond_epoch_encode(0x1234, true, record);
    assert(BR_BOND_EPOCH_RECORD_SIZE == 4 && record[0] == 2 && record[1] == 0x34 && record[2] == 0x12 &&
           record[3] == 1 && record[4] == 0xA5);
    uint16_t epoch = 0;
    enum br_bond_record recorded = BR_BOND_RECORD_UNKNOWN;
    assert(br_bond_epoch_parse(record, BR_BOND_EPOCH_RECORD_SIZE, &epoch, &recorded) && epoch == 0x1234 &&
           recorded == BR_BOND_RECORD_BONDED);
    br_bond_epoch_encode(0xFFFF, false, record);
    assert(record[0] == 2 && record[1] == 0xFF && record[2] == 0xFF && record[3] == 0);
    assert(br_bond_epoch_parse(record, BR_BOND_EPOCH_RECORD_SIZE, &epoch, &recorded) && epoch == 0xFFFF &&
           recorded == BR_BOND_RECORD_UNBONDED);
    /* Version 1 ([1][epoch LE], no bonded byte) still loads, with the bond unknown. */
    const uint8_t v1[] = {1, 0x34, 0x12};
    assert(br_bond_epoch_parse(v1, sizeof(v1), &epoch, &recorded) && epoch == 0x1234 &&
           recorded == BR_BOND_RECORD_UNKNOWN);
    /* Anything else: false, epoch 0, bond unknown. */
    static const struct { uint8_t bytes[5]; size_t size; } bad[] = {
        {{2, 0x34, 0x12}, 3},          /* v2 without the bonded byte */
        {{2, 0x34, 0x12, 1, 0}, 5},    /* long */
        {{2, 0x34, 0x12, 2}, 4},       /* bonded byte neither 0 nor 1 */
        {{1, 0x34, 0x12, 1}, 4},       /* v1 with a fourth byte */
        {{1, 0x34}, 2},                /* short */
        {{3, 0x34, 0x12, 1}, 4},       /* unknown version */
        {{0}, 0},                      /* empty */
    };
    for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); ++i) {
        epoch = 7; recorded = BR_BOND_RECORD_BONDED;
        assert(!br_bond_epoch_parse(bad[i].bytes, bad[i].size, &epoch, &recorded) && epoch == 0 &&
               recorded == BR_BOND_RECORD_UNKNOWN);
    }
    epoch = 7; recorded = BR_BOND_RECORD_BONDED;
    assert(!br_bond_epoch_parse(NULL, BR_BOND_EPOCH_RECORD_SIZE, &epoch, &recorded) && epoch == 0 &&
           recorded == BR_BOND_RECORD_UNKNOWN);
    assert(!br_bond_epoch_parse(record, BR_BOND_EPOCH_RECORD_SIZE, NULL, &recorded));
    assert(br_bond_epoch_parse(record, BR_BOND_EPOCH_RECORD_SIZE, &epoch, NULL) && epoch == 0xFFFF);
    /* A bond change nobody saw: the store, read once the Host loaded it, no
     * longer matches the record (the Host dropped the bond at load over its
     * config flags or a key length, a corrupt bt/keys record, a bump lost to a
     * reboot). A version 1 record moves on only when no bond is left: that
     * loss is the one that would keep a phone's dead bond. */
    assert(br_bond_epoch_unseen_change(BR_BOND_RECORD_BONDED, false));
    assert(br_bond_epoch_unseen_change(BR_BOND_RECORD_UNBONDED, true));
    assert(!br_bond_epoch_unseen_change(BR_BOND_RECORD_BONDED, true));
    assert(!br_bond_epoch_unseen_change(BR_BOND_RECORD_UNBONDED, false));
    assert(br_bond_epoch_unseen_change(BR_BOND_RECORD_UNKNOWN, false));
    assert(!br_bond_epoch_unseen_change(BR_BOND_RECORD_UNKNOWN, true));
}

static void test_adv_window_advertised(void)
{
    /* LAN REKEY_OPEN answers once the data the Host accepted carries the
     * window: PAIRING, and BONDED|REKEY too for a bonded BR. */
    uint8_t data[BR_ADV_MANUFACTURER_SIZE];
    const uint8_t network = BR_ADV_WIFI | BR_ADV_THREAD;
    br_adv_manufacturer(0x3F7A, BR_ADV_PAIRING | BR_ADV_BONDED | BR_ADV_REKEY | network, 9, data);
    assert(br_adv_window_advertised(data, true));
    br_adv_manufacturer(0x3F7A, BR_ADV_BONDED | network, 9, data); /* the window not on the air yet */
    assert(!br_adv_window_advertised(data, true));
    br_adv_manufacturer(0x3F7A, BR_ADV_PAIRING | BR_ADV_BONDED, 9, data); /* a takeover window, not a re-key */
    assert(!br_adv_window_advertised(data, true));
    br_adv_manufacturer(0x3F7A, BR_ADV_PAIRING | network, 9, data);
    assert(br_adv_window_advertised(data, false) && !br_adv_window_advertised(data, true));
    br_adv_manufacturer(0x3F7A, network, 9, data);
    assert(!br_adv_window_advertised(data, false));
    /* Nothing accepted yet (zeroed), or not this layout. */
    memset(data, 0, sizeof(data));
    assert(!br_adv_window_advertised(data, false));
    br_adv_manufacturer(0x3F7A, BR_ADV_PAIRING, 9, data);
    data[2] = 2;
    assert(!br_adv_window_advertised(data, false));
    br_adv_manufacturer(0x3F7A, BR_ADV_PAIRING, 9, data);
    data[0] = 0x00;
    assert(!br_adv_window_advertised(data, false));
    assert(!br_adv_window_advertised(NULL, false));
}

static void test_info(void)
{
    uint8_t out[512];
    memset(out, 0xA5, sizeof(out));
    size_t n = br_info_encode(BR_CAP_WIFI_SCAN | BR_CAP_WIFI_APPLY | BR_CAP_SETUP_STATE |
                              BR_CAP_THREAD_CHANNEL_SELECT | BR_CAP_FACTORY_PAIRING | BR_CAP_LAN_UNSUPPORTED_REPLY,
                              0x3F7A, "2.0-abc", "lan_br_rt582", out, sizeof(out));
    const uint8_t golden[] = {1, 2, 0x3F, 0, 0, 0, 0x7A, 0x3F, 7, '2', '.', '0', '-', 'a', 'b', 'c',
                              12, 'l', 'a', 'n', '_', 'b', 'r', '_', 'r', 't', '5', '8', '2'};
    assert(n == sizeof(golden) && memcmp(out, golden, n) == 0);
    char long_text[80];
    memset(long_text, 'v', sizeof(long_text) - 1); long_text[sizeof(long_text) - 1] = 0;
    n = br_info_encode(0, 0, long_text, long_text, out, sizeof(out));
    assert(n == 8 + 1 + 48 + 1 + 32 && out[8] == 48 && out[8 + 49] == 32);
    n = br_info_encode(0, 0, NULL, NULL, out, sizeof(out));
    assert(n == 10 && out[8] == 0 && out[9] == 0);
    assert(br_info_encode(0, 0, "", "", out, 89) == 0); /* worst case must fit */
}

static void test_setup_state(void)
{
    const struct br_setup_state s = {
        .flags = BR_SETUP_PAIRING | BR_SETUP_STORAGE_UNCERTAIN, .wifi_state = BR_WIFI_FAILED,
        .wifi_reason = BR_WIFI_REASON_WRONG_KEY, .wifi_rssi = -61, .wifi_channel = 6,
        .ipv4 = {192, 168, 1, 23}, .thread_state = BR_THREAD_LEADER, .thread_channel = 20,
        .rcp_state = BR_RCP_OK, .lan_state = 1, .op_kind = BR_OP_WIFI_APPLY, .op_state = BR_OP_FAILED,
        .op_result = BR_WIFI_REASON_WRONG_KEY, .op_seq = 3, .uptime_s = 0x01020304};
    uint8_t out[32];
    memset(out, 0xA5, sizeof(out));
    assert(br_setup_state_encode(&s, out, sizeof(out)) == BR_SETUP_STATE_SIZE);
    const uint8_t golden[24] = {1, 0x05, 3, 1, (uint8_t)-61, 6, 192, 168, 1, 23, 5, 20, 1, 1, 1, 3, 1, 3,
                                0x04, 0x03, 0x02, 0x01, 0, 0};
    assert(memcmp(out, golden, sizeof(golden)) == 0 && out[24] == 0xA5);
    assert(br_setup_state_encode(&s, out, 23) == 0);
    assert(br_setup_state_encode(NULL, out, sizeof(out)) == 0);
    const struct br_setup_state zero = {0};
    assert(br_setup_state_encode(&zero, out, sizeof(out)) == 24 && out[0] == 1);
    for (unsigned i = 1; i < 24; ++i) assert(out[i] == 0);
    /* Optional SSID tail: [len][ssid] after byte 24, only when there is one. */
    struct br_setup_state named = s;
    named.ssid_len = 3; memcpy(named.ssid, "Lab", 3);
    uint8_t tail[BR_SETUP_STATE_MAX];
    memset(tail, 0xA5, sizeof(tail));
    assert(br_setup_state_encode(&named, tail, sizeof(tail)) == 28);
    assert(memcmp(tail, golden, sizeof(golden)) == 0 && tail[24] == 3 && memcmp(tail + 25, "Lab", 3) == 0 &&
           tail[28] == 0xA5);
    assert(br_setup_state_encode(&named, tail, 27) == 0);
    named.ssid_len = BR_SETUP_SSID_MAX;
    assert(br_setup_state_encode(&named, tail, sizeof(tail)) == BR_SETUP_STATE_MAX);
    named.ssid_len = BR_SETUP_SSID_MAX + 1;
    assert(br_setup_state_encode(&named, tail, sizeof(tail)) == 0);
    /* Wire values fixed by spec 3.2. */
    assert(BR_WIFI_SAVED_IDLE == 5 && BR_WIFI_REASON_INTERNAL == 7 && BR_THREAD_UNAVAILABLE == 6 &&
           BR_RCP_RECOVERING == 4 && BR_OP_THREAD_CREATE == 2 && BR_OP_FAILED == 3 && BR_SETUP_REBOOT_PENDING == 16);
}

static void add(ipro_wifi_scan_snapshot *scan, const char *ssid, int8_t rssi, uint8_t channel, uint8_t auth)
{
    ipro_wifi_scan_entry *e = &scan->entries[scan->count++];
    memset(e, 0, sizeof(*e));
    e->ssid_length = (uint8_t)strlen(ssid);
    memcpy(e->ssid, ssid, e->ssid_length);
    e->bssid[5] = (uint8_t)scan->count;
    e->rssi = rssi; e->channel = channel; e->auth = auth;
}

static void test_scan_list(void)
{
    static ipro_wifi_scan_snapshot scan;
    uint8_t out[600];
    for (unsigned auth = 0; auth < 256; ++auth) {
        const uint8_t expected[] = {0, 6, 4, 1, 4, 5, 2, 3};
        assert(br_wifi_security((uint8_t)auth) == (auth < 8 ? expected[auth] : BR_SEC_OTHER));
    }
    memset(&scan, 0, sizeof(scan));
    add(&scan, "home", -70, 1, 3);
    add(&scan, "", -30, 6, 3);         /* hidden: dropped */
    add(&scan, "cafe", -50, 11, 0);
    add(&scan, "home", -40, 6, 7);     /* stronger BSS of "home" wins */
    add(&scan, "home", -80, 13, 3);
    add(&scan, "lab", -50, 3, 5);      /* same RSSI as cafe: scan order kept */
    add(&scan, "home2", -90, 9, 6);
    size_t n = br_wifi_scan_list(&scan, out, sizeof(out));
    const uint8_t golden[] = {4,
        4, 'h', 'o', 'm', 'e', (uint8_t)-40, 6, BR_SEC_WPA2_WPA3,
        4, 'c', 'a', 'f', 'e', (uint8_t)-50, 11, BR_SEC_OPEN,
        3, 'l', 'a', 'b', (uint8_t)-50, 3, BR_SEC_ENTERPRISE,
        5, 'h', 'o', 'm', 'e', '2', (uint8_t)-90, 9, BR_SEC_WPA3_SAE};
    assert(n == sizeof(golden) && memcmp(out, golden, n) == 0);
    /* Empty and all-hidden scans give count 0. */
    memset(&scan, 0, sizeof(scan));
    assert(br_wifi_scan_list(&scan, out, sizeof(out)) == 1 && out[0] == 0);
    add(&scan, "", -20, 1, 3);
    assert(br_wifi_scan_list(&scan, out, sizeof(out)) == 1 && out[0] == 0);
    /* Size cap: 64 distinct 32-byte SSIDs (36 bytes each) stop at 14 = 505 bytes. */
    memset(&scan, 0, sizeof(scan));
    for (unsigned i = 0; i < IPRO_WIFI_SCAN_CAPACITY; ++i) {
        char ssid[33];
        memset(ssid, '-', 32); ssid[32] = 0;
        ssid[0] = (char)('0' + i / 10); ssid[1] = (char)('0' + i % 10);
        add(&scan, ssid, (int8_t)(-30 - (int)i), 1, 3);
    }
    n = br_wifi_scan_list(&scan, out, sizeof(out));
    assert(n == 1 + 14 * 36 && n <= BR_WIFI_SCAN_BODY_MAX && out[0] == 14);
    assert(memcmp(out + 2, "00", 2) == 0 && memcmp(out + 2 + 13 * 36, "13", 2) == 0); /* strongest first */
    /* Sorted strongest first even when the scan arrives weakest first. */
    memset(&scan, 0, sizeof(scan));
    for (int i = 0; i < 40; ++i) { char ssid[8]; snprintf(ssid, sizeof(ssid), "n%d", i); add(&scan, ssid, (int8_t)(-90 + i), 1, 3); }
    n = br_wifi_scan_list(&scan, out, sizeof(out));
    int8_t previous = 127;
    unsigned count = 0;
    for (size_t at = 1; at < n; at += 4u + out[at], ++count) {
        const int8_t rssi = (int8_t)out[at + 1 + out[at]];
        assert(rssi <= previous); previous = rssi;
    }
    assert(count == out[0] && n <= BR_WIFI_SCAN_BODY_MAX);
    /* A smaller output buffer is a hard cap too; nothing is written past it. */
    memset(out, 0xA5, sizeof(out));
    n = br_wifi_scan_list(&scan, out, 20);
    assert(n <= 20 && out[20] == 0xA5 && out[0] == 2);
    assert(br_wifi_scan_list(NULL, out, sizeof(out)) == 0 && br_wifi_scan_list(&scan, out, 0) == 0);
    /* A corrupt count is clamped to the snapshot capacity. */
    scan.count = 1000;
    assert(br_wifi_scan_list(&scan, out, sizeof(out)) <= BR_WIFI_SCAN_BODY_MAX);
}

static int wifi_mhz(unsigned channel) { return channel == 14 ? 2484 : 2412 + 5 * ((int)channel - 1); }
static unsigned rank(unsigned channel) /* spec 3.5 preference order */
{
    return channel == 15 ? 0 : channel == 20 ? 1 : channel == 25 ? 2 : channel == 26 ? 3 : 4 + channel;
}

static void test_thread_channel(void)
{
    const uint32_t all = 0x07FFF800u;
    assert(br_thread_channel(0, all) == 15 && br_thread_channel(0, 0) == 15);
    assert(br_thread_channel(1, all) == 15);  /* 2425 vs 2412: 13 MHz apart */
    assert(br_thread_channel(2, all) == 20);
    assert(br_thread_channel(6, all) == 20);  /* 15 is exactly 12 MHz from 2437: excluded */
    assert(br_thread_channel(7, all) == 15);
    assert(br_thread_channel(11, all) == 15);
    assert(br_thread_channel(99, all) == 15); /* out of range = unknown */
    /* Preference order 15, 20, 25, 26, then the rest. */
    assert(br_thread_channel(0, all & ~(1u << 15)) == 20);
    assert(br_thread_channel(0, (1u << 25) | (1u << 26)) == 25);
    assert(br_thread_channel(0, (1u << 26) | (1u << 11)) == 26);
    assert(br_thread_channel(0, 1u << 12) == 12);
    assert(br_thread_channel(2, all & ~((1u << 15) | (1u << 20) | (1u << 25) | (1u << 26))) == 16);
    assert(br_thread_channel(1, 1u << 11) == 0); /* the only channel is too close */
    for (unsigned wifi = 1; wifi <= 14; ++wifi) {
        const uint8_t channel = br_thread_channel((uint8_t)wifi, all);
        assert(channel >= 11 && channel <= 26);
        assert(abs(2405 + 5 * (channel - 11) - wifi_mhz(wifi)) > 12);
        for (unsigned c = 11; c <= 26; ++c) /* every better-ranked channel was too close */
            if (rank(c) < rank(channel)) assert(abs(2405 + 5 * ((int)c - 11) - wifi_mhz(wifi)) <= 12);
    }
}

static uint8_t reason(uint32_t result, int state, uint16_t status, uint16_t code, bool sae)
{
    const struct br_wifi_attempt a = {.result = result, .max_state = state, .status = status, .reason = code, .sae = sae};
    return br_wifi_failure_reason(&a);
}

static void test_failure_reason(void)
{
    const uint32_t nc = IPRO_WIFI_CONNECT_NOT_CONNECTED;
    assert(br_wifi_failure_reason(NULL) == BR_WIFI_REASON_INTERNAL);
    assert(reason(IPRO_WIFI_CONNECT_PREPARATION_FAILED, 3, 0xFFFF, 0xFFFF, false) == BR_WIFI_REASON_INTERNAL);
    assert(reason(IPRO_WIFI_CONNECT_PREPARATION_TIMEOUT, -1, 0, 0, false) == BR_WIFI_REASON_INTERNAL);
    assert(reason(IPRO_WIFI_CONNECT_TASK_FAILED, -1, 0, 0, false) == BR_WIFI_REASON_INTERNAL);
    assert(reason(IPRO_WIFI_CONNECT_CONNECTED, 9, 0, 0, false) == BR_WIFI_REASON_NO_IP);
    /* Key handshake did not complete after association: wrong passphrase. */
    assert(reason(nc, BR_WIFI_RAW_ASSOCIATED, 0, 2, false) == BR_WIFI_REASON_WRONG_KEY);
    assert(reason(nc, 7, 0xFFFF, 0xFFFF, false) == BR_WIFI_REASON_WRONG_KEY);
    assert(reason(nc, -1, 0, 15, false) == BR_WIFI_REASON_WRONG_KEY);  /* 4-way handshake timeout */
    assert(reason(nc, -1, 0, 14, false) == BR_WIFI_REASON_WRONG_KEY);  /* MIC failure */
    assert(reason(BR_WIFI_RESULT_UNKNOWN, -1, 0, 23, false) == BR_WIFI_REASON_WRONG_KEY);
    /* Never past scanning: no such network. */
    assert(reason(nc, BR_WIFI_RAW_SCANNING, 12, 0, false) == BR_WIFI_REASON_NOT_FOUND);
    assert(reason(nc, 0, 0xFFFF, 0xFFFF, true) == BR_WIFI_REASON_NOT_FOUND);
    assert(reason(nc, -1, 12, 0, false) == BR_WIFI_REASON_NOT_FOUND);  /* manager's not-found code */
    /* 802.11 status 12 after association started is an AP refusal, not "not found". */
    assert(reason(nc, BR_WIFI_RAW_ASSOCIATING, 12, 0xFFFF, false) == BR_WIFI_REASON_REJECTED);
    assert(reason(nc, BR_WIFI_RAW_ASSOCIATING, 17, 0, false) == BR_WIFI_REASON_REJECTED);
    assert(reason(nc, BR_WIFI_RAW_AUTHENTICATING, 1, 0, false) == BR_WIFI_REASON_REJECTED);
    /* Security the AP and the BR do not share. */
    assert(reason(nc, BR_WIFI_RAW_ASSOCIATING, 43, 0, false) == BR_WIFI_REASON_UNSUPPORTED_SECURITY);
    assert(reason(nc, BR_WIFI_RAW_ASSOCIATING, 77, 0, false) == BR_WIFI_REASON_UNSUPPORTED_SECURITY);
    assert(reason(nc, -1, 0, 20, false) == BR_WIFI_REASON_UNSUPPORTED_SECURITY);
    /* WPA3-SAE without a confirm from the AP: wrong password; without SAE a timeout. */
    assert(reason(nc, BR_WIFI_RAW_AUTHENTICATING, 0xFFFF, 0xFFFF, true) == BR_WIFI_REASON_WRONG_KEY);
    assert(reason(nc, BR_WIFI_RAW_AUTHENTICATING, 0xFFFF, 0xFFFF, false) == BR_WIFI_REASON_TIMEOUT);
    assert(reason(nc, -1, 0xFFFF, 0xFFFF, false) == BR_WIFI_REASON_TIMEOUT);
    assert(reason(nc, BR_WIFI_RAW_COMPLETED, 0, 3, false) == BR_WIFI_REASON_TIMEOUT);
}

static void test_lan_allowlist(void)
{
    /* LAN admits 1, 3, 4, 5, 6, 8, 9, 10 and 12: spec 3 plus WIFI_CONFIGURE, which
     * revision 1 admitted and the apps still send there, and the LAN-only
     * BLE_REKEY_OPEN. WIFI_SCAN, LAN_CREDENTIALS and WIFI_APPLY stay on BLE; the
     * LAN server answers the rest with UNSUPPORTED. */
    assert(BR_BLE_GET_INFO == 9 && BR_BLE_SETUP_STATE == 10 && BR_BLE_WIFI_APPLY == 11 && BR_BLE_REKEY_OPEN == 12);
    for (unsigned op = 0; op <= 255; ++op)
        assert(br_lan_opcode_allowed((uint8_t)op) ==
               (op == 1 || op == 3 || op == 4 || op == 5 || op == 6 || op == 8 || op == 9 || op == 10 || op == 12));
    /* The BLE transport refuses only the LAN-only opcode; the executor answers unknown ones. */
    for (unsigned op = 0; op <= 255; ++op) assert(br_ble_opcode_allowed((uint8_t)op) == (op != 12));
}

static enum br_pairing_window boot(bool bonded, uint32_t auto_s, uint32_t takeover_s, uint32_t rekey_s,
                                   uint32_t uptime_ms, uint32_t expected_ms)
{
    uint32_t left = 0xA5A5A5A5u;
    const enum br_pairing_window kind = br_pairing_boot_window(bonded, auto_s, takeover_s, rekey_s, uptime_ms, &left);
    assert(left == expected_ms && (kind == BR_WINDOW_NONE) == (left == 0));
    return kind;
}

static bool reference_admits(enum br_pairing_window kind, bool bonded, bool owner, unsigned attempts,
                             unsigned max_attempts, int32_t left_ticks)
{
    if (kind == BR_WINDOW_NONE || attempts >= max_attempts || left_ticks <= 0) return false;
    return !bonded || kind == BR_WINDOW_TAKEOVER || (kind == BR_WINDOW_REKEY && owner);
}

static void test_pairing_window(void)
{
    /* Spec 2.2, counted from power-on: the auto window without a bond; with one,
     * the takeover window when set, otherwise the re-key window. */
    assert(boot(false, 600, 0, 300, 0, 600000u) == BR_WINDOW_FIRST);
    assert(boot(false, 600, 0, 300, 25000, 575000u) == BR_WINDOW_FIRST); /* Host up 25 s after power-on */
    assert(boot(true, 600, 0, 300, 25000, 275000u) == BR_WINDOW_REKEY);   /* every boot of a bonded BR */
    assert(boot(true, 600, 0, 300, 0, 300000u) == BR_WINDOW_REKEY);
    assert(boot(true, 600, 0, 0, 25000, 0) == BR_WINDOW_NONE);            /* re-key off */
    assert(boot(true, 600, 0, 20, 25000, 0) == BR_WINDOW_NONE);           /* already over */
    assert(boot(true, 600, 60, 300, 25000, 35000u) == BR_WINDOW_TAKEOVER); /* takeover wins when set */
    assert(boot(true, 600, 20, 300, 25000, 0) == BR_WINDOW_NONE);         /* takeover set but over */
    assert(boot(false, 0, 60, 300, 1000, 0) == BR_WINDOW_NONE);           /* console only */
    assert(boot(false, 3600, 0, 300, 0, 3600000u) == BR_WINDOW_FIRST);
    assert(br_pairing_boot_window(true, 600, 0, 300, 0, NULL) == BR_WINDOW_REKEY);
    /* Open window, time left, under the attempt limit, and: unbonded, a takeover
     * window, or a re-key window with the bonded identity (owner). */
    assert(br_pairing_admits(BR_WINDOW_FIRST, false, false, 0, 5, 1));
    assert(br_pairing_admits(BR_WINDOW_FIRST, false, false, 4, 5, 1));
    assert(!br_pairing_admits(BR_WINDOW_FIRST, false, false, 5, 5, 1));
    assert(!br_pairing_admits(BR_WINDOW_NONE, false, false, 0, 5, 1000));
    assert(!br_pairing_admits(BR_WINDOW_FIRST, false, false, 0, 5, 0));
    assert(!br_pairing_admits(BR_WINDOW_FIRST, false, false, 0, 5, -1));
    assert(!br_pairing_admits(BR_WINDOW_FIRST, true, true, 0, 5, 1000));    /* bonded: first pairing is over */
    assert(br_pairing_admits(BR_WINDOW_TAKEOVER, true, false, 0, 5, 1000));
    assert(br_pairing_admits(BR_WINDOW_REKEY, true, true, 0, 5, 1000));     /* the bonded phone */
    assert(br_pairing_admits(BR_WINDOW_REKEY, true, true, 4, 5, 1000));
    assert(!br_pairing_admits(BR_WINDOW_REKEY, true, false, 0, 5, 1000));   /* any other identity */
    assert(!br_pairing_admits(BR_WINDOW_REKEY, true, true, 5, 5, 1000));    /* attempt cap */
    assert(!br_pairing_admits(BR_WINDOW_REKEY, true, true, 0, 5, 0));       /* expired */
    assert(!br_pairing_admits(BR_WINDOW_NONE, true, true, 0, 5, 1000));     /* bonded, closed: the incident */
    assert(br_pairing_admits(BR_WINDOW_REKEY, false, false, 0, 5, 1000));   /* bond gone: unbonded rules */
    const int32_t lefts[] = {-1, 0, 1, 1000};
    for (unsigned kind = BR_WINDOW_NONE; kind <= BR_WINDOW_REKEY; ++kind)
        for (unsigned bits = 0; bits < 4; ++bits)
            for (unsigned attempts = 0; attempts <= 6; ++attempts)
                for (size_t l = 0; l < sizeof(lefts) / sizeof(lefts[0]); ++l)
                    assert(br_pairing_admits((enum br_pairing_window)kind, bits & 1, bits & 2, attempts, 5, lefts[l]) ==
                           reference_admits((enum br_pairing_window)kind, bits & 1, bits & 2, attempts, 5, lefts[l]));
}

static void test_pairing_failure(void)
{
    /* A failure during key distribution makes the Host drop the bond being
     * re-keyed: an empty store means unbonded, with the normal first-pairing window. */
    uint32_t window = 0xA5A5A5A5u;
    assert(br_pairing_bond_lost(true, false, 600, &window) && window == 600000u);
    window = 0xA5A5A5A5u;
    assert(br_pairing_bond_lost(true, false, 0, &window) && window == 0);       /* console profile */
    window = 0xA5A5A5A5u;
    assert(!br_pairing_bond_lost(true, true, 600, &window) && window == 0);     /* wrong passkey: bond kept */
    window = 0xA5A5A5A5u;
    assert(!br_pairing_bond_lost(false, false, 600, &window) && window == 0);   /* first pairing failed */
    window = 0xA5A5A5A5u;
    assert(!br_pairing_bond_lost(false, true, 600, &window) && window == 0);
    assert(br_pairing_bond_lost(true, false, 600, NULL));
}

int main(void)
{
    test_factory_record();
    test_advertising();
    test_adv_flags();
    test_bond_epoch();
    test_adv_window_advertised();
    test_info();
    test_setup_state();
    test_scan_list();
    test_thread_channel();
    test_failure_reason();
    test_lan_allowlist();
    test_pairing_window();
    test_pairing_failure();
    puts("BR onboarding v2: factory record (spec vector), advertising and flags, bond epoch and unseen bond "
         "changes, re-key window on the air, GET_INFO, "
         "SETUP_STATE, WIFI_SCAN list, Thread channel, Wi-Fi failure reasons, LAN allowlist, pairing and "
         "re-key windows, pairing failure PASS");
    return 0;
}
