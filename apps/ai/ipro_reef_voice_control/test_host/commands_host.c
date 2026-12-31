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
 * @file commands_host.c
 * @brief Host test: syllables -> the command model -> voice_command_t -> app_commands.c.
 *
 * Everything between the acoustic model and the fan, on the PC: no board, no RISC-V
 * toolchain. Run it after you change the command set or the handlers:
 *
 *     sh apps/ai/ipro_reef_voice_control/test_host/run.sh
 *
 * Each case is what the acoustic model would hear (pinyin without tones) and the
 * state the fan must be in afterwards. Replace the cases with your own commands.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "app_commands.h"
#include "app_led.h"
#include "ipro_llm.h"
#include "timers.h"
#include "voice_priv.h"

/* ---- stand-ins for the board ---- */
static bool s_on;
static int s_speed;
static uint32_t s_timer_ms;                 /* 0 = not running */
static TimerCallbackFunction_t s_timer_cb;

void app_led_fan(bool on, int speed) { s_on = on; s_speed = speed; }
void app_led_idle(void) {}

TimerHandle_t xTimerCreate(const char *name, TickType_t period, BaseType_t reload, void *id, TimerCallbackFunction_t cb)
{
    (void)name; (void)period; (void)reload; (void)id;
    s_timer_cb = cb;
    return (TimerHandle_t)&s_timer_cb;
}
BaseType_t xTimerStop(TimerHandle_t t, TickType_t wait) { (void)t; (void)wait; s_timer_ms = 0; return pdTRUE; }
BaseType_t xTimerChangePeriod(TimerHandle_t t, TickType_t period, TickType_t wait)
{
    (void)t; (void)wait;
    s_timer_ms = period;
    return pdTRUE;
}
uint32_t ipro_llm_clock(void) { return 0; }

/* ---- the cases ---- */
typedef struct {
    const char *said;       /* for the report */
    const char *syllables;
    int calls;              /* commands expected */
    bool on;
    int speed;
    uint32_t timer_min;     /* 0 = not running */
} case_t;

static const case_t CASES[] = {
    {"開電扇",                 "kai dian shan",                              1, true,  1, 0},
    {"風速三段",               "feng su san duan",                           1, true,  3, 0},
    {"幫我風速調到五段",       "bang wo feng su tiao dao wu duan",           1, true,  5, 0},
    {"風速八段 (out of range)", "feng su ba duan",                            1, true,  5, 0},
    {"三十分鐘後關電扇",       "san shi fen zhong hou guan dian shan",       1, true,  5, 30},
    {"今天天氣如何",           "jin tian tian qi ru he",                     0, true,  5, 30},
    {"風速二段然後定時半小時", "feng su er duan ran hou ding shi ban xiao shi", 2, true, 2, 30},
    {"(the timer runs out)",   NULL,                                         0, false, 2, 0},
    {"開電扇",                 "kai dian shan",                              1, true,  2, 0},
    {"關電扇",                 "guan dian shan",                             1, false, 2, 0},
};

static void *read_file(const char *path, size_t *len)
{
    FILE *f = fopen(path, "rb");
    if (!f) {
        return NULL;
    }
    fseek(f, 0, SEEK_END);
    const long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    void *p = malloc((size_t)n);
    if (p && fread(p, 1, (size_t)n, f) != (size_t)n) {
        free(p);
        p = NULL;
    }
    fclose(f);
    *len = (size_t)n;
    return p;
}

int main(int argc, char **argv)
{
    if (argc < 2) {
        fprintf(stderr, "usage: %s <commands.iplm>\n", argv[0]);
        return 2;
    }
    size_t len = 0;
    uint8_t *blob = read_file(argv[1], &len);
    const size_t need = blob ? ipro_llm_work_bytes(blob, len) : 0;
    void *work = need ? malloc(need) : NULL;
    ipro_llm_t *llm = NULL;
    if (!work || ipro_llm_open(&llm, blob, len, work, need) != IPRO_LLM_OK) {
        fprintf(stderr, "cannot open %s\n", argv[1]);
        return 2;
    }
    if (app_commands_init() != 0) {
        return 2;
    }
    int bad = 0;
    static ipro_llm_result_t res;
    for (size_t i = 0; i < sizeof CASES / sizeof CASES[0]; i++) {
        const case_t *c = &CASES[i];
        int calls = 0;
        if (c->syllables) {
            if (ipro_llm_run(llm, c->syllables, &res) != IPRO_LLM_OK) {
                printf("FAIL  %s: the model returned an error\n", c->said);
                bad++;
                continue;
            }
            calls = res.n_calls;
            for (int k = 0; k < res.n_calls; k++) {
                voice_command_t cmd;
                voice_command_from_call(llm, &res.calls[k], &cmd);
                app_on_command(&cmd);
            }
        } else if (s_timer_cb) {            /* the off timer runs out */
            s_timer_ms = 0;
            s_timer_cb(NULL);
        }
        const bool ok = calls == c->calls && s_on == c->on && s_speed == c->speed
                        && s_timer_ms == c->timer_min * 60u * 1000u;
        printf("%s  %s: %d command(s), fan %s, speed %d, timer %lu min\n", ok ? "ok  " : "FAIL", c->said, calls,
               s_on ? "on" : "off", s_speed, (unsigned long)(s_timer_ms / 60000u));
        bad += !ok;
    }
    printf("%s\n", bad ? "SOME TESTS FAILED" : "ALL TESTS PASSED");
    return bad ? 1 : 0;
}
