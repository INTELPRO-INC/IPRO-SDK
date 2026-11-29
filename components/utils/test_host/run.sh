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

# Host test of dictionary logging (CONFIG_IPRO_LOG_DICT) - no board, no toolchain.
#
#   sh components/utils/test_host/run.sh [fixture dir]
#
# Builds the real IPRO_LOGx macros and record encoder for this computer, checks the compile-time
# signatures and the frames. With a directory it also writes stream.bin, dict.bin and
# expected.json there: the fixture of IPRO Workbench's monitor decoder tests.
set -e
cd "$(dirname "$0")/.."
OUT="${TMPDIR:-/tmp}"
CFLAGS="-std=gnu11 -Wall -Wextra -Werror -O1 -I include -DCONFIG_IPRO_LOG_DICT=1 -DCONFIG_LOG_DEFAULT_LEVEL=5"

cc $CFLAGS -o "$OUT/ipro_log_dict_test" test_host/test_ipro_log_dict_host.c src/ipro_log_dict_enc.c test_host/ipro_log_stub.c
"$OUT/ipro_log_dict_test" "$@"
