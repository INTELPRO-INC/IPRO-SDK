#!/bin/sh
#======================================================================
# Copyright (c) 2026 IntelPro Technology Co., Ltd.
# All rights reserved.
#
# This software and associated documentation files (the "Software") are
# proprietary and confidential to IntelPro Technology Co., Ltd..
#
# Access to and use of this Software is limited exclusively to authorized 
# customers and partners of IntelPro Technology Co., Ltd. who have entered into a 
# valid license or non-disclosure agreement.
#
# Unauthorized copying, modification, distribution, or reverse engineering 
# of this Software, via any medium, is strictly prohibited without 
# prior written permission from IntelPro Technology Co., Ltd..
#
# SPDX-License-Identifier: Proprietary
#======================================================================

# Host tests for the IPRO6M EVK board library - no board, no toolchain.
#
#   sh components/board/ipro6m_evk/test_host/run.sh
#
# The pure-logic pieces run here: row compositing / text placement against a virtual ILI9341 GRAM,
# the key debounce / short / long state machine, and the eFuse 0x18 decode.
set -e
cd "$(dirname "$0")/.."
OUT="${TMPDIR:-/tmp}"
CFLAGS="-std=c11 -Wall -Wextra -Werror -O1 -I include -I test_host"

cc $CFLAGS -o "$OUT/evk6m_gfx_test" test_host/test_evk_gfx_host.c src/evk_gfx.c src/font5x7.c test_host/ili9341_stub.c
"$OUT/evk6m_gfx_test"

cc $CFLAGS -DEVK_KEYS_HOST_TEST -o "$OUT/evk6m_keys_test" test_host/test_evk_keys_host.c src/evk_keys.c
"$OUT/evk6m_keys_test"

cc $CFLAGS -DEVK_INFO_HOST_TEST -o "$OUT/evk6m_info_test" test_host/test_evk_info_host.c src/evk_info.c
"$OUT/evk6m_info_test"
