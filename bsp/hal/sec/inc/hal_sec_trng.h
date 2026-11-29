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

#ifndef _HAL_SEC_TRNG_H
#define _HAL_SEC_TRNG_H

#include "platform_common.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Fill buf with len random bytes; use it for keys and nonces, it is the only
 * TRNG read that reports failures. Returns 0, -1 (buf NULL or TRNG timeout,
 * also after one re-initialisation) or 1 (all-zero block, also after one
 * re-initialisation); on a non-zero return treat the whole output as unusable. */
int hal_rand_stream(uint8_t *buf, int len);
/* hal_rand() and hal_sec_get_random_word() have no error return: if the TRNG
 * still delivers nothing after three tries they print a message and stop the
 * system (configASSERT() in FreeRTOS builds) instead of returning a value that
 * is not random. */
int hal_rand(void);
uint32_t hal_sec_get_random_word(void);
int hal_sec_trng_init(void);
uint32_t hal_rosc_measure(uint8_t rosc_idx, uint16_t *t_cnt, uint16_t *g_cnt);

#ifdef __cplusplus
}
#endif

#endif
