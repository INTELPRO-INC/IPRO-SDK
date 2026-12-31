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

# Host test of the bond epoch store (br_bond_epoch.c) and its factory-reset bump
# (br_factory_reset.c) over an in-memory EasyFlash. SANITIZERS defaults to
# address,undefined like tools/tests/test_br_*.sh; use SANITIZERS=undefined
# where ASan binaries do not start (macOS 27 hosts).
set -eu
app=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
root=$(CDPATH= cd -- "$app/../../../.." && pwd)
build=$(mktemp -d "${TMPDIR:-/tmp}/ipro-br-bond-epoch.XXXXXX")
trap 'rm -f "$build/test"; rmdir "$build"' EXIT HUP INT TERM
"${CC:-clang}" -std=c11 -Wall -Wextra -Werror -fsanitize="${SANITIZERS:-address,undefined}" \
    -fno-sanitize-recover=all -DCONFIG_THREAD_BR_BLE_MANAGEMENT=1 -I"$app/tests/stubs" -I"$app" \
    -I"$root/components/fs/easyflash4/inc" -I"$root/components/wireless/thread/openthread/include" \
    -I"$root/components/matter/include" \
    "$app/tests/test_br_bond_epoch.c" "$app/br_bond_epoch.c" "$app/br_factory_reset.c" \
    "$app/br_onboarding_codec.c" -o "$build/test"
"$build/test"
