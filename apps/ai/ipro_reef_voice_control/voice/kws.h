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
 * @file kws.h
 * @brief Wake word on the NPU (model/kws.inm; the default model hears "IPRO7").
 *
 * The caller (voice_asr.c) keeps the last KWS_FRAMES log-mel frames in a ring and asks for a score
 * every few frames; a score over KWS_THRESHOLD is the wake word.
 */
#ifndef KWS_H
#define KWS_H

#include <stdint.h>

#include "kws_model_params.h"

/* Loads the model. 0 = ready. */
int kws_init(void);

/* Score of the window held by ring (KWS_FRAMES x 40 u8 log-mel frames, oldest at ring[head]):
 * max over the output steps of (wake - other), logits. Takes the NPU lock. NAN on failure. */
float kws_score(const uint8_t *ring, int head);

/* Scores a constant window and prints it. */
float kws_selftest(void);

/* NPU time of the last kws_score(), microseconds. */
uint32_t kws_last_us(void);

#endif /* KWS_H */
