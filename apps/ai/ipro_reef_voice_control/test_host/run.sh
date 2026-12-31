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

# Host test of the commands: model/commands.iplz -> the engine -> app_commands.c.
#
#   sh apps/ai/ipro_reef_voice_control/test_host/run.sh
#
# Needs a C compiler and python3 (to unpack the .iplz). No board.
set -e
APP="$(cd "$(dirname "$0")/.." && pwd)"
SDK="$(cd "$APP/../../.." && pwd)"
LLM="$SDK/components/ipro_llm"
OUT="${TMPDIR:-/tmp}/ipro_voice_control_host"
mkdir -p "$OUT"

python3 - "$APP/model/commands.iplz" "$OUT/commands.iplm" <<'PY'
import lzma, struct, sys
raw = open(sys.argv[1], "rb").read()
magic, version, method, packed, size = struct.unpack_from("<4sHHII", raw)
assert magic == b"IPLZ" and version == 1 and method == 1, "not a command model of this version"
blob = lzma.decompress(raw[32:packed])
assert len(blob) == size and blob[:4] == b"IPLM"
open(sys.argv[2], "wb").write(blob)
PY

cc -std=c11 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all \
   -I "$APP/test_host/stub" -I "$APP" -I "$APP/voice" -I "$LLM/include" \
   -o "$OUT/commands_host" \
   "$APP/test_host/commands_host.c" "$APP/app_commands.c" "$APP/voice/voice_command.c" \
   "$LLM/src/llm_math.c" "$LLM/src/llm_cq.c" "$LLM/src/llm_tok.c" "$LLM/src/llm_model.c" \
   "$LLM/src/llm_grammar.c" "$LLM/src/llm_engine.c" "$LLM/src/llm_accel.c" -lm
"$OUT/commands_host" "$OUT/commands.iplm"
