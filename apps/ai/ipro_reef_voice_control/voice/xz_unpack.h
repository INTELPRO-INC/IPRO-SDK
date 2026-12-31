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
 * @file xz_unpack.h
 * @brief One .xz stream (LZMA2, CRC-32) unpacked in a single call into a new heap buffer.
 */
#ifndef XZ_UNPACK_H
#define XZ_UNPACK_H

#include <stddef.h>
#include <stdint.h>

/* out_size bytes from the stream at in (in_size bytes) in a pvPortMalloc() buffer, or NULL
 * (no memory, a damaged stream or another size). The caller frees it with vPortFree(). */
uint8_t *xz_unpack(const uint8_t *in, size_t in_size, size_t out_size);

#endif /* XZ_UNPACK_H */
