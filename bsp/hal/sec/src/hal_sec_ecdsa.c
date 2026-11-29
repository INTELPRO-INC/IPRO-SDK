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

#include "hal_sec_ecdsa.h"
#include "drv_sec_eng.h"
#if defined(CONFIG_FREERTOS) || defined(CONFIG_ZEPHYR)
#include "hal_sec_trng.h"
#endif

#define ECP_SECP256R1_REG_TYPE           SEC_ENG_PKA_REG_SIZE_32
#define ECP_SECP256R1_N_REG_INDEX        0
#define ECP_SECP256R1_NPRIME_N_REG_INDEX 1
#define ECP_SECP256R1_INVR_N_REG_INDEX   2
#define ECP_SECP256R1_NPRIME_P_REG_INDEX 3
#define ECP_SECP256R1_INVR_P_REG_INDEX   4
#define ECP_SECP256R1_SIZE               32
/* Used in verify */
#define ECP_SECP256R1_S_REG_INDEX     5
#define ECP_SECP256R1_BAR_S_REG_INDEX 6
#define ECP_SECP256R1_HASH_REG_INDEX  6 //use ECP_SECP256R1_BAR_S_REG_INDEX since it's temp
#define ECP_SECP256R1_U1_REG_INDEX    7
#define ECP_SECP256R1_LT_REG_TYPE     SEC_ENG_PKA_REG_SIZE_64
#define ECP_SECP256R1_LT_REG_INDEX    7
#define ECP_SECP256R1_SLT_REG_TYPE    SEC_ENG_PKA_REG_SIZE_128
#define ECP_SECP256R1_SLT_REG_INDEX   3

//#define ECDSA_DBG                                   1
//#define ECDSA_DBG_DETAIL                            1

#define secp256r1
#define secp256k1
#define SEC_ECC_POINT_MUL_PARAM_CFG(G) sec_ecc_point_mul_cfg( \
    (uint32_t *)G##P,                                         \
    (uint32_t *)G##PrimeN_P,                                  \
    (uint32_t *)G##_1,                                        \
    (uint32_t *)G##_BAR2,                                     \
    (uint32_t *)G##_BAR3,                                     \
    (uint32_t *)G##_BAR4,                                     \
    (uint32_t *)G##_BAR8,                                     \
    (uint32_t *)G##_1P1,                                      \
    (uint32_t *)G##_1M1)

#define SEC_ECC_BASIC_PARAM_CFG(G) sec_ecc_basic_parameter_cfg( \
    (uint32_t *)G##N,                                           \
    (uint32_t *)G##PrimeN_N,                                    \
    (uint32_t *)G##InvR_N)

void platform_dump(uint8_t *data, uint32_t len);

#if (defined(ECDSA_DBG) || defined(ECDSA_DBG_DETAIL))
uint32_t pka_tmp[32] = { 0 };
#endif
/********************************************** secp256r1 *******************************************/
const uint8_t secp256r1P[32] ALIGN4 = {
    0xff, 0xff, 0xff, 0xff, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff
};
const uint8_t secp256r1B[32] ALIGN4 = {
    0x5a, 0xc6, 0x35, 0xd8, 0xaa, 0x3a, 0x93, 0xe7, 0xb3, 0xeb, 0xbd, 0x55, 0x76, 0x98, 0x86, 0xbc,
    0x65, 0x1d, 0x06, 0xb0, 0xcc, 0x53, 0xb0, 0xf6, 0x3b, 0xce, 0x3c, 0x3e, 0x27, 0xd2, 0x60, 0x4b
};
const uint8_t secp256r1Gx[32] ALIGN4 = {
    0x6b, 0x17, 0xd1, 0xf2, 0xe1, 0x2c, 0x42, 0x47, 0xf8, 0xbc, 0xe6, 0xe5, 0x63, 0xa4, 0x40, 0xf2,
    0x77, 0x03, 0x7d, 0x81, 0x2d, 0xeb, 0x33, 0xa0, 0xf4, 0xa1, 0x39, 0x45, 0xd8, 0x98, 0xc2, 0x96
};
const uint8_t secp256r1Gy[32] ALIGN4 = {
    0x4f, 0xe3, 0x42, 0xe2, 0xfe, 0x1a, 0x7f, 0x9b, 0x8e, 0xe7, 0xeb, 0x4a, 0x7c, 0x0f, 0x9e, 0x16,
    0x2b, 0xce, 0x33, 0x57, 0x6b, 0x31, 0x5e, 0xce, 0xcb, 0xb6, 0x40, 0x68, 0x37, 0xbf, 0x51, 0xf5
};
const uint8_t secp256r1N[32] ALIGN4 = {
    0xff, 0xff, 0xff, 0xff, 0x00, 0x00, 0x00, 0x00, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff,
    0xbc, 0xe6, 0xfa, 0xad, 0xa7, 0x17, 0x9e, 0x84, 0xf3, 0xb9, 0xca, 0xc2, 0xfc, 0x63, 0x25, 0x51
};
const uint8_t secp256r1PrimeN_N[32] ALIGN4 = {
    0x60, 0xd0, 0x66, 0x33, 0xa9, 0xd6, 0x28, 0x1c, 0x50, 0xfe, 0x77, 0xec, 0xc5, 0x88, 0xc6, 0xf6,
    0x48, 0xc9, 0x44, 0x08, 0x7d, 0x74, 0xd2, 0xe4, 0xcc, 0xd1, 0xc8, 0xaa, 0xee, 0x00, 0xbc, 0x4f
};
const uint8_t secp256r1InvR_N[32] ALIGN4 = {
    0x60, 0xd0, 0x66, 0x33, 0x49, 0x05, 0xc1, 0xe9, 0x07, 0xf8, 0xb6, 0x04, 0x1e, 0x60, 0x77, 0x25,
    0xba, 0xde, 0xf3, 0xe2, 0x43, 0x56, 0x6f, 0xaf, 0xce, 0x1b, 0xc8, 0xf7, 0x9c, 0x19, 0x7c, 0x79
};
const uint8_t secp256r1PrimeN_P[32] ALIGN4 = {
    0xff, 0xff, 0xff, 0xff, 0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01
};
const uint8_t secp256r1InvR_P[32] ALIGN4 = {
    0xff, 0xff, 0xff, 0xfe, 0x00, 0x00, 0x00, 0x03, 0xff, 0xff, 0xff, 0xfd, 0x00, 0x00, 0x00, 0x02,
    0x00, 0x00, 0x00, 0x01, 0xff, 0xff, 0xff, 0xfe, 0x00, 0x00, 0x00, 0x03, 0x00, 0x00, 0x00, 0x00
};
const uint8_t secp256r1_1[32] ALIGN4 = {
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01
};
const uint8_t secp256r1_BAR2[32] ALIGN4 = {
    0x00, 0x00, 0x00, 0x01, 0xff, 0xff, 0xff, 0xfd, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff,
    0xff, 0xff, 0xff, 0xfe, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x02
};
const uint8_t secp256r1_BAR3[32] ALIGN4 = {
    0x00, 0x00, 0x00, 0x02, 0xff, 0xff, 0xff, 0xfc, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff,
    0xff, 0xff, 0xff, 0xfd, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x03
};
const uint8_t secp256r1_BAR4[32] ALIGN4 = {
    0x00, 0x00, 0x00, 0x03, 0xff, 0xff, 0xff, 0xfb, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff,
    0xff, 0xff, 0xff, 0xfc, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x04
};
const uint8_t secp256r1_BAR8[32] ALIGN4 = {
    0x00, 0x00, 0x00, 0x07, 0xff, 0xff, 0xff, 0xf7, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff,
    0xff, 0xff, 0xff, 0xf8, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x08
};
const uint8_t secp256r1_1P1[32] ALIGN4 = {
    0x00, 0x00, 0x00, 0x00, 0xff, 0xff, 0xff, 0xfe, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff,
    0xff, 0xff, 0xff, 0xff, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x02
};
const uint8_t secp256r1_1M1[32] ALIGN4 = {
    0x00, 0x00, 0x00, 0x00, 0xff, 0xff, 0xff, 0xfe, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff,
    0xff, 0xff, 0xff, 0xff, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00
};
const uint8_t secp256r1_Zerox[32] ALIGN4 = {
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00
};
const uint8_t secp256r1_Zeroy[32] ALIGN4 = {
    0x00, 0x00, 0x00, 0x00, 0xff, 0xff, 0xff, 0xfe, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff,
    0xff, 0xff, 0xff, 0xff, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01
};
const uint8_t secp256r1_Gx[32] ALIGN4 = {
    0x18, 0x90, 0x5f, 0x76, 0xa5, 0x37, 0x55, 0xc6, 0x79, 0xfb, 0x73, 0x2b, 0x77, 0x62, 0x25, 0x10,
    0x75, 0xba, 0x95, 0xfc, 0x5f, 0xed, 0xb6, 0x01, 0x79, 0xe7, 0x30, 0xd4, 0x18, 0xa9, 0x14, 0x3c
};
const uint8_t secp256r1_Gy[32] ALIGN4 = {
    0x85, 0x71, 0xff, 0x18, 0x25, 0x88, 0x5d, 0x85, 0xd2, 0xe8, 0x86, 0x88, 0xdd, 0x21, 0xf3, 0x25,
    0x8b, 0x4a, 0xb8, 0xe4, 0xba, 0x19, 0xe4, 0x5c, 0xdd, 0xf2, 0x53, 0x57, 0xce, 0x95, 0x56, 0x0a
};

/********************************************** secp256k1 *******************************************/
const uint8_t secp256k1P[32] ALIGN4 = {
    0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
    0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFE, 0xFF, 0xFF, 0xFC, 0x2F
};
const uint8_t secp256k1B[32] ALIGN4 = {
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x07
};
const uint8_t secp256k1Gx[32] ALIGN4 = {
    0x79, 0xBE, 0x66, 0x7E, 0xF9, 0xDC, 0xBB, 0xAC, 0x55, 0xA0, 0x62, 0x95, 0xCE, 0x87, 0x0B, 0x07,
    0x02, 0x9B, 0xFC, 0xDB, 0x2D, 0xCE, 0x28, 0xD9, 0x59, 0xF2, 0x81, 0x5B, 0x16, 0xF8, 0x17, 0x98
};
const uint8_t secp256k1Gy[32] ALIGN4 = {
    0x48, 0x3a, 0xda, 0x77, 0x26, 0xa3, 0xc4, 0x65, 0x5d, 0xa4, 0xfb, 0xfc, 0x0e, 0x11, 0x08, 0xa8,
    0xfd, 0x17, 0xb4, 0x48, 0xa6, 0x85, 0x54, 0x19, 0x9c, 0x47, 0xd0, 0x8f, 0xfb, 0x10, 0xd4, 0xb8
};
const uint8_t secp256k1N[32] ALIGN4 = {
    0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFE,
    0xBA, 0xAE, 0xDC, 0xE6, 0xAF, 0x48, 0xA0, 0x3B, 0xBF, 0xD2, 0x5E, 0x8C, 0xD0, 0x36, 0x41, 0x41
};
const uint8_t secp256k1PrimeN_N[32] ALIGN4 = {
    0xd9, 0xe8, 0x89, 0xd, 0x64, 0x94, 0xef, 0x93, 0x89, 0x7f, 0x30, 0xc1, 0x27, 0xcf, 0xab, 0x5e,
    0x50, 0xa5, 0x1a, 0xc8, 0x34, 0xb9, 0xec, 0x24, 0x4b, 0xd, 0xff, 0x66, 0x55, 0x88, 0xb1, 0x3f
};
const uint8_t secp256k1InvR_N[32] ALIGN4 = {
    0xd9, 0xe8, 0x89, 0xd, 0x64, 0x94, 0xef, 0x93, 0x89, 0x7f, 0x30, 0xc1, 0x27, 0xcf, 0xab, 0x5d,
    0x3b, 0xbb, 0xd4, 0x56, 0x7f, 0xa5, 0xc, 0x3c, 0x80, 0xfd, 0x22, 0x93, 0x80, 0x97, 0xc0, 0x16
};
const uint8_t secp256k1PrimeN_P[32] ALIGN4 = {
    0xc9, 0xbd, 0x19, 0x5, 0x15, 0x53, 0x83, 0x99, 0x9c, 0x46, 0xc2, 0xc2, 0x95, 0xf2, 0xb7, 0x61,
    0xbc, 0xb2, 0x23, 0xfe, 0xdc, 0x24, 0xa0, 0x59, 0xd8, 0x38, 0x9, 0x1d, 0xd2, 0x25, 0x35, 0x31
};
const uint8_t secp256k1InvR_P[32] ALIGN4 = {
    0xc9, 0xbd, 0x19, 0x5, 0x15, 0x53, 0x83, 0x99, 0x9c, 0x46, 0xc2, 0xc2, 0x95, 0xf2, 0xb7, 0x61,
    0xbc, 0xb2, 0x23, 0xfe, 0xdc, 0x24, 0xa0, 0x59, 0xd8, 0x38, 0x9, 0x1d, 0x8, 0x68, 0x19, 0x2a
};
const uint8_t secp256k1_1[32] ALIGN4 = {
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01
};
const uint8_t secp256k1_BAR2[32] ALIGN4 = {
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x07, 0xa2
};
const uint8_t secp256k1_BAR3[32] ALIGN4 = {
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x03, 0x00, 0x00, 0x0b, 0x73
};
const uint8_t secp256k1_BAR4[32] ALIGN4 = {
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x04, 0x00, 0x00, 0x0f, 0x44
};
const uint8_t secp256k1_BAR8[32] ALIGN4 = {
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x08, 0x00, 0x00, 0x1e, 0x88
};
const uint8_t secp256k1_1P1[32] ALIGN4 = {
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x03, 0xd2
};
const uint8_t secp256k1_1M1[32] ALIGN4 = {
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x03, 0xd0
};
const uint8_t secp256k1_Zerox[32] ALIGN4 = {
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00
};
const uint8_t secp256k1_Zeroy[32] ALIGN4 = {
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x03, 0xd1
};
const uint8_t secp256k1_Gx[32] ALIGN4 = {
    0x99, 0x81, 0xe6, 0x43, 0xe9, 0x08, 0x9f, 0x48, 0x97, 0x9f, 0x48, 0xc0, 0x33, 0xfd, 0x12, 0x9c,
    0x23, 0x1e, 0x29, 0x53, 0x29, 0xbc, 0x66, 0xdb, 0xd7, 0x36, 0x2e, 0x5a, 0x48, 0x7e, 0x20, 0x97
};
const uint8_t secp256k1_Gy[32] ALIGN4 = {
    0xcf, 0x3f, 0x85, 0x1f, 0xd4, 0xa5, 0x82, 0xd6, 0x70, 0xb6, 0xb5, 0x9a, 0xac, 0x19, 0xc1, 0x36,
    0x8d, 0xfc, 0x5d, 0x5d, 0x1f, 0x1d, 0xc6, 0x4d, 0xb1, 0x5e, 0xa6, 0xd2, 0xd3, 0xdb, 0xab, 0xe2
};

static int32_t sec_ecc_is_zero(uint8_t *a, uint32_t len);
static int32_t sec_ecc_cmp(uint8_t *a, uint8_t *b, uint32_t len);

/* Group order n of curve id (id already range-checked). */
static const uint8_t *sec_ecc_order(uint8_t id)
{
    return (id == ECP_SECP256K1) ? secp256k1N : secp256r1N;
}

/* Field prime p of curve id (id already range-checked). */
static const uint8_t *sec_ecc_prime(uint8_t id)
{
    return (id == ECP_SECP256K1) ? secp256k1P : secp256r1P;
}

/* 1 if the 32-byte big-endian scalar k lies in [1, n - 1]. */
static int sec_ecc_scalar_in_range(uint8_t id, const uint32_t *k)
{
    return !sec_ecc_is_zero((uint8_t *)k, 32) &&
           sec_ecc_cmp((uint8_t *)k, (uint8_t *)sec_ecc_order(id), 32) < 0;
}

static int sec_ecc_basic_parameter_cfg(uint32_t *n, uint32_t *prime_n, uint32_t *invr_n)
{
    Sec_Eng_PKA_Write_Data(ECP_SECP256R1_REG_TYPE, ECP_SECP256R1_N_REG_INDEX, (uint32_t *)n, ECP_SECP256R1_SIZE / 4, 0);
    Sec_Eng_PKA_Write_Data(ECP_SECP256R1_REG_TYPE, ECP_SECP256R1_NPRIME_N_REG_INDEX, (uint32_t *)prime_n, ECP_SECP256R1_SIZE / 4, 0);
    Sec_Eng_PKA_Write_Data(ECP_SECP256R1_REG_TYPE, ECP_SECP256R1_INVR_N_REG_INDEX, (uint32_t *)invr_n, ECP_SECP256R1_SIZE / 4, 0);
    return SUCCESS;
}
static int sec_ecc_basic_parameter_init(uint8_t id)
{
    if (id >= ECP_TYPE_MAX) {
        return ERROR;
    }

    if (id == ECP_SECP256R1) {
        SEC_ECC_BASIC_PARAM_CFG(secp256r1);
    } else if (id == ECP_SECP256K1) {
        SEC_ECC_BASIC_PARAM_CFG(secp256k1);
    }

    return SUCCESS;
}

static int sec_ecc_point_mul_cfg(uint32_t *p, uint32_t *primeN_p, uint32_t *ori_1, uint32_t *bar2,
                                         uint32_t *bar3, uint32_t *bar4, uint32_t *bar8, uint32_t *bar1p1, uint32_t *bar1m1)
{
    Sec_Eng_PKA_Write_Data(SEC_ENG_PKA_REG_SIZE_32, 0, (uint32_t *)p, ECP_SECP256R1_SIZE / 4, 0);
    Sec_Eng_PKA_Write_Data(SEC_ENG_PKA_REG_SIZE_32, 1, (uint32_t *)primeN_p, ECP_SECP256R1_SIZE / 4, 0);
    Sec_Eng_PKA_Write_Data(SEC_ENG_PKA_REG_SIZE_32, 8, (uint32_t *)ori_1, ECP_SECP256R1_SIZE / 4, 0);
    Sec_Eng_PKA_Write_Data(SEC_ENG_PKA_REG_SIZE_32, 9, (uint32_t *)bar2, ECP_SECP256R1_SIZE / 4, 0);
    Sec_Eng_PKA_Write_Data(SEC_ENG_PKA_REG_SIZE_32, 10, (uint32_t *)bar3, ECP_SECP256R1_SIZE / 4, 0);
    Sec_Eng_PKA_Write_Data(SEC_ENG_PKA_REG_SIZE_32, 11, (uint32_t *)bar4, ECP_SECP256R1_SIZE / 4, 0);
    Sec_Eng_PKA_Write_Data(SEC_ENG_PKA_REG_SIZE_32, 12, (uint32_t *)bar8, ECP_SECP256R1_SIZE / 4, 0);
    Sec_Eng_PKA_Write_Data(SEC_ENG_PKA_REG_SIZE_32, 19, (uint32_t *)bar1p1, ECP_SECP256R1_SIZE / 4, 0);
    Sec_Eng_PKA_Write_Data(SEC_ENG_PKA_REG_SIZE_32, 20, (uint32_t *)bar1m1, ECP_SECP256R1_SIZE / 4, 0);

    return SUCCESS;
}

static int sec_ecc_point_mul_init(uint8_t id)
{
    if (id >= ECP_TYPE_MAX) {
        return ERROR;
    }

    if (id == ECP_SECP256R1) {
        SEC_ECC_POINT_MUL_PARAM_CFG(secp256r1);
    } else if (id == ECP_SECP256K1) {
        SEC_ECC_POINT_MUL_PARAM_CFG(secp256k1);
    }

    return SUCCESS;
}

static void sec_ecdsa_point_add_inf_check(uint8_t *pka_p1_eq_inf, uint8_t *pka_p2_eq_inf)
{
    uint8_t res[4];

    /* index 2:BAR_Zero_x
     * index 3:BAR_Zero_y
     * index 4:BAR_Zero_z
     * index 5:BAR_G_x
     * index 6:BAR_G_y
     * index 7:BAR_G_z
     * index 8:1
     * index 9:2
     * index 10:3
     * index 11:4
     * index 12:8
     * index 19:1P1
     * index 20:1m1*/

    //cout = 1 if X1 = 0
    Sec_Eng_PKA_LCMP(res, 3, 2, 3, 8); //s0 < s1 => cout = 1
    //cout = 1 if Y1 < Bar_1p1
    Sec_Eng_PKA_LCMP(res + 1, 3, 3, 3, 19);
    //cout=1 if Y1 > Bar_1m1
    Sec_Eng_PKA_LCMP(res + 2, 3, 20, 3, 3);
    //cout =1 if Z1 = 0
    Sec_Eng_PKA_LCMP(res + 3, 3, 4, 3, 8);
    *pka_p1_eq_inf = res[0] & res[1] & res[2] & res[3];

    //cout = 1 if X2 = 0
    Sec_Eng_PKA_LCMP(res, 3, 5, 3, 8);
    // cout = 1 if Y2 < Bar_1p1
    Sec_Eng_PKA_LCMP(res + 1, 3, 6, 3, 19);
    //cout = 1 if Y2 > Bar_1m1
    Sec_Eng_PKA_LCMP(res + 2, 3, 20, 3, 6);
    //cout = 1 if Z2 = 0
    Sec_Eng_PKA_LCMP(res + 3, 3, 7, 3, 8);
    *pka_p2_eq_inf = res[0] & res[1] & res[2] & res[3];
}

static void sec_ecdsa_copy_x2_to_x1(uint8_t id)
{
    //X2->X1
    Sec_Eng_PKA_Move_Data(3, 2, 3, 5, 0);
    //Y2->Y1
    Sec_Eng_PKA_Move_Data(3, 3, 3, 6, 0);
    //Z2->Z1
    Sec_Eng_PKA_Move_Data(3, 4, 3, 7, 1); //Caution!!! wait movdat ready to execute next command
}

static void sec_ecdsa_point_add(uint8_t id)
{
    /* index 2:BAR_Zero_x
     * index 3:BAR_Zero_y
     * index 4:BAR_Zero_z
     * index 5:BAR_G_x
     * index 6:BAR_G_y
     * index 7:BAR_G_z
     * index 8:1
     * index 9:2
     * index 10:3
     * index 11:4
     * index 12:8
     * index 19:1P1
     * index 20:1m1*/

    //U1 = Y2*Z1
    //PKA_MMUL(0,3,13,3, 6,3, 4,3,0);//d_reg_type,d_reg_idx,s0_reg_type,s0_reg_idx,s1_reg_type,s1_reg_idx,s2_reg_type,s2_reg_idx
    Sec_Eng_PKA_MMUL(3, 13, 3, 6, 3, 4, 3, 0, 0);

    //U2 = Y1*Z2
    //PKA_MMUL(0,3,14,3, 3,3, 7,3,0);
    Sec_Eng_PKA_MMUL(3, 14, 3, 3, 3, 7, 3, 0, 0);

    //V1 = X2*Z1
    //PKA_MMUL(0,3,15,3, 5,3, 4,3,0);
    Sec_Eng_PKA_MMUL(3, 15, 3, 5, 3, 4, 3, 0, 0);

    //V2 = X1*Z2
    //PKA_MMUL(0,3,16,3, 2,3, 7,3,0);
    Sec_Eng_PKA_MMUL(3, 16, 3, 2, 3, 7, 3, 0, 0);

    //U = U1-U2
    //PKA_MSUB(0,3,13,3,13,3,14,3,0);
    Sec_Eng_PKA_MSUB(3, 13, 3, 13, 3, 14, 3, 0, 0);

    //V = V1-V2
    //PKA_MSUB(0,3,15,3,15,3,16,3,0);
    Sec_Eng_PKA_MSUB(3, 15, 3, 15, 3, 16, 3, 0, 0);

    //W = Z1*Z2
    //PKA_MMUL(0,3, 2,3, 4,3, 7,3,0);
    Sec_Eng_PKA_MMUL(3, 2, 3, 4, 3, 7, 3, 0, 0);

    //V^2
    //PKA_MMUL(0,3, 3,3,15,3,15,3,0);
    Sec_Eng_PKA_MMUL(3, 3, 3, 15, 3, 15, 3, 0, 0);

    //V^3
    //PKA_MMUL(0,3, 4,3, 3,3,15,3,0);
    Sec_Eng_PKA_MMUL(3, 4, 3, 3, 3, 15, 3, 0, 0);

    //U^2
    //PKA_MMUL(0,3,17,3,13,3,13,3,0);
    Sec_Eng_PKA_MMUL(3, 17, 3, 13, 3, 13, 3, 0, 0);

    //U^2*W
    //PKA_MMUL(0,3,17,3,17,3, 2,3,0);
    Sec_Eng_PKA_MMUL(3, 17, 3, 17, 3, 2, 3, 0, 0);

    //U^2*W-V^3
    //PKA_MSUB(0,3,17,3,17,3, 4,3,0);
    Sec_Eng_PKA_MSUB(3, 17, 3, 17, 3, 4, 3, 0, 0);

    //2*V^2
    //PKA_MMUL(0,3,18,3, 9,3, 3,3,0);
    Sec_Eng_PKA_MMUL(3, 18, 3, 9, 3, 3, 3, 0, 0);

    //2*V^2*V2
    //PKA_MMUL(0,3,18,3,18,3,16,3,0);
    Sec_Eng_PKA_MMUL(3, 18, 3, 18, 3, 16, 3, 0, 0);

    //A = U^2*W-V^3-2*V^2*V2
    //PKA_MSUB(0,3,18,3,17,3,18,3,0);
    Sec_Eng_PKA_MSUB(3, 18, 3, 17, 3, 18, 3, 0, 0);

    //V^2*V2
    //PKA_MMUL(0,3, 3,3, 3,3,16,3,0);
    Sec_Eng_PKA_MMUL(3, 3, 3, 3, 3, 16, 3, 0, 0);

    //V^3*U2
    //PKA_MMUL(0,3,14,3, 4,3,14,3,0);
    Sec_Eng_PKA_MMUL(3, 14, 3, 4, 3, 14, 3, 0, 0);

    //Z3 = V^3*W
    //PKA_MMUL(0,3, 4,3, 4,3, 2,3,0);
    Sec_Eng_PKA_MMUL(3, 4, 3, 4, 3, 2, 3, 0, 0);

    //X3 = V*A
    //PKA_MMUL(0,3, 2,3,15,3,18,3,0);
    Sec_Eng_PKA_MMUL(3, 2, 3, 15, 3, 18, 3, 0, 0);

    //V^2*V2-A
    //PKA_MSUB(0,3, 3,3, 3,3,18,3,0);
    Sec_Eng_PKA_MSUB(3, 3, 3, 3, 3, 18, 3, 0, 0);

    //U*(V^2*V2-A)
    //PKA_MMUL(0,3, 3,3,13,3, 3,3,0);
    Sec_Eng_PKA_MMUL(3, 3, 3, 13, 3, 3, 3, 0, 0);

    //Y3 = U*(V^2*V2-A)-V^3*U2
    //PKA_MSUB(1,3, 3,3, 3,3,14,3,0);
    Sec_Eng_PKA_MSUB(3, 3, 3, 3, 3, 14, 3, 0, 1);
}
/**
 * @brief calculate secp256r1's W
 *
 * @note index 13:W = 3X^2-3Z^2
 */
static void sec_ecdsa_cal_secp256r1_w(void)
{
    //X1^2
    //PKA_MMUL(0,3,13,3, 5,3, 5,3,0);//d_reg_type,d_reg_idx,s0_reg_type,s0_reg_idx,s1_reg_type,s1_reg_idx,s2_reg_type,s2_reg_idx
    Sec_Eng_PKA_MMUL(3, 13, 3, 5, 3, 5, 3, 0, 0);

    //Z1^2
    //PKA_MMUL(0,3,14,3, 7,3, 7,3,0);
    Sec_Eng_PKA_MMUL(3, 14, 3, 7, 3, 7, 3, 0, 0);

    //X1^2-Z1^2
    //PKA_MSUB(0,3,13,3,13,3,14,3,0);
    Sec_Eng_PKA_MSUB(3, 13, 3, 13, 3, 14, 3, 0, 0);

    //W = 3*(X1^2-Z1^2)
    //PKA_MMUL(0,3,13,3,10,3,13,3,0);
    Sec_Eng_PKA_MMUL(3, 13, 3, 10, 3, 13, 3, 0, 0);
}

/**
 * @brief calculate secp256k1's W
 *
 * @note index 13:W = 3X^2
 */
static void sec_ecdsa_cal_secp256k1_w(void)
{
    //X1^2
    Sec_Eng_PKA_MMUL(3, 13, 3, 5, 3, 5, 3, 0, 0);

    //W = 3* (X1^2)
    Sec_Eng_PKA_MMUL(3, 13, 3, 10, 3, 13, 3, 0, 0);
}

static int sec_ecdsa_point_double(sec_ecp_type id)
{
    /* index 2:BAR_Zero_x
     * index 3:BAR_Zero_y
     * index 4:BAR_Zero_z
     * index 5:BAR_G_x
     * index 6:BAR_G_y
     * index 7:BAR_G_z
     * index 8:1
     * index 9:2
     * index 10:3
     * index 11:4
     * index 12:8
     * index 19:1P1
     * index 20:1m1*/

    if (id >= ECP_TYPE_MAX) {
        return ERROR;
    }

    if (id == ECP_SECP256R1) {
        sec_ecdsa_cal_secp256r1_w();
    } else if (id == ECP_SECP256K1) {
        sec_ecdsa_cal_secp256k1_w();
    }

    //S = Y1*Z1
    //PKA_MMUL(0,3,14,3, 6,3, 7,3,0);
    Sec_Eng_PKA_MMUL(3, 14, 3, 6, 3, 7, 3, 0, 0);

    //X1*Y1
    //PKA_MMUL(0,3,15,3, 5,3, 6,3,0);
    Sec_Eng_PKA_MMUL(3, 15, 3, 5, 3, 6, 3, 0, 0);

    //W^2
    //PKA_MMUL(0,3, 7,3,13,3,13,3,0);
    Sec_Eng_PKA_MMUL(3, 7, 3, 13, 3, 13, 3, 0, 0);

    //B = X1*Y1*S
    //PKA_MMUL(0,3,15,3,15,3,14,3,0);
    Sec_Eng_PKA_MMUL(3, 15, 3, 15, 3, 14, 3, 0, 0);

    //8*B
    //PKA_MMUL(0,3, 5,3,12,3,15,3,0);
    Sec_Eng_PKA_MMUL(3, 5, 3, 12, 3, 15, 3, 0, 0);

    //H = W^2-8*B
    //PKA_MSUB(0,3, 7,3, 7,3, 5,3,0);
    Sec_Eng_PKA_MSUB(3, 7, 3, 7, 3, 5, 3, 0, 0);

    //2*H
    //PKA_MMUL(0,3, 5,3, 9,3, 7,3,0);
    Sec_Eng_PKA_MMUL(3, 5, 3, 9, 3, 7, 3, 0, 0);

    //X2 = 2*H*S
    //PKA_MMUL(0,3, 5,3, 5,3,14,3,0);
    Sec_Eng_PKA_MMUL(3, 5, 3, 5, 3, 14, 3, 0, 0);

    //4*B
    //PKA_MMUL(0,3,15,3,11,3,15,3,0);
    Sec_Eng_PKA_MMUL(3, 15, 3, 11, 3, 15, 3, 0, 0);

    //S^2
    //PKA_MMUL(0,3,16,3,14,3,14,3,0);
    Sec_Eng_PKA_MMUL(3, 16, 3, 14, 3, 14, 3, 0, 0);

    //4*B-H
    //PKA_MSUB(0,3,15,3,15,3, 7,3,0);
    Sec_Eng_PKA_MSUB(3, 15, 3, 15, 3, 7, 3, 0, 0);

    //Y1^2
    //PKA_MMUL(0,3, 6,3, 6,3, 6,3,0);
    Sec_Eng_PKA_MMUL(3, 6, 3, 6, 3, 6, 3, 0, 0);

    //W*(4*B-H)
    //PKA_MMUL(0,3,15,3,15,3,13,3,0);
    Sec_Eng_PKA_MMUL(3, 15, 3, 15, 3, 13, 3, 0, 0);

    //8*Y1^2
    //PKA_MMUL(0,3, 6,3,12,3, 6,3,0);
    Sec_Eng_PKA_MMUL(3, 6, 3, 12, 3, 6, 3, 0, 0);

    //8*Y1^2*S^2
    //PKA_MMUL(0,3, 6,3, 6,3,16,3,0);
    Sec_Eng_PKA_MMUL(3, 6, 3, 6, 3, 16, 3, 0, 0);

    //Y2 = W*(4*B-H)-8*Y1^2*S^2
    //PKA_MSUB(0,3, 6,3,15,3, 6,3,0);
    Sec_Eng_PKA_MSUB(3, 6, 3, 15, 3, 6, 3, 0, 0);

    //S^3
    //PKA_MMUL(0,3, 7,3,14,3,16,3,0);
    Sec_Eng_PKA_MMUL(3, 7, 3, 14, 3, 16, 3, 0, 0);

    //Z2 = 8*S^3
    //PKA_MMUL(1,3, 7,3,12,3, 7,3,0);
    Sec_Eng_PKA_MMUL(3, 7, 3, 12, 3, 7, 3, 0, 1);

    return SUCCESS;
}
#ifdef ECDSA_DBG_DETAIL
static void sec_ecdsa_dump_temp_result()
{
    Sec_Eng_PKA_Read_Data(ECP_SECP256R1_REG_TYPE, 2, (uint32_t *)pka_tmp, ECP_SECP256R1_SIZE / 4);
    printf("2=\r\n");
    platform_dump(pka_tmp, ECP_SECP256R1_SIZE);
    Sec_Eng_PKA_Read_Data(ECP_SECP256R1_REG_TYPE, 3, (uint32_t *)pka_tmp, ECP_SECP256R1_SIZE / 4);
    printf("3=\r\n");
    platform_dump(pka_tmp, ECP_SECP256R1_SIZE);
    Sec_Eng_PKA_Read_Data(ECP_SECP256R1_REG_TYPE, 4, (uint32_t *)pka_tmp, ECP_SECP256R1_SIZE / 4);
    printf("4=\r\n");
    platform_dump(pka_tmp, ECP_SECP256R1_SIZE);

    Sec_Eng_PKA_Read_Data(ECP_SECP256R1_REG_TYPE, 5, (uint32_t *)pka_tmp, ECP_SECP256R1_SIZE / 4);
    printf("5=\r\n");
    platform_dump(pka_tmp, ECP_SECP256R1_SIZE);
    Sec_Eng_PKA_Read_Data(ECP_SECP256R1_REG_TYPE, 6, (uint32_t *)pka_tmp, ECP_SECP256R1_SIZE / 4);
    printf("6=\r\n");
    platform_dump(pka_tmp, ECP_SECP256R1_SIZE);
    Sec_Eng_PKA_Read_Data(ECP_SECP256R1_REG_TYPE, 7, (uint32_t *)pka_tmp, ECP_SECP256R1_SIZE / 4);
    printf("7=\r\n");
    platform_dump(pka_tmp, ECP_SECP256R1_SIZE);
}
#endif
static int sec_ecdsa_verify_point_mul(uint8_t id, const uint32_t *m)
{
    uint32_t i, j, k;
    uint32_t tmp;
    uint32_t isOne = 0;
    uint8_t *p = (uint8_t *)m;
    uint8_t pka_p1_eq_inf, pka_p2_eq_inf;

    /* Remove zeros bytes*/
    k = 0;

    while (p[k] == 0 && k < 31) {
        k++;
    }

    i = 31;

    for (; i >= k; i--) {
        tmp = p[i];
        j = 0;

        for (j = 0; j < 8; j++) {
            isOne = tmp & (1 << j);

            if (isOne) {
                sec_ecdsa_point_add_inf_check(&pka_p1_eq_inf, &pka_p2_eq_inf);

                if (pka_p1_eq_inf == 1 && pka_p2_eq_inf == 0) {
                    //sum = X2
                    sec_ecdsa_copy_x2_to_x1(id);
#ifdef ECDSA_DBG_DETAIL
                    printf("sum = X2\r\n");
                    sec_ecdsa_dump_temp_result();
#endif
                } else if (pka_p1_eq_inf == 0 && pka_p2_eq_inf == 1) {
                    //sum = X1
                    //printf("sum = X1\r\n");
                } else if (pka_p1_eq_inf == 0 && pka_p2_eq_inf == 0) {
                    //sum = X1 + X2
                    sec_ecdsa_point_add(id);
#ifdef ECDSA_DBG_DETAIL
                    printf("sum = X1+X2\r\n");
                    sec_ecdsa_dump_temp_result();
#endif
                } else {
                    //printf("Error! infinite point + infinite point\r\n");
                    return -1;
                }
            }

            sec_ecdsa_point_double(id);
#ifdef ECDSA_DBG_DETAIL
            sec_ecdsa_dump_temp_result();
#endif
        }

        if (i == 0) {
            break;
        }
    }

    return 0;
}

/*
 * Software mod-p arithmetic on 256-bit numbers held as eight little-endian
 * 32-bit limbs. It only handles public values (peer points, signature r), so
 * it need not run in constant time.
 */
#define SEC_ECC_LIMBS 8

static void sec_ecc_limbs_from_be(uint32_t *out, const uint8_t *be)
{
    for (int i = 0; i < SEC_ECC_LIMBS; i++) {
        const uint8_t *q = be + 4 * (SEC_ECC_LIMBS - 1 - i);
        out[i] = ((uint32_t)q[0] << 24) | ((uint32_t)q[1] << 16) | ((uint32_t)q[2] << 8) | q[3];
    }
}

static void sec_ecc_limbs_to_be(uint8_t *be, const uint32_t *in)
{
    for (int i = 0; i < SEC_ECC_LIMBS; i++) {
        uint8_t *q = be + 4 * (SEC_ECC_LIMBS - 1 - i);
        q[0] = (uint8_t)(in[i] >> 24);
        q[1] = (uint8_t)(in[i] >> 16);
        q[2] = (uint8_t)(in[i] >> 8);
        q[3] = (uint8_t)in[i];
    }
}

static int sec_ecc_limbs_cmp(const uint32_t *a, const uint32_t *b)
{
    for (int i = SEC_ECC_LIMBS - 1; i >= 0; i--) {
        if (a[i] != b[i]) {
            return (a[i] > b[i]) ? 1 : -1;
        }
    }

    return 0;
}

/* r = a + b; returns the carry out. r may alias a or b. */
static uint32_t sec_ecc_limbs_add(uint32_t *r, const uint32_t *a, const uint32_t *b)
{
    uint64_t carry = 0;

    for (int i = 0; i < SEC_ECC_LIMBS; i++) {
        uint64_t t = (uint64_t)a[i] + b[i] + carry;
        r[i] = (uint32_t)t;
        carry = t >> 32;
    }

    return (uint32_t)carry;
}

/* r = a - b; returns the borrow out. r may alias a or b. */
static uint32_t sec_ecc_limbs_sub(uint32_t *r, const uint32_t *a, const uint32_t *b)
{
    uint64_t borrow = 0;

    for (int i = 0; i < SEC_ECC_LIMBS; i++) {
        uint64_t t = (uint64_t)a[i] - b[i] - borrow;
        r[i] = (uint32_t)t;
        borrow = t >> 63;
    }

    return (uint32_t)borrow;
}

/* r = (a + b) mod p for a, b < p */
static void sec_ecc_mod_add(uint32_t *r, const uint32_t *a, const uint32_t *b, const uint32_t *p)
{
    if (sec_ecc_limbs_add(r, a, b) || sec_ecc_limbs_cmp(r, p) >= 0) {
        sec_ecc_limbs_sub(r, r, p);
    }
}

/* r = (a - b) mod p for a, b < p */
static void sec_ecc_mod_sub(uint32_t *r, const uint32_t *a, const uint32_t *b, const uint32_t *p)
{
    if (sec_ecc_limbs_sub(r, a, b)) {
        sec_ecc_limbs_add(r, r, p);
    }
}

/* r = (a * b) mod p for a, b < p: schoolbook product, bit-serial reduction */
static void sec_ecc_mod_mul(uint32_t *r, const uint32_t *a, const uint32_t *b, const uint32_t *p)
{
    uint32_t prod[2 * SEC_ECC_LIMBS] = { 0 };
    uint32_t acc[SEC_ECC_LIMBS] = { 0 };

    for (int i = 0; i < SEC_ECC_LIMBS; i++) {
        uint64_t carry = 0;

        for (int j = 0; j < SEC_ECC_LIMBS; j++) {
            uint64_t t = (uint64_t)a[i] * b[j] + prod[i + j] + carry;
            prod[i + j] = (uint32_t)t;
            carry = t >> 32;
        }

        prod[i + SEC_ECC_LIMBS] = (uint32_t)carry;
    }

    /* acc < p before each step, so 2 * acc + bit < 2p: one subtraction
     * brings it back. 'top' is the bit shifted out of the 256-bit acc. */
    for (int bit = 2 * SEC_ECC_LIMBS * 32 - 1; bit >= 0; bit--) {
        uint32_t top = acc[SEC_ECC_LIMBS - 1] >> 31;

        for (int k = SEC_ECC_LIMBS - 1; k > 0; k--) {
            acc[k] = (acc[k] << 1) | (acc[k - 1] >> 31);
        }

        acc[0] = (acc[0] << 1) | ((prod[bit / 32] >> (bit % 32)) & 1);

        if (top || sec_ecc_limbs_cmp(acc, p) >= 0) {
            sec_ecc_limbs_sub(acc, acc, p);
        }
    }

    memcpy(r, acc, sizeof(acc));
}

/*
 * 1 if (x, y) is a point of curve id: x, y < p and y^2 = x^3 + a*x + b mod p.
 * Both curves have cofactor 1, so such a point lies in the group of order n.
 */
static int sec_ecc_point_on_curve(uint8_t id, const uint32_t *x_be, const uint32_t *y_be)
{
    uint32_t p[SEC_ECC_LIMBS], x[SEC_ECC_LIMBS], y[SEC_ECC_LIMBS];
    uint32_t lhs[SEC_ECC_LIMBS], rhs[SEC_ECC_LIMBS], t[SEC_ECC_LIMBS];

    sec_ecc_limbs_from_be(p, sec_ecc_prime(id));
    sec_ecc_limbs_from_be(x, (const uint8_t *)x_be);
    sec_ecc_limbs_from_be(y, (const uint8_t *)y_be);

    if (sec_ecc_limbs_cmp(x, p) >= 0 || sec_ecc_limbs_cmp(y, p) >= 0) {
        return 0;
    }

    sec_ecc_mod_mul(lhs, y, y, p);
    sec_ecc_mod_mul(t, x, x, p);
    sec_ecc_mod_mul(rhs, t, x, p);

    if (id == ECP_SECP256R1) {
        /* a = -3; secp256k1 has a = 0 */
        sec_ecc_mod_add(t, x, x, p);
        sec_ecc_mod_add(t, t, x, p);
        sec_ecc_mod_sub(rhs, rhs, t, p);
    }

    sec_ecc_limbs_from_be(t, (id == ECP_SECP256K1) ? secp256k1B : secp256r1B);
    sec_ecc_mod_add(rhs, rhs, t, p);

    return sec_ecc_limbs_cmp(lhs, rhs) == 0;
}

/* a = a mod m for a < 2m (32-byte big-endian values) */
static void sec_ecc_reduce_once(uint32_t *a_be, const uint8_t *m_be)
{
    uint32_t a[SEC_ECC_LIMBS], m[SEC_ECC_LIMBS];

    sec_ecc_limbs_from_be(a, (const uint8_t *)a_be);
    sec_ecc_limbs_from_be(m, m_be);

    if (sec_ecc_limbs_cmp(a, m) >= 0) {
        sec_ecc_limbs_sub(a, a, m);
        sec_ecc_limbs_to_be((uint8_t *)a_be, a);
    }
}

/*
 * Affine (pRx, pRy) = d * G if pkX/pkY are NULL, d * (pkX, pkY) otherwise,
 * with d = private_key in [1, n - 1]. The peer point must lie on the curve.
 * Outputs are reduced mod p.
 */
static int32_t sec_ecdh_get_scalar_point(uint8_t id, const uint32_t *pkX, const uint32_t *pkY, const uint32_t *private_key, uint32_t *pRx, uint32_t *pRy)
{
#ifdef ECDSA_DBG
    uint32_t pk_z[8];
#endif

    if (id >= ECP_TYPE_MAX) {
        return ERROR;
    }

    /* Pointer check */
    if (private_key == NULL || pRx == NULL || pRy == NULL || (pkX == NULL) != (pkY == NULL)) {
        return -1;
    }

    if (!sec_ecc_scalar_in_range(id, private_key)) {
        return -1;
    }

    /* An off-curve peer point would make the result a multiple of a point
     * on another curve of small order (invalid-curve attack). */
    if (pkX != NULL && !sec_ecc_point_on_curve(id, pkX, pkY)) {
        return -1;
    }

    Sec_Eng_PKA_Reset();
    Sec_Eng_PKA_BigEndian_Enable();

    sec_ecc_basic_parameter_init(id);

    //Clear D[7]
    //PKA_CREG(1,4, 7,0);
    Sec_Eng_PKA_CREG(ECP_SECP256R1_LT_REG_TYPE, 7, ECP_SECP256R1_SIZE / 4, 1);

    sec_ecc_point_mul_init(id);

    if (id == ECP_SECP256R1) {
        //X1
        //PKA_CTREG(3, 2,8,bar_Zero_x);
        Sec_Eng_PKA_Write_Data(ECP_SECP256R1_REG_TYPE, 2, (uint32_t *)secp256r1_Zerox, ECP_SECP256R1_SIZE / 4, 0);
        //Y1
        //PKA_CTREG(3, 3,8,bar_Zero_y);
        Sec_Eng_PKA_Write_Data(ECP_SECP256R1_REG_TYPE, 3, (uint32_t *)secp256r1_Zeroy, ECP_SECP256R1_SIZE / 4, 0);
    } else if (id == ECP_SECP256K1) {
        //X1
        Sec_Eng_PKA_Write_Data(ECP_SECP256R1_REG_TYPE, 2, (uint32_t *)secp256k1_Zerox, ECP_SECP256R1_SIZE / 4, 0);
        //Y1
        Sec_Eng_PKA_Write_Data(ECP_SECP256R1_REG_TYPE, 3, (uint32_t *)secp256k1_Zeroy, ECP_SECP256R1_SIZE / 4, 0);
    }
    //Z1
    //PKA_CTREG(3, 4,8,bar_Zero_z);
    //PKA_MOVDAT(1,3, 4,3, 2);
    Sec_Eng_PKA_Move_Data(3, 4, 3, 2, 1);

    if (pkX == NULL) {
        if (id == ECP_SECP256R1) {
            //X2
            //PKA_CTREG(3, 5,8,bar_G_x);
            Sec_Eng_PKA_Write_Data(ECP_SECP256R1_REG_TYPE, 5, (uint32_t *)secp256r1_Gx, ECP_SECP256R1_SIZE / 4, 0);
            //Y2
            //PKA_CTREG(3, 6,8,bar_G_y);
            Sec_Eng_PKA_Write_Data(ECP_SECP256R1_REG_TYPE, 6, (uint32_t *)secp256r1_Gy, ECP_SECP256R1_SIZE / 4, 0);
        } else if (id == ECP_SECP256K1) {
            //X2
            Sec_Eng_PKA_Write_Data(ECP_SECP256R1_REG_TYPE, 5, (uint32_t *)secp256k1_Gx, ECP_SECP256R1_SIZE / 4, 0);
            //Y2
            Sec_Eng_PKA_Write_Data(ECP_SECP256R1_REG_TYPE, 6, (uint32_t *)secp256k1_Gy, ECP_SECP256R1_SIZE / 4, 0);
        }
    } else {
        /* chaneg peer's public key to mont domain*/
        //PUB_x
        //PKA_CTREG(3, 5,8,PUB_x);
        Sec_Eng_PKA_Write_Data(ECP_SECP256R1_REG_TYPE, 5, (uint32_t *)pkX, ECP_SECP256R1_SIZE / 4, 0);
        //bar_pub_x
        //PKA_GF2MONT(3, 5,3, 5);
        /* Change s to Mont domain,remember to clear temp register and index 0 is P256*/
        /* Clear register for ECP_SECP256R1_LT_REG_INDEX*/
        Sec_Eng_PKA_CREG(ECP_SECP256R1_REG_TYPE, 2 * ECP_SECP256R1_LT_REG_INDEX - 1, ECP_SECP256R1_SIZE / 4, 1);
        Sec_Eng_PKA_CREG(ECP_SECP256R1_REG_TYPE, 2 * ECP_SECP256R1_LT_REG_INDEX, ECP_SECP256R1_SIZE / 4, 1);
        Sec_Eng_PKA_GF2Mont(ECP_SECP256R1_REG_TYPE, 5, ECP_SECP256R1_REG_TYPE, 5, 256,
                            ECP_SECP256R1_LT_REG_TYPE, ECP_SECP256R1_LT_REG_INDEX, ECP_SECP256R1_REG_TYPE, 0);
#ifdef ECDSA_DBG
        Sec_Eng_PKA_Read_Data(ECP_SECP256R1_REG_TYPE, 5, (uint32_t *)pka_tmp, ECP_SECP256R1_SIZE / 4);
        printf("PK.x in Mont:\r\n");
        platform_dump(pka_tmp, ECP_SECP256R1_SIZE);
#endif

        //PUB_y
        //PKA_CTREG(3, 6,8,PUB_y);
        Sec_Eng_PKA_Write_Data(ECP_SECP256R1_REG_TYPE, 6, (uint32_t *)pkY, ECP_SECP256R1_SIZE / 4, 0);
        //bar_pub_y
        //PKA_GF2MONT(3, 6,3, 6);
        Sec_Eng_PKA_CREG(ECP_SECP256R1_REG_TYPE, 2 * ECP_SECP256R1_LT_REG_INDEX - 1, ECP_SECP256R1_SIZE / 4, 1);
        Sec_Eng_PKA_CREG(ECP_SECP256R1_REG_TYPE, 2 * ECP_SECP256R1_LT_REG_INDEX, ECP_SECP256R1_SIZE / 4, 1);
        Sec_Eng_PKA_GF2Mont(ECP_SECP256R1_REG_TYPE, 6, ECP_SECP256R1_REG_TYPE, 6, 256,
                            ECP_SECP256R1_LT_REG_TYPE, ECP_SECP256R1_LT_REG_INDEX, ECP_SECP256R1_REG_TYPE, 0);
#ifdef ECDSA_DBG
        Sec_Eng_PKA_Read_Data(ECP_SECP256R1_REG_TYPE, 6, (uint32_t *)pka_tmp, ECP_SECP256R1_SIZE / 4);
        printf("PK.y in Mont:\r\n");
        platform_dump(pka_tmp, ECP_SECP256R1_SIZE);
#endif
    }

    //Z2
    //PKA_CTREG(3, 7,8,bar_G_z);
    //PKA_MOVDAT(1,3, 7,3, 3);
    Sec_Eng_PKA_Move_Data(3, 7, 3, 3, 1);
    /* Clear temp register since it's used in point-mul*/
    Sec_Eng_PKA_CREG(ECP_SECP256R1_LT_REG_TYPE, 7, ECP_SECP256R1_SIZE / 4, 1);

    if (sec_ecdsa_verify_point_mul(id, private_key) != 0) {
        Sec_Eng_PKA_Reset(); /* do not leave key-derived values in the PKA */
        return -1;
    }
    //get bar_u1_x
    Sec_Eng_PKA_Read_Data(ECP_SECP256R1_REG_TYPE, 2, (uint32_t *)pRx, ECP_SECP256R1_SIZE / 4);
#ifdef ECDSA_DBG
    printf("bar_u1_x\r\n");
    platform_dump(pRx, ECP_SECP256R1_SIZE);
#endif
    Sec_Eng_PKA_Read_Data(ECP_SECP256R1_REG_TYPE, 3, (uint32_t *)pRy, ECP_SECP256R1_SIZE / 4);
#ifdef ECDSA_DBG
    printf("bar_u1_y\r\n");
    platform_dump(pRy, ECP_SECP256R1_SIZE);
#endif
#ifdef ECDSA_DBG
    Sec_Eng_PKA_Read_Data(ECP_SECP256R1_REG_TYPE, 4, (uint32_t *)pk_z, ECP_SECP256R1_SIZE / 4);
    printf("bar_u1_z\r\n");
    platform_dump(pk_z, ECP_SECP256R1_SIZE);
#endif

    //get R.x
    //R.z ^ -1
    Sec_Eng_PKA_MINV(ECP_SECP256R1_REG_TYPE, 5, ECP_SECP256R1_REG_TYPE, 4, ECP_SECP256R1_REG_TYPE, 0, 1);
    if (id == ECP_SECP256R1) {
        //inv_r
        //PKA_CTREG(3, 6,8,inv_r);
        Sec_Eng_PKA_Write_Data(ECP_SECP256R1_REG_TYPE, 6, (uint32_t *)secp256r1InvR_P, ECP_SECP256R1_SIZE / 4, 0);
    } else if (id == ECP_SECP256K1) {
        Sec_Eng_PKA_Write_Data(ECP_SECP256R1_REG_TYPE, 6, (uint32_t *)secp256k1InvR_P, ECP_SECP256R1_SIZE / 4, 0);
    }
    //R.z ^ -1
    Sec_Eng_PKA_CREG(ECP_SECP256R1_REG_TYPE, 2 * ECP_SECP256R1_LT_REG_INDEX - 1, ECP_SECP256R1_SIZE / 4, 1);
    Sec_Eng_PKA_CREG(ECP_SECP256R1_REG_TYPE, 2 * ECP_SECP256R1_LT_REG_INDEX, ECP_SECP256R1_SIZE / 4, 1);
    //PKA_MONT2GF(3, 5,3, 5,3, 6);
    Sec_Eng_PKA_Mont2GF(ECP_SECP256R1_REG_TYPE, 5, ECP_SECP256R1_REG_TYPE, 5, ECP_SECP256R1_REG_TYPE, 6,
                        ECP_SECP256R1_LT_REG_TYPE, ECP_SECP256R1_LT_REG_INDEX, ECP_SECP256R1_REG_TYPE, 0);

    //R.x (Montgomery to GF)
    //PKA_MONT2GF(3, 6,3, 2,3, 6);
    Sec_Eng_PKA_Mont2GF(ECP_SECP256R1_REG_TYPE, 6, ECP_SECP256R1_REG_TYPE, 2, ECP_SECP256R1_REG_TYPE, 6,
                        ECP_SECP256R1_LT_REG_TYPE, ECP_SECP256R1_LT_REG_INDEX, ECP_SECP256R1_REG_TYPE, 0);

    //R.x (GF to Affine domain)
    //PKA_MONT2GF(3, 2,3, 5,3, 6);
    Sec_Eng_PKA_Mont2GF(ECP_SECP256R1_REG_TYPE, 2, ECP_SECP256R1_REG_TYPE, 5, ECP_SECP256R1_REG_TYPE, 6,
                        ECP_SECP256R1_LT_REG_TYPE, ECP_SECP256R1_LT_REG_INDEX, ECP_SECP256R1_REG_TYPE, 0);
#ifdef ECDSA_DBG
    Sec_Eng_PKA_Read_Data(ECP_SECP256R1_REG_TYPE, 2, (uint32_t *)pRx, ECP_SECP256R1_SIZE / 4);
    printf("R.x=\r\n");
    platform_dump(pRx, ECP_SECP256R1_SIZE);
#endif
    /* Canonical coordinate in [0, p - 1]; register 0 still holds p. */
    Sec_Eng_PKA_MREM(ECP_SECP256R1_REG_TYPE, 2, ECP_SECP256R1_REG_TYPE, 2,
                     ECP_SECP256R1_REG_TYPE, 0, 1);
    Sec_Eng_PKA_Read_Data(ECP_SECP256R1_REG_TYPE, 2, (uint32_t *)pRx, ECP_SECP256R1_SIZE / 4);
#ifdef ECDSA_DBG
    printf("R.x%%p=\r\n");
    platform_dump(pRx, ECP_SECP256R1_SIZE);
#endif

    //get R.y
    //R.z ^ -1
    Sec_Eng_PKA_MINV(ECP_SECP256R1_REG_TYPE, 5, ECP_SECP256R1_REG_TYPE, 4, ECP_SECP256R1_REG_TYPE, 0, 1);
    //inv_r
    //PKA_CTREG(3, 6,8,inv_r);
    if (id == ECP_SECP256R1) {
        Sec_Eng_PKA_Write_Data(ECP_SECP256R1_REG_TYPE, 6, (uint32_t *)secp256r1InvR_P, ECP_SECP256R1_SIZE / 4, 0);
    } else if (id == ECP_SECP256K1) {
        Sec_Eng_PKA_Write_Data(ECP_SECP256R1_REG_TYPE, 6, (uint32_t *)secp256k1InvR_P, ECP_SECP256R1_SIZE / 4, 0);
    }
    //R.z ^ -1
    Sec_Eng_PKA_CREG(ECP_SECP256R1_REG_TYPE, 2 * ECP_SECP256R1_LT_REG_INDEX - 1, ECP_SECP256R1_SIZE / 4, 1);
    Sec_Eng_PKA_CREG(ECP_SECP256R1_REG_TYPE, 2 * ECP_SECP256R1_LT_REG_INDEX, ECP_SECP256R1_SIZE / 4, 1);
    //PKA_MONT2GF(3, 5,3, 5,3, 6);
    Sec_Eng_PKA_Mont2GF(ECP_SECP256R1_REG_TYPE, 5, ECP_SECP256R1_REG_TYPE, 5, ECP_SECP256R1_REG_TYPE, 6,
                        ECP_SECP256R1_LT_REG_TYPE, ECP_SECP256R1_LT_REG_INDEX, ECP_SECP256R1_REG_TYPE, 0);
    //R.x (Montgomery to GF)
    //PKA_MONT2GF(3, 6,3, 2,3, 6);
    Sec_Eng_PKA_Mont2GF(ECP_SECP256R1_REG_TYPE, 6, ECP_SECP256R1_REG_TYPE, 3, ECP_SECP256R1_REG_TYPE, 6,
                        ECP_SECP256R1_LT_REG_TYPE, ECP_SECP256R1_LT_REG_INDEX, ECP_SECP256R1_REG_TYPE, 0);

    //R.x (GF to Affine domain)
    //PKA_MONT2GF(3, 2,3, 5,3, 6);
    Sec_Eng_PKA_Mont2GF(ECP_SECP256R1_REG_TYPE, 3, ECP_SECP256R1_REG_TYPE, 5, ECP_SECP256R1_REG_TYPE, 6,
                        ECP_SECP256R1_LT_REG_TYPE, ECP_SECP256R1_LT_REG_INDEX, ECP_SECP256R1_REG_TYPE, 0);
#ifdef ECDSA_DBG
    Sec_Eng_PKA_Read_Data(ECP_SECP256R1_REG_TYPE, 3, (uint32_t *)pRy, ECP_SECP256R1_SIZE / 4);
    printf("R.y=\r\n");
    platform_dump(pRy, ECP_SECP256R1_SIZE);
#endif
    Sec_Eng_PKA_MREM(ECP_SECP256R1_REG_TYPE, 3, ECP_SECP256R1_REG_TYPE, 3,
                     ECP_SECP256R1_REG_TYPE, 0, 1);
    Sec_Eng_PKA_Read_Data(ECP_SECP256R1_REG_TYPE, 3, (uint32_t *)pRy, ECP_SECP256R1_SIZE / 4);
#ifdef ECDSA_DBG
    printf("R.y%%p=\r\n");
    platform_dump(pRy, ECP_SECP256R1_SIZE);
#endif
    return 0;
}

static int32_t sec_ecc_is_zero(uint8_t *a, uint32_t len)
{
    uint32_t i = 0;

    for (i = 0; i < len; i++) {
        if (a[i] != 0) {
            return 0;
        }
    }

    return 1;
}

static int32_t sec_ecc_cmp(uint8_t *a, uint8_t *b, uint32_t len)
{
    uint32_t i = 0, j = 0;

    for (i = 0; i < len; i++) {
        if (a[i] != 0) {
            break;
        }
    }

    for (j = 0; j < len; j++) {
        if (b[j] != 0) {
            break;
        }
    }

    if (i == len && j == len) {
        return (0);
    }

    if (i > j) {
        return (-1);
    }

    if (j > i) {
        return (1);
    }

    for (; i < len; i++) {
        if (a[i] > b[i]) {
            return (1);
        }

        if (a[i] < b[i]) {
            return (-1);
        }
    }

    return 0;
}

int sec_ecdsa_init(sec_ecdsa_handle_t *handle, sec_ecp_type id)
{
    Sec_Eng_PKA_Reset();
    Sec_Eng_PKA_BigEndian_Enable();
    Sec_Eng_Trng_Enable();

    handle->ecpId = id;

    return 0;
}

int sec_ecdsa_deinit(sec_ecdsa_handle_t *handle)
{
    Sec_Eng_PKA_Reset();

    return 0;
}

/* Public verification only. The generic add formula requires distinct finite
 * points; handle equal/opposite points before its U/V denominators collapse.
 * Coordinates are homogeneous (x=X/Z, y=Y/Z), all in Montgomery form.
 * Input P1=(2,3,4), P2=(5,6,7); result always P1. */
static void sec_ecdsa_verify_point_add(uint8_t id)
{
    uint8_t z1_zero, z2_zero, u_zero, v_zero;
    Sec_Eng_PKA_LCMP(&z1_zero, 3, 4, 3, 8); /* Z1 < 1 */
    Sec_Eng_PKA_LCMP(&z2_zero, 3, 7, 3, 8); /* Z2 < 1 */
    if (z1_zero) {
        sec_ecdsa_copy_x2_to_x1(id);
        return;
    }
    if (z2_zero) {
        return;
    }

    Sec_Eng_PKA_MMUL(3, 13, 3, 6, 3, 4, 3, 0, 0); /* Y2*Z1 */
    Sec_Eng_PKA_MMUL(3, 14, 3, 3, 3, 7, 3, 0, 0); /* Y1*Z2 */
    Sec_Eng_PKA_MMUL(3, 15, 3, 5, 3, 4, 3, 0, 0); /* X2*Z1 */
    Sec_Eng_PKA_MMUL(3, 16, 3, 2, 3, 7, 3, 0, 0); /* X1*Z2 */
    Sec_Eng_PKA_MSUB(3, 13, 3, 13, 3, 14, 3, 0, 0);
    Sec_Eng_PKA_MSUB(3, 15, 3, 15, 3, 16, 3, 0, 1);
    Sec_Eng_PKA_LCMP(&u_zero, 3, 13, 3, 8);
    Sec_Eng_PKA_LCMP(&v_zero, 3, 15, 3, 8);
    if (v_zero) {
        if (u_zero) {
            (void)sec_ecdsa_point_double(id); /* 2*P2, result P2 */
            sec_ecdsa_copy_x2_to_x1(id);
        } else {
            /* P + (-P) = infinity; canonical Montgomery (0,1,0). */
            Sec_Eng_PKA_CREG(3, 2, 8, 0);
            Sec_Eng_PKA_Write_Data(3, 3, (const uint32_t *)secp256r1_Zeroy, 8, 0);
            Sec_Eng_PKA_CREG(3, 4, 8, 1);
        }
        return;
    }
    sec_ecdsa_point_add(id);
}

/**
 * @brief Shamir's trick: compute u1*G + u2*Q in a single MSB-first loop
 *
 * @param id        curve ID (ECP_SECP256R1)
 * @param u1        8-word big-endian scalar
 * @param u2        8-word big-endian scalar
 * @param pub_x_bar public key Q.x in Montgomery form
 * @param pub_y_bar public key Q.y in Montgomery form
 * @return 0 on success, result point in P1(2,3,4)
 *
 * @note Precomputes table {G, Q, G+Q} and uses a software flag to track
 *       identity accumulator (PKA point_double turns identity into (0,0,0)
 *       which is not recognized by point_add_inf_check).
 */
static int sec_ecdsa_verify_shamir(uint8_t id,
                                   const uint32_t *u1, const uint32_t *u2,
                                   const uint32_t *pub_x_bar, const uint32_t *pub_y_bar)
{
    uint32_t tbl_x[3][8];
    uint32_t tbl_y[3][8];
    uint32_t tbl_z[3][8];
    const uint8_t *u1p = (const uint8_t *)u1;
    const uint8_t *u2p = (const uint8_t *)u2;
    uint32_t i, j, start;
    uint32_t acc_is_inf = 1;
    uint8_t b1, b2, idx;
    uint8_t sum_is_inf;

    /* table[0] = G (Montgomery homogeneous coordinates) */
    memcpy(tbl_x[0], secp256r1_Gx, 32);
    memcpy(tbl_y[0], secp256r1_Gy, 32);
    memcpy(tbl_z[0], secp256r1_Zeroy, 32); /* BAR(1) = R mod P */

    /* table[1] = Q (already in Montgomery) */
    memcpy(tbl_x[1], pub_x_bar, 32);
    memcpy(tbl_y[1], pub_y_bar, 32);
    memcpy(tbl_z[1], secp256r1_Zeroy, 32); /* BAR(1) */

    /* table[2] = G + Q: load G into P1, Q into P2, add */
    Sec_Eng_PKA_Write_Data(ECP_SECP256R1_REG_TYPE, 2, tbl_x[0], ECP_SECP256R1_SIZE / 4, 0);
    Sec_Eng_PKA_Write_Data(ECP_SECP256R1_REG_TYPE, 3, tbl_y[0], ECP_SECP256R1_SIZE / 4, 0);
    Sec_Eng_PKA_Write_Data(ECP_SECP256R1_REG_TYPE, 4, tbl_z[0], ECP_SECP256R1_SIZE / 4, 0);
    Sec_Eng_PKA_Write_Data(ECP_SECP256R1_REG_TYPE, 5, tbl_x[1], ECP_SECP256R1_SIZE / 4, 0);
    Sec_Eng_PKA_Write_Data(ECP_SECP256R1_REG_TYPE, 6, tbl_y[1], ECP_SECP256R1_SIZE / 4, 0);
    Sec_Eng_PKA_Write_Data(ECP_SECP256R1_REG_TYPE, 7, tbl_z[1], ECP_SECP256R1_SIZE / 4, 0);
    sec_ecdsa_verify_point_add(id);
    Sec_Eng_PKA_Read_Data(ECP_SECP256R1_REG_TYPE, 2, tbl_x[2], ECP_SECP256R1_SIZE / 4);
    Sec_Eng_PKA_Read_Data(ECP_SECP256R1_REG_TYPE, 3, tbl_y[2], ECP_SECP256R1_SIZE / 4);
    Sec_Eng_PKA_Read_Data(ECP_SECP256R1_REG_TYPE, 4, tbl_z[2], ECP_SECP256R1_SIZE / 4);

    Sec_Eng_PKA_LCMP(&sum_is_inf, 3, 4, 3, 8);

    /* Skip leading zero bytes where both u1 and u2 are zero */
    start = 0;
    while (start < 31 && u1p[start] == 0 && u2p[start] == 0) {
        start++;
    }

    /* MSB-first double-and-add loop */
    for (i = start; i < 32; i++) {
        for (j = 8; j > 0; j--) {
            if (!acc_is_inf) {
                sec_ecdsa_point_double(id);
            }

            b1 = (u1p[i] >> (j - 1)) & 1;
            b2 = (u2p[i] >> (j - 1)) & 1;
            idx = b1 | (b2 << 1);

            if (idx != 0) {
                idx--; /* 0-indexed: 0=G, 1=Q, 2=G+Q */
                if (idx == 2 && sum_is_inf) {
                    continue; /* Adding the identity does not change ACC. */
                }
                if (acc_is_inf) {
                    /* First non-zero: load table point as ACC into P2 */
                    Sec_Eng_PKA_Write_Data(ECP_SECP256R1_REG_TYPE, 5, tbl_x[idx], ECP_SECP256R1_SIZE / 4, 0);
                    Sec_Eng_PKA_Write_Data(ECP_SECP256R1_REG_TYPE, 6, tbl_y[idx], ECP_SECP256R1_SIZE / 4, 0);
                    Sec_Eng_PKA_Write_Data(ECP_SECP256R1_REG_TYPE, 7, tbl_z[idx], ECP_SECP256R1_SIZE / 4, 0);
                    acc_is_inf = 0;
                } else {
                    /* ACC (P2) -> P1, load table into P2, add, result P1 -> P2 */
                    sec_ecdsa_copy_x2_to_x1(id);
                    Sec_Eng_PKA_Write_Data(ECP_SECP256R1_REG_TYPE, 5, tbl_x[idx], ECP_SECP256R1_SIZE / 4, 0);
                    Sec_Eng_PKA_Write_Data(ECP_SECP256R1_REG_TYPE, 6, tbl_y[idx], ECP_SECP256R1_SIZE / 4, 0);
                    Sec_Eng_PKA_Write_Data(ECP_SECP256R1_REG_TYPE, 7, tbl_z[idx], ECP_SECP256R1_SIZE / 4, 0);
                    sec_ecdsa_verify_point_add(id);
                    /* Move result P1(2,3,4) -> P2(5,6,7) */
                    Sec_Eng_PKA_Move_Data(3, 5, 3, 2, 0);
                    Sec_Eng_PKA_Move_Data(3, 6, 3, 3, 0);
                    Sec_Eng_PKA_Move_Data(3, 7, 3, 4, 1);
                    uint8_t z_zero;
                    Sec_Eng_PKA_LCMP(&z_zero, 3, 7, 3, 8);
                    acc_is_inf = z_zero;
                }
            }
        }
    }

    if (acc_is_inf) {
        return -1; /* ECDSA must reject R=infinity before inversion. */
    }

    /* Move final ACC from P2(5,6,7) to P1(2,3,4) */
    sec_ecdsa_copy_x2_to_x1(id);

    return 0;
}

int sec_ecdsa_verify(sec_ecdsa_handle_t *handle, const uint32_t *hash, uint32_t hashLenInWord, const uint32_t *r, const uint32_t *s)
{
    uint32_t pub_x_bar[8];
    uint32_t pub_y_bar[8];
    uint32_t pka_u1[8] = { 0 };
    uint32_t pka_u2[8] = { 0 };
    uint32_t i = 0;

    /* Pointer check */
    if (handle == NULL || handle->ecpId != ECP_SECP256R1 || hashLenInWord != 8 ||
        hash == NULL || handle->publicKeyx == NULL || handle->publicKeyy == NULL || r == NULL || s == NULL) {
        return -1;
    }

    Sec_Eng_PKA_Reset();
    Sec_Eng_PKA_BigEndian_Enable();

    /*Step 0: make sure r and s are in range 1..n-1*/

    /* r and s should not be 0*/
    Sec_Eng_PKA_Write_Data(ECP_SECP256R1_REG_TYPE, ECP_SECP256R1_S_REG_INDEX, (uint32_t *)r, ECP_SECP256R1_SIZE / 4, 0);
    Sec_Eng_PKA_Write_Data(ECP_SECP256R1_REG_TYPE, 8, (uint32_t *)secp256r1_1, ECP_SECP256R1_SIZE / 4, 0);
    //cout = 1 if r = 0
    Sec_Eng_PKA_LCMP((uint8_t *)&i, ECP_SECP256R1_REG_TYPE, ECP_SECP256R1_S_REG_INDEX, ECP_SECP256R1_REG_TYPE, 8); //s0 < s1 => cout = 1

    if (i == 1) {
        return -1;
    }

    Sec_Eng_PKA_Write_Data(ECP_SECP256R1_REG_TYPE, ECP_SECP256R1_S_REG_INDEX, (uint32_t *)s, ECP_SECP256R1_SIZE / 4, 0);
    //cout = 1 if r = 0
    Sec_Eng_PKA_LCMP((uint8_t *)&i, ECP_SECP256R1_REG_TYPE, ECP_SECP256R1_S_REG_INDEX, ECP_SECP256R1_REG_TYPE, 8); //s0 < s1 => cout = 1

    if (i == 1) {
        return -1;
    }

    sec_ecc_basic_parameter_init(handle->ecpId);

    /* r and s should not be 0*/
    Sec_Eng_PKA_Write_Data(ECP_SECP256R1_REG_TYPE, ECP_SECP256R1_S_REG_INDEX, (uint32_t *)r, ECP_SECP256R1_SIZE / 4, 0);
    //cout = 1 if r < N
    Sec_Eng_PKA_LCMP((uint8_t *)&i, ECP_SECP256R1_REG_TYPE, ECP_SECP256R1_S_REG_INDEX, ECP_SECP256R1_REG_TYPE, ECP_SECP256R1_N_REG_INDEX);

    if (i != 1) {
        return -1;
    }

    Sec_Eng_PKA_Write_Data(ECP_SECP256R1_REG_TYPE, ECP_SECP256R1_S_REG_INDEX, (uint32_t *)s, ECP_SECP256R1_SIZE / 4, 0);
    //cout = 1 if r < N
    Sec_Eng_PKA_LCMP((uint8_t *)&i, ECP_SECP256R1_REG_TYPE, ECP_SECP256R1_S_REG_INDEX, ECP_SECP256R1_REG_TYPE, ECP_SECP256R1_N_REG_INDEX);

    if (i != 1) {
        return -1;
    }

    /* u1 = e / s mod n, u2 = r / s mod n
     * R = u1 G + u2 Q*/

    /* Step1: Get S^-1*/
    Sec_Eng_PKA_Write_Data(ECP_SECP256R1_REG_TYPE, ECP_SECP256R1_S_REG_INDEX, (uint32_t *)s, ECP_SECP256R1_SIZE / 4, 0);
    /* Change s to Mont domain */
    /* Clear register for ECP_SECP256R1_LT_REG_INDEX*/
    Sec_Eng_PKA_CREG(ECP_SECP256R1_REG_TYPE, 2 * ECP_SECP256R1_LT_REG_INDEX - 1, ECP_SECP256R1_SIZE / 4, 1);
    Sec_Eng_PKA_CREG(ECP_SECP256R1_REG_TYPE, 2 * ECP_SECP256R1_LT_REG_INDEX, ECP_SECP256R1_SIZE / 4, 1);
    Sec_Eng_PKA_GF2Mont(ECP_SECP256R1_REG_TYPE, ECP_SECP256R1_S_REG_INDEX, ECP_SECP256R1_REG_TYPE, ECP_SECP256R1_S_REG_INDEX, 256,
                        ECP_SECP256R1_LT_REG_TYPE, ECP_SECP256R1_LT_REG_INDEX, ECP_SECP256R1_REG_TYPE, ECP_SECP256R1_N_REG_INDEX);
#ifdef ECDSA_DBG
    Sec_Eng_PKA_Read_Data(ECP_SECP256R1_REG_TYPE, ECP_SECP256R1_S_REG_INDEX, (uint32_t *)pka_tmp, ECP_SECP256R1_SIZE / 4);
    printf("GF2Mont Result of s:\r\n");
    platform_dump(pka_tmp, ECP_SECP256R1_SIZE);
#endif

    /* Get S^-1 in Mont domain */
    Sec_Eng_PKA_MINV(ECP_SECP256R1_REG_TYPE, ECP_SECP256R1_BAR_S_REG_INDEX, ECP_SECP256R1_REG_TYPE, ECP_SECP256R1_S_REG_INDEX,
                     ECP_SECP256R1_REG_TYPE, ECP_SECP256R1_N_REG_INDEX, 1);
#ifdef ECDSA_DBG
    Sec_Eng_PKA_Read_Data(ECP_SECP256R1_REG_TYPE, ECP_SECP256R1_BAR_S_REG_INDEX, (uint32_t *)pka_tmp, ECP_SECP256R1_SIZE / 4);
    printf("s^-1 in Mont:\r\n");
    platform_dump(pka_tmp, ECP_SECP256R1_SIZE);
#endif

    /* Change S^-1 into GF domain,now  ECP_SECP256R1_S_REG_INDEX store s^-1*/
    /* Clear register for ECP_SECP256R1_LT_REG_INDEX*/
    Sec_Eng_PKA_Mont2GF(ECP_SECP256R1_REG_TYPE, ECP_SECP256R1_S_REG_INDEX, ECP_SECP256R1_REG_TYPE, ECP_SECP256R1_BAR_S_REG_INDEX, ECP_SECP256R1_REG_TYPE, ECP_SECP256R1_INVR_N_REG_INDEX,
                        ECP_SECP256R1_LT_REG_TYPE, ECP_SECP256R1_LT_REG_INDEX, ECP_SECP256R1_REG_TYPE, ECP_SECP256R1_N_REG_INDEX);
#ifdef ECDSA_DBG
    Sec_Eng_PKA_Read_Data(ECP_SECP256R1_REG_TYPE, ECP_SECP256R1_S_REG_INDEX, (uint32_t *)pka_tmp, ECP_SECP256R1_SIZE / 4);
    printf("S^-1:\r\n");
    platform_dump(pka_tmp, ECP_SECP256R1_SIZE);
#endif

    /* Step2: Get u1*/
    //u1=hash(e)*s^-1;
    Sec_Eng_PKA_Write_Data(ECP_SECP256R1_REG_TYPE, ECP_SECP256R1_HASH_REG_INDEX, (uint32_t *)hash, ECP_SECP256R1_SIZE / 4, 0);
    Sec_Eng_PKA_LMUL(ECP_SECP256R1_LT_REG_TYPE, ECP_SECP256R1_LT_REG_INDEX, ECP_SECP256R1_REG_TYPE, ECP_SECP256R1_HASH_REG_INDEX,
                     ECP_SECP256R1_REG_TYPE, ECP_SECP256R1_S_REG_INDEX, 0);
    Sec_Eng_PKA_MREM(ECP_SECP256R1_REG_TYPE, ECP_SECP256R1_U1_REG_INDEX, ECP_SECP256R1_LT_REG_TYPE, ECP_SECP256R1_LT_REG_INDEX,
                     ECP_SECP256R1_REG_TYPE, ECP_SECP256R1_N_REG_INDEX, 1);
    Sec_Eng_PKA_Read_Data(ECP_SECP256R1_REG_TYPE, ECP_SECP256R1_U1_REG_INDEX, (uint32_t *)pka_u1, ECP_SECP256R1_SIZE / 4);
#ifdef ECDSA_DBG
    printf("u1:\r\n");
    platform_dump(pka_u1, ECP_SECP256R1_SIZE);
#endif

    /* Step3: Get u2*/
    //u2=r*s^-1;
    // use hash and u1 temp register
    Sec_Eng_PKA_Write_Data(ECP_SECP256R1_REG_TYPE, ECP_SECP256R1_HASH_REG_INDEX, (uint32_t *)r, ECP_SECP256R1_SIZE / 4, 0);
    Sec_Eng_PKA_LMUL(ECP_SECP256R1_LT_REG_TYPE, ECP_SECP256R1_LT_REG_INDEX, ECP_SECP256R1_REG_TYPE, ECP_SECP256R1_HASH_REG_INDEX,
                     ECP_SECP256R1_REG_TYPE, ECP_SECP256R1_S_REG_INDEX, 0);
    Sec_Eng_PKA_MREM(ECP_SECP256R1_REG_TYPE, ECP_SECP256R1_U1_REG_INDEX, ECP_SECP256R1_LT_REG_TYPE, ECP_SECP256R1_LT_REG_INDEX,
                     ECP_SECP256R1_REG_TYPE, ECP_SECP256R1_N_REG_INDEX, 1);
    Sec_Eng_PKA_Read_Data(ECP_SECP256R1_REG_TYPE, ECP_SECP256R1_U1_REG_INDEX, (uint32_t *)pka_u2, ECP_SECP256R1_SIZE / 4);
#ifdef ECDSA_DBG
    printf("u2:\r\n");
    platform_dump(pka_u2, ECP_SECP256R1_SIZE);
#endif

    /* Step4: Shamir's trick - compute R = u1*G + u2*Q in one pass */
    Sec_Eng_PKA_CREG(ECP_SECP256R1_LT_REG_TYPE, 7, ECP_SECP256R1_SIZE / 4, 1);
    sec_ecc_point_mul_init(handle->ecpId);

    /* Convert Q public key to Montgomery form */
    Sec_Eng_PKA_Write_Data(ECP_SECP256R1_REG_TYPE, 5, (uint32_t *)handle->publicKeyx, ECP_SECP256R1_SIZE / 4, 0);
    Sec_Eng_PKA_CREG(ECP_SECP256R1_REG_TYPE, 2 * ECP_SECP256R1_LT_REG_INDEX - 1, ECP_SECP256R1_SIZE / 4, 1);
    Sec_Eng_PKA_CREG(ECP_SECP256R1_REG_TYPE, 2 * ECP_SECP256R1_LT_REG_INDEX, ECP_SECP256R1_SIZE / 4, 1);
    Sec_Eng_PKA_GF2Mont(ECP_SECP256R1_REG_TYPE, 5, ECP_SECP256R1_REG_TYPE, 5, 256,
                        ECP_SECP256R1_LT_REG_TYPE, ECP_SECP256R1_LT_REG_INDEX, ECP_SECP256R1_REG_TYPE, 0);
    Sec_Eng_PKA_Read_Data(ECP_SECP256R1_REG_TYPE, 5, pub_x_bar, ECP_SECP256R1_SIZE / 4);

    Sec_Eng_PKA_Write_Data(ECP_SECP256R1_REG_TYPE, 6, (uint32_t *)handle->publicKeyy, ECP_SECP256R1_SIZE / 4, 0);
    Sec_Eng_PKA_CREG(ECP_SECP256R1_REG_TYPE, 2 * ECP_SECP256R1_LT_REG_INDEX - 1, ECP_SECP256R1_SIZE / 4, 1);
    Sec_Eng_PKA_CREG(ECP_SECP256R1_REG_TYPE, 2 * ECP_SECP256R1_LT_REG_INDEX, ECP_SECP256R1_SIZE / 4, 1);
    Sec_Eng_PKA_GF2Mont(ECP_SECP256R1_REG_TYPE, 6, ECP_SECP256R1_REG_TYPE, 6, 256,
                        ECP_SECP256R1_LT_REG_TYPE, ECP_SECP256R1_LT_REG_INDEX, ECP_SECP256R1_REG_TYPE, 0);
    Sec_Eng_PKA_Read_Data(ECP_SECP256R1_REG_TYPE, 6, pub_y_bar, ECP_SECP256R1_SIZE / 4);

    /* Clear LT register upper half (dirtied by GF2Mont) before point operations */
    Sec_Eng_PKA_CREG(ECP_SECP256R1_LT_REG_TYPE, 7, ECP_SECP256R1_SIZE / 4, 1);

    if (sec_ecdsa_verify_shamir(handle->ecpId, pka_u1, pka_u2, pub_x_bar, pub_y_bar) != 0) {
        return -1;
    }

    /* Step6 Get R.x(R=u1G+u2P)*/
    //R.z ^ -1
    //PKA_MINV(0,3, 5,3, 4,3, 0);
    Sec_Eng_PKA_MINV(ECP_SECP256R1_REG_TYPE, 5, ECP_SECP256R1_REG_TYPE, 4, ECP_SECP256R1_REG_TYPE, 0, 1);
    //inv_r
    //PKA_CTREG(3, 6,8,inv_r);
    Sec_Eng_PKA_Write_Data(ECP_SECP256R1_REG_TYPE, 6, (uint32_t *)secp256r1InvR_P, ECP_SECP256R1_SIZE / 4, 0);
    //R.z ^ -1
    Sec_Eng_PKA_CREG(ECP_SECP256R1_REG_TYPE, 2 * ECP_SECP256R1_LT_REG_INDEX - 1, ECP_SECP256R1_SIZE / 4, 1);
    Sec_Eng_PKA_CREG(ECP_SECP256R1_REG_TYPE, 2 * ECP_SECP256R1_LT_REG_INDEX, ECP_SECP256R1_SIZE / 4, 1);
    //PKA_MONT2GF(3, 5,3, 5,3, 6);
    Sec_Eng_PKA_Mont2GF(ECP_SECP256R1_REG_TYPE, 5, ECP_SECP256R1_REG_TYPE, 5, ECP_SECP256R1_REG_TYPE, 6,
                        ECP_SECP256R1_LT_REG_TYPE, ECP_SECP256R1_LT_REG_INDEX, ECP_SECP256R1_REG_TYPE, 0);

    //R.x (Montgomery to GF)
    //PKA_MONT2GF(3, 6,3, 2,3, 6);
    Sec_Eng_PKA_Mont2GF(ECP_SECP256R1_REG_TYPE, 6, ECP_SECP256R1_REG_TYPE, 2, ECP_SECP256R1_REG_TYPE, 6,
                        ECP_SECP256R1_LT_REG_TYPE, ECP_SECP256R1_LT_REG_INDEX, ECP_SECP256R1_REG_TYPE, 0);

    //R.x (GF to Affine domain)
    //PKA_MONT2GF(3, 2,3, 5,3, 6);
    Sec_Eng_PKA_Mont2GF(ECP_SECP256R1_REG_TYPE, 2, ECP_SECP256R1_REG_TYPE, 5, ECP_SECP256R1_REG_TYPE, 6,
                        ECP_SECP256R1_LT_REG_TYPE, ECP_SECP256R1_LT_REG_INDEX, ECP_SECP256R1_REG_TYPE, 0);
    /* ECDSA compares affine R.x modulo group order N, not field P. */
    Sec_Eng_PKA_Write_Data(3, 5, (const uint32_t *)secp256r1N, 8, 0);
    Sec_Eng_PKA_MREM(3, 2, 3, 2, 3, 5, 1);
    Sec_Eng_PKA_Read_Data(ECP_SECP256R1_REG_TYPE, 2, (uint32_t *)pub_x_bar, ECP_SECP256R1_SIZE / 4);
#ifdef ECDSA_DBG
    printf("R.x=\r\n");
    platform_dump(pub_x_bar, ECP_SECP256R1_SIZE);
#endif

    /* Step7 check R.x=r*/
    /* Check Result */
    for (i = 0; i < 8; i++) {
        if (pub_x_bar[i] != r[i]) {
            return -1;
        }
    }

#ifdef ECDSA_DBG
    printf("Verify success\r\n");
#endif
    return 0;
}

/* Clear secret material; the volatile store is not optimised away. */
static void sec_ecc_wipe(void *buf, uint32_t len)
{
    volatile uint8_t *p = (volatile uint8_t *)buf;

    while (len--) {
        *p++ = 0;
    }
}

/* Draw a scalar in [1, n - 1] of curve id from the TRNG. */
static int sec_ecc_get_scalar(uint8_t id, uint32_t *k)
{
    uint32_t maxTry = 100;

    while (maxTry--) {
        if (sec_ecc_get_random_value(k, (uint32_t *)sec_ecc_order(id), 32) != 0) {
            return -1;
        }

        if (!sec_ecc_is_zero((uint8_t *)k, 32)) {
            return 0;
        }
    }

    return -1;
}

int sec_ecdsa_sign(sec_ecdsa_handle_t *handle, const uint32_t *random_k, const uint32_t *hash, uint32_t hashLenInWord, uint32_t *r, uint32_t *s)
{
    uint32_t k[8];
    uint32_t e[8] = { 0 };
    uint32_t Rx[8];
    uint32_t Ry[8];
    uint32_t KInvert[8];
    uint32_t maxTry1 = 100;
    const uint8_t *order;
    int ret = -1;

    /* Pointer check */
    if (handle == NULL || handle->ecpId >= ECP_TYPE_MAX || handle->privateKey == NULL ||
        hash == NULL || hashLenInWord == 0 || r == NULL || s == NULL) {
        return -1;
    }

    if (!sec_ecc_scalar_in_range(handle->ecpId, handle->privateKey) ||
        (random_k != NULL && !sec_ecc_scalar_in_range(handle->ecpId, random_k))) {
        return -1;
    }

    order = sec_ecc_order(handle->ecpId);

    /* e from the digest (SEC 1, 4.1.3 step 5): a digest shorter than the
     * 256-bit order is the low-order end of e, a longer one keeps its
     * leading 256 bits. */
    if (hashLenInWord >= 8) {
        memcpy(e, hash, 32);
    } else {
        memcpy(e + (8 - hashLenInWord), hash, hashLenInWord * 4);
    }

    Sec_Eng_PKA_Reset();
    Sec_Eng_PKA_BigEndian_Enable();
    Sec_Eng_Trng_Enable();

    while (maxTry1--) {
        /* step 1 ,get random k*/
        if (random_k == NULL) {
            if (sec_ecc_get_scalar(handle->ecpId, k) != 0) {
                goto out;
            }
        } else {
            memcpy(k, random_k, 32);
        }

#ifdef ECDSA_DBG
        printf("Random k:\r\n");
        platform_dump(k, ECP_SECP256R1_SIZE);
#endif

        /*step 2, calc R=kG*/
        if (sec_ecdsa_get_public_key(handle, k, Rx, Ry) != 0) {
            goto out;
        }

        /* r = R.x mod n; R.x < p < 2n on both curves */
        sec_ecc_reduce_once(Rx, order);

        if (sec_ecc_is_zero((uint8_t *)Rx, 32)) {
            if (random_k != NULL) {
                goto out; /* the same k gives the same r again */
            }
            continue;
        }

        memcpy(r, Rx, 32);
#ifdef ECDSA_DBG
        printf("r:\r\n");
        platform_dump(r, ECP_SECP256R1_SIZE);
#endif
        sec_ecc_basic_parameter_init(handle->ecpId);
        /* step 3,get k^-1*/
        Sec_Eng_PKA_Write_Data(ECP_SECP256R1_REG_TYPE, 5, (uint32_t *)k, ECP_SECP256R1_SIZE / 4, 0);
        Sec_Eng_PKA_Write_Data(ECP_SECP256R1_REG_TYPE, ECP_SECP256R1_N_REG_INDEX, (const uint32_t *)order, ECP_SECP256R1_SIZE / 4, 0);
        /* Change k to Mont domain */
        /* Clear register for ECP_SECP256R1_LT_REG_INDEX*/
        Sec_Eng_PKA_CREG(ECP_SECP256R1_REG_TYPE, 2 * ECP_SECP256R1_LT_REG_INDEX - 1, ECP_SECP256R1_SIZE / 4, 1);
        Sec_Eng_PKA_CREG(ECP_SECP256R1_REG_TYPE, 2 * ECP_SECP256R1_LT_REG_INDEX, ECP_SECP256R1_SIZE / 4, 1);
        Sec_Eng_PKA_GF2Mont(ECP_SECP256R1_REG_TYPE, 5, ECP_SECP256R1_REG_TYPE, 5, 256,
                            ECP_SECP256R1_LT_REG_TYPE, ECP_SECP256R1_LT_REG_INDEX, ECP_SECP256R1_REG_TYPE, ECP_SECP256R1_N_REG_INDEX);
#ifdef ECDSA_DBG
        Sec_Eng_PKA_Read_Data(ECP_SECP256R1_REG_TYPE, 5, (uint32_t *)pka_tmp, ECP_SECP256R1_SIZE / 4);
        printf("GF2Mont Result of k:\r\n");
        platform_dump(pka_tmp, ECP_SECP256R1_SIZE);
#endif

        /* Get k^-1 in Mont domain */
        Sec_Eng_PKA_MINV(ECP_SECP256R1_REG_TYPE, 6, ECP_SECP256R1_REG_TYPE, 5,
                         ECP_SECP256R1_REG_TYPE, ECP_SECP256R1_N_REG_INDEX, 1);
#ifdef ECDSA_DBG
        Sec_Eng_PKA_Read_Data(ECP_SECP256R1_REG_TYPE, 6, (uint32_t *)KInvert, ECP_SECP256R1_SIZE / 4);
        printf("k^-1 in Mont:\r\n");
        platform_dump(KInvert, ECP_SECP256R1_SIZE);
#endif

        /* Change k^-1 into GF domain,now  ECP_SECP256R1_S_REG_INDEX store k^-1*/
        /* Clear register for ECP_SECP256R1_LT_REG_INDEX*/
        Sec_Eng_PKA_Mont2GF(ECP_SECP256R1_REG_TYPE, 5, ECP_SECP256R1_REG_TYPE, 6, ECP_SECP256R1_REG_TYPE, ECP_SECP256R1_INVR_N_REG_INDEX,
                            ECP_SECP256R1_LT_REG_TYPE, ECP_SECP256R1_LT_REG_INDEX, ECP_SECP256R1_REG_TYPE, ECP_SECP256R1_N_REG_INDEX);
        Sec_Eng_PKA_Read_Data(ECP_SECP256R1_REG_TYPE, 5, (uint32_t *)KInvert, ECP_SECP256R1_SIZE / 4);
#ifdef ECDSA_DBG
        printf("k^-1:\r\n");
        platform_dump(KInvert, ECP_SECP256R1_SIZE);
#endif

        /* Step 4,r*d     ((e + r * d) / k) */
        Sec_Eng_PKA_Write_Data(ECP_SECP256R1_REG_TYPE, 4, (uint32_t *)handle->privateKey, ECP_SECP256R1_SIZE / 4, 0);
        Sec_Eng_PKA_Write_Data(ECP_SECP256R1_REG_TYPE, 5, (uint32_t *)r, ECP_SECP256R1_SIZE / 4, 0);
        Sec_Eng_PKA_LMUL(ECP_SECP256R1_SLT_REG_TYPE, ECP_SECP256R1_SLT_REG_INDEX, ECP_SECP256R1_REG_TYPE, 4,
                         ECP_SECP256R1_REG_TYPE, 5, 1);
#ifdef ECDSA_DBG
        Sec_Eng_PKA_Read_Data(ECP_SECP256R1_SLT_REG_TYPE, ECP_SECP256R1_SLT_REG_INDEX, (uint32_t *)pka_tmp, ECP_SECP256R1_SIZE / 2);
        printf("r*d:\r\n");
        platform_dump(pka_tmp, ECP_SECP256R1_SIZE * 2);
#endif

        /* Step 5,e+r*d   ((e + r * d) / k) */
        Sec_Eng_PKA_Write_Data(ECP_SECP256R1_REG_TYPE, 5, e, ECP_SECP256R1_SIZE / 4, 0);
        Sec_Eng_PKA_LADD(ECP_SECP256R1_SLT_REG_TYPE, ECP_SECP256R1_SLT_REG_INDEX, ECP_SECP256R1_SLT_REG_TYPE, ECP_SECP256R1_SLT_REG_INDEX,
                         ECP_SECP256R1_REG_TYPE, 5, 1);
#ifdef ECDSA_DBG
        Sec_Eng_PKA_Read_Data(ECP_SECP256R1_SLT_REG_TYPE, ECP_SECP256R1_SLT_REG_INDEX, (uint32_t *)pka_tmp, ECP_SECP256R1_SIZE / 2);
        printf("e+r*d:\r\n");
        platform_dump(pka_tmp, ECP_SECP256R1_SIZE * 2);
#endif

        /* Step 6,(e+r*d)*k^-1   ((e + r * d) / k) */
        Sec_Eng_PKA_Write_Data(ECP_SECP256R1_REG_TYPE, 5, (uint32_t *)KInvert, ECP_SECP256R1_SIZE / 4, 0);
        Sec_Eng_PKA_LMUL(ECP_SECP256R1_SLT_REG_TYPE, ECP_SECP256R1_SLT_REG_INDEX, ECP_SECP256R1_SLT_REG_TYPE, ECP_SECP256R1_SLT_REG_INDEX,
                         ECP_SECP256R1_REG_TYPE, 5, 1);
#ifdef ECDSA_DBG
        Sec_Eng_PKA_Read_Data(ECP_SECP256R1_SLT_REG_TYPE, ECP_SECP256R1_SLT_REG_INDEX, (uint32_t *)pka_tmp, ECP_SECP256R1_SIZE / 2);
        printf("(e+r*d)*k^-1:\r\n");
        platform_dump(pka_tmp, ECP_SECP256R1_SIZE * 2);
#endif
        /*N write only this time,add following operation will not change this register*/
        Sec_Eng_PKA_Write_Data(ECP_SECP256R1_REG_TYPE, ECP_SECP256R1_N_REG_INDEX, (const uint32_t *)order, ECP_SECP256R1_SIZE / 4, 0);
        Sec_Eng_PKA_MREM(ECP_SECP256R1_REG_TYPE, 4, ECP_SECP256R1_SLT_REG_TYPE, ECP_SECP256R1_SLT_REG_INDEX,
                         ECP_SECP256R1_REG_TYPE, ECP_SECP256R1_N_REG_INDEX, 1);
        Sec_Eng_PKA_Read_Data(ECP_SECP256R1_REG_TYPE, 4, (uint32_t *)s, ECP_SECP256R1_SIZE / 4);
#ifdef ECDSA_DBG
        printf("s:\r\n");
        platform_dump(s, ECP_SECP256R1_SIZE);
#endif

        /* Check s zero*/
        if (sec_ecc_is_zero((uint8_t *)s, 32)) {
            if (random_k != NULL) {
                goto out;
            }
            continue;
        }

        ret = 0;
        break;
    }

out:
    /* k and k^-1 reveal the private key together with (r, s) */
    sec_ecc_wipe(k, sizeof(k));
    sec_ecc_wipe(KInvert, sizeof(KInvert));
    sec_ecc_wipe(e, sizeof(e));
    return ret;
}

int sec_ecdsa_get_private_key(sec_ecdsa_handle_t *handle, uint32_t *private_key)
{
    /* A NULL handle keeps the old behaviour of a P-256 key. */
    uint8_t id = (handle != NULL) ? handle->ecpId : ECP_SECP256R1;

    if (private_key == NULL || id >= ECP_TYPE_MAX) {
        return -1;
    }

    return sec_ecc_get_scalar(id, private_key);
}

int sec_ecdsa_get_public_key(sec_ecdsa_handle_t *handle, const uint32_t *private_key, uint32_t *pRx, uint32_t *pRy)
{
    if (handle == NULL) {
        return -1;
    }

    return sec_ecdh_get_scalar_point(handle->ecpId, NULL, NULL, private_key, pRx, pRy);
}

/* Re-arm a TRNG that stopped producing output, as hal_sec_trng.c does. */
static void sec_ecc_trng_restart(void)
{
#if defined(CONFIG_FREERTOS) || defined(CONFIG_ZEPHYR)
    hal_sec_trng_init(); /* also selects the IPRO7 entropy ring oscillators */
#else
    Sec_Eng_Trng_Enable();
#endif
}

/*
 * Fill out with TRNG output, one 32-byte block at a time. Sec_Eng_Trng_Read()
 * returns SUCCESS (0) or TIMEOUT. A TRNG whose enable bit was cleared, for
 * example by a PDS power cycle of the security engine, still reports SUCCESS
 * but delivers all-zero blocks. Either failure re-arms the TRNG once; a
 * second failure is reported.
 */
static int sec_ecc_trng_read(uint8_t *out, uint32_t size)
{
    uint8_t block[32];
    uint32_t done = 0;
    int ret = 0;

    while (done < size) {
        uint32_t len = size - done;
        int ok = 0;

        for (int attempt = 0; attempt < 2 && !ok; attempt++) {
            if (attempt > 0) {
                sec_ecc_trng_restart();
            }

            ok = (Sec_Eng_Trng_Read(block) == SUCCESS) && !sec_ecc_is_zero(block, sizeof(block));
        }

        if (!ok) {
            ret = -1;
            break;
        }

        if (len > sizeof(block)) {
            len = sizeof(block);
        }

        memcpy(out + done, block, len);
        done += len;
    }

    memset(block, 0, sizeof(block));
    return ret;
}

int sec_ecc_get_random_value(uint32_t *randomData, uint32_t *maxRef, uint32_t size)
{
    uint32_t maxTry = 100;

    if (randomData == NULL || size == 0) {
        return -1;
    }

    while (maxTry--) {
        if (sec_ecc_trng_read((uint8_t *)randomData, size) != 0) {
            return -1;
        }

        if (maxRef != NULL) {
            if (sec_ecc_cmp((uint8_t *)maxRef, (uint8_t *)randomData, size) > 0) {
                return 0;
            }
        } else {
            return 0;
        }
    }

    return -1;
}

int sec_eng_trng_enable(void)
{
    return Sec_Eng_Trng_Enable();
}

void sec_eng_trng_disable(void)
{
    Sec_Eng_Trng_Disable();
}

int sec_eng_trng_read(uint8_t data[32])
{
    return Sec_Eng_Trng_Read(data);
}

int sec_ecdh_init(sec_ecdh_handle_t *handle, sec_ecp_type id)
{
    Sec_Eng_PKA_Reset();
    Sec_Eng_PKA_BigEndian_Enable();
    Sec_Eng_Trng_Enable();

    handle->ecpId = id;

    return 0;
}

int sec_ecdh_deinit(sec_ecdh_handle_t *handle)
{
    Sec_Eng_PKA_Reset();

    return 0;
}

int sec_ecdh_get_encrypt_key(sec_ecdh_handle_t *handle, const uint32_t *pkX, const uint32_t *pkY, const uint32_t *private_key, uint32_t *pRx, uint32_t *pRy)
{
    /* A missing peer point must not fall back to d * G (the own public key). */
    if (handle == NULL || pkX == NULL || pkY == NULL) {
        return -1;
    }

    return sec_ecdh_get_scalar_point(handle->ecpId, pkX, pkY, private_key, pRx, pRy);
}

int sec_ecdh_get_public_key(sec_ecdh_handle_t *handle, const uint32_t *private_key, uint32_t *pRx, uint32_t *pRy)
{
    if (handle == NULL) {
        return -1;
    }

    return sec_ecdh_get_scalar_point(handle->ecpId, NULL, NULL, private_key, pRx, pRy);
}
