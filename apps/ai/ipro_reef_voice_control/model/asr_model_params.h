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
 * @file asr_model_params.h
 * @brief Numbers of the linked acoustic model (model/asr.inm) and its decoder.
 *
 * Written by the IPRO7AI Voice Training Kit together with asr.tflite
 * (notebook 02_speech_recognition): replace this file whenever you replace asr.inm.
 */
#ifndef ASR_MODEL_PARAMS_H
#define ASR_MODEL_PARAMS_H

#define ASR_FRAMES      400      /* fixed input, 10 ms frames */
#define ASR_STEPS       50       /* output steps, 80 ms each */
#define ASR_CLASSES     426      /* blank + toneless syllables */
#define ASR_IN_SCALE    0.137438729f
#define ASR_IN_ZERO     1
#define ASR_OUT_ZERO    98       /* TFLite's output zero point */
#define ASR_BEAM_WIDTH  16
#define ASR_BEAM_TOP    12
#define ASR_LM_ALPHA    0.3f     /* weight of the language model */
#define ASR_LM_BETA     1.5f     /* bonus per syllable */
#define ASR_BEAM_PRUNE  12.0f

#endif /* ASR_MODEL_PARAMS_H */
