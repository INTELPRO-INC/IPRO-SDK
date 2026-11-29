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
 * @file test_sec_pka.c
 * @brief Unit tests for the PKA-based HAL: ECDSA/ECDH (hal_sec_ecdsa.h) and
 *        modular exponentiation (hal_sec_dsa.h)
 *
 * Regression tests for:
 * - sec_ecdsa_sign() reducing with the P-256 order on every curve and
 *   ignoring hashLenInWord;
 * - the ECDH/public-key helper reducing coordinates mod n instead of mod p,
 *   and accepting peer points that are not on the curve;
 * - sec_ecc_get_random_value() missing TRNG failures;
 * - sec_dsa_mexp_binary() looping forever on an exponent whose top byte is
 *   not zero.
 */

#include <stdio.h>
#include <string.h>
#include "unity.h"
#include "hal_sec_ecdsa.h"
#include "hal_sec_dsa.h"
#include "hal_sec_trng.h"
#include "FreeRTOS.h"
#include "task.h"
#include "test_sec_pka_vectors.h"

#define W(x) ((const uint32_t *)(x))

static sec_ecdsa_handle_t ecdsa_handle;
static sec_ecdh_handle_t ecdh_handle;

typedef struct {
    sec_ecp_type id;
    const char *name;
    const uint8_t *d, *qx, *qy, *k, *n, *p;
    const uint8_t *sha256_r, *sha256_s, *sha1_r, *sha1_s, *sha512_r, *sha512_s;
    const uint8_t *peer_x, *peer_y, *shared_x, *shared_y;
    const uint8_t *bigx_peer_x, *bigx_peer_y, *bigx_shared_x, *bigx_shared_y;
    const uint8_t *bigy_peer_x, *bigy_peer_y, *bigy_shared_x, *bigy_shared_y;
} curve_vectors_t;

#define CURVE_VECTORS(ID, NM)                                                  \
    {                                                                          \
        ID, #NM, NM##_d, NM##_qx, NM##_qy, NM##_k, NM##_n, NM##_p,             \
        NM##_sha256_r, NM##_sha256_s, NM##_sha1_r, NM##_sha1_s,                \
        NM##_sha512_r, NM##_sha512_s,                                          \
        NM##_peer_x, NM##_peer_y, NM##_shared_x, NM##_shared_y,                \
        NM##_bigx_peer_x, NM##_bigx_peer_y, NM##_bigx_shared_x, NM##_bigx_shared_y, \
        NM##_bigy_peer_x, NM##_bigy_peer_y, NM##_bigy_shared_x, NM##_bigy_shared_y, \
    }

static const curve_vectors_t curves[] = {
    CURVE_VECTORS(ECP_SECP256R1, r1),
    CURVE_VECTORS(ECP_SECP256K1, k1),
};

#define NUM_CURVES (sizeof(curves) / sizeof(curves[0]))

/* Big-endian a = b + delta (delta may be negative), ignoring overflow */
static void be_add(uint8_t out[32], const uint8_t in[32], int delta)
{
    int carry = delta;

    for (int i = 31; i >= 0; i--) {
        int v = in[i] + carry;
        out[i] = (uint8_t)v;
        carry = (v < 0) ? -1 : (v >> 8);
    }
}

static int sign_with(const curve_vectors_t *c, const uint8_t *k, const uint8_t *hash,
                     uint32_t words, uint32_t r[8], uint32_t s[8])
{
    int ret;

    sec_ecdsa_init(&ecdsa_handle, c->id);
    ecdsa_handle.privateKey = (uint32_t *)c->d;
    ret = sec_ecdsa_sign(&ecdsa_handle, W(k), W(hash), words, r, s);
    sec_ecdsa_deinit(&ecdsa_handle);
    ecdsa_handle.privateKey = NULL;

    return ret;
}

static void check_sign_kat(const uint8_t *hash, uint32_t words, int which)
{
    for (size_t i = 0; i < NUM_CURVES; i++) {
        const curve_vectors_t *c = &curves[i];
        const uint8_t *er = (which == 0) ? c->sha256_r : (which == 1) ? c->sha1_r : c->sha512_r;
        const uint8_t *es = (which == 0) ? c->sha256_s : (which == 1) ? c->sha1_s : c->sha512_s;
        uint32_t r[8], s[8];

        printf("    %s\n", c->name);
        TEST_ASSERT_EQUAL_INT(0, sign_with(c, c->k, hash, words, r, s));
        TEST_ASSERT_EQUAL_MEMORY(er, r, 32);
        TEST_ASSERT_EQUAL_MEMORY(es, s, 32);
    }
}

/* ---- ECDSA sign ---------------------------------------------------------- */

/* SHA-256 digest on both curves: secp256k1 needs its own group order */
TEST_CASE(test_ecdsa_sign_kat_sha256)
{
    check_sign_kat(sha256_abc, 8, 0);
}

/* hashLenInWord 5: the 160-bit digest is the low-order end of e */
TEST_CASE(test_ecdsa_sign_kat_short_digest)
{
    check_sign_kat(sha1_abc, 5, 1);
}

/* hashLenInWord 16: only the leading 256 bits of the digest count */
TEST_CASE(test_ecdsa_sign_kat_long_digest)
{
    check_sign_kat(sha512_abc, 16, 2);
}

/* A TRNG nonce gives a signature that sec_ecdsa_verify() accepts */
TEST_CASE(test_ecdsa_sign_trng_nonce_verifies)
{
    const curve_vectors_t *c = &curves[0];
    uint32_t r[8], s[8];
    int ret;

    sec_ecdsa_init(&ecdsa_handle, c->id);
    ecdsa_handle.privateKey = (uint32_t *)c->d;
    ret = sec_ecdsa_sign(&ecdsa_handle, NULL, W(sha256_abc), 8, r, s);
    TEST_ASSERT_EQUAL_INT(0, ret);

    ecdsa_handle.publicKeyx = (uint32_t *)c->qx;
    ecdsa_handle.publicKeyy = (uint32_t *)c->qy;
    TEST_ASSERT_EQUAL_INT(0, sec_ecdsa_verify(&ecdsa_handle, W(sha256_abc), 8, r, s));
    sec_ecdsa_deinit(&ecdsa_handle);
    memset(&ecdsa_handle, 0, sizeof(ecdsa_handle));
}

TEST_CASE(test_ecdsa_sign_rejects_bad_input)
{
    const curve_vectors_t *c = &curves[1];
    uint8_t zero[32] ALIGNED4 = { 0 };
    uint32_t r[8], s[8];

    /* nonce 0 and nonce n are outside [1, n - 1] */
    TEST_ASSERT_EQUAL_INT(-1, sign_with(c, zero, sha256_abc, 8, r, s));
    TEST_ASSERT_EQUAL_INT(-1, sign_with(c, c->n, sha256_abc, 8, r, s));
    TEST_ASSERT_EQUAL_INT(-1, sign_with(c, c->k, sha256_abc, 0, r, s));
    TEST_ASSERT_EQUAL_INT(-1, sec_ecdsa_sign(NULL, NULL, W(sha256_abc), 8, r, s));

    /* private key n is outside [1, n - 1] */
    sec_ecdsa_init(&ecdsa_handle, c->id);
    ecdsa_handle.privateKey = (uint32_t *)c->n;
    TEST_ASSERT_EQUAL_INT(-1, sec_ecdsa_sign(&ecdsa_handle, W(c->k), W(sha256_abc), 8, r, s));
    sec_ecdsa_deinit(&ecdsa_handle);
    ecdsa_handle.privateKey = NULL;
}

/* ---- Public key / ECDH ----------------------------------------------------- */

TEST_CASE(test_ecdsa_public_key_kat)
{
    for (size_t i = 0; i < NUM_CURVES; i++) {
        const curve_vectors_t *c = &curves[i];
        uint32_t x[8], y[8];

        printf("    %s\n", c->name);
        sec_ecdsa_init(&ecdsa_handle, c->id);
        TEST_ASSERT_EQUAL_INT(0, sec_ecdsa_get_public_key(&ecdsa_handle, W(c->d), x, y));
        sec_ecdsa_deinit(&ecdsa_handle);
        TEST_ASSERT_EQUAL_MEMORY(c->qx, x, 32);
        TEST_ASSERT_EQUAL_MEMORY(c->qy, y, 32);
    }
}

static void check_shared(const curve_vectors_t *c, const uint8_t *px, const uint8_t *py,
                         const uint8_t *ex, const uint8_t *ey)
{
    uint32_t x[8], y[8];

    sec_ecdh_init(&ecdh_handle, c->id);
    TEST_ASSERT_EQUAL_INT(0, sec_ecdh_get_encrypt_key(&ecdh_handle, W(px), W(py), W(c->d), x, y));
    sec_ecdh_deinit(&ecdh_handle);
    TEST_ASSERT_EQUAL_MEMORY(ex, x, 32);
    TEST_ASSERT_EQUAL_MEMORY(ey, y, 32);
}

TEST_CASE(test_ecdh_shared_kat)
{
    for (size_t i = 0; i < NUM_CURVES; i++) {
        const curve_vectors_t *c = &curves[i];

        printf("    %s\n", c->name);
        check_shared(c, c->peer_x, c->peer_y, c->shared_x, c->shared_y);
    }
}

/* Coordinates in [n, p - 1] must come back unchanged (reduced mod p, not n) */
TEST_CASE(test_ecdh_shared_coordinate_above_n)
{
    for (size_t i = 0; i < NUM_CURVES; i++) {
        const curve_vectors_t *c = &curves[i];

        printf("    %s x >= n\n", c->name);
        check_shared(c, c->bigx_peer_x, c->bigx_peer_y, c->bigx_shared_x, c->bigx_shared_y);
        printf("    %s y >= n\n", c->name);
        check_shared(c, c->bigy_peer_x, c->bigy_peer_y, c->bigy_shared_x, c->bigy_shared_y);
    }
}

TEST_CASE(test_ecdh_rejects_invalid_peer)
{
    for (size_t i = 0; i < NUM_CURVES; i++) {
        const curve_vectors_t *c = &curves[i];
        uint8_t bad[32] ALIGNED4;
        uint32_t x[8], y[8];

        printf("    %s\n", c->name);
        sec_ecdh_init(&ecdh_handle, c->id);

        /* y + 1: off the curve */
        be_add(bad, c->peer_y, 1);
        TEST_ASSERT_EQUAL_INT(-1, sec_ecdh_get_encrypt_key(&ecdh_handle, W(c->peer_x), W(bad), W(c->d), x, y));
        /* x = p: not a field element */
        TEST_ASSERT_EQUAL_INT(-1, sec_ecdh_get_encrypt_key(&ecdh_handle, W(c->p), W(c->peer_y), W(c->d), x, y));
        /* (0, 0) */
        memset(bad, 0, sizeof(bad));
        TEST_ASSERT_EQUAL_INT(-1, sec_ecdh_get_encrypt_key(&ecdh_handle, W(bad), W(bad), W(c->d), x, y));
        /* no peer point: must not fall back to d * G */
        TEST_ASSERT_EQUAL_INT(-1, sec_ecdh_get_encrypt_key(&ecdh_handle, NULL, NULL, W(c->d), x, y));

        sec_ecdh_deinit(&ecdh_handle);
    }
}

TEST_CASE(test_ecdh_rejects_bad_scalar)
{
    for (size_t i = 0; i < NUM_CURVES; i++) {
        const curve_vectors_t *c = &curves[i];
        uint8_t zero[32] ALIGNED4 = { 0 };
        uint8_t n_minus_1[32] ALIGNED4;
        uint32_t x[8], y[8];

        printf("    %s\n", c->name);
        be_add(n_minus_1, c->n, -1);
        sec_ecdh_init(&ecdh_handle, c->id);
        TEST_ASSERT_EQUAL_INT(-1, sec_ecdh_get_public_key(&ecdh_handle, W(zero), x, y));
        TEST_ASSERT_EQUAL_INT(-1, sec_ecdh_get_public_key(&ecdh_handle, W(c->n), x, y));
        TEST_ASSERT_EQUAL_INT(0, sec_ecdh_get_public_key(&ecdh_handle, W(n_minus_1), x, y));
        sec_ecdh_deinit(&ecdh_handle);
    }
}

/* ---- TRNG use by the ECC code ----------------------------------------------- */

/*
 * A disabled TRNG (what a PDS power cycle leaves behind) returns all-zero
 * blocks while the driver reports success. The key must still be random.
 */
TEST_CASE(test_ecc_private_key_with_disabled_trng)
{
    for (size_t i = 0; i < NUM_CURVES; i++) {
        const curve_vectors_t *c = &curves[i];
        uint8_t key[32] ALIGNED4;
        uint8_t zero[32] = { 0 };

        printf("    %s\n", c->name);
        sec_ecdsa_init(&ecdsa_handle, c->id);
        sec_eng_trng_disable();
        memset(key, 0, sizeof(key));
        TEST_ASSERT_EQUAL_INT(0, sec_ecdsa_get_private_key(&ecdsa_handle, (uint32_t *)key));
        TEST_ASSERT(memcmp(key, zero, sizeof(key)) != 0);
        TEST_ASSERT(memcmp(key, c->n, sizeof(key)) < 0);
        sec_ecdsa_deinit(&ecdsa_handle);
    }

    /* Leave the TRNG as hal_sec_trng.h expects it */
    hal_sec_trng_init();
}

TEST_CASE(test_ecc_random_value_rejects_bad_args)
{
    uint32_t buf[8];

    TEST_ASSERT_EQUAL_INT(-1, sec_ecc_get_random_value(NULL, NULL, 32));
    TEST_ASSERT_EQUAL_INT(-1, sec_ecc_get_random_value(buf, NULL, 0));
    TEST_ASSERT_EQUAL_INT(0, sec_ecc_get_random_value(buf, NULL, sizeof(buf)));
}

/* ---- Modular exponentiation ---------------------------------------------- */

static void check_mexp(uint32_t bits, const uint8_t *a, const uint8_t *b, const uint8_t *c,
                       const uint8_t *expected)
{
    static uint32_t r[64];
    sec_dsa_handle_t h;
    TickType_t t0;
    int ret;

    memset(r, 0, sizeof(r));
    sec_dsa_init(&h, bits);
    t0 = xTaskGetTickCount();
    ret = sec_dsa_mexp_binary(bits, W(a), W(b), W(c), r);
    printf("    %lu-bit: %lu ms\n", (unsigned long)bits,
           (unsigned long)((xTaskGetTickCount() - t0) * portTICK_PERIOD_MS));
    TEST_ASSERT_EQUAL_INT(0, ret);
    TEST_ASSERT_EQUAL_MEMORY(expected, r, bits / 8);
    if (memcmp(expected, r, bits / 8) != 0) {
        printf("    got:");
        for (uint32_t i = 0; i < bits / 8; i++) {
            printf("%s%02x", (i % 32) ? "" : "\n     ", ((const uint8_t *)r)[i]);
        }
        printf("\n");
    }
}

/* Exponent with a non-zero top byte (any RSA private exponent) */
TEST_CASE(test_mexp_binary_full_exponent)
{
    check_mexp(256, mexp256_a, mexp256_b, mexp256_c, mexp256_r);
    check_mexp(2048, mexp2048_a, mexp2048_b, mexp2048_c, mexp2048_r);
}

TEST_CASE(test_mexp_binary_zero_exponent)
{
    uint8_t zero[32] ALIGNED4 = { 0 };
    uint8_t one[32] ALIGNED4 = { 0 };

    one[31] = 1;
    check_mexp(256, mexp256_a, zero, mexp256_c, one);
}

/* Test suite runner */
void test_sec_pka_run(void)
{
    printf("Running PKA (ECDSA / ECDH / modexp) tests\n");

    RUN_TEST(test_ecdsa_sign_kat_sha256);
    RUN_TEST(test_ecdsa_sign_kat_short_digest);
    RUN_TEST(test_ecdsa_sign_kat_long_digest);
    RUN_TEST(test_ecdsa_sign_trng_nonce_verifies);
    RUN_TEST(test_ecdsa_sign_rejects_bad_input);
    RUN_TEST(test_ecdsa_public_key_kat);
    RUN_TEST(test_ecdh_shared_kat);
    RUN_TEST(test_ecdh_shared_coordinate_above_n);
    RUN_TEST(test_ecdh_rejects_invalid_peer);
    RUN_TEST(test_ecdh_rejects_bad_scalar);
    RUN_TEST(test_ecc_private_key_with_disabled_trng);
    RUN_TEST(test_ecc_random_value_rejects_bad_args);
    RUN_TEST(test_mexp_binary_full_exponent);
    RUN_TEST(test_mexp_binary_zero_exponent);
}
