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

# Host checks of the Reef board library's board-free code (touch mapping, taps and swipes).
#   sh components/board/ipro7ai_reef/test_host/run.sh
set -e
cd "$(dirname "$0")/.."
OUT="${TMPDIR:-/tmp}"
cc -std=c11 -O2 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all \
   -I include -o "$OUT/reef_gesture_host" src/reef_touch_gesture.c test_host/gesture_host.c
"$OUT/reef_gesture_host"
