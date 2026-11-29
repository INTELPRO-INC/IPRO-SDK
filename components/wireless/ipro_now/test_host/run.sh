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

# Host tests for IPRO NOW - no board, no toolchain.
#
#   sh components/wireless/ipro_now/test_host/run.sh
#
# test_frame: frame layout, the peer table, duplicate detection, channel choice, rates (src/ipro_now_frame.c).
set -e
cd "$(dirname "$0")/.."
out=$(mktemp -d)
trap 'rm -rf "$out"' EXIT
CFLAGS="-std=c11 -Wall -Wextra -Werror -O1 -I include -I src"

cc $CFLAGS -o "$out/test_frame" test_host/test_frame.c src/ipro_now_frame.c
"$out/test_frame"
