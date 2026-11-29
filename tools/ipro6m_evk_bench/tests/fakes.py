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

"""Test doubles: a board console that answers like the bench firmware, a PPK2, an iperf process."""
from __future__ import annotations

import io
from typing import Callable, Dict, List, Optional


class FakeClock:
    def __init__(self, step: float = 0.01):
        self.t = 100.0
        self.step = step

    def __call__(self) -> float:
        self.t += self.step
        return self.t


class FakeSerial:
    """Each command written gets the lines a handler returns; lines come back a few per read()."""

    def __init__(self, handlers: Dict[str, Callable[[str], List[str]]], lines_per_read: int = 3,
                 split: int = 0):
        """lines_per_read: lines handed out per read(), like a real port that buffered several.
        split > 0: hand out the bytes in pieces of that size instead (a line cut across reads)."""
        self.handlers = handlers
        self.lines_per_read = lines_per_read
        self.split = split
        self._bytes = b""
        self.pending: List[str] = []
        self.written: List[str] = []
        self.closed = False

    def write(self, data: bytes) -> int:
        cmd = data.decode().strip()
        self.written.append(cmd)
        self.pending.append(f"ipro /> {cmd}")  # the shell echoes the command
        for prefix, handler in self.handlers.items():
            if cmd.startswith(prefix):
                self.pending.extend(handler(cmd))
                break
        return len(data)

    def flush(self) -> None:
        pass

    def read(self, n: int) -> bytes:
        if self.split:
            if not self._bytes and self.pending:
                self._bytes = "".join(line + "\r\n" for line in self.pending).encode()
                self.pending.clear()
            out, self._bytes = self._bytes[:self.split], self._bytes[self.split:]
            return out
        if not self.pending:
            return b""
        batch, self.pending = self.pending[:self.lines_per_read], self.pending[self.lines_per_read:]
        return "".join(line + "\r\n" for line in batch).encode()

    def close(self) -> None:
        self.closed = True


INFO_LINES = [
    "bench: IPRO6M EVK bench firmware 1.0.0",
    "bench: chip IPRO6M package QFN56 flash 4MB mac c2:74:15:00:01:20",
    "bench: sleep clock RC32K, cpu 240 MHz, free heap 70000 B",
]
LINK_UP = "bench: link up ssid HomeAP ch 6 rssi -42 dBm ip 192.168.68.80 gw 192.168.68.1"


def board_handlers(linked: Optional[List[bool]] = None, hold_reads: int = 3) -> Dict[str, Callable]:
    state = linked if linked is not None else [False]

    def info(cmd: str) -> List[str]:
        return INFO_LINES + [LINK_UP if state[0] else "bench: link down"]

    def join(cmd: str) -> List[str]:
        state[0] = True
        return ["bench: joining HomeAP", LINK_UP]

    def pwr(cmd: str) -> List[str]:
        _, _, name, seconds = cmd.split()
        if name.startswith("dtim") or name in ("rx", "ps"):
            if not state[0]:
                return [f"bench: pwr {name} needs a Wi-Fi link: bench join <ssid> [password]"]
        else:
            state[0] = False
        lines = [f"bench: pwr {name} start hold {seconds} s"] + ["..."] * hold_reads
        if name == "hbn":
            return lines + ["", "IPRO6M EVK bench firmware 1.0.0 (Wi-Fi performance and power measurement)",
                            "bench: boot reason POWER_ON", "bench: wifi ready"]
        lines.append(f"bench: pwr {name} end {int(seconds) * 1000 + 3} ms ok")
        if name.startswith("dtim"):
            lines.append(f"bench: pwr {name} pds_wakes 29 parks 2")
        if name == "pds":
            lines += ["bench: pwr pds pds_wakes 1", "bench: pwr pds restarts the chip to bring Wi-Fi back", "",
                      "IPRO6M EVK bench firmware 1.0.0 (Wi-Fi performance and power measurement)",
                      "bench: boot reason Software", "bench: wifi ready"]
        return lines

    return {"bench info": info, "bench join": join, "bench pwr": pwr}


class FakePpk2Api:
    """ppk2-api look-alike: every get_data() returns one chunk of samples."""

    def __init__(self, port: str, ua_per_chunk: Optional[List[float]] = None, chunk: int = 1000):
        self.port = port
        self.calls: List[str] = []
        self.values = ua_per_chunk or [80.0]
        self.chunk = chunk
        self.i = 0

    def get_modifiers(self) -> None:
        self.calls.append("get_modifiers")

    def use_ampere_meter(self) -> None:
        self.calls.append("use_ampere_meter")

    def start_measuring(self) -> None:
        self.calls.append("start")

    def stop_measuring(self) -> None:
        self.calls.append("stop")

    def get_data(self) -> bytes:
        return b"x"

    def get_samples(self, data: bytes):
        value = self.values[min(self.i, len(self.values) - 1)]
        self.i += 1
        return [value] * self.chunk, [0] * self.chunk


class FakeProc:
    """subprocess.Popen look-alike that prints a fixed output."""

    def __init__(self, lines: List[str]):
        self.stdout = io.StringIO("".join(line + "\n" for line in lines))
        self.returncode: Optional[int] = None
        self.terminated = False

    def poll(self) -> Optional[int]:
        return self.returncode

    def wait(self, timeout: Optional[float] = None) -> int:
        self.returncode = 0
        return 0

    def terminate(self) -> None:
        self.terminated = True
        self.returncode = -15

    def kill(self) -> None:
        self.returncode = -9
