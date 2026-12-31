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

# Host preview of the BR status panel (br_panel_ui.c) with the firmware's LVGL
# tree and settings: renders a few states to PNG for layout checks.
#   sh panel/host/run.sh [out_dir]      (from the app directory)
# LVGL objects are cached in $BUILD (default /tmp/br_panel_host).
set -eu
here=$(cd "$(dirname "$0")" && pwd)
app=$(cd "$here/../.." && pwd)
sdk=$(cd "$app/../../../.." && pwd)
lv="$sdk/components/3rdparty/lvgl"
out=${1:-$here/out}
build=${BUILD:-/tmp/br_panel_host}
cc=${CC:-cc}
mkdir -p "$out" "$build/obj"

flags="-O1 -w -DLV_CONF_INCLUDE_SIMPLE -DLV_CONF_APP_OVERRIDE -DWRAM_BSS= -I$here -I$lv -I$lv/lvgl -I$app"

# LVGL: one object per source, rebuilt when the source or a config is newer.
find "$lv/lvgl/src" -name '*.c' | while read -r src; do
    obj="$build/obj/$(echo "$src" | sed "s|$lv/lvgl/src/||; s|/|_|g; s|\.c$|.o|")"
    if [ ! -f "$obj" ] || [ "$src" -nt "$obj" ] || [ "$lv/lv_conf.h" -nt "$obj" ] ||
       [ "$app/panel/lv_conf_app.h" -nt "$obj" ]; then
        echo "$src $obj"
    fi
done | xargs -n 2 -P 8 sh -c "$cc $flags -c \"\$0\" -o \"\$1\""

$cc $flags "$here/preview.c" "$app/br_panel_ui.c" "$build"/obj/*.o -o "$build/preview"
"$build/preview" "$out"
for f in "$out"/*.ppm; do
    sips -s format png "$f" --out "${f%.ppm}.png" >/dev/null && rm -f "$f"
done
ls "$out"/*.png
