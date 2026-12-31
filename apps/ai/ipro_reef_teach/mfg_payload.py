#!/usr/bin/env python3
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

"""The --mfg payload for the combined Teach firmware: the mode sector, which sets the mode
the board starts in (src/reef_mode.h). IntelProCube writes it at mfg + 0x1000; the image and
Sensor slots after it are not touched (IPRO AI Studio deploys those models over USB).

It is optional: a blank mode sector means image mode, and `mode <name>` on the console or
IPRO AI Studio's **Switch to ...** stores another. The voiceprint model is not part of it any
more: since 2026-12-01 it is linked into the firmware.

    python3 mfg_payload.py [--mode image|voice|sensor] -o reef_teach_mfg.bin
"""
from __future__ import annotations

import argparse
import struct
import sys
from pathlib import Path

MODES = ("image", "voice", "sensor")
MAGIC = 0x444D5452                       # "RTMD"
SECTOR = 0x1000


def payload(mode: str) -> bytes:
    m = MODES.index(mode)
    return struct.pack("<III", MAGIC, m, ~m & 0xFFFFFFFF).ljust(SECTOR, b"\xff")


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--mode", choices=MODES, default="image", help="the mode to boot into")
    ap.add_argument("--voice", type=Path, help=argparse.SUPPRESS)      # until 2026-12-01: the model to include
    ap.add_argument("-o", "--out", type=Path, default=Path("reef_teach_mfg.bin"))
    args = ap.parse_args(argv)
    if args.voice:
        print("mfg_payload: --voice is ignored, the voiceprint model is linked into the firmware", file=sys.stderr)
    data = payload(args.mode)
    try:
        args.out.write_bytes(data)
    except OSError as exc:
        print(f"mfg_payload: {exc}", file=sys.stderr)
        return 1
    print(f"{args.out}: {len(data)} B (mode {args.mode})")
    return 0


if __name__ == "__main__":
    sys.exit(main())
