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
 * @file voice_cli.c
 * @brief `voice` shell command.
 *
 *   voice listen            record one request now (as after the wake word)
 *   voice say <syllables>   run the command model on typed syllables
 *   voice stat              timings of the last request, wake-word counters
 *   voice kws on|off        print the wake-word scores near the threshold
 */

#include <generated/autoconf.h>

#ifdef CONFIG_SHELL

#include <stdio.h>
#include <string.h>

#include "kws.h"
#include "shell.h"
#include "voice.h"

static int cmd_voice(int argc, char **argv)
{
    const char *c = argc > 1 ? argv[1] : "help";
    if (!strcmp(c, "listen")) {
        return voice_listen();
    }
    if (!strcmp(c, "say") && argc > 2) {
        char text[160];
        size_t n = 0;
        text[0] = '\0';
        for (int i = 2; i < argc && n + 1 < sizeof text; i++) {
            n += (size_t)snprintf(text + n, sizeof text - n, "%s%s", i > 2 ? " " : "", argv[i]);
        }
        return voice_say(text);
    }
    if (!strcmp(c, "kws")) {
        voice_kws_log(argc > 2 && !strcmp(argv[2], "on"));
        return 0;
    }
    if (!strcmp(c, "stat")) {
        voice_stats_t s;
        voice_get_stats(&s);
        printf("requests %lu, last: %lu ms recorded (%lu ms speech), peak %lu, acoustic model %lu ms, "
               "beam %lu ms, command model %lu ms\r\n",
               (unsigned long)s.requests, (unsigned long)s.rec_ms, (unsigned long)s.speech_ms, (unsigned long)s.peak,
               (unsigned long)s.npu_ms, (unsigned long)s.decode_ms, (unsigned long)s.llm_ms);
        printf("wake words %lu (%lu more ignored as too quiet), best score since the last stat %.2f "
               "(threshold %.2f), late microphone frames %lu\r\n",
               (unsigned long)s.wakes, (unsigned long)s.wakes_ignored, (double)s.kws_best, (double)KWS_THRESHOLD,
               (unsigned long)s.mic_dropped);
        return 0;
    }
    printf("voice listen            record one request now\r\n"
           "voice say <syllables>   run the command model on typed syllables, e.g. voice say feng su san duan\r\n"
           "voice stat              timings of the last request, wake-word counters\r\n"
           "voice kws on|off        print the wake-word scores near the threshold\r\n");
    return 0;
}

SHELL_CMD_EXPORT_ALIAS(cmd_voice, voice, on-device voice control);

#endif /* CONFIG_SHELL */
