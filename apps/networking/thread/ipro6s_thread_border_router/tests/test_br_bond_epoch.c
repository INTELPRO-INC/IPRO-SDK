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

/* Host test of the bond epoch store (br_bond_epoch.c) and its factory-reset
 * bump (br_factory_reset.c) over an in-memory EasyFlash: load and settle,
 * wrap, bond changes nobody saw (the store disagreeing with the record at
 * boot), version 1 records, corrupt and unreadable records, write failures,
 * the bump committed before the reset journal, the reset going ahead when that
 * write fails, and the boot erase keeping the epoch key. */
#include "br_bond_epoch.h"
#include "br_factory_reset.h"
#include "br_lan_management.h"
#include "br_wifi_storage.h"
#include <easyflash.h>
#include <assert.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#define SLOTS 8
#define VALUE_MAX 16
static struct { char key[32]; uint8_t value[VALUE_MAX]; size_t size; bool used; } sStore[SLOTS];
static char sWrites[8][32]; /* Keys in write order. */
static unsigned sWriteCount;
static const char *sFailSet, *sFailGet;
static char sLog[512]; /* Every line since reset_store(). */

void test_log(const char *tag, const char *format, ...)
{
    (void)tag;
    const size_t used = strlen(sLog);
    va_list args;
    va_start(args, format);
    vsnprintf(sLog + used, sizeof(sLog) - used, format, args);
    va_end(args);
}

static int find(const char *key)
{
    for (int i = 0; i < SLOTS; ++i) if (sStore[i].used && strcmp(sStore[i].key, key) == 0) return i;
    return -1;
}

static void put(const char *key, const void *value, size_t size)
{
    int i = find(key);
    for (int j = 0; i < 0 && j < SLOTS; ++j) if (!sStore[j].used) i = j;
    assert(i >= 0 && size <= VALUE_MAX && strlen(key) < sizeof(sStore[i].key));
    strcpy(sStore[i].key, key);
    memcpy(sStore[i].value, value, size);
    sStore[i].size = size; sStore[i].used = true;
}

static void reset_store(void)
{
    memset(sStore, 0, sizeof(sStore));
    sWriteCount = 0; sFailSet = sFailGet = NULL; sLog[0] = 0;
}

EfErrCode easyflash_init(void) { return EF_NO_ERR; }

EfErrCode ef_env_get_checked(const char *key, size_t offset, void *buf, size_t cap, size_t *copied, size_t *total)
{
    if (copied) *copied = 0;
    if (total) *total = 0;
    if (sFailGet && strcmp(sFailGet, key) == 0) return EF_READ_ERR;
    const int i = find(key);
    if (i < 0) return EF_ENV_NOT_FOUND;
    assert(offset == 0 && (buf || cap == 0));
    const size_t n = cap < sStore[i].size ? cap : sStore[i].size;
    if (n) memcpy(buf, sStore[i].value, n);
    if (copied) *copied = n;
    if (total) *total = sStore[i].size;
    return EF_NO_ERR;
}

EfErrCode ef_env_set_checked(const char *key, const void *value, size_t len)
{
    if (sFailSet && strcmp(sFailSet, key) == 0) return EF_WRITE_ERR;
    assert(sWriteCount < sizeof(sWrites) / sizeof(sWrites[0]));
    strcpy(sWrites[sWriteCount++], key);
    put(key, value, len);
    return EF_NO_ERR;
}

EfErrCode ef_env_del_checked(const char *key)
{
    const int i = find(key);
    if (i < 0) return EF_ENV_NOT_FOUND;
    sStore[i].used = false;
    return EF_NO_ERR;
}

EfErrCode ef_env_del_prefix_checked(const char *prefix)
{
    for (int i = 0; i < SLOTS; ++i)
        if (sStore[i].used && strncmp(sStore[i].key, prefix, strlen(prefix)) == 0) sStore[i].used = false;
    return EF_NO_ERR;
}

static void stored_epoch(uint16_t expected, bool bonded)
{
    const int i = find(BR_BOND_EPOCH_KEY);
    assert(i >= 0 && sStore[i].size == 4 && sStore[i].value[0] == 2 && sStore[i].value[1] == (uint8_t)expected &&
           sStore[i].value[2] == (uint8_t)(expected >> 8) && sStore[i].value[3] == bonded);
}

static void record(uint16_t epoch, bool bonded)
{
    put(BR_BOND_EPOCH_KEY, (const uint8_t[]){2, (uint8_t)epoch, (uint8_t)(epoch >> 8), bonded}, 4);
}

static void test_load_and_settle(void)
{
    bool moved = true;
    reset_store();
    assert(br_bond_epoch_load() == 0 && br_bond_epoch_get() == 0); /* never written */
    /* Nothing known about the bond: a held one is recorded without a move. */
    assert(br_bond_epoch_settle(false, true, &moved) == EF_NO_ERR && !moved && br_bond_epoch_get() == 0);
    stored_epoch(0, true);
    /* Matching the record: no move and no write. */
    sWriteCount = 0;
    assert(br_bond_epoch_settle(false, true, &moved) == EF_NO_ERR && !moved && sWriteCount == 0);
    /* A bond change the callbacks saw always moves it on and records the bond. */
    assert(br_bond_epoch_settle(true, true, &moved) == EF_NO_ERR && moved && br_bond_epoch_get() == 1);
    stored_epoch(1, true);
    assert(br_bond_epoch_settle(true, false, NULL) == EF_NO_ERR && br_bond_epoch_get() == 2);
    stored_epoch(2, false);
    assert(br_bond_epoch_load() == 2); /* the next boot reads it back */
    sWriteCount = 0;
    assert(br_bond_epoch_settle(false, false, &moved) == EF_NO_ERR && !moved && sWriteCount == 0);
    /* Wrap past 0xFFFF to 1. */
    record(0xFFFF, true);
    assert(br_bond_epoch_load() == 0xFFFF);
    assert(br_bond_epoch_settle(true, true, &moved) == EF_NO_ERR && moved && br_bond_epoch_get() == 1);
    stored_epoch(1, true);
    /* A write failure is reported; RAM still moves on and the next write stores the newer value. */
    record(9, true);
    assert(br_bond_epoch_load() == 9);
    sFailSet = BR_BOND_EPOCH_KEY;
    assert(br_bond_epoch_settle(true, true, &moved) == EF_WRITE_ERR && moved && br_bond_epoch_get() == 10);
    stored_epoch(9, true);
    sFailSet = NULL;
    assert(br_bond_epoch_settle(true, true, &moved) == EF_NO_ERR && br_bond_epoch_get() == 11);
    stored_epoch(11, true);
}

static void test_unseen_changes(void)
{
    bool moved = false;
    /* The phone stored epoch 5 while bonded. A firmware update changed the
     * Host's key config flags, so the Host dropped the bond at load: the first
     * settle after the load finds no bond and moves the epoch on, which lets
     * the app tell this "unbonded" from a stale one. */
    reset_store();
    record(5, true);
    assert(br_bond_epoch_load() == 5);
    assert(br_bond_epoch_settle(false, false, &moved) == EF_NO_ERR && moved && br_bond_epoch_get() == 6);
    stored_epoch(6, false);
    /* Later boots agree with the record and leave it alone. */
    assert(br_bond_epoch_load() == 6);
    sWriteCount = 0;
    assert(br_bond_epoch_settle(false, false, &moved) == EF_NO_ERR && !moved && sWriteCount == 0);
    /* A bond stored, then a reboot that skipped the BLE shutdown lost its bump. */
    record(5, false);
    assert(br_bond_epoch_load() == 5);
    assert(br_bond_epoch_settle(false, true, &moved) == EF_NO_ERR && moved && br_bond_epoch_get() == 6);
    stored_epoch(6, true);
    /* Version 1 records carry no bond state: a held bond is recorded as is,
     * an empty store moves the epoch on (the bond may have been lost). */
    reset_store();
    put(BR_BOND_EPOCH_KEY, (const uint8_t[]){1, 5, 0}, 3);
    assert(br_bond_epoch_load() == 5);
    assert(br_bond_epoch_settle(false, true, &moved) == EF_NO_ERR && !moved && br_bond_epoch_get() == 5);
    stored_epoch(5, true);
    put(BR_BOND_EPOCH_KEY, (const uint8_t[]){1, 5, 0}, 3);
    assert(br_bond_epoch_load() == 5);
    assert(br_bond_epoch_settle(false, false, &moved) == EF_NO_ERR && moved && br_bond_epoch_get() == 6);
    stored_epoch(6, false);
    /* No record at all and no bond: moves on from 0. */
    reset_store();
    assert(br_bond_epoch_load() == 0);
    assert(br_bond_epoch_settle(false, false, &moved) == EF_NO_ERR && moved && br_bond_epoch_get() == 1);
    stored_epoch(1, false);
}

static void test_bad_records(void)
{
    static const struct { uint8_t bytes[5]; size_t size; } bad[] = {
        {{3, 5, 0, 1}, 4},    /* unknown version */
        {{2, 5, 0}, 3},       /* v2 without the bonded byte */
        {{2, 5, 0, 1, 0}, 5}, /* long */
        {{2, 5, 0, 7}, 4},    /* bonded byte neither 0 nor 1 */
        {{1, 5}, 2},          /* short */
        {{0}, 0},             /* empty */
    };
    for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); ++i) {
        reset_store();
        put(BR_BOND_EPOCH_KEY, bad[i].bytes, bad[i].size);
        assert(br_bond_epoch_load() == 0 && br_bond_epoch_get() == 0);
        assert(strstr(sLog, "epoch") != NULL);
        /* Counted from 0 with the bond unknown: no bond moves it on. */
        bool moved = false;
        assert(br_bond_epoch_settle(false, false, &moved) == EF_NO_ERR && moved);
        stored_epoch(1, false);
    }
    reset_store();
    record(5, true);
    sFailGet = BR_BOND_EPOCH_KEY;
    assert(br_bond_epoch_load() == 0 && strstr(sLog, "epoch") != NULL);
}

static void seed_settings(void)
{
    put("ot-active-dataset", "a", 1);
    put(BR_WIFI_KEY, "w", 1);
    put(BR_LAN_KEY, "l", 1);
    put("bt/keys/c0ffee", "k", 1);
    put("br-rcp-v1", "r", 1);
    record(7, true);
}

static void test_factory_reset(void)
{
    bool moved = false;
    /* The epoch is committed before the journal and records no bond (the
     * erase drops them), so a committed reset comes back with a new epoch. */
    reset_store();
    seed_settings();
    assert(br_bond_epoch_load() == 7);
    assert(br_factory_reset_request() == 0 && br_factory_reset_pending());
    assert(sWriteCount == 2 && strcmp(sWrites[0], BR_BOND_EPOCH_KEY) == 0 &&
           strcmp(sWrites[1], BR_FACTORY_RESET_KEY) == 0);
    stored_epoch(8, false);
    /* The boot erase drops bonds, Thread, Wi-Fi and the LAN identity, and keeps the epoch. */
    assert(br_factory_reset_boot_apply() == BR_FACTORY_RESET_APPLIED);
    assert(find("ot-active-dataset") < 0 && find(BR_WIFI_KEY) < 0 && find(BR_LAN_KEY) < 0 &&
           find("bt/keys/c0ffee") < 0 && find(BR_FACTORY_RESET_KEY) < 0);
    assert(find("br-rcp-v1") >= 0);
    stored_epoch(8, false);
    assert(br_bond_epoch_load() == 8);
    sWriteCount = 0;
    assert(br_bond_epoch_settle(false, false, &moved) == EF_NO_ERR && !moved && sWriteCount == 0);
    /* The epoch write failing does not refuse the reset: the record still
     * says bonded, so the boot after the erase finds no bond and moves it on. */
    reset_store();
    seed_settings();
    assert(br_bond_epoch_load() == 7);
    sFailSet = BR_BOND_EPOCH_KEY;
    assert(br_factory_reset_request() == 0 && br_factory_reset_pending());
    assert(sWriteCount == 1 && strcmp(sWrites[0], BR_FACTORY_RESET_KEY) == 0);
    assert(strstr(sLog, "epoch") != NULL);
    sFailSet = NULL;
    stored_epoch(7, true);
    assert(br_factory_reset_boot_apply() == BR_FACTORY_RESET_APPLIED && find("bt/keys/c0ffee") < 0);
    assert(br_bond_epoch_load() == 7);
    assert(br_bond_epoch_settle(false, false, &moved) == EF_NO_ERR && moved && br_bond_epoch_get() == 8);
    stored_epoch(8, false);
}

int main(void)
{
    test_load_and_settle();
    test_unseen_changes();
    test_bad_records();
    test_factory_reset();
    puts("BR bond epoch: load, settle, wrap, unseen bond changes, v1 and bad records, write failure, "
         "factory reset bump, fallback and erase PASS");
    return 0;
}
