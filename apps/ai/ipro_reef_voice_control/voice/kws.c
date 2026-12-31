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
 * @file kws.c
 * @brief Wake-word model on the NPU. See kws.h.
 *
 * The input is built as for the acoustic model (voice_asr.c, infer()): the window's log-mel minus the
 * mean of every band over the window (the training normalisation), moved one frame and one band
 * later (the exported graph expects that), int8 with the graph's input scale, sent as u8 = int8 ^ 0x80.
 * The output is uint8 [KWS_STEPS][1][4] (2 classes padded to 4) with the runtime's zero point.
 */
#include "kws.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

#include <FreeRTOS.h>

#include <iproai_core.h>
#include <iproai_def.h>

#include "asr_fbank.h"
#include "hal_common.h"
#include "hal_mtimer.h"
#include "hal_npu.h"
#include "ipro_ai.h"

#define IN_HEAD 4                    /* the AI runtime's imgBuffer convention: input - 4 */
#define PITCH   4                    /* output channels padded to 4 */

extern const uint8_t g_kws_inm[], g_kws_inm_end[];

static iproai_model_hdl_t s_hdl;
static struct iproai_net_info_t *s_net;
static int8_t *s_in;
static float s_out_scale;
static int s_out_zp;
static uint32_t s_us;

uint32_t kws_last_us(void) { return s_us; }

int kws_init(void)
{
    uint8_t *in = pvPortMalloc(IN_HEAD + (size_t)KWS_FRAMES * ASR_MELS);
    if (!in) {
        return -1;
    }
    s_in = (int8_t *)(in + IN_HEAD);
    s_hdl = iproai_create();
    ipro_ai_npu_lock();                     /* the load writes the NPU registers */
    imgBuffer = (char *)s_in - IN_HEAD;
    const IPROAI_Status_e st = s_hdl ? iproai_load_model_from_buffer(s_hdl, g_kws_inm) : IPROAI_STATUS_OUT_OF_MEMORY;
    ipro_ai_npu_unlock();
    if (st != IPROAI_STATUS_NO_ERROR || !(s_net = iproai_getNetInfo(s_hdl)) || s_net->output_num != 1) {
        printf("[KWS] NPU model load failed\r\n");
        return -1;
    }
    if (s_net->w != ASR_MELS || s_net->h != KWS_FRAMES) {
        printf("[KWS] model input %dx%d, want %dx%d\r\n", s_net->w, s_net->h, ASR_MELS, KWS_FRAMES);
        return -1;
    }
    const struct cpu_inst_layer_t *ol = &s_net->layers[s_net->output_layer[0]];
    s_out_scale = ol->output_scale;
    s_out_zp = ol->tf_output_offset;
    printf("[KWS] model: %d layers (%d NPU), input %dx%dx%d%s, out scale %.4f zp %d, %u B, threshold %.2f\r\n",
           s_net->layer_cnt, s_net->npu_layer_cnt, s_net->w, s_net->h, s_net->c, s_net->ext_input ? " (external)" : "",
           (double)s_out_scale, s_out_zp, (unsigned)(g_kws_inm_end - g_kws_inm), (double)KWS_THRESHOLD);
    return 0;
}

static void build_input(const uint8_t *ring, int head)
{
    float mean[ASR_MELS] = {0};
    for (int t = 0; t < KWS_FRAMES; t++) {
        const uint8_t *f = ring + (size_t)((head + t) % KWS_FRAMES) * ASR_MELS;
        for (int m = 0; m < ASR_MELS; m++) {
            mean[m] += asr_fbank_value(f[m]);
        }
    }
    for (int m = 0; m < ASR_MELS; m++) {
        mean[m] /= (float)KWS_FRAMES;
    }
    for (int t = 0; t < KWS_FRAMES; t++) {
        const int st = t - 1;
        const uint8_t *f = ring + (size_t)((head + (st < 0 ? 0 : st)) % KWS_FRAMES) * ASR_MELS;
        for (int m = 0; m < ASR_MELS; m++) {
            const int sm = m - 1;
            const float v = st >= 0 && sm >= 0 ? asr_fbank_value(f[sm]) - mean[sm] : 0.0f;
            const float q = rintf(v / KWS_IN_SCALE + (float)KWS_IN_ZERO);
            const int8_t v8 = (int8_t)(q < -128.0f ? -128.0f : q > 127.0f ? 127.0f : q);
            s_in[t * ASR_MELS + m] = (int8_t)((uint8_t)v8 ^ 0x80u);
        }
    }
}

float kws_selftest(void)
{
    /* Every frame the same: after the window mean the input is the zero point everywhere.
     * The score is a fixed number for a given model: a quick check that the NPU runs it. */
    static uint8_t ring[KWS_FRAMES * ASR_MELS];
    memset(ring, 100, sizeof ring);
    const float sc = kws_score(ring, 0);
    printf("[KWS] self-test: constant window scores %.3f (NPU %lu us)\r\n", (double)sc, (unsigned long)s_us);
    return sc;
}

float kws_score(const uint8_t *ring, int head)
{
    if (!s_net) {
        return NAN;
    }
    build_input(ring, head);
    /* Shared NPU (the LLM's projections, the acoustic model): point it at this model first. */
    ipro_ai_npu_lock();
    const IPROAI_Model_t *md = (const IPROAI_Model_t *)s_hdl;
    imgBuffer = (char *)s_in - IN_HEAD;
    hal_npu_layer_setup(md->inst.npu.inst_buf, md->inst.npu.weights_buf, md->inst.npu.bias_buf,
                        md->inst.npu.mult_shift_buf);
    hal_npu_set_input_buffer(md->buffer, md->net->patch_size);
    hal_npu_set_net_param((uint8_t)md->net->unsign_input, (uint8_t)md->net->relu_n, (uint8_t)md->net->use_tflite,
                          (uint32_t)md->net->mode);
    L1C_DCACHE_CLEAN_INVALID_RANGE((uintptr_t)s_in, KWS_FRAMES * ASR_MELS);
    NPU_Img_Ext_Addr_Cfg((uint32_t)(uintptr_t)s_in);
    const uint64_t t0 = mtimer_get_time_us();
    const IPROAI_Status_e st = iproai_startCompute(s_hdl);
    s_us = (uint32_t)(mtimer_get_time_us() - t0);
    uint32_t osz = 0;
    const uint8_t *out = st == IPROAI_STATUS_NO_ERROR ? iproai_getOutputBuffer(s_hdl, &osz) : NULL;
    float best = NAN;
    if (out && osz >= (uint32_t)(KWS_STEPS * PITCH)) {
        L1C_DCACHE_INVALID_RANGE((uintptr_t)out, (uint32_t)(KWS_STEPS * PITCH));
        best = -1e30f;
        for (int t = 0; t < KWS_STEPS; t++) {
            const float d = ((float)out[t * PITCH + 1] - (float)out[t * PITCH]) * s_out_scale;
            best = d > best ? d : best;
        }
    }
    ipro_ai_npu_unlock();
    return best;
}
