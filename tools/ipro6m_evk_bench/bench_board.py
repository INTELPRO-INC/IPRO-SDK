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

"""Console of the IPRO6M EVK bench firmware: send commands, wait for the lines they print.

The firmware prints machine-readable lines that start with "bench: " (see
apps/platform/ipro6m_evk_bench/README.md). Everything the board prints is also written to a log.
"""
from __future__ import annotations

import re
import time
from dataclasses import dataclass, field
from collections import deque
from typing import Callable, Deque, List, Optional, Pattern, Sequence, Tuple

BAUD = 115200
LINE_END = "\r\n"

RE_FW = re.compile(r"bench: IPRO6M EVK bench firmware (\S+)")
RE_CHIP = re.compile(r"bench: chip (\S+) package (\S+) flash (\S+) mac (\S+)")
RE_LINK_UP = re.compile(r"bench: link up ssid (.*) ch (\d+) rssi (-?\d+) dBm ip (\S+) gw (\S+)")
RE_LINK_DOWN = re.compile(r"bench: link down")
RE_WIFI_STARTING = re.compile(r"bench: wifi starting")
RE_WIFI_READY = re.compile(r"bench: wifi ready")
RE_JOIN_FAIL = re.compile(r"bench: join failed: (.*)")
RE_BOOT = re.compile(r"bench: boot reason (.+)")
RE_PWR_START = re.compile(r"bench: pwr (\S+) start hold (\d+) s")
RE_PWR_END = re.compile(r"bench: pwr (\S+) end (\d+) ms (ok|fail)")
RE_PWR_DETAIL = re.compile(r"bench: pwr (\S+) (pds_wakes .*|power save refused)")
RE_PWR_ERROR = re.compile(r"bench: pwr(?::| \S+) (needs a Wi-Fi link.*|could not disconnect|"
                          r"another state is still running|the state did not end in time|"
                          r"unknown state.*|seconds must be.*|too many arguments|"
                          r"hbn did not enter hibernate)")
RE_IPERF_LINE = re.compile(r"\[\s*\d+\]\s+(\d+)\.0-\s*(\d+)\.0 sec\s+([\d.]+) MByte\s+([\d.]+) Mbits/sec")
RE_IPERF_BUSY = re.compile(r"iperf is running")


class BoardError(RuntimeError):
    """The board answered with an error, or did not answer in time."""


@dataclass
class LinkInfo:
    up: bool
    ssid: str = ""
    channel: int = 0
    rssi_dbm: int = 0
    ip: str = ""
    gateway: str = ""


@dataclass
class BoardInfo:
    firmware: str = ""
    chip: str = ""
    package: str = ""
    flash: str = ""
    mac: str = ""
    wifi_ready: bool = False
    link: LinkInfo = field(default_factory=lambda: LinkInfo(up=False))


@dataclass
class PwrResult:
    state: str
    seconds: int
    ok: bool
    t_start: float           # host clock (time.monotonic) when the start line arrived
    t_end: float             # host clock when the end line (hbn: the boot line) arrived
    board_ms: Optional[int]  # the hold as the board measured it; None for hbn
    detail: str = ""


def parse_link(line: str) -> Optional[LinkInfo]:
    m = RE_LINK_UP.search(line)
    if m:
        return LinkInfo(True, m.group(1), int(m.group(2)), int(m.group(3)), m.group(4), m.group(5))
    if RE_LINK_DOWN.search(line):
        return LinkInfo(False)
    return None


def parse_info(lines: Sequence[str]) -> BoardInfo:
    info = BoardInfo()
    for line in lines:
        m = RE_FW.search(line)
        if m:
            info.firmware = m.group(1)
        m = RE_CHIP.search(line)
        if m:
            info.chip, info.package, info.flash, info.mac = m.groups()
        link = parse_link(line)
        if link is not None:
            info.link = link
            info.wifi_ready = True
    return info


class BoardConsole:
    """Line-oriented access to the board's console (a pyserial-like object)."""

    def __init__(self, port, log_path: Optional[str] = None, clock: Callable[[], float] = time.monotonic,
                 echo: Optional[Callable[[str], None]] = None):
        self._port = port
        self._buf = ""
        self._pending: Deque[str] = deque()  # complete lines read but not handed out yet
        self._log_buf = ""                    # raw text waiting for its line end before it is logged
        self._clock = clock
        self._echo = echo
        self._log = open(log_path, "a", encoding="utf-8") if log_path else None
        self._secrets: List[str] = []

    @classmethod
    def open(cls, device: str, log_path: Optional[str] = None, echo=None) -> "BoardConsole":
        import serial  # pyserial; imported here so the tests do not need it

        port = serial.Serial(device, BAUD, timeout=0.05, write_timeout=2)
        return cls(port, log_path=log_path, echo=echo)

    def close(self) -> None:
        if self._log:
            self._log.write(self._mask(self._log_buf))
            self._log_buf = ""
            self._log.close()
            self._log = None
        self._port.close()

    def send(self, command: str, log_as: Optional[str] = None) -> None:
        """Send one command line. log_as replaces it in the log (to keep a password out)."""
        self._log_text(f"\n>>> {log_as if log_as is not None else command}\n")
        self._port.write((command + LINE_END).encode("utf-8"))
        self._port.flush()

    def add_secret(self, secret: str) -> None:
        """Never write this text to the log or the echo (the shell echoes typed commands)."""
        if secret and secret not in self._secrets:
            self._secrets.append(secret)

    def _mask(self, text: str) -> str:
        for secret in self._secrets:
            text = text.replace(secret, "********")
        return text

    def _log_text(self, text: str) -> None:
        """Log by whole lines only, so a secret split across two reads is still masked."""
        if not self._log:
            return
        self._log_buf += text
        cut = self._log_buf.rfind("\n") + 1
        if cut:
            self._log.write(self._mask(self._log_buf[:cut]))
            self._log.flush()
            self._log_buf = self._log_buf[cut:]

    def _read_lines(self) -> List[str]:
        """Lines read so far that nobody has taken yet, plus whatever the port has now."""
        data = self._port.read(4096)
        if data:
            text = data.decode("utf-8", errors="replace")
            self._log_text(text)
            self._buf += text.replace("\r", "")
            *lines, self._buf = self._buf.split("\n")
            if self._echo:
                for line in lines:
                    self._echo(self._mask(line))
            self._pending.extend(lines)
        out = list(self._pending)
        self._pending.clear()
        return out

    def wait_for(self, patterns: Sequence[Pattern], timeout_s: float,
                 seen: Optional[List[str]] = None) -> Tuple[int, re.Match, float]:
        """Read lines until one matches a pattern. Returns (pattern index, match, host time)."""
        end = self._clock() + timeout_s
        while self._clock() < end:
            lines = self._read_lines()
            for n, line in enumerate(lines):
                if seen is not None:
                    seen.append(line)
                for i, pattern in enumerate(patterns):
                    m = pattern.search(line)
                    if m:
                        self._pending.extendleft(reversed(lines[n + 1:]))  # keep the rest for the next wait
                        return i, m, self._clock()
        raise BoardError(f"no answer from the board in {timeout_s:.0f} s "
                         f"(waiting for {', '.join(p.pattern for p in patterns)})")

    def collect(self, duration_s: float) -> List[str]:
        """Read whatever the board prints for duration_s."""
        lines: List[str] = []
        end = self._clock() + duration_s
        while self._clock() < end:
            lines.extend(self._read_lines())
        return lines

    # --- commands -------------------------------------------------------------------------------

    def info(self, timeout_s: float = 5.0) -> BoardInfo:
        self.collect(0.1)
        self.send("bench info")
        seen: List[str] = []
        idx, _, _ = self.wait_for([RE_LINK_UP, RE_LINK_DOWN, RE_WIFI_STARTING], timeout_s, seen)
        info = parse_info(seen)
        info.wifi_ready = idx != 2
        if not info.firmware:
            raise BoardError("this board does not run the IPRO6M EVK bench firmware (no 'bench' answer)")
        return info

    def wait_wifi_ready(self, timeout_s: float = 20.0) -> None:
        """Ask until Wi-Fi is up; a board that is still starting may not answer at all at first."""
        end = self._clock() + timeout_s
        while self._clock() < end:
            try:
                if self.info(timeout_s=5.0).wifi_ready:
                    return
            except BoardError:
                pass
            self.collect(1.0)
        raise BoardError("the board's Wi-Fi did not start")

    @staticmethod
    def _shell_word(text: str, what: str) -> str:
        """Quote a word for the board's shell, which knows double quotes but no escapes."""
        if '"' in text:
            raise BoardError(f"the {what} contains a double quote, which the board's console cannot take")
        return f'"{text}"' if (" " in text or not text) else text

    def join(self, ssid: str, password: Optional[str], timeout_s: float = 40.0) -> LinkInfo:
        command = f"bench join {self._shell_word(ssid, 'SSID')}"
        if password:
            self.add_secret(password)
            command += " " + self._shell_word(password, "password")
        self.send(command)
        idx, m, _ = self.wait_for([RE_LINK_UP, RE_JOIN_FAIL], timeout_s)
        if idx == 1:
            raise BoardError(f"join failed: {m.group(1)}")
        link = parse_link(m.group(0))
        assert link is not None
        return link

    def pwr(self, state: str, seconds: int, on_start: Optional[Callable[[float], None]] = None,
            start_timeout_s: float = 15.0) -> PwrResult:
        """Run `bench pwr <state> <seconds>` and wait until it ends."""
        self.collect(0.1)
        self.send(f"bench pwr {state} {seconds}")
        idx, m, t_start = self.wait_for([RE_PWR_START, RE_PWR_ERROR], start_timeout_s)
        if idx == 1:
            raise BoardError(f"bench pwr {state}: {m.group(1)}")
        if on_start:
            on_start(t_start)
        if state == "hbn":
            _, _, t_end = self.wait_for([RE_BOOT], seconds + 20.0)
            return PwrResult(state, seconds, True, t_start, t_end, None, "woke and restarted")
        seen: List[str] = []
        _, m, t_end = self.wait_for([RE_PWR_END], seconds + 60.0, seen)
        ok, board_ms = m.group(3) == "ok", int(m.group(2))
        if state == "pds":  # the chip restarts after pds; its detail line comes before the restart
            self.wait_for([RE_BOOT], 20.0, seen)
        else:
            seen += self.collect(0.2)
        detail = ""
        for line in seen:
            d = RE_PWR_DETAIL.search(line)
            if d:
                detail = d.group(2)
        return PwrResult(state, seconds, ok, t_start, t_end, board_ms, detail)
