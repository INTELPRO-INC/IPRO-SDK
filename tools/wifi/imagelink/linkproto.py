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

"""IPRO6M EVK image link: the datagram format and the reassembly rules of the firmware
(apps/platform/ipro6m_evk_imagelink/src/link_proto.c), for the PC side.

Datagram = 16-byte header (big-endian) + up to MAX_PAYLOAD bytes of one JPEG:

    0  u16 magic 0x494C ("IL")   2  u8 version (1)      3  u8 flags (bit 0: picture upside down)
    4  u16 frame id (wraps)      6  u8 fragment index   7  u8 fragment count
    8  u32 JPEG length          12  u16 width          14  u16 height

The other way, the receiver sends the 8 bytes HELLO to the camera every HELLO_S: on the camera's
soft-AP that is how the camera learns where to send.
"""

from __future__ import annotations

import struct
from dataclasses import dataclass

PORT = 5600
MAGIC = 0x494C
VERSION = 1
HDR_BYTES = 16
MAX_PAYLOAD = 1400
MAX_FRAGS = 32
FLAG_VFLIP = 0x01
RESYNC_LATE = 16
HELLO = b"IL-HELLO"
HELLO_S = 1.0

_HDR = struct.Struct(">HBBHBBIHH")


@dataclass(frozen=True)
class Header:
    flags: int
    frame_id: int
    frag_idx: int
    frag_cnt: int
    frame_len: int
    width: int
    height: int


def frag_count(length: int) -> int:
    """Fragments for a JPEG of `length` bytes; 0 when it cannot be sent."""
    n = (length + MAX_PAYLOAD - 1) // MAX_PAYLOAD
    return 0 if length == 0 or n > MAX_FRAGS else n


def _frag_bytes(length: int, idx: int) -> int:
    off = idx * MAX_PAYLOAD
    return 0 if off >= length else min(MAX_PAYLOAD, length - off)


def split(jpeg: bytes, frame_id: int, width: int, height: int, flags: int = 0) -> list[bytes]:
    """All datagrams of one frame, in order."""
    cnt = frag_count(len(jpeg))
    if cnt == 0:
        raise ValueError(f"cannot send a {len(jpeg)}-byte frame")
    out = []
    for i in range(cnt):
        hdr = _HDR.pack(MAGIC, VERSION, flags, frame_id & 0xFFFF, i, cnt, len(jpeg), width, height)
        out.append(hdr + jpeg[i * MAX_PAYLOAD:i * MAX_PAYLOAD + _frag_bytes(len(jpeg), i)])
    return out


def parse(pkt: bytes) -> Header | None:
    """Header of a datagram, or None when it is not ours or inconsistent."""
    if len(pkt) < HDR_BYTES:
        return None
    magic, ver, flags, fid, idx, cnt, length, w, h = _HDR.unpack_from(pkt)
    if magic != MAGIC or ver != VERSION or cnt == 0 or cnt != frag_count(length) or idx >= cnt:
        return None
    if len(pkt) - HDR_BYTES != _frag_bytes(length, idx):
        return None
    return Header(flags, fid, idx, cnt, length, w, h)


def is_hello(pkt: bytes) -> bool:
    """True when the datagram is the receiver's hello."""
    return pkt == HELLO


def _newer(a: int, b: int) -> int:
    """Signed 16-bit distance a - b."""
    d = (a - b) & 0xFFFF
    return d - 0x10000 if d >= 0x8000 else d


class Reassembler:
    """Collects datagrams into frames: whole frames only, newest wins, late datagrams ignored,
    and a run of late ones means the sender restarted."""

    def __init__(self, cap: int = 32 * 1024) -> None:
        self.cap = cap
        self.cur: Header | None = None
        self.active = False
        self._parts: dict[int, bytes] = {}
        self.packets = self.bad = self.late = self.late_run = self.resyncs = 0
        self.dup = self.frames = self.dropped = 0

    def _late_one(self) -> bool:
        self.late += 1
        self.late_run += 1
        if self.late_run < RESYNC_LATE:
            return False
        self.late_run = 0
        self.resyncs += 1
        if self.active:
            self.dropped += 1
            self.active = False
        return True

    def feed(self, pkt: bytes) -> tuple[Header, bytes] | None:
        """Take one datagram; returns (header, jpeg) when it completed a frame."""
        h = parse(pkt)
        if h is None or h.frame_len > self.cap:
            self.bad += 1
            return None
        resynced = False  # this datagram already ended a run of late ones: take it as new
        if self.active and h.frame_id != self.cur.frame_id:
            if _newer(h.frame_id, self.cur.frame_id) < 0:
                if not self._late_one():
                    return None
                resynced = True
            if self.active:
                self.dropped += 1
                self.active = False
        if not self.active:
            if (not resynced and self.frames and _newer(h.frame_id, self.cur.frame_id) <= 0
                    and not self._late_one()):
                return None
            self.cur, self.active, self._parts = h, True, {}
        elif h.frame_len != self.cur.frame_len or h.frag_cnt != self.cur.frag_cnt:
            self.bad += 1
            return None
        self.late_run = 0
        self.packets += 1
        if h.frag_idx in self._parts:
            self.dup += 1
            return None
        self._parts[h.frag_idx] = pkt[HDR_BYTES:]
        if len(self._parts) < self.cur.frag_cnt:
            return None
        self.active = False
        self.frames += 1
        return self.cur, b"".join(self._parts[i] for i in range(self.cur.frag_cnt))
