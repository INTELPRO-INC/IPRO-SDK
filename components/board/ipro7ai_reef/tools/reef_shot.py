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

"""Turn the console dump of `lvgl shot` (CONFIG_REEF_LVGL_SHOT) into a PNG.

Capture the dump with the SDK's serial monitor, then decode it:

    python3 tools/serial_monitor.py /dev/cu.usbmodem1102 --send "lvgl shot" \
        --wait-for "REEF-SHOT-END" --timeout 90 > shot.log
    python3 components/board/ipro7ai_reef/tools/reef_shot.py shot.log -o shot.png

Format (reef_lvgl.c): a "REEF-SHOT-BEGIN <w> <h> rle3 crc32=<hex>" line, base64 lines of runs
(count - 1, colour high byte, colour low byte; RGB565), and "REEF-SHOT-END <bytes>". The CRC-32 is
of the raw frame (little-endian RGB565, as the board keeps it) and is checked.
"""
import argparse
import base64
import re
import struct
import sys
import zlib

BEGIN = re.compile(r"REEF-SHOT-BEGIN (\d+) (\d+) rle3 crc32=([0-9a-fA-F]{8})")
END = re.compile(r"REEF-SHOT-END (\d+)")
B64_LINE = re.compile(r"^[A-Za-z0-9+/]+={0,2}$")


def parse(text: str) -> tuple[int, int, int, bytes]:
    """Returns (width, height, crc, rle bytes) of the last complete dump in the text."""
    lines = [ln.strip() for ln in text.replace("\r", "\n").split("\n")]
    found = None
    i = 0
    while i < len(lines):
        m = BEGIN.search(lines[i])
        if not m:
            i += 1
            continue
        w, h, crc = int(m.group(1)), int(m.group(2)), int(m.group(3), 16)
        chunks = []
        j = i + 1
        while j < len(lines) and not END.search(lines[j]):
            if B64_LINE.match(lines[j]):
                chunks.append(lines[j])
            j += 1
        if j < len(lines):
            data = base64.b64decode("".join(chunks))
            want = int(END.search(lines[j]).group(1))
            if len(data) != want:
                raise ValueError(f"dump has {len(data)} bytes, the board sent {want}: lines were lost")
            found = (w, h, crc, data)
        i = j + 1
    if not found:
        raise ValueError("no complete REEF-SHOT-BEGIN ... REEF-SHOT-END dump in the input")
    return found


def unrle(w: int, h: int, data: bytes) -> list[int]:
    if len(data) % 3:
        raise ValueError("run data is not a multiple of 3 bytes")
    px = []
    for k in range(0, len(data), 3):
        px.extend([(data[k + 1] << 8) | data[k + 2]] * (data[k] + 1))
    if len(px) != w * h:
        raise ValueError(f"{len(px)} pixels decoded, {w * h} expected")
    return px


def png(w: int, h: int, px: list[int]) -> bytes:
    rows = bytearray()
    for y in range(h):
        rows.append(0)
        for c in px[y * w:(y + 1) * w]:
            r, g, b = (c >> 11) & 31, (c >> 5) & 63, c & 31
            rows += bytes(((r * 255 + 15) // 31, (g * 255 + 31) // 63, (b * 255 + 15) // 31))

    def chunk(tag: bytes, body: bytes) -> bytes:
        return struct.pack(">I", len(body)) + tag + body + struct.pack(">I", zlib.crc32(tag + body) & 0xFFFFFFFF)

    return (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 2, 0, 0, 0)) +
            chunk(b"IDAT", zlib.compress(bytes(rows), 9)) + chunk(b"IEND", b""))


def main() -> None:
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("log", help="console log holding the dump ('-' for stdin)")
    ap.add_argument("-o", "--out", default="reef_shot.png", help="PNG to write (default reef_shot.png)")
    a = ap.parse_args()
    text = sys.stdin.read() if a.log == "-" else open(a.log, encoding="utf-8", errors="replace").read()
    w, h, crc, data = parse(text)
    px = unrle(w, h, data)
    raw = struct.pack(f"<{len(px)}H", *px)
    if zlib.crc32(raw) & 0xFFFFFFFF != crc:
        raise SystemExit("CRC mismatch: the dump is corrupt")
    with open(a.out, "wb") as f:
        f.write(png(w, h, px))
    print(f"{a.out}: {w}x{h}, {len(data)} bytes of runs, CRC ok")


if __name__ == "__main__":
    main()
