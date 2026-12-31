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
 * @file voice_priv.h
 * @brief Between the two halves of the pipeline (voice_asr.c, voice_llm.c). Not for the application.
 */
#ifndef VOICE_PRIV_H
#define VOICE_PRIV_H

#include "ipro_llm.h"
#include "voice.h"

extern const voice_cb_t *g_voice_cb;        /* never NULL after voice_init() */

/* Command model: unpack model/commands.iplz, open it, start its task. 0 = ready. */
int voice_llm_init(void);

/* Queue the syllables the acoustic model heard. 0 = queued. */
int voice_llm_say(const char *syllables);

/* Time of the last command-model run, milliseconds. */
uint32_t voice_llm_last_ms(void);

/* One call of the command model as a voice_command_t (voice_command.c). The strings belong to the model. */
void voice_command_from_call(const ipro_llm_t *llm, const ipro_llm_call_t *c, voice_command_t *out);

/* The state seen by the application: set by whichever half is working. */
void voice_set_state(voice_state_t st);

#endif /* VOICE_PRIV_H */
