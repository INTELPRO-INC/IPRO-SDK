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

/*
 * Host test of dictionary logging (CONFIG_IPRO_LOG_DICT): the real IPRO_LOGx macros and the real
 * encoder, built for the computer. Checks the compile-time signatures and the frames, then writes
 * a stream for the monitor's decoder tests (IPRO Workbench, tools/ipro-serial):
 *
 *   stream.bin     what a board would send: text, an identity record, log records, a broken frame
 *   dict.bin       the .ipro_logfmt bytes (a record's id is an offset in here)
 *   expected.json  per record: level, timestamp, task, tag and the message as the C library
 *                  formats it (vsnprintf with the same format and arguments)
 *
 *   sh components/utils/test_host/run.sh [output dir]
 */
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(__APPLE__)
#define IPRO_LOG_DICT_SECTION "__DATA,__ipro_logfmt"
extern const char dict_start[] __asm("section$start$__DATA$__ipro_logfmt");
extern const char dict_end[] __asm("section$end$__DATA$__ipro_logfmt");
#else
/* An allocated section named like a C identifier: the linker defines __start_/__stop_ for it. */
#define IPRO_LOG_DICT_SECTION "ipro_logfmt"
extern const char __start_ipro_logfmt[];
extern const char __stop_ipro_logfmt[];
#define dict_start __start_ipro_logfmt
#define dict_end __stop_ipro_logfmt
#endif

#include "ipro_log.h"
#include "ipro_log_dict_enc.h"

#define STR_MAX 24
#define RECORD_MAX 160

static int failures;
#define CHECK(cond) do { if (!(cond)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); failures++; } } while (0)

static uint8_t stream[16384];
static size_t stream_len;
static char expected[16384];
static size_t expected_len;
static uint32_t clock_ms = 1000;
static int records;
static const char *cut_note; /* set by the caller when a %s is expected to be cut */

static void out(const void *p, size_t n)
{
    if (stream_len + n > sizeof(stream)) {
        fprintf(stderr, "stream full\n");
        exit(1);
    }
    memcpy(stream + stream_len, p, n);
    stream_len += n;
}

static void text(const char *s)
{
    out(s, strlen(s));
}

static void json_str(const char *s)
{
    expected_len += (size_t)snprintf(expected + expected_len, sizeof(expected) - expected_len, "\"");
    for (; *s; s++) {
        unsigned char c = (unsigned char)*s;
        if (c == '"' || c == '\\') {
            expected_len += (size_t)snprintf(expected + expected_len, sizeof(expected) - expected_len, "\\%c", c);
        } else if (c < 0x20 || c >= 0x7f) {
            expected_len += (size_t)snprintf(expected + expected_len, sizeof(expected) - expected_len, "\\u%04x", c);
        } else {
            expected[expected_len++] = (char)c;
        }
    }
    expected_len += (size_t)snprintf(expected + expected_len, sizeof(expected) - expected_len, "\"");
}

/* Text path (a call with too many arguments): written as the firmware's default output would. */
void ipro_log_write(ipro_log_level_t level, const char *tag, const char *format, ...)
{
    static const char letters[] = "?EWIDV";
    char line[512];
    int n = snprintf(line, sizeof(line), "%c (%u) [0] %s: ", letters[level], (unsigned)clock_ms, tag);
    va_list ap;
    va_start(ap, format);
    n += vsnprintf(line + n, sizeof(line) - (size_t)n, format, ap);
    va_end(ap);
    snprintf(line + n, sizeof(line) - (size_t)n, "\r\n");
    text(line);
}

void ipro_log_dict_write(uint32_t sig, const char *tag, uint32_t id, ...)
{
    uint32_t offset = id - (uint32_t)(uintptr_t)dict_start;
    const char *format = dict_start + offset;
    CHECK(format >= dict_start && format < dict_end);
    ipro_log_dict_meta_t meta = {
        .level = (uint8_t)((sig >> 28) & 7u), .colors = (records % 2) == 0,
        .has_timestamp = true, .has_task = (records % 3) != 2,
        .timestamp_ms = clock_ms, .task = 0x11012340u + (uint32_t)records, .tag = tag,
    };
    va_list ap, copy;
    va_start(ap, id);
    va_copy(copy, ap);
    char message[512];
    vsnprintf(message, sizeof(message), format, copy);
    va_end(copy);
    uint8_t frame[RECORD_MAX + IPRO_LOG_DICT_FRAME_OVERHEAD];
    uint32_t len = ipro_log_dict_encode(frame, RECORD_MAX, STR_MAX, &meta, offset, sig, ap);
    va_end(ap);
    CHECK(len > 0);
    out(frame, len);

    char task[16] = "null";
    if (meta.has_task) {
        snprintf(task, sizeof(task), "%u", (unsigned)meta.task);
    }
    expected_len += (size_t)snprintf(expected + expected_len, sizeof(expected) - expected_len,
        "%s\n  {\"level\": %u, \"colors\": %s, \"timestamp\": %u, \"task\": %s, \"tag\": ",
        records ? "," : "", meta.level, meta.colors ? "true" : "false", (unsigned)meta.timestamp_ms, task);
    if (tag) {
        json_str(tag);
    } else {
        expected_len += (size_t)snprintf(expected + expected_len, sizeof(expected) - expected_len, "null");
    }
    expected_len += (size_t)snprintf(expected + expected_len, sizeof(expected) - expected_len, ", \"format\": ");
    json_str(format);
    expected_len += (size_t)snprintf(expected + expected_len, sizeof(expected) - expected_len, ", \"message\": ");
    json_str(cut_note ? cut_note : message);
    expected_len += (size_t)snprintf(expected + expected_len, sizeof(expected) - expected_len, ", \"bytes\": %u}", (unsigned)len);
    records++;
    clock_ms += 7;
}

static void signatures(void)
{
    CHECK(_IPRO_LD_NARG() == 0);
    CHECK(_IPRO_LD_NARG(a) == 1);
    CHECK(_IPRO_LD_NARG(a, (b, c), d) == 3);
    CHECK(_IPRO_LD_SIG(0) == 0);
    int i = 1;
    long long q = 2;
    double d = 3;
    float f = 4;
    const char *s = "x";
    uint8_t buf[4] = { 0 };
    struct { unsigned bits : 3; } bf = { 5 };
    CHECK(_IPRO_LD_SIG(0, i) == (1u | IPRO_LOG_DICT_ARG_I32 << 4));
    CHECK(_IPRO_LD_SIG(0, q, d, f, s) == (4u | IPRO_LOG_DICT_ARG_I64 << 4 | IPRO_LOG_DICT_ARG_F64 << 6
                                       | IPRO_LOG_DICT_ARG_F64 << 8 | IPRO_LOG_DICT_ARG_STR << 10));
    CHECK(_IPRO_LD_SIG(0, "lit", buf, 'c', bf.bits) == (4u | IPRO_LOG_DICT_ARG_STR << 4 | IPRO_LOG_DICT_ARG_STR << 6
                                                       | IPRO_LOG_DICT_ARG_I32 << 8 | IPRO_LOG_DICT_ARG_I32 << 10));
    /* A format with %p: uint8_t * is an address there (64-bit on this computer); char * stays text. */
    CHECK(_IPRO_LD_SIG(1, buf, s) == (2u | (sizeof(void *) > 4 ? IPRO_LOG_DICT_ARG_I64 : IPRO_LOG_DICT_ARG_I32) << 4
                                      | IPRO_LOG_DICT_ARG_STR << 6));
    CHECK(_IPRO_LD_HAS_P("buf=%p") && !_IPRO_LD_HAS_P("100%% %s"));
    CHECK(_IPRO_LD_SIG(0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13) == IPRO_LOG_DICT_SIG_TEXT);
    CHECK((_IPRO_LD_SIG(0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12) & 0xFu) == 12u);
    (void)i; (void)q; (void)d; (void)f; (void)s; (void)buf; (void)bf;
}

static void codec(void)
{
    static const uint8_t check[] = "123456789";
    CHECK(ipro_log_dict_crc16(check, 9) == 0x29B1); /* CRC-16/CCITT-FALSE check value */
    uint8_t note[36] = { 4, 0, 0, 0, 20, 0, 0, 0, 3, 0, 0, 0, 'G', 'N', 'U', 0 };
    for (int k = 0; k < 20; k++) {
        note[16 + k] = (uint8_t)(0xA0 + k);
    }
    uint32_t n = 0;
    const uint8_t *id = ipro_log_dict_build_id(note, sizeof(note), &n);
    CHECK(id == note + 16 && n == 20);
    CHECK(ipro_log_dict_build_id(note, 20, &n) == NULL && n == 0);
    CHECK(ipro_log_dict_build_id(NULL, 0, &n) == NULL);
    note[8] = 1; /* not NT_GNU_BUILD_ID */
    CHECK(ipro_log_dict_build_id(note, sizeof(note), &n) == NULL);
}

#define MAC_FMT "%02x:%02x:%02x"
#define MAC_ARGS(m) (m)[0], (m)[1], (m)[2]

static void log_calls(void)
{
    static const char TAG[] = "dict";
    const uint8_t mac[3] = { 0xA4, 0x0B, 0x7F };
    const unsigned char ssid[] = "IPRO-Lab";
    char long_text[80];
    memset(long_text, 'z', sizeof(long_text) - 1);
    long_text[sizeof(long_text) - 1] = '\0';

    IPRO_LOGI(TAG, "boot done");
    IPRO_LOGE("main", "error %d, code %u, hex %08x %X", -22, 4000000000u, 0xbeefu, 0xabcu);
    IPRO_LOGW(TAG, "%lld / %llu / %lld", -1234567890123LL, (unsigned long long)UINT64_MAX, (long long)INT64_MIN);
    IPRO_LOGI(TAG, "pi %f, %.2f, %8.3f|%-8.1f|%e %g %g", 3.14159265, 2.5, -1.0f / 3, 42.0, 12345.678, 0.0001, 1e20);
    IPRO_LOGD(TAG, "name '%s' ssid %s null %s char %c%c %%", "Reef", ssid, (const char *)NULL, 'O', 'K');
    IPRO_LOGV(TAG, "mac " MAC_FMT " len %d", MAC_ARGS(mac), 3);
    IPRO_LOGI(NULL, "no tag, %5d|%-5d|%05d|%+d", 42, 42, 42, 42);
    IPRO_LOGI(TAG, "unicode \xe6\xb8\xac\xe8\xa9\xa6 %s", "\xe5\xae\x8c\xe6\x88\x90");
    IPRO_LOGI(TAG, "width %*d|%-*s|%.*s", 6, 7, 4, "ab", 3, "abcdef");
    IPRO_LOGI(TAG, "twelve %d %d %d %d %d %d %d %d %d %d %d %d", 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12);
    cut_note = "cut zzzzzzzzzzzzzzzzzzzzzzzz\xe2\x80\xa6 end";
    IPRO_LOGI(TAG, "cut %s end", long_text);
    cut_note = NULL;
}

static int save(const char *dir, const char *name, const void *p, size_t n)
{
    char path[1024];
    snprintf(path, sizeof(path), "%s/%s", dir, name);
    FILE *f = fopen(path, "wb");
    if (!f || fwrite(p, 1, n, f) != n) {
        fprintf(stderr, "cannot write %s\n", path);
        return 1;
    }
    return fclose(f) != 0;
}

int main(int argc, char **argv)
{
    signatures();
    codec();
    ipro_log_init(NULL);

    text("BL ROM boot\r\nbuild: dict host test\r\n");
    uint8_t build_id[20];
    for (int k = 0; k < 20; k++) {
        build_id[k] = (uint8_t)(0x10 + k * 7);
    }
    uint8_t frame[IPRO_LOG_DICT_IDENTITY_MAX];
    out(frame, ipro_log_dict_encode_identity(frame, build_id, sizeof(build_id), true));
    text("printf before the records\r\n");
    log_calls();
    text("partial printf line ");
    IPRO_LOGI("mix", "record in the middle of a text line");
    text("... rest of it\r\n");
    /* Too many arguments: the macro logs this one as text. */
    IPRO_LOGI("text", "thirteen %d %d %d %d %d %d %d %d %d %d %d %d %d", 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13);
    /* A broken frame (one payload byte flipped), then a good one: the decoder resynchronises. */
    size_t broken = stream_len;
    IPRO_LOGI("bad", "this record is broken");
    stream[broken + 5] ^= 0x40;
    IPRO_LOGI("good", "after the broken one %u", 7u);
    text("bye\r\n");
    expected_len += (size_t)snprintf(expected + expected_len, sizeof(expected) - expected_len, "\n");

    printf("dictionary %ld bytes, %d records, stream %zu bytes\n", (long)(dict_end - dict_start), records, stream_len);
    if (failures) {
        fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    if (argc > 1) {
        char json[16384 + 256];
        char hex[41];
        for (int k = 0; k < 20; k++) {
            snprintf(hex + 2 * k, 3, "%02x", build_id[k]);
        }
        int n = snprintf(json, sizeof(json),
            "{\n\"buildId\": \"%s\",\n\"brokenRecord\": %d,\n\"records\": [%.*s]\n}\n",
            hex, records - 2, (int)expected_len, expected);
        if (save(argv[1], "stream.bin", stream, stream_len) || save(argv[1], "dict.bin", dict_start, (size_t)(dict_end - dict_start))
            || save(argv[1], "expected.json", json, (size_t)n)) {
            return 1;
        }
        printf("wrote %s/{stream.bin,dict.bin,expected.json}\n", argv[1]);
    }
    printf("PASS\n");
    return 0;
}
