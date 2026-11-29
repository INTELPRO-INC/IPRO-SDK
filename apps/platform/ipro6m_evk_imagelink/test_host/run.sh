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

# Host tests for the image-link datagram format and reassembly, the stored pairing's record and the
# camera's data-rate ladder - no board, no toolchain.
#
#   sh apps/platform/ipro6m_evk_imagelink/test_host/run.sh
set -e
cd "$(dirname "$0")/.."
OUT="${TMPDIR:-/tmp}"
cc -std=c11 -Wall -Wextra -Werror -O1 -I src -o "$OUT/link_proto_test" test_host/test_link_proto.c src/link_proto.c
"$OUT/link_proto_test"
cc -std=c11 -Wall -Wextra -Werror -O1 -I src -o "$OUT/link_pair_test" test_host/test_link_pair.c src/link_pair.c
"$OUT/link_pair_test"
cc -std=c11 -Wall -Wextra -Werror -O1 -I src -o "$OUT/link_rate_test" test_host/test_link_rate.c src/link_rate.c
"$OUT/link_rate_test"
