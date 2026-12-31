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
 * @file voice_llm.c
 * @brief Syllables -> command model (components/ipro_llm) -> voice_cb_t.on_command.
 *
 * The model (model/commands.iplz, linked by voice_blobs.S) is unpacked into PSRAM, where the
 * engine reads it about 4x faster than over XIP. One task owns the engine (it is not
 * reentrant); requests reach it through a queue.
 */

#include <stdio.h>
#include <string.h>

#include <generated/autoconf.h>

#include <FreeRTOS.h>
#include <queue.h>
#include <task.h>

#include "hal_mtimer.h"
#include "ipro_llm.h"
#if defined(CONFIG_IPRO_LLM_NPU)
#include "ipro_llm_npu.h"
#endif
#include "voice.h"
#include "voice_priv.h"
#include "xz_unpack.h"

#define REQ_TEXT       160
#define REQ_QUEUE      2
#define TASK_WORDS     4096        /* 16 KB */
#define TASK_PRIO      4
#define PACK_HEADER    32u         /* "IPLZ", version, method, sizes, CRC */

typedef struct { char text[REQ_TEXT]; } req_t;

extern const uint8_t g_llm_blob[], g_llm_blob_end[];

static ipro_llm_t *s_llm;
static QueueHandle_t s_q;
static uint32_t s_last_ms;

uint32_t ipro_llm_clock(void)       /* the engine's profile clock, microseconds */
{
    return (uint32_t)mtimer_get_time_us();
}

uint32_t voice_llm_last_ms(void)
{
    return s_last_ms;
}

static void print_command(const voice_command_t *cmd)
{
    printf("%s(", cmd->tool);
    for (int a = 0; a < cmd->n_args; a++) {
        const voice_arg_t *x = &cmd->args[a];
        if (x->word) {
            printf("%s%s=%s", a ? ", " : "", x->name, x->word);
        } else {
            printf("%s%s=%d%s", a ? ", " : "", x->name, x->value, x->out_of_range ? " (out of range)" : "");
        }
    }
    printf(")");
}

static void run_one(const req_t *r)
{
    static ipro_llm_result_t res;
    voice_command_t cmd;

    voice_set_state(VOICE_THINKING);
    const uint32_t t0 = (uint32_t)mtimer_get_time_us();
    const int rc = ipro_llm_run(s_llm, r->text, &res);
    s_last_ms = ((uint32_t)mtimer_get_time_us() - t0) / 1000u;
    if (rc != IPRO_LLM_OK || res.n_calls == 0) {
        if (rc != IPRO_LLM_OK) {
            printf("[CMD] \"%s\": error %d\r\n", r->text, rc);
        } else {
            printf("[CMD] \"%s\" -> no command (%lu ms)\r\n", r->text, (unsigned long)s_last_ms);
        }
        if (g_voice_cb->on_no_command) {
            g_voice_cb->on_no_command(r->text);
        }
        voice_set_state(VOICE_IDLE);
        return;
    }
    printf("[CMD] \"%s\" -> ", r->text);
    for (int i = 0; i < res.n_calls; i++) {
        voice_command_from_call(s_llm, &res.calls[i], &cmd);
        printf("%s", i ? "  " : "");
        print_command(&cmd);
    }
    printf(" (%lu ms)\r\n", (unsigned long)s_last_ms);
    for (int i = 0; i < res.n_calls; i++) {         /* in the spoken order */
        voice_command_from_call(s_llm, &res.calls[i], &cmd);
        if (g_voice_cb->on_command) {
            g_voice_cb->on_command(&cmd);
        }
    }
    voice_set_state(VOICE_IDLE);
}

static void llm_task(void *arg)
{
    (void)arg;
    req_t r;
    for (;;) {
        if (xQueueReceive(s_q, &r, portMAX_DELAY) == pdTRUE) {
            run_one(&r);
        }
    }
}

int voice_llm_say(const char *syllables)
{
    req_t r;
    if (!s_llm || !syllables) {
        return -1;
    }
    strncpy(r.text, syllables, sizeof r.text - 1);
    r.text[sizeof r.text - 1] = '\0';
    return xQueueSend(s_q, &r, 0) == pdTRUE ? 0 : -1;
}

int voice_say(const char *syllables)
{
    return voice_llm_say(syllables);
}

#if defined(CONFIG_IPRO_LLM_NPU)
/* The attention projections on the NPU: built from the scales the model file carries. */
static void npu_attach(void)
{
    static ipro_llm_accel_t npu;
    const size_t n = ipro_llm_accel_scratch_bytes(s_llm);
    if (!n) {
        printf("[CMD] the model has no NPU scales: it runs on the CPU\r\n");
        return;
    }
    void *scratch = pvPortMalloc(n);
    const int rc = scratch && ipro_llm_npu_init(&npu) == 0 ? ipro_llm_accel_attach(s_llm, &npu, scratch, n)
                                                           : IPRO_LLM_E_NOMEM;
    vPortFree(scratch);
    if (rc != IPRO_LLM_OK) {
        printf("[CMD] NPU attach failed (%d): CPU only\r\n", rc);
        (void)ipro_llm_accel_attach(s_llm, NULL, NULL, 0);
        ipro_llm_npu_release();
        return;
    }
    const ipro_llm_npu_stats_t *st = ipro_llm_npu_stats();
    printf("[CMD] NPU projections on: %d models, %lu KB\r\n", st->models, (unsigned long)(st->heap_bytes / 1024u));
}
#endif

/* The model inside the linked .iplz, unpacked into a new heap buffer; NULL on failure. */
static uint8_t *unpack(size_t *len)
{
    const uint8_t *p = g_llm_blob;
    uint32_t packed, out;
    uint16_t version, method;
    memcpy(&version, p + 4, sizeof version);
    memcpy(&method, p + 6, sizeof method);
    memcpy(&packed, p + 8, sizeof packed);
    memcpy(&out, p + 12, sizeof out);
    if (memcmp(p, "IPLZ", 4) != 0 || version != 1 || method != 1
        || packed > (uint32_t)(g_llm_blob_end - g_llm_blob)) {
        printf("[CMD] model/commands.iplz is not a command model of this version\r\n");
        return NULL;
    }
    uint8_t *blob = xz_unpack(p + PACK_HEADER, packed - PACK_HEADER, out);
    if (!blob || memcmp(blob, "IPLM", 4) != 0) {
        printf("[CMD] unpack of %lu B failed\r\n", (unsigned long)out);
        vPortFree(blob);
        return NULL;
    }
    *len = out;
    return blob;
}

int voice_llm_init(void)
{
    size_t len = 0;
    uint8_t *blob = unpack(&len);
    if (!blob) {
        return -1;
    }
    const size_t need = ipro_llm_work_bytes(blob, len);
    void *work = need ? pvPortMalloc(need) : NULL;
    if (!work) {
        printf("[CMD] no memory: work %u B\r\n", (unsigned)need);
        vPortFree(blob);
        return -1;
    }
    const int rc = ipro_llm_open(&s_llm, blob, len, work, need);
    if (rc != IPRO_LLM_OK) {
        printf("[CMD] model rejected: %d\r\n", rc);
        s_llm = NULL;
        vPortFree(work);
        vPortFree(blob);
        return -1;
    }
#if defined(CONFIG_IPRO_LLM_NPU)
    npu_attach();
#endif
    s_q = xQueueCreate(REQ_QUEUE, sizeof(req_t));
    if (!s_q || xTaskCreate(llm_task, "voice_cmd", TASK_WORDS, NULL, TASK_PRIO, NULL) != pdPASS) {
        printf("[CMD] task start failed\r\n");
        s_llm = NULL;
        return -1;
    }
    printf("[CMD] ready: %d tools:", ipro_llm_n_tools(s_llm));
    for (int i = 0; i < ipro_llm_n_tools(s_llm); i++) {
        printf(" %s", ipro_llm_tool_name(s_llm, i));
    }
    printf("\r\n");
    return 0;
}
