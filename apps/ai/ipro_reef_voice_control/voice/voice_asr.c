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
 * @file voice_asr.c
 * @brief Microphone, wake word and speech recognition. See voice.h.
 *
 * One task owns the microphone. Between requests it reads 20 ms PDM frames, resamples them from
 * the AUADC's real rate (about 15,872 Hz) to 16 kHz, turns them into log-mel frames
 * (asr_fbank.c) and keeps the last KWS_FRAMES of them in a ring that the wake-word model
 * (kws.c) scores every KWS_HOP frames.
 *
 * A request starts on the wake word, on SW4 (push to talk) or on voice_listen(). Then:
 *   - the log-mel frames from 300 ms before the speech starts, until 800 ms of silence
 *   - the silence trimmed, the per-band mean removed, quantised with the model's input scale
 *   - one NPU run of the acoustic model: a probability for every syllable, every 80 ms
 *   - CTC beam search with the command set's syllable language model (asr_ctc.c)
 *   - the syllables go to the command model (voice_llm.c)
 * Models: voice_blobs.S links model/asr.inm, model/kws.inm and model/commands_lm.slz.
 */

#include <math.h>
#include <stdio.h>
#include <string.h>

#include <FreeRTOS.h>
#include <task.h>

#include <iproai_core.h>
#include <iproai_def.h>

#include "asr_ctc.h"
#include "asr_fbank.h"
#include "asr_model_params.h"
#include "audio_capture.h"
#include "board_config.h"
#include "hal_common.h"
#include "hal_gpio.h"
#include "hal_npu.h"
#include "ipro_ai.h"
#include "hal_mtimer.h"
#include "kws.h"
#include "xz_unpack.h"
#include "voice.h"
#include "voice_priv.h"

#define MIC_FRAME       320                 /* 20 ms at the nominal 16 kHz */
#define MIC_REAL_HZ     15872u              /* the Reef's PDM microphone, measured */
#define KEY_PIN         BOARD_KEY_SW4_PIN   /* active low */
#define TASK_WORDS      3072
#define TASK_PRIO       5
#define TEXT_MAX        160
#define END_SILENCE     40                  /* quiet frames (800 ms) in a row after speech: the request is over.
                                               500 ms, and quiet meaning 20 dB under the loudest frame, ended
                                               takes in the pauses and soft words of a real sentence */
#define END_MIN_SPEECH  15                  /* frames (300 ms) of speech before the end can be called */
#define MIN_PEAK        1500u               /* a take quieter than this heard nobody: a quiet room measured
                                               350-970, a soft request 2,300-3,200 (the Reef's PDM, 18 dB gain) */
#define KWS_HOP         10                  /* frames (100 ms) between two wake-word scores */
#define KWS_MIN_PEAK    1500                /* a window whose loudest sample is under this cannot wake the board:
                                               room noise alone can score over the threshold */
#define PEAK_SLOTS      (KWS_FRAMES / 2)    /* one 20 ms microphone frame per slot: the window's 1.6 s */
#define WAKE_TAIL_MS    300                 /* after the wake word, let its tail and the room die away: heard as
                                               speech, they would end the take before the request began */
#define WAKE_LISTEN_MS  8000                /* longest take after the wake word: ONSET_WAIT_MS + the 4 s window */
#define ONSET_WAIT_MS   4000                /* after the wake word, nobody speaking for this long: no request
                                               (the take starts while the wake word may still be ending) */
#define PRE_FRAMES      30                  /* log-mel frames (300 ms) kept from before the speech starts */
#define FLOOR_FRAMES    5                   /* microphone frames (100 ms) that set the noise floor first */
#define ONSET_RUN       2                   /* loud microphone frames in a row that start the speech */
#define ONSET_MIN_RMS   250u                /* and at least this loud: the room's frame RMS was 70-140 */
#define LEVEL_FULL      2500u               /* frame RMS reported as level 100 */

extern const uint8_t g_asr_inm[], g_asr_inm_end[], g_asr_lm[], g_asr_lm_end[];

static const char *const SYL[ASR_CLASSES - 1] = {
#include "asr_syllables.inc"
};

static iproai_model_hdl_t s_hdl;
static struct iproai_net_info_t *s_net;
static float s_out_scale;
static int s_out_zp, s_pitch;
static asr_lm_t s_lm;
static int s_mic = -1;
static uint8_t *s_feat;                     /* ASR_FRAMES x 40 */
static int8_t *s_in;                        /* the model input, ASR_FRAMES x 40, after IN_HEAD bytes */
#define IN_HEAD 4                           /* the AI runtime's imgBuffer convention: input - 4 */
static float *s_logp;                       /* ASR_STEPS x ASR_CLASSES */
static volatile bool s_want, s_by_key;
static volatile uint32_t s_until;
typedef struct { uint32_t takes, frames, kept, rec_ms, npu_ms, decode_ms, peak, mic_dropped; } take_stats_t;
static take_stats_t s_st;
static const voice_cb_t s_no_cb;
const voice_cb_t *g_voice_cb = &s_no_cb;
static voice_state_t s_state;
static uint8_t s_ring[KWS_FRAMES * ASR_MELS];   /* the wake word's window, oldest frame at s_ring_head */
static int s_ring_head, s_ring_n, s_ring_new;
static bool s_kws;                          /* the wake-word model loaded */
static float s_kws_best = -1e30f;           /* highest score since the last `asr stat` */
static uint32_t s_wakes, s_gated;            /* wake words heard; scores over the threshold too quiet to count */
static uint16_t s_peaks[PEAK_SLOTS];         /* the loudest sample of each of the last microphone frames */
static int s_peak_i;
static volatile bool s_kws_log;             /* `voice kws on`: print the scores near the threshold */

void voice_kws_log(bool on) { s_kws_log = on; }

void voice_set_state(voice_state_t st)
{
    if (st != s_state) {
        s_state = st;
        if (g_voice_cb->on_state) {
            g_voice_cb->on_state(st);
        }
    }
}

static uint32_t now_ms(void);

void voice_get_stats(voice_stats_t *out)
{
    *out = (voice_stats_t){.requests = s_st.takes, .rec_ms = s_st.rec_ms, .speech_ms = s_st.kept * 10u,
                           .peak = s_st.peak, .npu_ms = s_st.npu_ms, .decode_ms = s_st.decode_ms,
                           .llm_ms = voice_llm_last_ms(), .wakes = s_wakes, .wakes_ignored = s_gated,
                           .mic_dropped = s_st.mic_dropped, .kws_best = s_kws_best};
    s_kws_best = -1e30f;
}

static uint32_t now_ms(void)
{
    return (uint32_t)(mtimer_get_time_us() / 1000u);
}

int voice_listen(void)
{
    if (!s_net) {
        return -1;
    }
    if (s_want || s_state != VOICE_IDLE) {
        return 1;
    }
    s_by_key = false;
    s_until = now_ms() + WAKE_LISTEN_MS;
    s_want = true;
    return 0;
}

static bool key_down(void)
{
    return gpio_read(KEY_PIN) == 0;
}

/* Linear resampling MIC_REAL_HZ -> 16 kHz across frame boundaries. */
typedef struct { float last; uint32_t pos_q16; bool primed; } resamp_t;

static int resample(resamp_t *r, const int16_t *in, int n, float *out)
{
    const uint32_t step = (uint32_t)(((uint64_t)MIC_REAL_HZ << 16) / ASR_RATE);   /* input samples per output, Q16 */
    int k = 0;
    for (;;) {
        const uint32_t i = r->pos_q16 >> 16;            /* index into [last, in...] */
        if ((int)i >= n) {
            break;
        }
        const float a = i == 0 ? r->last : in[i - 1] / 32768.0f, b = in[i] / 32768.0f;
        const float t = (float)(r->pos_q16 & 0xFFFFu) / 65536.0f;
        out[k++] = r->primed || i > 0 ? a + (b - a) * t : b;
        r->pos_q16 += step;
    }
    r->last = in[n - 1] / 32768.0f;
    r->pos_q16 -= (uint32_t)n << 16;
    r->primed = true;
    return k;
}

/* Record one take into s_feat; the number of frames.
 *
 * The model's 4 s window starts where the speech does, not when the take starts: until the first
 * loud frame only the last PRE_FRAMES frames are kept (a ring), then they open s_feat and the take
 * runs on from there, so a pause before speaking does not cost the end of the request. */
static int record(void)
{
    static int16_t pcm[MIC_FRAME];
    static float x[MIC_FRAME + 8];
    static uint8_t pre[PRE_FRAMES * ASR_MELS];
    uint8_t got[2 * ASR_MELS];
    int pre_head = 0, pre_n = 0;
    asr_fbank_t fb;
    resamp_t rs = {0};
    int frames = 0, settle = 0, speech = 0, quiet = 0, n_mic = 0, run = 0;   /* the capture is already running */
    uint32_t peak = 0, loudest = 0, floor_rms = 0, onset_ms = 0, onset_rms = 0, onset_floor = 0;
    const uint32_t t0 = now_ms();

    asr_fbank_init(&fb);
    voice_set_state(VOICE_LISTENING);
    while (audio_capture_read(s_mic, pcm, sizeof pcm, 0) == sizeof pcm) {}   /* frames from before the take */
    while (frames < ASR_FRAMES) {
        if (audio_capture_read(s_mic, pcm, sizeof pcm, 100) != sizeof pcm) {
            s_st.mic_dropped++;
            continue;
        }
        if (settle > 0) {
            settle--;
            continue;
        }
        for (int i = 0; i < MIC_FRAME; i++) {
            const uint32_t a = (uint32_t)(pcm[i] < 0 ? -pcm[i] : pcm[i]);
            peak = a > peak ? a : peak;
        }
        /* End of speech: loud frames seen, then END_SILENCE quiet ones. */
        uint64_t sq = 0;
        for (int i = 0; i < MIC_FRAME; i++) {
            sq += (uint64_t)((int32_t)pcm[i] * pcm[i]);
        }
        const uint32_t rms = (uint32_t)sqrtf((float)(sq / MIC_FRAME));
        loudest = rms > loudest ? rms : loudest;
        const int lvl = (int)(rms >= LEVEL_FULL ? 100u : rms * 100u / LEVEL_FULL);
        if (g_voice_cb->on_level) {
            g_voice_cb->on_level(lvl);
        }
        /* Speech starts on ONSET_RUN frames in a row 12 dB over the floor of the first frames (the
         * floor was 0 on the first frame, which made every take "start" at 40 ms). */
        n_mic++;
        if (speech == 0) {
            const bool loud = n_mic > FLOOR_FRAMES && rms > 4u * floor_rms && rms > ONSET_MIN_RMS;
            run = loud ? run + 1 : 0;
            if (run >= ONSET_RUN) {
                speech = 1;
                quiet = 0;
            } else if (floor_rms == 0 || rms < floor_rms) {
                floor_rms = rms ? rms : 1;      /* the quietest frame before speech */
            }
        } else if (rms > 4u * floor_rms && rms > ONSET_MIN_RMS / 2u) {   /* still over the room */
            speech++;
            quiet = 0;
        } else {
            quiet++;
        }
        const int n = resample(&rs, pcm, MIC_FRAME, x);
        if (speech == 0) {                  /* before the speech: the pre-roll ring only */
            const int k = asr_fbank_push(&fb, x, n, got, 2);
            for (int j = 0; j < k; j++) {
                memcpy(pre + (size_t)((pre_head + pre_n) % PRE_FRAMES) * ASR_MELS, got + j * ASR_MELS, ASR_MELS);
                if (pre_n < PRE_FRAMES) pre_n++; else pre_head = (pre_head + 1) % PRE_FRAMES;
            }
        } else {
            if (frames == 0) {              /* the speech starts: the pre-roll opens the window */
                onset_ms = now_ms() - t0;
                onset_rms = rms;
                onset_floor = floor_rms;
                for (int j = 0; j < pre_n; j++) {
                    memcpy(s_feat + (size_t)j * ASR_MELS, pre + (size_t)((pre_head + j) % PRE_FRAMES) * ASR_MELS, ASR_MELS);
                }
                frames = pre_n;
            }
            frames += asr_fbank_push(&fb, x, n, s_feat + (size_t)frames * ASR_MELS, ASR_FRAMES - frames);
        }
        const bool done = speech >= END_MIN_SPEECH && quiet >= END_SILENCE;
        const bool no_onset = !s_by_key && speech == 0 && now_ms() - t0 >= ONSET_WAIT_MS;
        const bool stop = done || no_onset ||
                          (s_by_key ? !key_down() : (!s_want || (s_until && (int32_t)(now_ms() - s_until) >= 0)));
        if (stop) {
            break;
        }
    }
    s_want = false;
    if (onset_ms) {
        printf("[ASR] speech from %lu ms (rms %lu over a floor of %lu)\r\n", (unsigned long)onset_ms,
               (unsigned long)onset_rms, (unsigned long)onset_floor);
    } else {
        printf("[ASR] nobody spoke in %lu ms (floor %lu)\r\n", (unsigned long)(now_ms() - t0), (unsigned long)floor_rms);
    }
    s_st.rec_ms = now_ms() - t0;
    s_st.peak = peak;
    return frames;
}

static int run_npu(void);
static int decode(int steps, char *text, size_t len);

#define VAD_DROP   4.6f    /* a frame is speech within 20 dB (ln units) of the loudest */
#define VAD_KEEP   15      /* frames kept around the speech (150 ms) */

/* Cut the take to its speech: frames whose mean log-mel is within VAD_DROP of the loudest,
 * plus VAD_KEEP on each side. The acoustic model expects little silence around the speech; a
 * take can carry seconds of it, which the model would turn into syllables.
 * Moves the kept frames to the front of s_feat; returns their number. */
static int trim(int frames)
{
    float e[ASR_FRAMES], top = -1e30f;
    for (int t = 0; t < frames; t++) {
        int sum = 0;
        for (int m = 0; m < ASR_MELS; m++) {
            sum += s_feat[t * ASR_MELS + m];
        }
        e[t] = (float)sum / ASR_MELS * ASR_U8_STEP;
        top = e[t] > top ? e[t] : top;
    }
    int first = frames, last = -1;
    for (int t = 0; t < frames; t++) {
        if (e[t] >= top - VAD_DROP) {
            first = t < first ? t : first;
            last = t;
        }
    }
    if (last < 0) {
        return frames;
    }
    first = first > VAD_KEEP ? first - VAD_KEEP : 0;
    last = last + VAD_KEEP < frames - 1 ? last + VAD_KEEP : frames - 1;
    memmove(s_feat, s_feat + (size_t)first * ASR_MELS, (size_t)(last - first + 1) * ASR_MELS);
    s_st.kept = (uint32_t)(last - first + 1);
    return last - first + 1;
}

/* Normalise, quantise into the NPU input, run, read log-probabilities. 0 = ok. */
static int infer(int frames)
{
    float mean[ASR_MELS] = {0};
    for (int t = 0; t < frames; t++) {
        for (int m = 0; m < ASR_MELS; m++) {
            mean[m] += asr_fbank_value(s_feat[t * ASR_MELS + m]);
        }
    }
    for (int m = 0; m < ASR_MELS; m++) {
        mean[m] /= (float)(frames > 0 ? frames : 1);
    }
    int8_t *in = s_in;
    /* Shifted one frame and one band later, zeros in front: the first convolution is a SAME
     * stride-2 one on this (the exported graph expects that). */
    for (int t = 0; t < ASR_FRAMES; t++) {
        for (int m = 0; m < ASR_MELS; m++) {
            const int st = t - 1, sm = m - 1;
            const float v = st >= 0 && sm >= 0 && st < frames ? asr_fbank_value(s_feat[st * ASR_MELS + sm]) - mean[sm]
                                                              : 0.0f;
            const float q = rintf(v / ASR_IN_SCALE + (float)ASR_IN_ZERO);
            const int8_t v8 = (int8_t)(q < -128.0f ? -128.0f : q > 127.0f ? 127.0f : q);
            in[t * ASR_MELS + m] = (int8_t)((uint8_t)v8 ^ 0x80u);   /* the NPU reads u8 = int8 + 128 */
        }
    }
    return run_npu();
}

/* NPU on the input buffer as it is; log-probabilities into s_logp. 0 = ok. */
static int run_npu(void)
{
    /* The NPU is shared with the wake-word model and the command model's projections:
     * hold the runtime's lock and point the NPU at this model's sections and input before the run -
     * the runtime writes them only when a model is loaded, so the last one loaded would run. */
    ipro_ai_npu_lock();
    const IPROAI_Model_t *md = (const IPROAI_Model_t *)s_hdl;
    imgBuffer = (char *)s_in - IN_HEAD;
    hal_npu_layer_setup(md->inst.npu.inst_buf, md->inst.npu.weights_buf, md->inst.npu.bias_buf,
                        md->inst.npu.mult_shift_buf);
    hal_npu_set_input_buffer(md->buffer, md->net->patch_size);
    hal_npu_set_net_param((uint8_t)md->net->unsign_input, (uint8_t)md->net->relu_n, (uint8_t)md->net->use_tflite,
                          (uint32_t)md->net->mode);
    L1C_DCACHE_CLEAN_INVALID_RANGE((uintptr_t)s_in, ASR_FRAMES * ASR_MELS);
    NPU_Img_Ext_Addr_Cfg((uint32_t)(uintptr_t)s_in);
    const uint32_t t0 = now_ms();
    if (iproai_startCompute(s_hdl) != IPROAI_STATUS_NO_ERROR) {
        ipro_ai_npu_unlock();
        return -1;
    }
    s_st.npu_ms = now_ms() - t0;
    uint32_t osz = 0;
    const uint8_t *out = iproai_getOutputBuffer(s_hdl, &osz);
    if (!out || osz < (uint32_t)(ASR_STEPS * s_pitch)) {
        printf("[ASR] output %lu B, want %d\r\n", (unsigned long)osz, ASR_STEPS * s_pitch);
        ipro_ai_npu_unlock();
        return -1;
    }
    L1C_DCACHE_INVALID_RANGE((uintptr_t)out, (uint32_t)(ASR_STEPS * s_pitch));
    for (int t = 0; t < ASR_STEPS; t++) {
        float *row = s_logp + (size_t)t * ASR_CLASSES, mx = -1e30f, sum = 0.0f;
        for (int c = 0; c < ASR_CLASSES; c++) {
            row[c] = ((float)out[t * s_pitch + c] - (float)s_out_zp) * s_out_scale;
            mx = row[c] > mx ? row[c] : mx;
        }
        for (int c = 0; c < ASR_CLASSES; c++) {
            sum += expf(row[c] - mx);
        }
        const float lse = mx + logf(sum);
        for (int c = 0; c < ASR_CLASSES; c++) {
            row[c] -= lse;
        }
    }
    ipro_ai_npu_unlock();
    return 0;
}

static int steps_of(int frames)
{
    for (int i = 0; i < 3; i++) {
        frames = (frames + 1) / 2;
    }
    return frames;
}

/* Nothing to act on. */
static void quiet_end(void)
{
    voice_set_state(VOICE_IDLE);
}

static void take(void)
{
    static char text[TEXT_MAX];
    const int frames = record();
    s_st.takes++;
    s_st.frames = (uint32_t)frames;
    if (frames < 20) {                      /* under 0.2 s: a tap, not a request */
        quiet_end();
        return;
    }
    if (s_st.peak < MIN_PEAK) {             /* nobody spoke: noise must not become a request */
        printf("[ASR] %lu ms audio, peak %lu: nothing said\r\n", (unsigned long)s_st.rec_ms, (unsigned long)s_st.peak);
        quiet_end();
        return;
    }
    voice_set_state(VOICE_THINKING);
    const int speech = trim(frames);
    if (infer(speech) != 0) {
        printf("[ASR] NPU run failed\r\n");
        quiet_end();
        return;
    }
    const uint32_t t1 = now_ms();
    const int n = decode(steps_of(speech), text, sizeof text);
    s_st.decode_ms = now_ms() - t1;
    printf("[ASR] %lu ms audio (%lu ms speech), peak %lu, NPU %lu ms, beam %lu ms: \"%s\"\r\n", (unsigned long)s_st.rec_ms,
           (unsigned long)s_st.kept * 10u, (unsigned long)s_st.peak, (unsigned long)s_st.npu_ms, (unsigned long)s_st.decode_ms, text);
    if (n == 0) {
        quiet_end();
        return;
    }
    if (voice_llm_say(text) != 0) {         /* the command model is still on the last request */
        printf("[ASR] busy: request dropped\r\n");
        quiet_end();
    }
}

/* Syllables of s_logp over `steps` as one string. */
static int decode(int steps, char *text, size_t len)
{
    uint16_t syl[ASR_MAX_SYL];
    const asr_beam_cfg_t cfg = {.width = ASR_BEAM_WIDTH, .top = ASR_BEAM_TOP, .alpha = ASR_LM_ALPHA,
                                .beta = ASR_LM_BETA, .prune = ASR_BEAM_PRUNE};
    const int n = asr_beam(s_logp, steps, ASR_CLASSES, &s_lm, &cfg, syl, ASR_MAX_SYL);
    size_t used = 0;
    text[0] = '\0';
    for (int i = 0; i < n && used + 8 < len; i++) {
        used += (size_t)snprintf(text + used, len - used, "%s%s", i ? " " : "", SYL[syl[i]]);
    }
    return n;
}

/* ---- wake word ---- */

/* One microphone frame into the wake-word ring; true when a window is due for a score. */
static bool kws_push(asr_fbank_t *fb, resamp_t *rs, const int16_t *pcm)
{
    static float x[MIC_FRAME + 8];
    uint8_t f[2 * ASR_MELS];
    const int n = resample(rs, pcm, MIC_FRAME, x);
    const int got = asr_fbank_push(fb, x, n, f, 2);
    for (int k = 0; k < got; k++) {
        const int slot = (s_ring_head + s_ring_n) % KWS_FRAMES;
        memcpy(s_ring + (size_t)slot * ASR_MELS, f + k * ASR_MELS, ASR_MELS);
        if (s_ring_n < KWS_FRAMES) {
            s_ring_n++;
        } else {
            s_ring_head = (s_ring_head + 1) % KWS_FRAMES;
        }
        s_ring_new++;
    }
    if (s_ring_n < KWS_FRAMES || s_ring_new < KWS_HOP) {
        return false;
    }
    s_ring_new = 0;
    return true;
}

static uint32_t window_peak(void)
{
    uint32_t p = 0;
    for (int i = 0; i < PEAK_SLOTS; i++) p = s_peaks[i] > p ? s_peaks[i] : p;
    return p;
}

static void kws_reset(asr_fbank_t *fb, resamp_t *rs)
{
    memset(s_peaks, 0, sizeof s_peaks);
    s_ring_head = s_ring_n = s_ring_new = 0;
    asr_fbank_init(fb);
    *rs = (resamp_t){0};
}

/* The wake word was heard: answer, then listen for the request. */
static void wake(float score)
{
    static int16_t pcm[MIC_FRAME];
    s_wakes++;
    printf("[KWS] wake (score %.2f, peak %lu, NPU %lu us)\r\n", (double)score, (unsigned long)window_peak(),
           (unsigned long)kws_last_us());
    if (g_voice_cb->on_wake) {
        g_voice_cb->on_wake();
    }
    for (const uint32_t t1 = now_ms(); now_ms() - t1 < WAKE_TAIL_MS;) {   /* the mic keeps running */
        (void)audio_capture_read(s_mic, pcm, sizeof pcm, 20);
    }
    s_by_key = false;
    s_until = now_ms() + WAKE_LISTEN_MS;
    s_want = true;
}

static void voice_task(void *arg)
{
    (void)arg;
    static int16_t pcm[MIC_FRAME];
    asr_fbank_t fb;
    resamp_t rs;
    bool was_down = false;
    kws_reset(&fb, &rs);
    audio_capture_start();
    for (;;) {
        const bool down = key_down();
        if (down && !was_down && s_state == VOICE_IDLE) {   /* press: talk while held */
            s_by_key = true;
            s_want = true;
        }
        was_down = down;
        if (s_want) {
            take();
            was_down = key_down();
            kws_reset(&fb, &rs);
            continue;
        }
        if (audio_capture_read(s_mic, pcm, sizeof pcm, 100) != sizeof pcm) {
            continue;
        }
        if (!s_kws) {
            continue;
        }
        if (s_state != VOICE_IDLE) {                /* no wake word while a request is being understood */
            kws_reset(&fb, &rs);
            continue;
        }
        uint32_t pk = 0;
        for (int i = 0; i < MIC_FRAME; i++) {
            const uint32_t a = (uint32_t)(pcm[i] < 0 ? -pcm[i] : pcm[i]);
            pk = a > pk ? a : pk;
        }
        s_peaks[s_peak_i] = (uint16_t)(pk > 65535u ? 65535u : pk);
        s_peak_i = (s_peak_i + 1) % PEAK_SLOTS;
        if (kws_push(&fb, &rs, pcm)) {
            const float sc = kws_score(s_ring, s_ring_head);
            s_kws_best = sc > s_kws_best ? sc : s_kws_best;
            static float peak_sc = -1e30f;
            static int n_sc;
            peak_sc = sc > peak_sc ? sc : peak_sc;
            if (++n_sc == 5) {                      /* every 0.5 s: the best of the last 5 windows */
                if (s_kws_log && peak_sc > KWS_THRESHOLD - 4.0f) printf("[KWS] %.2f\r\n", (double)peak_sc);
                peak_sc = -1e30f;
                n_sc = 0;
            }
            if (sc > KWS_THRESHOLD && window_peak() < KWS_MIN_PEAK) {
                s_gated++;                          /* the model fired on room noise */
                if (s_kws_log) printf("[KWS] %.2f ignored: peak %lu\r\n", (double)sc, (unsigned long)window_peak());
            } else if (sc > KWS_THRESHOLD) {
                wake(sc);
                kws_reset(&fb, &rs);
            }
        }
    }
}

static int load_model(void)
{
    s_hdl = iproai_create();
    ipro_ai_npu_lock();                     /* the load writes the NPU registers */
    imgBuffer = (char *)s_in - IN_HEAD;
    const IPROAI_Status_e st = s_hdl ? iproai_load_model_from_buffer(s_hdl, g_asr_inm) : IPROAI_STATUS_OUT_OF_MEMORY;
    ipro_ai_npu_unlock();
    if (st != IPROAI_STATUS_NO_ERROR) {
        printf("[ASR] NPU model load failed\r\n");
        return -1;
    }
    s_net = iproai_getNetInfo(s_hdl);
    if (!s_net || s_net->output_num != 1) {
        printf("[ASR] no net info\r\n");
        return -1;
    }
    const struct cpu_inst_layer_t *ol = &s_net->layers[s_net->output_layer[0]];
    s_out_scale = ol->output_scale;
    s_out_zp = ol->tf_output_offset;
    s_pitch = (ASR_CLASSES + 3) & ~3;
    printf("[ASR] model: input %dx%dx%d%s, %d layers (%d NPU), out scale %.4f zp %d\r\n", s_net->w, s_net->h,
           s_net->c, s_net->ext_input ? " (external)" : "", s_net->layer_cnt, s_net->npu_layer_cnt,
           (double)s_out_scale, s_out_zp);
    if (s_net->w != ASR_MELS || s_net->h != ASR_FRAMES) {
        printf("[ASR] model input is not %dx%d\r\n", ASR_MELS, ASR_FRAMES);
        return -1;
    }
    return 0;
}

int voice_init(const voice_cb_t *cb)
{
    if (cb) {
        g_voice_cb = cb;
    }
    if (voice_llm_init() != 0) {
        return -1;
    }
    audio_capture_cfg_t cfg = {.type = AUDIO_SRC_DMIC, .sample_rate = ASR_RATE, .frame_samples = MIC_FRAME};
    cfg.dmic.clk_pin = BOARD_MIC_CLK_PIN;
    cfg.dmic.data_pin = BOARD_MIC_DAT_PIN;
    cfg.dmic.channel = BOARD_MIC_PDM_CHANNEL;
    cfg.dmic.digital_gain_db = 18.0f;
    if (audio_capture_init(&cfg) != 0 || (s_mic = audio_capture_add_consumer(MIC_FRAME * 2 * 16)) < 0) {
        printf("[ASR] microphone init failed\r\n");
        return -1;
    }
    uint32_t lm_len = 0;
    memcpy(&lm_len, g_asr_lm + 4, sizeof lm_len);
    const uint8_t *lm = memcmp(g_asr_lm, "SLZ1", 4) ? NULL
                      : xz_unpack(g_asr_lm + 8, (size_t)(g_asr_lm_end - g_asr_lm) - 8, lm_len);
    if (!lm || asr_lm_open(&s_lm, lm, lm_len) != 0 || s_lm.vocab != ASR_CLASSES - 1) {
        printf("[ASR] language model rejected\r\n");
        return -1;
    }
    s_feat = pvPortMalloc((size_t)ASR_FRAMES * ASR_MELS);
    uint8_t *in = pvPortMalloc(IN_HEAD + (size_t)ASR_FRAMES * ASR_MELS);
    s_in = in ? (int8_t *)(in + IN_HEAD) : NULL;
    s_logp = pvPortMalloc((size_t)ASR_STEPS * ASR_CLASSES * sizeof(float));
    if (!s_feat || !s_in || !s_logp || load_model() != 0) {
        return -1;
    }
    s_kws = kws_init() == 0;
    gpio_set_mode(KEY_PIN, GPIO_INPUT_PP_MODE);
    if (xTaskCreate(voice_task, "voice", TASK_WORDS, NULL, TASK_PRIO, NULL) != pdPASS) {
        return -1;
    }
    printf("[ASR] ready: %shold SW4 and speak\r\n", s_kws ? "say the wake word, or " : "");
    return 0;
}
