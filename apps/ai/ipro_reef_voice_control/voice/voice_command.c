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
 * @file voice_command.c
 * @brief The command model's call as the application sees it: names instead of indices.
 *        No RTOS in this file: the host test (test_host/) builds it too.
 */
#include "ipro_llm.h"
#include "voice_priv.h"

void voice_command_from_call(const ipro_llm_t *llm, const ipro_llm_call_t *c, voice_command_t *out)
{
    out->tool = ipro_llm_tool_name(llm, c->tool);
    out->n_args = c->n_args < VOICE_MAX_ARGS ? c->n_args : VOICE_MAX_ARGS;
    for (int a = 0; a < out->n_args; a++) {
        const ipro_llm_arg_t *x = &c->args[a];
        out->args[a] = (voice_arg_t){.name = ipro_llm_arg_name(llm, c->tool, x->arg),
                                     .word = ipro_llm_value_name(llm, c->tool, x->arg, x->value),
                                     .value = x->value,
                                     .out_of_range = x->out_of_range != 0};
    }
}
