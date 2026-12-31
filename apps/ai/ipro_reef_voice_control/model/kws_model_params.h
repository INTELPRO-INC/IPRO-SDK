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
 * @file kws_model_params.h
 * @brief Numbers of the linked wake-word model (model/kws.inm).
 *
 * Written by the IPRO7AI Voice Training Kit together with kws.tflite
 * (notebook 01_wake_word): replace this file whenever you replace kws.inm.
 */
#ifndef KWS_MODEL_PARAMS_H
#define KWS_MODEL_PARAMS_H

#define KWS_FRAMES      160      /* one window, 10 ms frames */
#define KWS_STEPS       20       /* output steps, 80 ms each */
#define KWS_CLASSES     2        /* other, wake */
#define KWS_IN_SCALE    0.129289210f
#define KWS_IN_ZERO     3
#define KWS_OUT_SCALE   0.172201023f
#define KWS_OUT_ZERO    -1       /* TFLite's; the board reads the runtime's own zero point */
#define KWS_THRESHOLD   0.5000f  /* max over steps of (wake - other), logits. Higher: fewer false
                                    wakes, more missed ones. `voice kws on` prints the live scores */

#endif /* KWS_MODEL_PARAMS_H */
