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
 * @file ipro_log_dict.h
 * @brief Dictionary form of IPRO_LOGE/W/I/D/V (CONFIG_IPRO_LOG_DICT); ipro_log.h includes it.
 *
 * A call site keeps its format string in .ipro_logfmt, a section the linker does not load, and
 * passes the string's offset in that section (its id) plus a 32-bit signature worked out at
 * compile time from the C types of the arguments:
 *
 *   bits 0-3    argument count (0-12; IPRO_LOG_DICT_SIG_TEXT for more: the call logs as text)
 *   bits 4-27   2-bit class per argument: I32, I64, F64 or STR
 *   bits 28-30  log level
 *
 * The firmware never reads the format. ipro_log_dict_write() reads the arguments by class and
 * sends one framed record; the monitor formats it with the string from the ELF.
 *
 * Classes: char pointers (const or not) are STR, their text is sent (a %p of a char * shows the
 * text: cast it to void *). signed and unsigned char pointers (uint8_t *) are STR too, unless the
 * format has a %p: then they are addresses. float and double are F64. Anything wider than 4 bytes
 * is I64 (long long, int64_t). The rest (int, long, size_t, enums, other pointers) is I32.
 * long double is not supported.
 */

#ifndef IPRO_LOG_DICT_H
#define IPRO_LOG_DICT_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define IPRO_LOG_DICT_ARG_I32 0u
#define IPRO_LOG_DICT_ARG_I64 1u
#define IPRO_LOG_DICT_ARG_F64 2u
#define IPRO_LOG_DICT_ARG_STR 3u

/** Most arguments a record carries; a call with more logs as text. */
#define IPRO_LOG_DICT_MAX_ARGS 12
/** Signature count of a call with too many arguments. */
#define IPRO_LOG_DICT_SIG_TEXT 15u

/*
 * Section of the format strings. GCC appends its own flags ("a": allocated) after the name; the
 * '#' starts an assembler comment, so the section keeps the empty flags written here and is not
 * loaded. A host test may define its own (Mach-O wants "segment,section").
 */
#ifndef IPRO_LOG_DICT_SECTION
#define IPRO_LOG_DICT_SECTION ".ipro_logfmt,\"\",@progbits #"
#endif

/**
 * @brief Sends one dictionary record (the IPRO_LOGx macros call it)
 * @param sig Argument count, classes and level (see above)
 * @param tag Module tag, may be NULL
 * @param id  Offset of the format string in .ipro_logfmt
 */
void ipro_log_dict_write(uint32_t sig, const char *tag, uint32_t id, ...);

#define _IPRO_LD_CAT(a, b) _IPRO_LD_CAT_(a, b)
#define _IPRO_LD_CAT_(a, b) a##b

/* Number of arguments, 0-32. */
#define _IPRO_LD_NARG(...) _IPRO_LD_NARG_(_ __VA_OPT__(,) __VA_ARGS__, 32, 31, 30, 29, 28, 27, 26, 25, 24, 23, 22, 21, 20, 19, 18, 17, 16, 15, 14, 13, 12, 11, 10, 9, 8, 7, 6, 5, 4, 3, 2, 1, 0)
#define _IPRO_LD_NARG_(_0, _1, _2, _3, _4, _5, _6, _7, _8, _9, _10, _11, _12, _13, _14, _15, _16, _17, _18, _19, _20, _21, _22, _23, _24, _25, _26, _27, _28, _29, _30, _31, _32, n, ...) n

/*
 * Integers by width after the usual promotions (0 ? (x) : (x) turns a bit-field, an enum or a
 * char into int and an array into a pointer, with no arithmetic a compiler would warn about);
 * what is left is a pointer. P: the format has a %p, so signed/unsigned char pointers are
 * addresses there, not text (char * stays text).
 */
#define _IPRO_LD_WIDE(t) (sizeof(t) > 4 ? IPRO_LOG_DICT_ARG_I64 : IPRO_LOG_DICT_ARG_I32)
#define _IPRO_LD_BYTES(P) ((P) ? _IPRO_LD_WIDE(void *) : IPRO_LOG_DICT_ARG_STR)
#define _IPRO_LD_CLASS(x, P) _Generic((x), \
    char *: IPRO_LOG_DICT_ARG_STR, const char *: IPRO_LOG_DICT_ARG_STR, \
    signed char *: _IPRO_LD_BYTES(P), const signed char *: _IPRO_LD_BYTES(P), \
    unsigned char *: _IPRO_LD_BYTES(P), const unsigned char *: _IPRO_LD_BYTES(P), \
    float: IPRO_LOG_DICT_ARG_F64, double: IPRO_LOG_DICT_ARG_F64, \
    default: _Generic(0 ? (x) : (x), \
        int: IPRO_LOG_DICT_ARG_I32, unsigned int: IPRO_LOG_DICT_ARG_I32, \
        long: _IPRO_LD_WIDE(long), unsigned long: _IPRO_LD_WIDE(long), \
        long long: IPRO_LOG_DICT_ARG_I64, unsigned long long: IPRO_LOG_DICT_ARG_I64, \
        default: _IPRO_LD_WIDE(void *)))

#define _IPRO_LD_C(i, x, P) ((uint32_t)_IPRO_LD_CLASS(x, P) << (4 + 2 * (i)))

/* Whether a literal format has a %p; GCC folds it to a constant (at -O0 it runs, still right). */
#define _IPRO_LD_HAS_P(format) (__builtin_strstr((format), "%p") != 0)

#define _IPRO_LD_SIG(P, ...) _IPRO_LD_CAT(_IPRO_LD_SIG_, _IPRO_LD_NARG(__VA_ARGS__))(P __VA_OPT__(,) __VA_ARGS__)
#define _IPRO_LD_SIG_0(P) 0u
#define _IPRO_LD_SIG_1(P, a0) (1u | _IPRO_LD_C(0, a0, P))
#define _IPRO_LD_SIG_2(P, a0, a1) (2u | _IPRO_LD_C(0, a0, P) | _IPRO_LD_C(1, a1, P))
#define _IPRO_LD_SIG_3(P, a0, a1, a2) (3u | _IPRO_LD_C(0, a0, P) | _IPRO_LD_C(1, a1, P) | _IPRO_LD_C(2, a2, P))
#define _IPRO_LD_SIG_4(P, a0, a1, a2, a3) (4u | _IPRO_LD_C(0, a0, P) | _IPRO_LD_C(1, a1, P) | _IPRO_LD_C(2, a2, P) | _IPRO_LD_C(3, a3, P))
#define _IPRO_LD_SIG_5(P, a0, a1, a2, a3, a4) (5u | _IPRO_LD_C(0, a0, P) | _IPRO_LD_C(1, a1, P) | _IPRO_LD_C(2, a2, P) | _IPRO_LD_C(3, a3, P) | _IPRO_LD_C(4, a4, P))
#define _IPRO_LD_SIG_6(P, a0, a1, a2, a3, a4, a5) (6u | _IPRO_LD_C(0, a0, P) | _IPRO_LD_C(1, a1, P) | _IPRO_LD_C(2, a2, P) | _IPRO_LD_C(3, a3, P) | _IPRO_LD_C(4, a4, P) | _IPRO_LD_C(5, a5, P))
#define _IPRO_LD_SIG_7(P, a0, a1, a2, a3, a4, a5, a6) (7u | _IPRO_LD_C(0, a0, P) | _IPRO_LD_C(1, a1, P) | _IPRO_LD_C(2, a2, P) | _IPRO_LD_C(3, a3, P) | _IPRO_LD_C(4, a4, P) | _IPRO_LD_C(5, a5, P) | _IPRO_LD_C(6, a6, P))
#define _IPRO_LD_SIG_8(P, a0, a1, a2, a3, a4, a5, a6, a7) (8u | _IPRO_LD_C(0, a0, P) | _IPRO_LD_C(1, a1, P) | _IPRO_LD_C(2, a2, P) | _IPRO_LD_C(3, a3, P) | _IPRO_LD_C(4, a4, P) | _IPRO_LD_C(5, a5, P) | _IPRO_LD_C(6, a6, P) | _IPRO_LD_C(7, a7, P))
#define _IPRO_LD_SIG_9(P, a0, a1, a2, a3, a4, a5, a6, a7, a8) (9u | _IPRO_LD_C(0, a0, P) | _IPRO_LD_C(1, a1, P) | _IPRO_LD_C(2, a2, P) | _IPRO_LD_C(3, a3, P) | _IPRO_LD_C(4, a4, P) | _IPRO_LD_C(5, a5, P) | _IPRO_LD_C(6, a6, P) | _IPRO_LD_C(7, a7, P) | _IPRO_LD_C(8, a8, P))
#define _IPRO_LD_SIG_10(P, a0, a1, a2, a3, a4, a5, a6, a7, a8, a9) (10u | _IPRO_LD_C(0, a0, P) | _IPRO_LD_C(1, a1, P) | _IPRO_LD_C(2, a2, P) | _IPRO_LD_C(3, a3, P) | _IPRO_LD_C(4, a4, P) | _IPRO_LD_C(5, a5, P) | _IPRO_LD_C(6, a6, P) | _IPRO_LD_C(7, a7, P) | _IPRO_LD_C(8, a8, P) | _IPRO_LD_C(9, a9, P))
#define _IPRO_LD_SIG_11(P, a0, a1, a2, a3, a4, a5, a6, a7, a8, a9, a10) (11u | _IPRO_LD_C(0, a0, P) | _IPRO_LD_C(1, a1, P) | _IPRO_LD_C(2, a2, P) | _IPRO_LD_C(3, a3, P) | _IPRO_LD_C(4, a4, P) | _IPRO_LD_C(5, a5, P) | _IPRO_LD_C(6, a6, P) | _IPRO_LD_C(7, a7, P) | _IPRO_LD_C(8, a8, P) | _IPRO_LD_C(9, a9, P) | _IPRO_LD_C(10, a10, P))
#define _IPRO_LD_SIG_12(P, a0, a1, a2, a3, a4, a5, a6, a7, a8, a9, a10, a11) (12u | _IPRO_LD_C(0, a0, P) | _IPRO_LD_C(1, a1, P) | _IPRO_LD_C(2, a2, P) | _IPRO_LD_C(3, a3, P) | _IPRO_LD_C(4, a4, P) | _IPRO_LD_C(5, a5, P) | _IPRO_LD_C(6, a6, P) | _IPRO_LD_C(7, a7, P) | _IPRO_LD_C(8, a8, P) | _IPRO_LD_C(9, a9, P) | _IPRO_LD_C(10, a10, P) | _IPRO_LD_C(11, a11, P))
#define _IPRO_LD_SIG_13(P, ...) IPRO_LOG_DICT_SIG_TEXT
#define _IPRO_LD_SIG_14(P, ...) IPRO_LOG_DICT_SIG_TEXT
#define _IPRO_LD_SIG_15(P, ...) IPRO_LOG_DICT_SIG_TEXT
#define _IPRO_LD_SIG_16(P, ...) IPRO_LOG_DICT_SIG_TEXT
#define _IPRO_LD_SIG_17(P, ...) IPRO_LOG_DICT_SIG_TEXT
#define _IPRO_LD_SIG_18(P, ...) IPRO_LOG_DICT_SIG_TEXT
#define _IPRO_LD_SIG_19(P, ...) IPRO_LOG_DICT_SIG_TEXT
#define _IPRO_LD_SIG_20(P, ...) IPRO_LOG_DICT_SIG_TEXT
#define _IPRO_LD_SIG_21(P, ...) IPRO_LOG_DICT_SIG_TEXT
#define _IPRO_LD_SIG_22(P, ...) IPRO_LOG_DICT_SIG_TEXT
#define _IPRO_LD_SIG_23(P, ...) IPRO_LOG_DICT_SIG_TEXT
#define _IPRO_LD_SIG_24(P, ...) IPRO_LOG_DICT_SIG_TEXT
#define _IPRO_LD_SIG_25(P, ...) IPRO_LOG_DICT_SIG_TEXT
#define _IPRO_LD_SIG_26(P, ...) IPRO_LOG_DICT_SIG_TEXT
#define _IPRO_LD_SIG_27(P, ...) IPRO_LOG_DICT_SIG_TEXT
#define _IPRO_LD_SIG_28(P, ...) IPRO_LOG_DICT_SIG_TEXT
#define _IPRO_LD_SIG_29(P, ...) IPRO_LOG_DICT_SIG_TEXT
#define _IPRO_LD_SIG_30(P, ...) IPRO_LOG_DICT_SIG_TEXT
#define _IPRO_LD_SIG_31(P, ...) IPRO_LOG_DICT_SIG_TEXT
#define _IPRO_LD_SIG_32(P, ...) IPRO_LOG_DICT_SIG_TEXT

/*
 * One call site. The format must be a string literal (it initialises the array). A call with
 * more than IPRO_LOG_DICT_MAX_ARGS arguments takes the text path; its format then stays in flash.
 */
#define _IPRO_LOG_DICT(level, tag, format, ...) do { \
        static const char _ipro_ld_fmt[] \
            __attribute__((section(IPRO_LOG_DICT_SECTION), used, aligned(1))) = format; \
        if (_IPRO_LD_NARG(__VA_ARGS__) > IPRO_LOG_DICT_MAX_ARGS) { \
            ipro_log_write((level), (tag), format __VA_OPT__(,) __VA_ARGS__); \
        } else { \
            ipro_log_dict_write(_IPRO_LD_SIG(_IPRO_LD_HAS_P(format), __VA_ARGS__) | ((uint32_t)(level) << 28), (tag), \
                (uint32_t)(uintptr_t)_ipro_ld_fmt __VA_OPT__(,) __VA_ARGS__); \
        } \
    } while (0)

/* __VA_OPT__ rather than ##: the arguments are macro-expanded before they are counted. */
#define IPRO_EARLY_LOGE(tag, format, ...) do { if ((1) <= CONFIG_LOG_DEFAULT_LEVEL) \
    _IPRO_LOG_DICT(IPRO_LOG_LEVEL_ERROR, tag, format __VA_OPT__(,) __VA_ARGS__); } while (0)
#define IPRO_EARLY_LOGW(tag, format, ...) do { if ((2) <= CONFIG_LOG_DEFAULT_LEVEL) \
    _IPRO_LOG_DICT(IPRO_LOG_LEVEL_WARN, tag, format __VA_OPT__(,) __VA_ARGS__); } while (0)
#define IPRO_EARLY_LOGI(tag, format, ...) do { if ((3) <= CONFIG_LOG_DEFAULT_LEVEL) \
    _IPRO_LOG_DICT(IPRO_LOG_LEVEL_INFO, tag, format __VA_OPT__(,) __VA_ARGS__); } while (0)
#define IPRO_EARLY_LOGD(tag, format, ...) do { if ((4) <= CONFIG_LOG_DEFAULT_LEVEL) \
    _IPRO_LOG_DICT(IPRO_LOG_LEVEL_DEBUG, tag, format __VA_OPT__(,) __VA_ARGS__); } while (0)
#define IPRO_EARLY_LOGV(tag, format, ...) do { if ((5) <= CONFIG_LOG_DEFAULT_LEVEL) \
    _IPRO_LOG_DICT(IPRO_LOG_LEVEL_VERBOSE, tag, format __VA_OPT__(,) __VA_ARGS__); } while (0)

#ifdef __cplusplus
}
#endif

#endif /* IPRO_LOG_DICT_H */
