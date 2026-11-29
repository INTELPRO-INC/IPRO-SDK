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

# Pack the IPRO6M EVK bench kit: firmware BIN, PC tool, firmware source, README, SHA-256 sums.
#   sh tools/ipro6m_evk_bench/make_kit.sh <out_dir> [version=1.0]
# Run from the SDK root after `make -C apps/platform/ipro6m_evk_bench`.
set -eu
OUT=${1:?usage: make_kit.sh <out_dir> [version]}
VER=${2:-1.0}
SDK=$(cd "$(dirname "$0")/../.." && pwd)
APP=$SDK/apps/platform/ipro6m_evk_bench
TOOL=$SDK/tools/ipro6m_evk_bench
BIN=$APP/build/build_out/ipro6m_evk_bench_IPRO6.bin
[ -f "$BIN" ] || { echo "no $BIN: build the firmware first"; exit 1; }

KIT=$OUT/IPRO6M_EVK_Bench_Kit_V$VER
rm -rf "$KIT"
mkdir -p "$KIT/firmware" "$KIT/pc_tool" "$KIT/source/ipro6m_evk_bench"
cp "$BIN" "$KIT/firmware/"
for f in evk_bench.py bench_board.py bench_iperf.py bench_power.py bench_report.py requirements.txt README.md; do
    cp "$TOOL/$f" "$KIT/pc_tool/"
done
printf '# Line 1: the 2.4 GHz Wi-Fi name (SSID). Line 2: its password (leave it out for an open network).\nMyAP\nmypassword\n' \
    > "$KIT/pc_tool/wifi_local.txt.example"
# Only the files git tracks: no build output, editor caches or local settings.
(cd "$APP" && git ls-files -z . | xargs -0 tar cf -) | (cd "$KIT/source/ipro6m_evk_bench" && tar xf -)
cp "$TOOL/kit_README.md" "$KIT/README.md"
(cd "$KIT" && find . -type f ! -name SHA256SUMS.txt | sort | sed 's|^\./||' | xargs shasum -a 256 > SHA256SUMS.txt)
xattr -cr "$KIT" 2>/dev/null || true
(cd "$OUT" && rm -f "IPRO6M_EVK_Bench_Kit_V$VER.zip" && zip -qr -X "IPRO6M_EVK_Bench_Kit_V$VER.zip" "IPRO6M_EVK_Bench_Kit_V$VER")
echo "kit: $KIT"
echo "zip: $OUT/IPRO6M_EVK_Bench_Kit_V$VER.zip"
