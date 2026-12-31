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
 * @file audio.c
 * @brief Tone, record, play and monitor on top of components/audio.
 */

#include <generated/autoconf.h>

#include "audio.h"
#include "board_config.h"

#include <stdio.h>
#include <string.h>
#include <math.h>

#include <FreeRTOS.h>
#include <task.h>
#include <stream_buffer.h>

#include "audio_output.h"
#include "audio_capture.h"
#include "audio_asrc.h"
#include "ff.h"
#include "hal_mtimer.h"
#include "keys.h"
#include "rgb_led.h"
#include "sdcard.h"
#include "hal_gpio.h"
#include "drv_glb.h"
#include "ipro_log.h"

#define LOG_TAG "AUDIO"

#define TONE_RATE_HZ      32000u   /* DAC native rate, skips the resampler */
#define TONE_CHUNK        512u
#define TONE_LUT_SIZE     256u

#define MIC_DIGITAL_GAIN_DB   18.0f  /* AUADC hardware maximum for PDM */
#define HSMIC_ANALOG_GAIN_DB  24     /* AUADC PGA, 6..42 in 3 dB steps */
#define AUX_ANALOG_GAIN_DB    6      /* line level - keep the PGA low */
#define GAIN_DB_DEFAULT       20

#define CAPTURE_BUF_BYTES     (AUDIO_FRAME_SAMPLES * sizeof(int16_t) * 8)   /* 160 ms */
/* SD recording rides out card stalls (cluster allocation, wear levelling)
 * that last well beyond the 160 ms above: 1 s of PCM. */
#define SDREC_BUF_BYTES       (AUDIO_RATE_HZ * sizeof(int16_t))
#define SDREC_CHUNK_SAMPLES   2048u      /* 128 ms per f_write */
#define SDREC_SYNC_SEC        30u        /* f_sync period: a pulled cable loses <= 30 s */
/* The PDM path does not run at the 16,000 Hz asked for: nominally 2.032 MHz /
 * 128 = 15,875 Hz, and a Reef measured 15,871.5-15,872.1 Hz against the mtimer
 * (2026-10-30, 20 s and 120 s takes, no stalls), about 200 ppm below that. The
 * header carries the rate each recording measures; one far from 15,875 means
 * blocks were lost. */
#define PDM_TRUE_RATE_HZ      15875u
#define PDM_RATE_TOL_HZ       80u        /* 0.5 %: a lost 128 ms block in 25 s */

typedef enum { JOB_NONE = 0, JOB_TONE, JOB_RECORD, JOB_PLAY, JOB_LOOP, JOB_SDREC, JOB_USBMIC,
               JOB_USBHOST, JOB_USBSPK } job_t;

typedef struct {
    job_t         job;
    audio_in_t   src;
    audio_route_t route;
    uint32_t      freq_hz;
    uint32_t      ms;
    uint32_t      amp_pct;
    uint32_t      seconds;
    char          path[AUDIO_SDREC_PATH_MAX];
} job_args_t;

static TaskHandle_t   s_task;
static volatile bool  s_busy;
static volatile bool  s_stop_req;
static job_args_t     s_args;

static int16_t       *s_rec;
static uint32_t       s_rec_cap;       /* samples */
static uint32_t       s_rec_len;       /* samples recorded */
static int            s_gain_db = GAIN_DB_DEFAULT;
static int32_t        s_gain_q8  = 256 * 10;   /* 20 dB */
static int            s_pdm_ch   = BOARD_MIC_PDM_CHANNEL;
static bool           s_spk_on;
static int16_t        s_peak;
static uint32_t       s_rms_amp;       /* RMS of the last take, after the settle window */
static int32_t        s_settle_peak;   /* peak inside the settle window */
static uint32_t       s_band_rms_amp;  /* 300-3400 Hz RMS of the last take */
static int32_t        s_dc;            /* mean of the last take */
static int16_t        s_lut[TONE_LUT_SIZE];
static bool           s_lut_ready;

/* ---------------------------------------------------------------------------
 * Amplifier
 * -------------------------------------------------------------------------*/

void audio_spk_enable(bool on)
{
    uint8_t pin[1] = { BOARD_SPK_EN_PIN };

    GLB_GPIO_Func_Init(GPIO_FUN_GPIO, pin, 1);
    gpio_set_mode(BOARD_SPK_EN_PIN, GPIO_OUTPUT_PP_MODE);
    gpio_write(BOARD_SPK_EN_PIN, on ? BOARD_SPK_EN_ACTIVE : !BOARD_SPK_EN_ACTIVE);
    s_spk_on = on;
}

bool audio_spk_enabled(void) { return s_spk_on; }

static void route_apply(audio_route_t route)
{
    audio_spk_enable(route == AUDIO_ROUTE_SPK);
}

/* ---------------------------------------------------------------------------
 * Output sink
 * -------------------------------------------------------------------------*/

/* ring_n / ring_ms: DAC ring segments and their length, 0 = backend default */
static audio_output_t *sink_open_ring(uint32_t rate, audio_route_t route,
                                      uint32_t ring_n, uint32_t ring_ms)
{
    audio_output_cfg_t cfg = {
        .type             = AUDIO_OUTPUT_DAC,
        .mode             = AUDIO_OUTPUT_MODE_STREAMING,
        .sample_rate      = rate,
        .channels         = 1,
        .ring_buf_count   = (uint8_t)ring_n,
        .ring_buf_ms      = (uint16_t)ring_ms,
        .dac_spk_gpio     = BOARD_SPK_EN_PIN,
        .dac_spk_en_active = BOARD_SPK_EN_ACTIVE ? 1 : -1,
    };
    audio_output_t *out = audio_output_create(&cfg);

    if (!out) {
        IPRO_LOGE(LOG_TAG, "audio_output_create failed");
        return NULL;
    }
    if (audio_output_start(out) != 0) {
        IPRO_LOGE(LOG_TAG, "audio_output_start failed");
        audio_output_destroy(out);
        return NULL;
    }
    /* start() switched the amplifier on; the route decides whether it stays. */
    route_apply(route);
    return out;
}

static audio_output_t *sink_open(uint32_t rate, audio_route_t route)
{
    return sink_open_ring(rate, route, 0, 0);
}

static void sink_close(audio_output_t *out)
{
    if (!out) {
        return;
    }
    audio_output_stop(out);
    audio_output_destroy(out);
    audio_spk_enable(false);
}

/* ---------------------------------------------------------------------------
 * Capture source
 * -------------------------------------------------------------------------*/

static int capture_open(audio_in_t src, uint32_t consumer_bytes, int *consumer)
{
    audio_capture_cfg_t cfg = {
        .sample_rate   = AUDIO_RATE_HZ,
        .frame_samples = AUDIO_FRAME_SAMPLES,
    };

    switch (src) {
    case AUDIO_IN_PDM:
        cfg.type = AUDIO_SRC_DMIC;
        cfg.dmic.clk_pin         = BOARD_MIC_CLK_PIN;
        cfg.dmic.data_pin        = BOARD_MIC_DAT_PIN;
        cfg.dmic.channel         = (uint8_t)s_pdm_ch;
        cfg.dmic.digital_gain_db = MIC_DIGITAL_GAIN_DB;
        break;
    case AUDIO_IN_HSMIC:
        cfg.type = AUDIO_SRC_AMIC;
        cfg.amic.single_ended = 0;
        cfg.amic.pos_ch       = BOARD_HSMIC_POS_CH;
        cfg.amic.neg_ch       = BOARD_HSMIC_NEG_CH;
        cfg.amic.gain_db      = HSMIC_ANALOG_GAIN_DB;
        break;
    case AUDIO_IN_AUX:
        cfg.type = AUDIO_SRC_AMIC;
        cfg.amic.single_ended = 1;
        cfg.amic.pos_ch       = BOARD_AUX_L_CH;
        cfg.amic.neg_ch       = BOARD_AUX_R_CH;
        cfg.amic.gain_db      = AUX_ANALOG_GAIN_DB;
        break;
    default:
        return -1;
    }

    if (audio_capture_init(&cfg) != 0) {
        IPRO_LOGE(LOG_TAG, "capture init failed (%s)", audio_src_name(src));
        return -1;
    }
    *consumer = audio_capture_add_consumer(consumer_bytes);
    if (*consumer < 0) {
        audio_capture_deinit();
        return -1;
    }
    if (audio_capture_start() != 0) {
        audio_capture_deinit();
        return -1;
    }
    return 0;
}

static void capture_close(void)
{
    audio_capture_stop();
    audio_capture_deinit();
}

/* ---------------------------------------------------------------------------
 * Helpers
 * -------------------------------------------------------------------------*/

static void gain_apply(int16_t *pcm, uint32_t n)
{
    for (uint32_t i = 0; i < n; i++) {
        int32_t v = ((int32_t)pcm[i] * s_gain_q8) >> 8;
        if (v > 32767) v = 32767;
        if (v < -32768) v = -32768;
        pcm[i] = (int16_t)v;
        if (v < 0) v = -v;
        if (v > s_peak) s_peak = (int16_t)v;
    }
}

static void lut_build(void)
{
    if (s_lut_ready) {
        return;
    }
    for (uint32_t i = 0; i < TONE_LUT_SIZE; i++) {
        s_lut[i] = (int16_t)(32767.0f * sinf(2.0f * 3.14159265f * (float)i / TONE_LUT_SIZE));
    }
    s_lut_ready = true;
}

static int rec_alloc(void)
{
    if (s_rec) {
        return 0;
    }
    s_rec_cap = AUDIO_RATE_HZ * AUDIO_REC_MAX_SEC;
    s_rec = pvPortMalloc(s_rec_cap * sizeof(int16_t));
    if (!s_rec) {
        IPRO_LOGE(LOG_TAG, "record buffer alloc failed (%u samples)", (unsigned)s_rec_cap);
        s_rec_cap = 0;
        return -1;
    }
    return 0;
}

/* ---------------------------------------------------------------------------
 * Jobs
 * -------------------------------------------------------------------------*/

static void do_tone(const job_args_t *a)
{
    static int16_t chunk[TONE_CHUNK];
    uint32_t total = (uint64_t)a->ms * TONE_RATE_HZ / 1000u;
    uint32_t done = 0, phase = 0;
    uint32_t step = (uint32_t)(((uint64_t)a->freq_hz * TONE_LUT_SIZE * 65536u) / TONE_RATE_HZ);
    int32_t  amp_q15 = (int32_t)((a->amp_pct > 100u ? 100u : a->amp_pct) * 32768u / 100u);
    audio_output_t *out;

    lut_build();
    out = sink_open(TONE_RATE_HZ, a->route);
    if (!out) {
        return;
    }
    while (done < total && !s_stop_req) {
        uint32_t n = (total - done < TONE_CHUNK) ? (total - done) : TONE_CHUNK;
        for (uint32_t i = 0; i < n; i++) {
            chunk[i] = (int16_t)(((int32_t)s_lut[(phase >> 16) & (TONE_LUT_SIZE - 1)] * amp_q15) >> 15);
            phase += step;
        }
        audio_output_write(out, chunk, n);
        done += n;
    }
    /* Let the ring drain so the tone is not clipped short. */
    vTaskDelay(pdMS_TO_TICKS(200));
    sink_close(out);
}

/* Every capture_open() starts the PDM decimator / AUADC from zero, and the
 * first tens of ms carry that step: on the Reef a silent PDM take peaked at
 * -2 dBFS with it counted (bench, 2026-10-06). Peak and RMS therefore leave
 * out the first REC_SETTLE_MS; the step's own peak is reported separately. */
#define REC_SETTLE_MS  100u

static int amp_dbfs(int32_t amp)
{
    if (amp <= 0) {
        return -96;
    }
    return (int)(20.0f * log10f((float)amp / 32768.0f));
}

/* One-pole high-pass 300 Hz and low-pass 3400 Hz at 16 kHz, Q15: the voice
 * band. Full-band RMS on a MEMS mic is dominated by DC and mains hum, so it
 * says little about speech (see the EVK PDM gain-budget measurements). */
#define BAND_HPF_A_Q15  29315   /* 1 / (1 + 2*pi*300/16000) */
#define BAND_LPF_A_Q15  18736   /* x / (1 + x), x = 2*pi*3400/16000 */

/* Peak / RMS / DC / voice-band RMS of the raw take, before make-up gain, so
 * they report the mic. Integer filters; only the final square roots are float. */
static void rec_stats(void)
{
    uint32_t skip = AUDIO_RATE_HZ * REC_SETTLE_MS / 1000u;
    uint64_t sq = 0, bsq = 0;
    int64_t  sum = 0;
    int32_t  peak = 0, x_prev = 0, hp = 0, lp = 0;
    uint32_t n = (s_rec_len > skip) ? s_rec_len - skip : 0u;

    s_settle_peak = 0;
    for (uint32_t i = 0; i < s_rec_len; i++) {
        int32_t x = s_rec[i];
        int32_t v = x < 0 ? -x : x;

        hp = (int32_t)(((int64_t)BAND_HPF_A_Q15 * (hp + x - x_prev)) >> 15);
        x_prev = x;
        lp += (int32_t)(((int64_t)BAND_LPF_A_Q15 * (hp - lp)) >> 15);
        if (i < skip) {
            if (v > s_settle_peak) s_settle_peak = v;
            continue;
        }
        if (v > peak) peak = v;
        sq  += (uint64_t)((int64_t)x * x);
        bsq += (uint64_t)((int64_t)lp * lp);
        sum += x;
    }
    s_peak = (int16_t)(peak > 32767 ? 32767 : peak);
    s_rms_amp      = n ? (uint32_t)sqrtf((float)(sq / n)) : 0u;
    s_band_rms_amp = n ? (uint32_t)sqrtf((float)(bsq / n)) : 0u;
    s_dc           = n ? (int32_t)(sum / (int64_t)n) : 0;
}

static void do_record(const job_args_t *a)
{
    int consumer;
    uint32_t want = a->seconds * AUDIO_RATE_HZ;

    if (rec_alloc() != 0 || capture_open(a->src, CAPTURE_BUF_BYTES, &consumer) != 0) {
        return;
    }
    if (want > s_rec_cap) {
        want = s_rec_cap;
    }
    s_rec_len = 0;
    s_peak = 0;
    while (s_rec_len < want && !s_stop_req) {
        uint32_t room = want - s_rec_len;
        uint32_t n = (room < AUDIO_FRAME_SAMPLES) ? room : AUDIO_FRAME_SAMPLES;
        size_t got = audio_capture_read(consumer, &s_rec[s_rec_len], n * sizeof(int16_t), 200);
        if (got == 0) {
            IPRO_LOGW(LOG_TAG, "capture stalled at %u samples", (unsigned)s_rec_len);
            break;
        }
        s_rec_len += got / sizeof(int16_t);
    }
    capture_close();
    rec_stats();
    IPRO_LOGI(LOG_TAG, "recorded %u samples from %s: peak %d dBFS, rms %d dBFS, dc %d, "
                       "voice band (300-3400 Hz) rms %d dBFS; first %u ms left out "
                       "(peak there %d dBFS)",
              (unsigned)s_rec_len, audio_src_name(a->src), audio_last_peak_dbfs(),
              audio_last_rms_dbfs(), (int)s_dc, audio_last_band_rms_dbfs(),
              (unsigned)REC_SETTLE_MS, amp_dbfs(s_settle_peak));
}

static void do_play(const job_args_t *a)
{
    static int16_t chunk[AUDIO_FRAME_SAMPLES];
    audio_output_t *out;
    uint32_t pos = 0;

    if (!s_rec || s_rec_len == 0) {
        IPRO_LOGW(LOG_TAG, "nothing recorded yet");
        return;
    }
    out = sink_open(AUDIO_RATE_HZ, a->route);
    if (!out) {
        return;
    }
    while (pos < s_rec_len && !s_stop_req) {
        uint32_t n = (s_rec_len - pos < AUDIO_FRAME_SAMPLES) ? (s_rec_len - pos) : AUDIO_FRAME_SAMPLES;
        memcpy(chunk, &s_rec[pos], n * sizeof(int16_t));
        gain_apply(chunk, n);
        audio_output_write(out, chunk, n);
        pos += n;
    }
    /* Let the ring drain before the DAC is torn down. */
    vTaskDelay(pdMS_TO_TICKS(200));
    sink_close(out);
}

static void do_loop(const job_args_t *a)
{
    static int16_t chunk[AUDIO_FRAME_SAMPLES];
    audio_output_t *out;
    int consumer;
    uint32_t frames = a->seconds ? a->seconds * (AUDIO_RATE_HZ / AUDIO_FRAME_SAMPLES) : 0;
    uint32_t done = 0;

    if (capture_open(a->src, CAPTURE_BUF_BYTES, &consumer) != 0) {
        return;
    }
    out = sink_open(AUDIO_RATE_HZ, a->route);
    if (!out) {
        capture_close();
        return;
    }
    s_peak = 0;
    while (!s_stop_req && (frames == 0 || done < frames)) {
        size_t got = audio_capture_read(consumer, chunk, sizeof(chunk), 200);
        if (got == 0) {
            IPRO_LOGW(LOG_TAG, "capture stalled");
            break;
        }
        gain_apply(chunk, got / sizeof(int16_t));
        audio_output_write(out, chunk, got / sizeof(int16_t));
        done++;
    }
    sink_close(out);
    capture_close();
}

/* ---------------------------------------------------------------------------
 * Record to the SD card (long takes, e.g. a meeting for a test set)
 * -------------------------------------------------------------------------*/

static int16_t s_sd_chunk[SDREC_CHUNK_SAMPLES];

static void put_le(uint8_t *p, uint32_t v, int bytes)
{
    for (int i = 0; i < bytes; i++) {
        p[i] = (uint8_t)(v >> (8 * i));
    }
}

/* 44-byte PCM WAV header: mono, 16-bit. */
static void wav_header(uint8_t h[44], uint32_t rate, uint32_t samples)
{
    const uint32_t data = samples * 2u;
    memcpy(h, "RIFF", 4);
    put_le(h + 4, data + 36u, 4);
    memcpy(h + 8, "WAVEfmt ", 8);
    put_le(h + 16, 16u, 4);          /* fmt chunk size */
    put_le(h + 20, 1u, 2);           /* PCM */
    put_le(h + 22, 1u, 2);           /* mono */
    put_le(h + 24, rate, 4);
    put_le(h + 28, rate * 2u, 4);    /* byte rate */
    put_le(h + 32, 2u, 2);           /* block align */
    put_le(h + 34, 16u, 2);          /* bits per sample */
    memcpy(h + 36, "data", 4);
    put_le(h + 40, data, 4);
}

static void do_sdrec(const job_args_t *a)
{
    FIL f;
    UINT bw;
    uint8_t hdr[44];
    int consumer;
    uint32_t n = 0, stalls = 0, next_sync = SDREC_SYNC_SEC;
    uint64_t t0 = 0;

    if (!sdcard_is_mounted() && sdcard_mount() != SD_OK) {
        IPRO_LOGE(LOG_TAG, "sdrec: no SD card");
        return;
    }
    (void)f_mkdir("sd:/rec");
    if (f_open(&f, a->path, FA_CREATE_ALWAYS | FA_WRITE) != FR_OK) {
        IPRO_LOGE(LOG_TAG, "sdrec: cannot create %s", a->path);
        return;
    }
    wav_header(hdr, PDM_TRUE_RATE_HZ, 0);
    if (f_write(&f, hdr, sizeof(hdr), &bw) != FR_OK ||
        capture_open(a->src, SDREC_BUF_BYTES, &consumer) != 0) {
        f_close(&f);
        return;
    }
    rgb_led_set(40, 0, 0);                       /* red while the microphone is recorded */
    s_peak = 0;
    const uint32_t want = a->seconds * PDM_TRUE_RATE_HZ;
    while (n < want && !s_stop_req) {
        size_t got = audio_capture_read(consumer, s_sd_chunk, sizeof(s_sd_chunk), 500);
        if (got == 0) {
            stalls++;
            IPRO_LOGW(LOG_TAG, "sdrec: capture stalled at %u samples", (unsigned)n);
            if (stalls > 3) break;
            continue;
        }
        if (t0 == 0) {
            t0 = mtimer_get_time_us();           /* rate counts from the first block on */
        } else {
            n += got / sizeof(int16_t);
        }
        /* the decimator's start-up step (REC_SETTLE_MS) would otherwise be the peak */
        for (uint32_t i = 0; n > PDM_TRUE_RATE_HZ / 4u && i < got / sizeof(int16_t); i++) {
            int16_t v = s_sd_chunk[i] < 0 ? (int16_t)-(s_sd_chunk[i] + 1) : s_sd_chunk[i];
            if (v > s_peak) s_peak = v;
        }
        if (f_write(&f, s_sd_chunk, got, &bw) != FR_OK || bw != got) {
            IPRO_LOGE(LOG_TAG, "sdrec: write failed after %u samples (card full?)", (unsigned)n);
            break;
        }
        if (n / PDM_TRUE_RATE_HZ >= next_sync) {
            f_sync(&f);
            next_sync += SDREC_SYNC_SEC;
        }
    }
    const uint64_t us = mtimer_get_time_us() - t0;
    capture_close();
    rgb_led_off();

    /* Every block after the first was counted against the time since the
     * first arrived; dropped blocks show up as a rate below 15,875. */
    const uint32_t total = (uint32_t)(f_size(&f) - sizeof(hdr)) / 2u;
    const uint32_t mhz10 = us ? (uint32_t)((uint64_t)n * 10000000ull / us) : 0;   /* Hz x 10 */
    uint32_t rate = (mhz10 + 5u) / 10u;
    if (rate + PDM_RATE_TOL_HZ < PDM_TRUE_RATE_HZ || rate > PDM_TRUE_RATE_HZ + PDM_RATE_TOL_HZ) {
        IPRO_LOGW(LOG_TAG, "sdrec: measured %u.%u Hz, far from 15875 - samples were lost",
                  (unsigned)(mhz10 / 10u), (unsigned)(mhz10 % 10u));
        rate = PDM_TRUE_RATE_HZ;
    }
    wav_header(hdr, rate, total);
    f_lseek(&f, 0);
    f_write(&f, hdr, sizeof(hdr), &bw);
    f_close(&f);
    IPRO_LOGI(LOG_TAG, "sdrec: %s %u samples (%u s) at %u Hz, measured %u.%u Hz, "
                       "peak %d dBFS, stalls %u",
              a->path, (unsigned)total, (unsigned)(total / rate), (unsigned)rate,
              (unsigned)(mhz10 / 10u), (unsigned)(mhz10 % 10u), amp_dbfs(s_peak), (unsigned)stalls);
}

/* ---------------------------------------------------------------------------
 * USB microphone: capture -> audio_asrc -> UAC at the host's 16,000 Hz
 * -------------------------------------------------------------------------*/

#if defined(CONFIG_CHERRYUSB_DEVICE_AUDIO)

/* The AUADC runs near 15,872.5 Hz on the Reef (PDM_TRUE_RATE_HZ above) and the
 * host drains exactly 16 samples per USB frame. A fixed packet size on a slower
 * source would underrun every few seconds (the UAC sink then inserts 32 ms of
 * silence), so the capture goes through the drift resampler and its level
 * controller holds the UAC queue near USBMIC_TARGET. */
#define USBMIC_IN_MHZ    15872500u
#define USBMIC_OUT_MHZ   16000000u
#define USBMIC_TARGET    1800        /* ring is primed with 1536 on open, plus a frame */
#define USBMIC_MAX_PPM   500
#define USBMIC_LOW       256         /* below one UAC segment: an underrun was close */

static audio_asrc_t     s_usb_asrc;
static audio_asrc_ctl_t s_usb_ctl;
static int16_t          s_usb_out[AUDIO_FRAME_SAMPLES + AUDIO_FRAME_SAMPLES / 8];
static audio_usbmic_stats_t s_usb_stats;

static void usbmic_feed(audio_output_t *usb, const int16_t *pcm, uint32_t n_in)
{
    uint32_t pos = 0;

    while (pos < n_in) {
        uint32_t used = 0;
        uint32_t n = audio_asrc_process(&s_usb_asrc, &pcm[pos], n_in - pos, s_usb_out,
                                        sizeof(s_usb_out) / sizeof(s_usb_out[0]), &used);
        if (n) {
            audio_output_write(usb, s_usb_out, n);
            s_usb_stats.samples += n;
        }
        if (used == 0 && n == 0) {
            break;
        }
        pos += used;
    }
}

static void do_usbmic(const job_args_t *a)
{
    static int16_t frame[AUDIO_FRAME_SAMPLES];
    audio_output_cfg_t cfg = {
        .type        = AUDIO_OUTPUT_UAC,
        .mode        = AUDIO_OUTPUT_MODE_STREAMING,
        .sample_rate = AUDIO_RATE_HZ,
        .channels    = 1,
    };
    audio_output_t *usb = audio_output_create(&cfg);
    uint32_t stalls = 0, captured = 0;
    int consumer;
    bool open = false;

    if (!usb) {
        IPRO_LOGE(LOG_TAG, "usb: UAC sink create failed");
        return;
    }
    if (audio_output_start(usb) != 0) {
        audio_output_destroy(usb);
        return;
    }
    if (capture_open(a->src, CAPTURE_BUF_BYTES, &consumer) != 0) {
        audio_output_destroy(usb);
        return;
    }
    audio_asrc_init(&s_usb_asrc, USBMIC_IN_MHZ, USBMIC_OUT_MHZ);
    /* One controller for the whole job: the clock offset it has learned (it
     * settles in ~2 min) carries over when the host closes and reopens. */
    audio_asrc_ctl_init(&s_usb_ctl, USBMIC_TARGET, USBMIC_MAX_PPM);
    memset(&s_usb_stats, 0, sizeof(s_usb_stats));
    rgb_led_set(40, 0, 0);                       /* red while the microphone is live */
    s_peak = 0;
    while (!s_stop_req) {
        size_t got = audio_capture_read(consumer, frame, sizeof(frame), 200);
        if (got == 0) {
            IPRO_LOGW(LOG_TAG, "usb: capture stalled");
            if (++stalls > 3) break;
            continue;
        }
        int32_t queued = audio_output_uac_queued(usb);
        if (queued < 0) {                        /* host is not recording: drop */
            if (open) {
                IPRO_LOGI(LOG_TAG, "usb: host closed the mic after %u samples, %u near-underruns",
                          (unsigned)s_usb_stats.samples, (unsigned)s_usb_stats.lows);
                open = false;
            }
            continue;
        }
        if (!open) {                             /* host (re)opened: the sink re-primed its ring */
            audio_asrc_reset(&s_usb_asrc);
            s_usb_stats.opens++;
            s_usb_stats.samples = 0;
            s_usb_stats.lows = 0;
            open = true;
        }
        if (queued < USBMIC_LOW) {
            s_usb_stats.lows++;
        }
        s_usb_stats.level = queued;
        s_usb_stats.trim_x100 = audio_asrc_ctl_update(&s_usb_ctl,
                                                      queued + (int32_t)audio_asrc_pending(&s_usb_asrc));
        audio_asrc_trim_ppm_x100(&s_usb_asrc, s_usb_stats.trim_x100);
        /* the decimator's start-up step (REC_SETTLE_MS) would otherwise be the peak */
        for (uint32_t i = 0; captured > AUDIO_RATE_HZ / 4u && i < got / sizeof(int16_t); i++) {
            int16_t v = frame[i] < 0 ? (int16_t)-(frame[i] + 1) : frame[i];
            if (v > s_peak) s_peak = v;
        }
        captured += got / sizeof(int16_t);
        usbmic_feed(usb, frame, got / sizeof(int16_t));
    }
    capture_close();
    audio_output_stop(usb);
    audio_output_destroy(usb);
    rgb_led_off();
    IPRO_LOGI(LOG_TAG, "usb: mic off (%u host opens, peak %d dBFS)",
              (unsigned)s_usb_stats.opens, amp_dbfs(s_peak));
}

void audio_usbmic_stats(audio_usbmic_stats_t *st)
{
    *st = s_usb_stats;
}

/* `mic usb host`: the host plays into the board (UAC speaker) and records it
 * back (UAC microphone). Both directions run on the host's USB frame clock, so
 * there is no resampler: a stream buffer carries the speaker packets from the
 * USB interrupt to this task, audio_usbhost_process() sees every 20 ms frame on
 * the way through, and the frame goes back out as the microphone. Digital
 * injection for scoring on-board processing against recorded audio. */
#define USBHOST_BUF_BYTES  (AUDIO_RATE_HZ * sizeof(int16_t))   /* 1 s */
/* A host that opens the microphone before it starts playing drains the UAC
 * queue into an underrun first, which leaves it two segments (32 ms) deep:
 * one late frame from then on is a gap. Below USBHOST_MIN the queue is topped
 * up with silence to USBHOST_TARGET; in steady state both sides run on the
 * same USB frame clock, so that happens once per playback start. */
#define USBHOST_MIN        768
#define USBHOST_TARGET     1536

static StreamBufferHandle_t s_host_sb;

static void usbhost_rx(const int16_t *pcm, uint32_t samples, void *ctx)
{
    BaseType_t woken = pdFALSE;
    size_t bytes = samples * sizeof(int16_t);
    size_t sent = xStreamBufferSendFromISR(s_host_sb, pcm, bytes, &woken);

    (void)ctx;
    s_usb_stats.rx += samples;
    if (sent < bytes) {
        s_usb_stats.rx_drop += (uint32_t)((bytes - sent) / sizeof(int16_t));
    }
    portYIELD_FROM_ISR(woken);
}

/* Pass-through; an on-board engine overrides this to see (and may rewrite)
 * every frame between the host's speaker stream and its microphone stream. */
__attribute__((weak)) void audio_usbhost_process(int16_t *pcm, uint32_t n)
{
    (void)pcm;
    (void)n;
}

static void do_usbhost(const job_args_t *a)
{
    static int16_t frame[AUDIO_FRAME_SAMPLES];
    static const int16_t silence[USBHOST_TARGET];
    audio_output_cfg_t cfg = {
        .type        = AUDIO_OUTPUT_UAC,
        .mode        = AUDIO_OUTPUT_MODE_STREAMING,
        .sample_rate = AUDIO_RATE_HZ,
        .channels    = 1,
        .uac_rx_hook = usbhost_rx,
    };
    audio_output_t *usb;
    bool open = false;

    (void)a;
    if (!s_host_sb) {
        s_host_sb = xStreamBufferCreate(USBHOST_BUF_BYTES, sizeof(frame));
        if (!s_host_sb) {
            IPRO_LOGE(LOG_TAG, "usb host: stream buffer alloc failed");
            return;
        }
    }
    xStreamBufferReset(s_host_sb);
    memset(&s_usb_stats, 0, sizeof(s_usb_stats));
    usb = audio_output_create(&cfg);
    if (!usb) {
        IPRO_LOGE(LOG_TAG, "usb host: UAC sink create failed");
        return;
    }
    if (audio_output_start(usb) != 0) {
        audio_output_destroy(usb);
        return;
    }
    rgb_led_set(0, 0, 40);                       /* blue: no microphone is live */
    while (!s_stop_req) {
        size_t got = xStreamBufferReceive(s_host_sb, frame, sizeof(frame), pdMS_TO_TICKS(200));
        if (got == 0) {
            continue;                            /* host is not playing */
        }
        uint32_t n = (uint32_t)(got / sizeof(int16_t));
        audio_usbhost_process(frame, n);
        int32_t queued = audio_output_uac_queued(usb);
        if (queued < 0) {                        /* host is not recording */
            open = false;
            continue;
        }
        if (!open) {
            s_usb_stats.opens++;
            open = true;
        }
        if (queued < USBHOST_MIN) {
            s_usb_stats.lows++;
            audio_output_write(usb, silence, (uint32_t)(USBHOST_TARGET - queued));
        }
        s_usb_stats.level = queued;
        audio_output_write(usb, frame, n);
        s_usb_stats.samples += n;
    }
    audio_output_stop(usb);
    audio_output_destroy(usb);
    rgb_led_off();
    IPRO_LOGI(LOG_TAG, "usb host: off (%u samples in, %u dropped, %u out, %u silence top-ups)",
              (unsigned)s_usb_stats.rx, (unsigned)s_usb_stats.rx_drop,
              (unsigned)s_usb_stats.samples, (unsigned)s_usb_stats.lows);
}

/* ---------------------------------------------------------------------------
 * `spk usb`: the board as a 48 kHz stereo USB speaker for the host's music
 *
 * USB interrupt: stereo -> mono -> stream buffer (host clock, 48 per ms).
 * This task:     63-tap low-pass at 48 kHz (the ASRC's interpolation filter
 *                sits near the input Nyquist, so 16-24 kHz would fold back)
 *                -> audio_asrc 48 -> 32 kHz, trimmed by the FIFO level so the
 *                DAC's crystal and the host's frame clock may differ
 *                -> host volume / mute -> DAC at its native 32 kHz.
 * While the host sends nothing the DAC gets silence: its ring is cyclic and
 * would otherwise replay the last segments as a buzz.
 * -------------------------------------------------------------------------*/

#include "usbd_audio.h"

#define USBSPK_RATE_HZ     48000u
#define USBSPK_DAC_HZ      32000u     /* DAC native: its own resampler is skipped */
#define USBSPK_IN_MHZ      48000000u
#define USBSPK_OUT_MHZ     32000000u
#define USBSPK_OUT_EP      0x02       /* AUDIO_OUT_EP in audio_output_uac.c */
#define USBSPK_BLOCK       480u       /* 10 ms of 48 kHz mono per pass */
#define USBSPK_FIFO_BYTES  (USBSPK_RATE_HZ / 1000u * 250u * sizeof(int16_t))   /* 250 ms */
/* The DAC ring must never run dry: the DMA keeps cycling, and once it has
 * caught the writer it replays old segments in between new ones for as long
 * as the writer only keeps pace (heard as choppy audio after a pause). So the
 * ring is kept full - silence while the host is quiet, writes block on it -
 * and the margin for clock drift and USB jitter sits in the FIFO in front.
 * The controller holds the sum, counted at 48 kHz: full ring + 20 ms FIFO. */
#define USBSPK_TARGET      4032       /* 64 ms ring + 20 ms FIFO */
#define USBSPK_PRIME       1440       /* 30 ms in the FIFO before playback starts */
#define USBSPK_MAX_PPM     1000
#define USBSPK_STARVE_MS   40u        /* nothing for this long: the host paused */
#define USBSPK_SILENCE     320u       /* 10 ms at 32 kHz, written while idle */
#define USBSPK_DAC_RING_N  4u         /* 4 x 16 ms = 64 ms of latency in the ring */
#define USBSPK_DAC_RING_MS 16u
#define USBSPK_PKT_FRAMES  64u        /* > 48 frames per 1 ms packet */
#define USBSPK_AA_TAPS     63u
#define USBSPK_VOL_MIN_DB  37         /* the class driver's GET_MIN */
#define USBSPK_VOL_ZERO    128        /* CherryUSB UAC1 volume encoding: dB + 128 */

/* Kaiser (beta 7) windowed sinc, 14.5 kHz at 48 kHz, Q15, unity DC gain:
 * flat to 13 kHz, -47 dB at 16 kHz, <= -69 dB from 16.5 kHz up. */
static const int16_t s_aa_coef[USBSPK_AA_TAPS] = {
    2, 2, -7, 3, 13, -18, -10, 42, -18, -57, 76, 30, -143, 67, 161, -224,
    -61, 369, -196, -372, 559, 96, -860, 524, 831, -1421, -125, 2386, -1874, -3132, 9843, 19796,
    9843, -3132, -1874, 2386, -125, -1421, 831, 524, -860, 96, 559, -372, -196, 369, -61, -224,
    161, 67, -143, 30, 76, -57, -18, 42, -10, -18, 13, 3, -7, 2, 2,
};

/* 10^(-dB/20) in Q15 for 0..37 dB of host attenuation */
static const int16_t s_vol_q15[USBSPK_VOL_MIN_DB + 1] = {
    32767, 29205, 26029, 23198, 20675, 18427, 16423, 14637, 13045, 11627, 10362, 9235, 8231,
    7336, 6538, 5827, 5193, 4629, 4125, 3677, 3277, 2920, 2603, 2320, 2068, 1843, 1642, 1464,
    1305, 1163, 1036, 924, 823, 734, 654, 583, 519, 463,
};

static StreamBufferHandle_t s_spk_sb;
static int16_t  s_spk_in[USBSPK_BLOCK];
static int16_t  s_spk_flt[USBSPK_BLOCK];
static int16_t  s_spk_out[USBSPK_BLOCK * 2u / 3u + 16u];
static int16_t  s_aa_hist[USBSPK_AA_TAPS - 1u + USBSPK_BLOCK];
static volatile uint8_t s_spk_vol = USBSPK_VOL_ZERO;
static volatile bool    s_spk_mute;
static uint32_t         s_spk_dac_written;   /* every sample handed to the DAC, silence included */
static int32_t          s_spk_dac_deficit;   /* DAC time that passed with nothing new to play */

static void usbspk_dac_write(audio_output_t *dac, const int16_t *pcm, uint32_t n)
{
    audio_output_write(dac, pcm, n);
    s_spk_dac_written += n;
}

/* Samples given to the DAC and not yet played, at 32 kHz. The DMA never stops:
 * when it runs ahead of the writer it replays old data (a stale segment), and
 * that time is gone, not owed - the queue is empty then, never negative. */
static int32_t usbspk_dac_queued(audio_output_t *dac)
{
    int32_t q = (int32_t)(s_spk_dac_written - audio_output_consumed(dac)) + s_spk_dac_deficit;

    if (q < 0) {
        s_spk_dac_deficit -= q;
        q = 0;
    }
    return q;
}

/* CherryUSB feature-unit hooks (weak in usbd_audio.c). Only the speaker's unit
 * (endpoint 0x02) is acted on; the microphone's reads back 0 dB, unmuted. */
void usbd_audio_set_volume(uint8_t ep, uint8_t ch, int volume)
{
    (void)ch;
    if (ep != USBSPK_OUT_EP) {
        return;
    }
    if (volume > USBSPK_VOL_ZERO) {
        volume = USBSPK_VOL_ZERO;
    }
    /* 0 = the host's -inf (silence); otherwise no quieter than GET_MIN */
    if (volume > 0 && volume < USBSPK_VOL_ZERO - USBSPK_VOL_MIN_DB) {
        volume = USBSPK_VOL_ZERO - USBSPK_VOL_MIN_DB;
    }
    s_spk_vol = (uint8_t)(volume < 0 ? 0 : volume);
}

int usbd_audio_get_volume(uint8_t ep, uint8_t ch)
{
    (void)ch;
    return (ep == USBSPK_OUT_EP) ? s_spk_vol : USBSPK_VOL_ZERO;
}

void usbd_audio_set_mute(uint8_t ep, uint8_t ch, bool mute)
{
    (void)ch;
    if (ep == USBSPK_OUT_EP) {
        s_spk_mute = mute;
    }
}

bool usbd_audio_get_mute(uint8_t ep, uint8_t ch)
{
    (void)ch;
    return (ep == USBSPK_OUT_EP) ? s_spk_mute : false;
}

/* USB interrupt, once per 1 ms packet: L/R average into the FIFO. */
static void usbspk_rx(const int16_t *pcm, uint32_t frames, void *ctx)
{
    static int16_t mono[USBSPK_PKT_FRAMES];
    BaseType_t woken = pdFALSE;
    uint32_t n = (frames > USBSPK_PKT_FRAMES) ? USBSPK_PKT_FRAMES : frames;

    (void)ctx;
    for (uint32_t i = 0; i < n; i++) {
        mono[i] = (int16_t)(((int32_t)pcm[2u * i] + (int32_t)pcm[2u * i + 1u]) >> 1);
    }
    size_t bytes = n * sizeof(int16_t);
    size_t sent = xStreamBufferSendFromISR(s_spk_sb, mono, bytes, &woken);

    s_usb_stats.rx += n;
    if (sent < bytes) {
        s_usb_stats.rx_drop += (uint32_t)((bytes - sent) / sizeof(int16_t));
    }
    portYIELD_FROM_ISR(woken);
}

/* Symmetric FIR, history kept across blocks; 64-bit sums (the taps' absolute
 * sum times full scale does not fit 32 bits). */
static void usbspk_lowpass(const int16_t *in, int16_t *out, uint32_t n)
{
    const uint32_t keep = USBSPK_AA_TAPS - 1u;

    memcpy(&s_aa_hist[keep], in, n * sizeof(int16_t));
    for (uint32_t i = 0; i < n; i++) {
        const int16_t *x = &s_aa_hist[i];
        int64_t acc = (int64_t)s_aa_coef[keep / 2u] * x[keep / 2u];
        for (uint32_t k = 0; k < keep / 2u; k++) {
            acc += (int64_t)s_aa_coef[k] * ((int32_t)x[k] + (int32_t)x[keep - k]);
        }
        acc >>= 15;
        out[i] = (int16_t)(acc > 32767 ? 32767 : (acc < -32768 ? -32768 : acc));
    }
    memmove(s_aa_hist, &s_aa_hist[n], keep * sizeof(int16_t));
}

/* Host volume and mute, then the route's cap. */
static int32_t usbspk_gain_q15(uint32_t max_pct)
{
    if (s_spk_mute) {
        return 0;
    }
    int32_t att = USBSPK_VOL_ZERO - (int32_t)s_spk_vol;
    if (att > USBSPK_VOL_MIN_DB) {
        return 0;                                /* -inf */
    }
    att = (att < 0) ? 0 : att;
    return (int32_t)s_vol_q15[att] * (int32_t)max_pct / 100;
}

/* One block: low-pass, resample, scale, play. */
static void usbspk_play(audio_output_t *dac, uint32_t n, int32_t gain_q15)
{
    uint32_t pos = 0;

    usbspk_lowpass(s_spk_in, s_spk_flt, n);
    while (pos < n) {
        uint32_t used = 0;
        uint32_t m = audio_asrc_process(&s_usb_asrc, &s_spk_flt[pos], n - pos, s_spk_out,
                                        sizeof(s_spk_out) / sizeof(s_spk_out[0]), &used);
        for (uint32_t i = 0; i < m; i++) {
            s_spk_out[i] = (int16_t)(((int32_t)s_spk_out[i] * gain_q15) >> 15);
        }
        if (m) {
            usbspk_dac_write(dac, s_spk_out, m);
            s_usb_stats.samples += m;
        }
        if (used == 0 && m == 0) {
            break;
        }
        pos += used;
    }
}

static void do_usbspk(const job_args_t *a)
{
    static const int16_t silence[USBSPK_SILENCE];
    audio_output_cfg_t ucfg = {
        .type        = AUDIO_OUTPUT_UAC,
        .mode        = AUDIO_OUTPUT_MODE_STREAMING,
        .sample_rate = USBSPK_RATE_HZ,
        .channels    = 2,
        .uac_rx_hook = usbspk_rx,
    };
    audio_output_t *usb;
    audio_output_t *dac;
    bool playing = false;

    if (!s_spk_sb) {
        s_spk_sb = xStreamBufferCreate(USBSPK_FIFO_BYTES, USBSPK_BLOCK * sizeof(int16_t));
        if (!s_spk_sb) {
            IPRO_LOGE(LOG_TAG, "usb spk: stream buffer alloc failed");
            return;
        }
    }
    xStreamBufferReset(s_spk_sb);
    memset(&s_usb_stats, 0, sizeof(s_usb_stats));
    s_spk_dac_written = 0;
    s_spk_dac_deficit = 0;
    audio_asrc_init(&s_usb_asrc, USBSPK_IN_MHZ, USBSPK_OUT_MHZ);
    audio_asrc_ctl_init(&s_usb_ctl, USBSPK_TARGET, USBSPK_MAX_PPM);

    dac = sink_open_ring(USBSPK_DAC_HZ, a->route, USBSPK_DAC_RING_N, USBSPK_DAC_RING_MS);
    if (!dac) {
        return;
    }
    usb = audio_output_create(&ucfg);
    if (!usb) {
        IPRO_LOGE(LOG_TAG, "usb spk: UAC sink create failed");
        sink_close(dac);
        return;
    }
    if (audio_output_start(usb) != 0) {
        audio_output_destroy(usb);
        sink_close(dac);
        return;
    }
    rgb_led_set(0, 40, 0);                       /* green: the board is a USB speaker */
    while (!s_stop_req) {
        s_usb_stats.dac_written = s_spk_dac_written;
        s_usb_stats.dac_played  = audio_output_consumed(dac);
        s_usb_stats.dac_stale   = audio_output_dac_stale_segments(dac);
        if (!playing) {
            if (xStreamBufferBytesAvailable(s_spk_sb) >= USBSPK_PRIME * sizeof(int16_t)) {
                audio_asrc_reset(&s_usb_asrc);
                memset(s_aa_hist, 0, sizeof(s_aa_hist));
                s_usb_stats.opens++;
                playing = true;
                continue;
            }
            usbspk_dac_write(dac, silence, USBSPK_SILENCE);   /* blocks once the ring is full */
            continue;
        }
        size_t got = xStreamBufferReceive(s_spk_sb, s_spk_in, sizeof(s_spk_in),
                                          pdMS_TO_TICKS(USBSPK_STARVE_MS));
        if (got == 0) {                          /* host paused: back to silence, re-prime */
            s_usb_stats.lows++;
            playing = false;
            continue;
        }
        int32_t level = (int32_t)(xStreamBufferBytesAvailable(s_spk_sb) / sizeof(int16_t)) +
                        (int32_t)audio_asrc_pending(&s_usb_asrc) +
                        usbspk_dac_queued(dac) * 3 / 2;
        s_usb_stats.level = level;
        s_usb_stats.trim_x100 = audio_asrc_ctl_update(&s_usb_ctl, level);
        audio_asrc_trim_ppm_x100(&s_usb_asrc, s_usb_stats.trim_x100);
        s_usb_stats.vol_db = (int32_t)s_spk_vol - USBSPK_VOL_ZERO;
        s_usb_stats.mute = s_spk_mute;
        usbspk_play(dac, (uint32_t)(got / sizeof(int16_t)), usbspk_gain_q15(a->amp_pct));
    }
    audio_output_stop(usb);
    audio_output_destroy(usb);
    sink_close(dac);
    rgb_led_off();
    IPRO_LOGI(LOG_TAG, "usb spk: off (%u starts, %u samples in, %u dropped, %u to the DAC, %u pauses)",
              (unsigned)s_usb_stats.opens, (unsigned)s_usb_stats.rx, (unsigned)s_usb_stats.rx_drop,
              (unsigned)s_usb_stats.samples, (unsigned)s_usb_stats.lows);
}

#else

static void do_usbmic(const job_args_t *a)
{
    (void)a;
    IPRO_LOGE(LOG_TAG, "usb: built without CONFIG_CHERRYUSB_DEVICE_AUDIO");
}

static void do_usbspk(const job_args_t *a)
{
    do_usbmic(a);
}

void audio_usbmic_stats(audio_usbmic_stats_t *st)
{
    memset(st, 0, sizeof(*st));
}

static void do_usbhost(const job_args_t *a)
{
    do_usbmic(a);
}

#endif /* CONFIG_CHERRYUSB_DEVICE_AUDIO */

static void audio_task(void *arg)
{
    (void)arg;

    for (;;) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        bool captures_aux = (s_args.job == JOB_RECORD || s_args.job == JOB_LOOP ||
                             s_args.job == JOB_SDREC || s_args.job == JOB_USBMIC) &&
                            s_args.src == AUDIO_IN_AUX;

        if (captures_aux) {
            keys_set_aux_mode(true);     /* GPIO10/11 become AIN4/AIN5 */
        }
        switch (s_args.job) {
        case JOB_TONE:   do_tone(&s_args);   break;
        case JOB_RECORD: do_record(&s_args); break;
        case JOB_PLAY:   do_play(&s_args);   break;
        case JOB_LOOP:   do_loop(&s_args);   break;
        case JOB_SDREC:  do_sdrec(&s_args);  break;
        case JOB_USBMIC: do_usbmic(&s_args); break;
        case JOB_USBHOST: do_usbhost(&s_args); break;
        case JOB_USBSPK: do_usbspk(&s_args); break;
        default: break;
        }
        if (captures_aux) {
            keys_set_aux_mode(false);    /* back to SW3/SW5 */
        }
        s_args.job = JOB_NONE;
        s_stop_req = false;
        s_busy = false;
    }
}

static int job_submit(const job_args_t *a)
{
    if (!s_task) {
        return -1;
    }
    if (s_busy) {
        IPRO_LOGW(LOG_TAG, "busy (%s) - `spk stop` / `mic stop` first", audio_job_name());
        return -1;
    }
    s_args = *a;
    s_stop_req = false;
    s_busy = true;              /* claimed here so a second submit is refused
                                 * even before the worker has woken up */
    xTaskNotifyGive(s_task);
    return 0;
}

/* ---------------------------------------------------------------------------
 * Public API
 * -------------------------------------------------------------------------*/

int audio_init(void)
{
    if (s_task) {
        return 0;
    }
    audio_spk_enable(false);
    if (xTaskCreate(audio_task, "audio", 2048, NULL, configMAX_PRIORITIES - 3, &s_task) != pdPASS) {
        IPRO_LOGE(LOG_TAG, "task create failed");
        return -1;
    }
    return 0;
}

int audio_tone(uint32_t freq_hz, uint32_t ms, uint32_t amp_pct, audio_route_t route)
{
    job_args_t a = { .job = JOB_TONE, .route = route,
                     .freq_hz = freq_hz, .ms = ms, .amp_pct = amp_pct };
    if (freq_hz < 20u || freq_hz > 12000u || ms == 0u) {
        return -1;
    }
    return job_submit(&a);
}

int audio_record(audio_in_t src, uint32_t seconds)
{
    job_args_t a = { .job = JOB_RECORD, .src = src, .seconds = seconds };
    if (src >= AUDIO_IN_COUNT || seconds == 0u || seconds > AUDIO_REC_MAX_SEC) {
        return -1;
    }
    return job_submit(&a);
}

int audio_sdrec(audio_in_t src, const char *name, uint32_t seconds)
{
    job_args_t a = { .job = JOB_SDREC, .src = src, .seconds = seconds };
    size_t len = name ? strlen(name) : 0;
    if (src >= AUDIO_IN_COUNT || seconds == 0u || seconds > AUDIO_SDREC_MAX_SEC ||
        len == 0 || len + sizeof("sd:/rec/.wav") > sizeof(a.path)) {
        return -1;
    }
    for (size_t i = 0; i < len; i++) {           /* one plain file name, no paths */
        char c = name[i];
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
              c == '_' || c == '-')) {
            return -1;
        }
    }
    snprintf(a.path, sizeof(a.path), "sd:/rec/%s.wav", name);
    return job_submit(&a);
}

int audio_usbmic(audio_in_t src)
{
    job_args_t a = { .job = JOB_USBMIC, .src = src };
    if (src >= AUDIO_IN_COUNT) {
        return -1;
    }
    return job_submit(&a);
}

int audio_usbhost(void)
{
    job_args_t a = { .job = JOB_USBHOST };
    return job_submit(&a);
}

int audio_usbspk(audio_route_t route, uint32_t max_pct)
{
    if (max_pct == 0 || max_pct > 100) {
        return -1;
    }
    job_args_t a = { .job = JOB_USBSPK, .route = route, .amp_pct = max_pct };
    return job_submit(&a);
}

int audio_play(audio_route_t route)
{
    job_args_t a = { .job = JOB_PLAY, .route = route };
    return job_submit(&a);
}

int audio_loop(audio_in_t src, uint32_t seconds, audio_route_t route)
{
    job_args_t a = { .job = JOB_LOOP, .src = src, .route = route, .seconds = seconds };
    if (src >= AUDIO_IN_COUNT) {
        return -1;
    }
    return job_submit(&a);
}

void audio_stop(void)
{
    if (!s_busy) {
        return;
    }
    s_stop_req = true;
    for (int i = 0; i < 100 && s_busy; i++) {
        vTaskDelay(pdMS_TO_TICKS(10));
    }
}

bool audio_busy(void) { return s_busy; }

const char *audio_job_name(void)
{
    switch (s_args.job) {
    case JOB_TONE:   return "tone";
    case JOB_RECORD: return "record";
    case JOB_PLAY:   return "play";
    case JOB_LOOP:   return "loop";
    case JOB_SDREC:  return "sdrec";
    case JOB_USBMIC: return "usb";
    case JOB_USBHOST: return "usbhost";
    case JOB_USBSPK: return "usbspk";
    default:         return "idle";
    }
}

int audio_set_gain_db(int db)
{
    if (db < 0 || db > 40) {
        return -1;
    }
    s_gain_db = db;
    s_gain_q8 = (int32_t)(256.0f * powf(10.0f, (float)db / 20.0f));
    return 0;
}

int audio_get_gain_db(void) { return s_gain_db; }

int audio_set_pdm_channel(int ch)
{
    if (ch != 0 && ch != 1) {
        return -1;
    }
    s_pdm_ch = ch;
    return 0;
}

int audio_get_pdm_channel(void) { return s_pdm_ch; }

int audio_last_peak_dbfs(void)
{
    return amp_dbfs(s_peak);
}

uint32_t audio_last_rms_amp(void)
{
    return s_rms_amp;
}

int audio_last_rms_dbfs(void)
{
    return amp_dbfs((int32_t)s_rms_amp);
}

int audio_last_band_rms_dbfs(void)
{
    return amp_dbfs((int32_t)s_band_rms_amp);
}

uint32_t audio_rec_samples(void) { return s_rec_len; }

const char *audio_src_name(audio_in_t src)
{
    switch (src) {
    case AUDIO_IN_PDM:   return "pdm";
    case AUDIO_IN_HSMIC: return "headset";
    case AUDIO_IN_AUX:   return "aux";
    default:              return "?";
    }
}
