#!/usr/bin/env bash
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

# Test the venv relocation in tools/zephyr/bootstrap.sh against a real venv that
# is moved to another directory, which is what the CI cache does when a job
# restores .venv that another job saved in a different build directory.
#   tools/zephyr/test_bootstrap_venv.sh [path/to/bootstrap.sh]
# Needs python3 only (no network, no west).
set -euo pipefail
BOOT="${1:-$(dirname "$0")/bootstrap.sh}"
T="$(mktemp -d)"
trap 'rm -rf "$T"' EXIT
pass=0; fail=0
ok()   { echo "PASS $*"; pass=$((pass + 1)); }
bad()  { echo "FAIL $*"; fail=$((fail + 1)); }

# The code under test: relocate_venv() and the check that follows it.
BLOCK="$(sed -n '/^relocate_venv() {/,/^if \[\[ ! -x .venv\/bin\/west \]\]; then/p' "$BOOT" | sed '$d')"
[[ -n "$BLOCK" ]] || { echo "block not found"; exit 1; }
# WS is read by the eval'd block, as in bootstrap.sh.
# shellcheck disable=SC2034
run_block() { (WS="$1"; cd "$1"; eval "$BLOCK") ; }

# A venv with a pip script. Hosts without python3-venv (the CI runner) get a
# pip-less venv plus a pip stand-in written the way pip writes its scripts.
mkvenv() {
    if python3 -m venv "$1/.venv" >/dev/null 2>&1 && [[ -x "$1/.venv/bin/pip" ]]; then return; fi
    rm -rf "$1/.venv"
    if python3 -m virtualenv "$1/.venv" >/dev/null 2>&1 && [[ -x "$1/.venv/bin/pip" ]]; then return; fi
    rm -rf "$1/.venv"
    python3 -m venv --without-pip "$1/.venv"
    printf '#!%s/.venv/bin/python\nimport sys\nprint("pip stand-in")\n' "$1" > "$1/.venv/bin/pip"
    chmod +x "$1/.venv/bin/pip"
    echo "(pip-less host: pip stand-in)"
}

# --- case 1: moved venv with pip, a fake west, a long-path launcher --------
A="$T/builds/runner/1/ipro_sdk/zephyr-workspace"
B="$T/builds/runner/0/ipro_sdk/zephyr-workspace"
mkdir -p "$A"
mkvenv "$A"
printf '#!%s/.venv/bin/python\nimport sys\nprint("west 9.9")\n' "$A" > "$A/.venv/bin/west"
printf '#!/bin/sh\n'"'''"'exec'"'"' "%s/.venv/bin/python3" "$0" "$@"\n'"' '''"'\nprint("long ok")\n' "$A" > "$A/.venv/bin/longtool"
printf '#!/bin/sh\necho "mentions %s/.venv/bin/python in the body"\n' "$A" > "$A/.venv/bin/note"
chmod +x "$A/.venv/bin/west" "$A/.venv/bin/longtool" "$A/.venv/bin/note"
mkdir -p "$(dirname "$B")"
mv "$A" "$B"

"$B/.venv/bin/pip" --version >/dev/null 2>&1 && bad "moved pip should be broken before the fix" || ok "moved pip is broken before the fix"
"$B/.venv/bin/west" --version >/dev/null 2>&1 && bad "moved west should be broken before the fix" || ok "moved west is broken before the fix"

run_block "$B"

[[ -d "$B/.venv" ]] && ok "venv kept (repointed, not recreated)" || bad "venv was removed"
"$B/.venv/bin/pip" --version >/dev/null 2>&1 && ok "pip runs after the fix" || bad "pip still broken"
[[ "$("$B/.venv/bin/west" --version)" == "west 9.9" ]] && ok "west runs after the fix" || bad "west still broken"
[[ "$("$B/.venv/bin/longtool")" == "long ok" ]] && ok "#!/bin/sh long-path launcher repointed" || bad "long-path launcher still broken"
grep -q "mentions $A/.venv/bin/python in the body" "$B/.venv/bin/note" && ok "script body left alone" || bad "script body was changed"
head -1 "$B/.venv/bin/pip" | grep -q "^#!$B/.venv/bin/python" && ok "pip shebang = this workspace" || bad "pip shebang: $(head -1 "$B/.venv/bin/pip")"

# --- case 2: second run is a no-op -----------------------------------------
before="$(cat "$B/.venv/bin/west" "$B/.venv/bin/pip" | shasum)"
run_block "$B"
after="$(cat "$B/.venv/bin/west" "$B/.venv/bin/pip" | shasum)"
[[ "$before" == "$after" ]] && ok "second run changes nothing" || bad "second run rewrote files"

# --- case 3: venv without a working west is removed (then recreated) -------
C="$T/ws_nowest"
mkdir -p "$C"
mkvenv "$C"
run_block "$C"
[[ ! -e "$C/.venv" ]] && ok "venv without west is removed so bootstrap recreates it" || bad "venv without west kept"

# --- case 4: no venv at all: nothing happens, no error ---------------------
D="$T/ws_empty"
mkdir -p "$D"
run_block "$D" && ok "no venv: block runs cleanly" || bad "no venv: block failed"

echo "---- $pass passed, $fail failed"
[[ $fail -eq 0 ]]
