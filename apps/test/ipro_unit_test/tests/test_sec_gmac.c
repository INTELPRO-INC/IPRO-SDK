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
 * @file test_sec_gmac.c
 * @brief Unit tests for HW GMAC engine
 */

#include <stdio.h>
#include <string.h>
#include "unity.h"
#include "hal_sec_gmac.h"
#include "hal_cache_alloc.h"

#define TAG "TEST_SEC_GMAC"

static sec_gmac_handle_t gmac_handle;
static bool hw_gmac_available = false;

static const uint8_t test_key[16] = {
    0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08,
    0x09, 0x0a, 0x0b, 0x0c, 0x0d, 0x0e, 0x0f, 0x10
};

static const uint8_t test_data[] = "Hello, GMAC test data for verification!";

/* GHASH_H(test_data zero-padded to 48 bytes), H = ghash_key; computed with
 * an independent Python GHASH (checked against NIST GCM test cases 2, 4, 5) */
static const uint8_t ghash_key[16] = {
    0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08, 0x09, 0x0a, 0x0b, 0x0c, 0x0d, 0x0e, 0x0f, 0x10,
};

static const uint8_t ghash_expected[16] = {
    0x47, 0x1c, 0xf3, 0xe8, 0xac, 0xb2, 0x17, 0xda, 0xdb, 0x9c, 0xc0, 0x57, 0x1f, 0xc6, 0x4a, 0xd4,
};

/* Cache-line aligned so the test controls every line the handle occupies */
static sec_gmac_handle_t aligned_handle __attribute__((aligned(HAL_CACHE_LINE_SIZE)));

static int ghash_test_data(sec_gmac_handle_t *h, uint8_t result[16])
{
    int ret = sec_gmac_clear(h);

    if (ret == 0) {
        ret = sec_gmac_update(h, test_data, sizeof(test_data) - 1);
    }
    if (ret == 0) {
        ret = sec_gmac_finish(h, result);
    }
    return ret;
}

/* Test cases */
TEST_CASE(test_gmac_init)
{
    if (!hw_gmac_available) {
        TEST_IGNORE_MESSAGE("HW GMAC not available");
    }

    TEST_ASSERT_TRUE(hw_gmac_available);
}

TEST_CASE(test_gmac_compute)
{
    if (!hw_gmac_available) {
        TEST_IGNORE_MESSAGE("HW GMAC not available");
    }

    uint8_t result[16];
    int ret;

    ret = sec_gmac_start(&gmac_handle, test_key);
    TEST_ASSERT_EQUAL_INT(0, ret);

    ret = sec_gmac_update(&gmac_handle, test_data, sizeof(test_data) - 1);
    TEST_ASSERT_EQUAL_INT(0, ret);

    ret = sec_gmac_finish(&gmac_handle, result);
    TEST_ASSERT_EQUAL_INT(0, ret);

    /* Result should not be all zeros */
    bool non_zero = false;
    for (int i = 0; i < 16; i++) {
        if (result[i] != 0) {
            non_zero = true;
            break;
        }
    }
    if (!non_zero) { TEST_FAIL("GMAC result is all zeros"); }

    sec_gmac_clear(&gmac_handle);
}

TEST_CASE(test_gmac_deterministic)
{
    if (!hw_gmac_available) {
        TEST_IGNORE_MESSAGE("HW GMAC not available");
    }

    uint8_t result1[16];
    uint8_t result2[16];
    int ret;

    /* First computation */
    ret = sec_gmac_start(&gmac_handle, test_key);
    TEST_ASSERT_EQUAL_INT(0, ret);

    ret = sec_gmac_update(&gmac_handle, test_data, sizeof(test_data) - 1);
    TEST_ASSERT_EQUAL_INT(0, ret);

    ret = sec_gmac_finish(&gmac_handle, result1);
    TEST_ASSERT_EQUAL_INT(0, ret);

    sec_gmac_clear(&gmac_handle);

    /* Second computation with same input */
    ret = sec_gmac_start(&gmac_handle, test_key);
    TEST_ASSERT_EQUAL_INT(0, ret);

    ret = sec_gmac_update(&gmac_handle, test_data, sizeof(test_data) - 1);
    TEST_ASSERT_EQUAL_INT(0, ret);

    ret = sec_gmac_finish(&gmac_handle, result2);
    TEST_ASSERT_EQUAL_INT(0, ret);

    sec_gmac_clear(&gmac_handle);

    /* Same input must produce same result */
    TEST_ASSERT_EQUAL_MEMORY(result1, result2, 16);
}

TEST_CASE(test_gmac_clear_and_recompute)
{
    if (!hw_gmac_available) {
        TEST_IGNORE_MESSAGE("HW GMAC not available");
    }

    uint8_t result1[16];
    uint8_t result2[16];
    int ret;

    /* First computation */
    ret = sec_gmac_start(&gmac_handle, test_key);
    TEST_ASSERT_EQUAL_INT(0, ret);

    ret = sec_gmac_update(&gmac_handle, test_data, sizeof(test_data) - 1);
    TEST_ASSERT_EQUAL_INT(0, ret);

    ret = sec_gmac_finish(&gmac_handle, result1);
    TEST_ASSERT_EQUAL_INT(0, ret);

    /* Clear and recompute */
    sec_gmac_clear(&gmac_handle);

    ret = sec_gmac_start(&gmac_handle, test_key);
    TEST_ASSERT_EQUAL_INT(0, ret);

    ret = sec_gmac_update(&gmac_handle, test_data, sizeof(test_data) - 1);
    TEST_ASSERT_EQUAL_INT(0, ret);

    ret = sec_gmac_finish(&gmac_handle, result2);
    TEST_ASSERT_EQUAL_INT(0, ret);

    sec_gmac_clear(&gmac_handle);

    /* Must produce same result after clear */
    TEST_ASSERT_EQUAL_MEMORY(result1, result2, 16);
}

TEST_CASE(test_gmac_different_inputs)
{
    if (!hw_gmac_available) {
        TEST_IGNORE_MESSAGE("HW GMAC not available");
    }

    static const uint8_t data_a[] = "Input data A";
    static const uint8_t data_b[] = "Input data B";
    uint8_t result_a[16];
    uint8_t result_b[16];
    int ret;

    /* Compute GMAC of data_a */
    ret = sec_gmac_start(&gmac_handle, test_key);
    TEST_ASSERT_EQUAL_INT(0, ret);

    ret = sec_gmac_update(&gmac_handle, data_a, sizeof(data_a) - 1);
    TEST_ASSERT_EQUAL_INT(0, ret);

    ret = sec_gmac_finish(&gmac_handle, result_a);
    TEST_ASSERT_EQUAL_INT(0, ret);

    sec_gmac_clear(&gmac_handle);

    /* Compute GMAC of data_b */
    ret = sec_gmac_start(&gmac_handle, test_key);
    TEST_ASSERT_EQUAL_INT(0, ret);

    ret = sec_gmac_update(&gmac_handle, data_b, sizeof(data_b) - 1);
    TEST_ASSERT_EQUAL_INT(0, ret);

    ret = sec_gmac_finish(&gmac_handle, result_b);
    TEST_ASSERT_EQUAL_INT(0, ret);

    sec_gmac_clear(&gmac_handle);

    /* Different inputs should produce different results */
    if (memcmp(result_a, result_b, 16) == 0) { TEST_FAIL("Different inputs produced same GMAC"); }
}

TEST_CASE(test_gmac_known_answer)
{
    if (!hw_gmac_available) { TEST_IGNORE_MESSAGE("HW GMAC not available"); return; }

    uint8_t result[16];

    TEST_ASSERT_EQUAL_INT(0, sec_gmac_start(&aligned_handle, ghash_key));
    TEST_ASSERT_EQUAL_INT(0, ghash_test_data(&aligned_handle, result));
    sec_gmac_deinit(&aligned_handle);
    TEST_ASSERT_EQUAL_MEMORY(ghash_expected, result, 16);
}

/*
 * A handle cleared through its cacheable address (what mbedtls_gcm_init() and
 * the old gcm_alt.c IV path did) has dirty cache lines. Write-back of those
 * lines after sec_gmac_start() must not reach the engine state: the test
 * forces the write-back that an eviction would cause at any time.
 */
TEST_CASE(test_gmac_start_after_cached_clear)
{
    if (!hw_gmac_available) { TEST_IGNORE_MESSAGE("HW GMAC not available"); return; }

    uint8_t result[16];

    memset(&aligned_handle, 0xA5, sizeof(aligned_handle));
    TEST_ASSERT_EQUAL_INT(0, sec_gmac_start(&aligned_handle, ghash_key));
    L1C_DCACHE_CLEAN_RANGE(&aligned_handle, sizeof(aligned_handle));
    TEST_ASSERT_EQUAL_INT(0, ghash_test_data(&aligned_handle, result));
    sec_gmac_deinit(&aligned_handle);
    TEST_ASSERT_EQUAL_MEMORY(ghash_expected, result, 16);
}

/* Test suite runner */
void test_sec_gmac_run(void)
{
    printf("Running HW GMAC tests\n");

    /* Probe HW availability */
    int ret = sec_gmac_init();
    if (ret == 0) {
        hw_gmac_available = true;
    } else {
        hw_gmac_available = false;
    }

    RUN_TEST(test_gmac_init);
    RUN_TEST(test_gmac_compute);
    RUN_TEST(test_gmac_deterministic);
    RUN_TEST(test_gmac_clear_and_recompute);
    RUN_TEST(test_gmac_different_inputs);
    RUN_TEST(test_gmac_known_answer);
    RUN_TEST(test_gmac_start_after_cached_clear);

    if (hw_gmac_available) {
        sec_gmac_deinit(&gmac_handle);
    }
}
