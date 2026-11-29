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
 * @file ipro_log_dict_enc.h
 * @brief Wire format of dictionary log records (CONFIG_IPRO_LOG_DICT); no RTOS, host-testable.
 *
 * Frame, mixed with ordinary text on the console UART:
 *
 *   1E FF | len | payload (len bytes) | CRC-16/CCITT-FALSE of len + payload, little endian
 *
 * 0xFF never occurs in UTF-8 text, so 1E FF does not start a text line. A reader that finds a bad
 * length or CRC drops the three header bytes and reads on from there: what follows may be text
 * (a reset cut the record short), which must not be lost with it.
 *
 * Log record payload:
 *   hdr     bits 0-2 level, 3 timestamp, 4 task, 5 tag, 6 colours; bit 7 clear
 *   [ts]    varint, milliseconds                       (hdr bit 3)
 *   [task]  4 bytes little endian, the task handle     (hdr bit 4)
 *   [tag]   varint length, then the bytes              (hdr bit 5)
 *   id      varint, offset of the format in .ipro_logfmt
 *   sig     varint, bits 0-27 of the signature (count + classes, see ipro_log_dict.h)
 *   args    I32: varint of the 32-bit value; I64: varint of the 64-bit value;
 *           F64: 8 bytes little endian (IEEE double); STR: varint (length << 1 | cut), bytes
 *
 * Identity record payload (sent first and then every CONFIG_IPRO_LOG_DICT_SYNC_MS):
 *   0x81 | version (1) | flags (bit 0: first since boot) | n | n bytes of the GNU build id
 *
 * Varints are LEB128: 7 bits a byte, low first, bit 7 set on every byte but the last.
 */

#ifndef IPRO_LOG_DICT_ENC_H
#define IPRO_LOG_DICT_ENC_H

#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define IPRO_LOG_DICT_SYNC0 0x1Eu
#define IPRO_LOG_DICT_SYNC1 0xFFu
#define IPRO_LOG_DICT_VERSION 1u
/** Frame bytes around the payload: two sync bytes and the length before, the CRC after. */
#define IPRO_LOG_DICT_FRAME_OVERHEAD 5u
#define IPRO_LOG_DICT_PAYLOAD_MAX 255u
#define IPRO_LOG_DICT_BUILD_ID_MAX 32u
/** Largest identity frame. */
#define IPRO_LOG_DICT_IDENTITY_MAX (IPRO_LOG_DICT_BUILD_ID_MAX + 4u + IPRO_LOG_DICT_FRAME_OVERHEAD)

#define IPRO_LOG_DICT_HDR_TS 0x08u
#define IPRO_LOG_DICT_HDR_TASK 0x10u
#define IPRO_LOG_DICT_HDR_TAG 0x20u
#define IPRO_LOG_DICT_HDR_COLOR 0x40u
#define IPRO_LOG_DICT_HDR_IDENTITY 0x81u
#define IPRO_LOG_DICT_IDENTITY_BOOT 0x01u

/** What a log record says besides the format and its arguments. */
typedef struct {
    uint8_t level;          /**< 1 (error) .. 5 (verbose) */
    bool colors;            /**< text mode would colour the level letter */
    bool has_timestamp;
    bool has_task;
    uint32_t timestamp_ms;
    uint32_t task;
    const char *tag;        /**< NULL: no tag */
} ipro_log_dict_meta_t;

/** CRC-16/CCITT-FALSE (poly 0x1021, init 0xFFFF, no reflection, no final xor). */
uint16_t ipro_log_dict_crc16(const uint8_t *data, uint32_t len);

/**
 * @brief Builds one log record frame
 * @param frame      Output, at least payload_max + IPRO_LOG_DICT_FRAME_OVERHEAD bytes
 * @param payload_max Payload limit, 16..255; %s text is cut to fit
 * @param str_max    Longest %s text sent
 * @param sig        Signature (count, classes; the level bits are ignored)
 * @param ap         The arguments, read by class
 * @return Frame length in bytes, 0 when the signature is unusable
 */
uint32_t ipro_log_dict_encode(uint8_t *frame, uint32_t payload_max, uint32_t str_max,
                              const ipro_log_dict_meta_t *meta, uint32_t id, uint32_t sig, va_list ap);

/**
 * @brief Builds the identity record frame
 * @param frame    Output, at least IPRO_LOG_DICT_IDENTITY_MAX bytes
 * @param build_id GNU build id bytes (n may be 0: the firmware has none)
 * @param boot     The first identity since boot (the monitor then expects the clock to start again)
 * @return Frame length in bytes
 */
uint32_t ipro_log_dict_encode_identity(uint8_t *frame, const uint8_t *build_id, uint32_t n, bool boot);

/**
 * @brief Finds the build id in a GNU note (.note.gnu.build-id as linked into flash)
 * @param note Start of the note, NULL when there is none
 * @param size Note size in bytes
 * @param n    Out: build id length (0 when not found)
 * @return The build id bytes, or NULL
 */
const uint8_t *ipro_log_dict_build_id(const uint8_t *note, uint32_t size, uint32_t *n);

#ifdef __cplusplus
}
#endif

#endif /* IPRO_LOG_DICT_ENC_H */
