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
 * @file voice.h
 * @brief On-device voice control: wake word -> speech -> syllables -> commands.
 *
 * The pipeline runs in two tasks of its own:
 *
 *   PDM microphone -> log-mel -> wake-word model (NPU)             voice_asr.c, kws.c
 *                             -> acoustic model (NPU) -> syllables  voice_asr.c, asr_ctc.c
 *   syllables -> command model -> calls with arguments              voice_llm.c
 *
 * The application gives voice_init() a set of callbacks and acts on them. It does
 * not need to know anything about the models: a command arrives as the tool name
 * and the argument names and values written in the command-set YAML that the
 * command model was trained from.
 *
 * All four model files in model/ come from the IPRO7AI Voice Training Kit
 * (see README.md, "Use your own models").
 */
#ifndef VOICE_H
#define VOICE_H

#include <stdbool.h>
#include <stdint.h>

#define VOICE_MAX_ARGS 6

/** What the pipeline is doing; reported through voice_cb_t.on_state. */
typedef enum {
    VOICE_IDLE = 0,     /* waiting for the wake word or the key */
    VOICE_LISTENING,    /* recording a request */
    VOICE_THINKING,     /* recognising and understanding it */
} voice_state_t;

/** One argument of a command, as named in the command-set YAML. */
typedef struct {
    const char *name;       /* parameter name, e.g. "speed" */
    const char *word;       /* the value's name for a list parameter, e.g. "on"; NULL for a number */
    int         value;      /* the number for an integer parameter; the index in the list otherwise */
    bool        out_of_range;   /* a number outside the range the YAML gives: tell the user, do not act */
} voice_arg_t;

/** One command the user asked for. */
typedef struct {
    const char *tool;       /* tool name, e.g. "fan_speed" */
    int         n_args;
    voice_arg_t args[VOICE_MAX_ARGS];
} voice_command_t;

/**
 * Callbacks. Any of them may be NULL. They run in the pipeline's tasks: return
 * quickly, and hand long work to a task of your own.
 */
typedef struct {
    /** The state changed. */
    void (*on_state)(voice_state_t state);
    /** Microphone level 0..100 while listening, 50 times a second. */
    void (*on_level)(int level);
    /** The wake word was heard (before the request is recorded). */
    void (*on_wake)(void);
    /** One command. A request with two commands ("... then ...") calls this twice, in the spoken order. */
    void (*on_command)(const voice_command_t *cmd);
    /** Speech that is not a command of this product (syllables is what was heard). */
    void (*on_no_command)(const char *syllables);
} voice_cb_t;

/**
 * Start the microphone, load the models and start the tasks.
 * @return 0 when everything runs; -1 when a model or the microphone failed (the reason is printed).
 */
int voice_init(const voice_cb_t *cb);

/**
 * Listen for one request now, as if the wake word had been heard (for a button or a touch key).
 * @return 0 started, 1 busy, -1 not initialised.
 */
int voice_listen(void);

/**
 * Run the command model on typed syllables, e.g. "feng su san duan" - a test without the microphone.
 * @return 0 queued, -1 not initialised or the queue is full.
 */
int voice_say(const char *syllables);

/** Print the wake-word scores near the threshold twice a second (to tune KWS_THRESHOLD). */
void voice_kws_log(bool on);

/** Numbers of the last request and of the wake word, for `voice stat`. */
typedef struct {
    uint32_t requests;      /* requests recorded */
    uint32_t rec_ms;        /* last: length of the recording */
    uint32_t speech_ms;     /* last: speech kept after trimming the silence */
    uint32_t peak;          /* last: loudest sample, 0..32767 */
    uint32_t npu_ms;        /* last: acoustic model on the NPU */
    uint32_t decode_ms;     /* last: beam search */
    uint32_t llm_ms;        /* last: command model */
    uint32_t wakes;         /* wake words heard */
    uint32_t wakes_ignored; /* wake-word scores over the threshold in windows too quiet to be speech */
    uint32_t mic_dropped;   /* microphone frames that came late */
    float    kws_best;      /* highest wake-word score since the last call */
} voice_stats_t;

void voice_get_stats(voice_stats_t *out);

#endif /* VOICE_H */
