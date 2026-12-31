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

# Host tests for the OpenThread port's pure logic. Usage: sh run.sh
set -e
here=$(cd "$(dirname "$0")" && pwd)
out=${TMPDIR:-/tmp}/ot_port_test_host
mkdir -p "$out"
cc -std=c11 -Wall -Wextra -Werror -O1 -g -fsanitize=address,undefined \
   -I"$here/../include" \
   "$here/test_rx_watchdog.c" "$here/../src/ot_rx_watchdog_core.c" \
   -o "$out/test_rx_watchdog"
"$out/test_rx_watchdog"
