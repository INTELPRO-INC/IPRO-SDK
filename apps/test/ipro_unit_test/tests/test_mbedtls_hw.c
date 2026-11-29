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
 * @file test_mbedtls_hw.c
 * @brief Unit tests for the mbedTLS hardware ports (components/crypto/mbedtls/
 *        port/hw_acc_ipro7): GCM, ECDSA sign and ECDH on the security engine
 *
 * Regression tests for:
 * - gcm_alt.c clearing a GMAC handle through its cached address before
 *   computing J0 for an IV that is not 96 bits long;
 * - ecdsa_alt.c left-aligning digests shorter than 32 bytes and signing
 *   secp256k1 with the P-256 order (signatures are checked with the software
 *   mbedtls_ecdsa_verify());
 * - ecdh_alt.c accepting a peer point that is not on the curve and returning
 *   shared secrets reduced mod n.
 */

#include <stdio.h>
#include <string.h>
#include "unity.h"
#include "mbedtls/gcm.h"
#include "mbedtls/ecdsa.h"
#include "mbedtls/ecdh.h"
#include "mbedtls/ecp.h"
#include "hal_sec_trng.h"
#include "test_sec_pka_vectors.h"

/* NIST GCM test case 5: 64-bit IV, so J0 is a GHASH of the IV */
static const uint8_t gcm_key[16] = {
    0xfe, 0xff, 0xe9, 0x92, 0x86, 0x65, 0x73, 0x1c, 0x6d, 0x6a, 0x8f, 0x94, 0x67, 0x30, 0x83, 0x08,
};

static const uint8_t gcm_iv[8] = {
    0xca, 0xfe, 0xba, 0xbe, 0xfa, 0xce, 0xdb, 0xad,
};

static const uint8_t gcm_pt[60] = {
    0xd9, 0x31, 0x32, 0x25, 0xf8, 0x84, 0x06, 0xe5, 0xa5, 0x59, 0x09, 0xc5, 0xaf, 0xf5, 0x26, 0x9a,
    0x86, 0xa7, 0xa9, 0x53, 0x15, 0x34, 0xf7, 0xda, 0x2e, 0x4c, 0x30, 0x3d, 0x8a, 0x31, 0x8a, 0x72,
    0x1c, 0x3c, 0x0c, 0x95, 0x95, 0x68, 0x09, 0x53, 0x2f, 0xcf, 0x0e, 0x24, 0x49, 0xa6, 0xb5, 0x25,
    0xb1, 0x6a, 0xed, 0xf5, 0xaa, 0x0d, 0xe6, 0x57, 0xba, 0x63, 0x7b, 0x39,
};

static const uint8_t gcm_aad[20] = {
    0xfe, 0xed, 0xfa, 0xce, 0xde, 0xad, 0xbe, 0xef, 0xfe, 0xed, 0xfa, 0xce, 0xde, 0xad, 0xbe, 0xef,
    0xab, 0xad, 0xda, 0xd2,
};

static const uint8_t gcm_ct[60] = {
    0x61, 0x35, 0x3b, 0x4c, 0x28, 0x06, 0x93, 0x4a, 0x77, 0x7f, 0xf5, 0x1f, 0xa2, 0x2a, 0x47, 0x55,
    0x69, 0x9b, 0x2a, 0x71, 0x4f, 0xcd, 0xc6, 0xf8, 0x37, 0x66, 0xe5, 0xf9, 0x7b, 0x6c, 0x74, 0x23,
    0x73, 0x80, 0x69, 0x00, 0xe4, 0x9f, 0x24, 0xb2, 0x2b, 0x09, 0x75, 0x44, 0xd4, 0x89, 0x6b, 0x42,
    0x49, 0x89, 0xb5, 0xe1, 0xeb, 0xac, 0x0f, 0x07, 0xc2, 0x3f, 0x45, 0x98,
};

static const uint8_t gcm_tag[16] = {
    0x36, 0x12, 0xd2, 0xe7, 0x9e, 0x3b, 0x07, 0x85, 0x56, 0x1b, 0xe1, 0x4a, 0xac, 0xa2, 0xfc, 0xcb,
};

static int trng_rng(void *ctx, unsigned char *buf, size_t len)
{
    (void)ctx;
    return (hal_rand_stream(buf, (int)len) == 0) ? 0 : -1;
}

TEST_CASE(test_gcm_hw_short_iv)
{
    mbedtls_gcm_context ctx;
    unsigned char out[sizeof(gcm_pt)];
    unsigned char tag[16];

    mbedtls_gcm_init(&ctx);
    TEST_ASSERT_EQUAL_INT(0, mbedtls_gcm_setkey(&ctx, MBEDTLS_CIPHER_ID_AES, gcm_key, 128));

    /* Run it twice: the second call reuses a context whose handle was used */
    for (int i = 0; i < 2; i++) {
        memset(out, 0, sizeof(out));
        TEST_ASSERT_EQUAL_INT(0, mbedtls_gcm_crypt_and_tag(&ctx, MBEDTLS_GCM_ENCRYPT, sizeof(gcm_pt),
                                                           gcm_iv, sizeof(gcm_iv), gcm_aad, sizeof(gcm_aad),
                                                           gcm_pt, out, sizeof(tag), tag));
        TEST_ASSERT_EQUAL_MEMORY(gcm_ct, out, sizeof(gcm_ct));
        TEST_ASSERT_EQUAL_MEMORY(gcm_tag, tag, sizeof(gcm_tag));
    }

    TEST_ASSERT_EQUAL_INT(0, mbedtls_gcm_auth_decrypt(&ctx, sizeof(gcm_ct), gcm_iv, sizeof(gcm_iv),
                                                      gcm_aad, sizeof(gcm_aad), gcm_tag, sizeof(gcm_tag),
                                                      gcm_ct, out));
    TEST_ASSERT_EQUAL_MEMORY(gcm_pt, out, sizeof(gcm_pt));
    mbedtls_gcm_free(&ctx);
}

/* Sign on the hardware, verify in software (mbedtls_ecdsa_verify is SW) */
static void sign_and_verify(mbedtls_ecp_group_id gid, const uint8_t *d, const uint8_t *qx,
                            const uint8_t *qy, const uint8_t *hash, size_t hlen)
{
    mbedtls_ecp_group grp;
    mbedtls_ecp_point Q;
    mbedtls_mpi md, r, s;
    int ret;

    mbedtls_ecp_group_init(&grp);
    mbedtls_ecp_point_init(&Q);
    mbedtls_mpi_init(&md);
    mbedtls_mpi_init(&r);
    mbedtls_mpi_init(&s);

    ret = mbedtls_ecp_group_load(&grp, gid);
    TEST_ASSERT_EQUAL_INT(0, ret);
    if (ret == 0) {
        TEST_ASSERT_EQUAL_INT(0, mbedtls_mpi_read_binary(&md, d, 32));
        TEST_ASSERT_EQUAL_INT(0, mbedtls_mpi_read_binary(&Q.X, qx, 32));
        TEST_ASSERT_EQUAL_INT(0, mbedtls_mpi_read_binary(&Q.Y, qy, 32));
        TEST_ASSERT_EQUAL_INT(0, mbedtls_mpi_lset(&Q.Z, 1));

        ret = mbedtls_ecdsa_sign(&grp, &r, &s, &md, hash, hlen, trng_rng, NULL);
        TEST_ASSERT_EQUAL_INT(0, ret);
        if (ret == 0) {
            TEST_ASSERT_EQUAL_INT(0, mbedtls_ecdsa_verify(&grp, hash, hlen, &Q, &r, &s));
        }
    }

    mbedtls_mpi_free(&s);
    mbedtls_mpi_free(&r);
    mbedtls_mpi_free(&md);
    mbedtls_ecp_point_free(&Q);
    mbedtls_ecp_group_free(&grp);
}

TEST_CASE(test_ecdsa_hw_sign_digest_lengths)
{
    printf("    P-256: SHA-256, SHA-1, SHA-512\n");
    sign_and_verify(MBEDTLS_ECP_DP_SECP256R1, r1_d, r1_qx, r1_qy, sha256_abc, sizeof(sha256_abc));
    sign_and_verify(MBEDTLS_ECP_DP_SECP256R1, r1_d, r1_qx, r1_qy, sha1_abc, sizeof(sha1_abc));
    sign_and_verify(MBEDTLS_ECP_DP_SECP256R1, r1_d, r1_qx, r1_qy, sha512_abc, sizeof(sha512_abc));
    printf("    secp256k1: SHA-256, SHA-1\n");
    sign_and_verify(MBEDTLS_ECP_DP_SECP256K1, k1_d, k1_qx, k1_qy, sha256_abc, sizeof(sha256_abc));
    sign_and_verify(MBEDTLS_ECP_DP_SECP256K1, k1_d, k1_qx, k1_qy, sha1_abc, sizeof(sha1_abc));
}

static int ecdh_shared(mbedtls_ecp_group_id gid, const uint8_t *d, const uint8_t *px,
                       const uint8_t *py, uint8_t z_out[32])
{
    mbedtls_ecp_group grp;
    mbedtls_ecp_point P;
    mbedtls_mpi md, z;
    int ret;

    mbedtls_ecp_group_init(&grp);
    mbedtls_ecp_point_init(&P);
    mbedtls_mpi_init(&md);
    mbedtls_mpi_init(&z);

    ret = mbedtls_ecp_group_load(&grp, gid);
    if (ret == 0) ret = mbedtls_mpi_read_binary(&md, d, 32);
    if (ret == 0) ret = mbedtls_mpi_read_binary(&P.X, px, 32);
    if (ret == 0) ret = mbedtls_mpi_read_binary(&P.Y, py, 32);
    if (ret == 0) ret = mbedtls_mpi_lset(&P.Z, 1);
    if (ret == 0) ret = mbedtls_ecdh_compute_shared(&grp, &z, &P, &md, trng_rng, NULL);
    if (ret == 0) ret = mbedtls_mpi_write_binary(&z, z_out, 32);

    mbedtls_mpi_free(&z);
    mbedtls_mpi_free(&md);
    mbedtls_ecp_point_free(&P);
    mbedtls_ecp_group_free(&grp);
    return ret;
}

TEST_CASE(test_ecdh_hw_shared_secret)
{
    uint8_t z[32];

    TEST_ASSERT_EQUAL_INT(0, ecdh_shared(MBEDTLS_ECP_DP_SECP256R1, r1_d, r1_peer_x, r1_peer_y, z));
    TEST_ASSERT_EQUAL_MEMORY(r1_shared_x, z, 32);
    /* shared x in [n, p - 1] */
    TEST_ASSERT_EQUAL_INT(0, ecdh_shared(MBEDTLS_ECP_DP_SECP256R1, r1_d, r1_bigx_peer_x, r1_bigx_peer_y, z));
    TEST_ASSERT_EQUAL_MEMORY(r1_bigx_shared_x, z, 32);
    TEST_ASSERT_EQUAL_INT(0, ecdh_shared(MBEDTLS_ECP_DP_SECP256K1, k1_d, k1_bigx_peer_x, k1_bigx_peer_y, z));
    TEST_ASSERT_EQUAL_MEMORY(k1_bigx_shared_x, z, 32);
}

TEST_CASE(test_ecdh_hw_rejects_off_curve_peer)
{
    uint8_t bad_y[32];
    uint8_t z[32];

    memcpy(bad_y, r1_peer_y, sizeof(bad_y));
    bad_y[31] ^= 1;
    TEST_ASSERT_EQUAL_INT(MBEDTLS_ERR_ECP_INVALID_KEY,
                          ecdh_shared(MBEDTLS_ECP_DP_SECP256R1, r1_d, r1_peer_x, bad_y, z));
}

/* Test suite runner */
void test_mbedtls_hw_run(void)
{
    printf("Running mbedTLS hardware port tests (GCM / ECDSA / ECDH)\n");

    RUN_TEST(test_gcm_hw_short_iv);
    RUN_TEST(test_ecdsa_hw_sign_digest_lengths);
    RUN_TEST(test_ecdh_hw_shared_secret);
    RUN_TEST(test_ecdh_hw_rejects_off_curve_peer);
}
