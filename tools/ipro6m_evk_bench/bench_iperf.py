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

"""Wi-Fi throughput between the board and this PC with iperf 2 on both ends.

Four tests (TX = from the board to the PC):

  tcp_tx  board `iperf -c <pc>`          PC `iperf -s -y C`          result: what the PC received
  tcp_rx  board `iperf -s -t T`          PC `iperf -c <board> -y C`  result: what the PC sent (TCP)
  udp_tx  board `iperf -u -c <pc> -b R`  PC `iperf -s -u -y C`       result: received, loss
  udp_rx  board `iperf -s -u -t T`       PC `iperf -c -u -b R -y C`  result: what the board received

iperf 3 does not talk to iperf 2: the PC needs iperf 2 (`iperf -v` says "iperf version 2...").
"""
from __future__ import annotations

import re
import shutil
import socket
import subprocess
import threading
import time
from dataclasses import dataclass
from typing import Callable, List, Optional, Sequence

from bench_board import RE_IPERF_LINE, BoardConsole, BoardError

TESTS = ("tcp_tx", "tcp_rx", "udp_tx", "udp_rx")
RE_IPERF_EXIT = re.compile(r"iperf exit")
RE_IPERF_RUNNING = re.compile(r"iperf is running")
RE_SERVER_LISTEN = re.compile(r"Server listening on (TCP|UDP) port")


class IperfError(RuntimeError):
    """iperf is missing on the PC, or a test did not complete."""


@dataclass(frozen=True)
class IperfRecord:
    """One iperf 2 CSV line (-y C)."""

    start: float
    end: float
    nbytes: int
    bps: float
    lost: Optional[int] = None
    total: Optional[int] = None


@dataclass(frozen=True)
class Transfer:
    nbytes: int
    seconds: float
    lost: Optional[int] = None
    total: Optional[int] = None

    @property
    def mbps(self) -> float:
        return self.nbytes * 8 / self.seconds / 1e6 if self.seconds > 0 else 0.0

    @property
    def loss_pct(self) -> Optional[float]:
        if self.lost is None or not self.total:
            return None
        return 100.0 * self.lost / self.total


@dataclass(frozen=True)
class WifiResult:
    test: str
    mbps: float
    seconds: int
    loss_pct: Optional[float]
    sent_bytes: Optional[int]
    received_bytes: Optional[int]
    board_mbps: Optional[float]
    note: str = ""


def parse_csv_line(line: str) -> Optional[IperfRecord]:
    """Parse one iperf 2 CSV report line; None for anything else."""
    parts = line.strip().split(",")
    if len(parts) < 9 or "-" not in parts[6]:
        return None
    try:
        start_s, end_s = parts[6].split("-", 1)
        rec = IperfRecord(float(start_s), float(end_s), int(parts[7]), float(parts[8]))
        if len(parts) >= 12:
            lost, total = int(parts[10]), int(parts[11])
            rec = IperfRecord(rec.start, rec.end, rec.nbytes, rec.bps, lost, total if total >= 0 else None)
        return rec
    except ValueError:
        return None


def summarize_csv(lines: Sequence[str]) -> Optional[Transfer]:
    """The whole-run line (0.0-T) if iperf printed one, else the sum of the 1-second lines."""
    recs = [r for r in (parse_csv_line(x) for x in lines) if r is not None]
    if not recs:
        return None
    whole = [r for r in recs if r.start == 0.0 and r.end - r.start > 1.5]
    if whole:
        best = max(whole, key=lambda r: r.end)
        return Transfer(best.nbytes, best.end - best.start, best.lost, best.total)
    intervals = [r for r in recs if r.end - r.start <= 1.5]
    nbytes = sum(r.nbytes for r in intervals)
    seconds = max(r.end for r in intervals) - min(r.start for r in intervals)
    lost = sum(r.lost for r in intervals if r.lost is not None) if intervals[0].lost is not None else None
    totals = [r.total for r in intervals if r.total is not None]
    return Transfer(nbytes, seconds, lost, sum(totals) if totals else None)


def parse_board_report(lines: Sequence[str], time_s: int) -> Optional[Transfer]:
    """What the board counted: its whole-run line `[ id]  0.0-T.0 sec  X MByte  Y Mbits/sec` (MByte = 1e6
    bytes). A TCP server stops when the client closes, before that line, so then the 1-second lines are
    added up instead (each rounded to 0.01 MByte)."""
    whole: Optional[Transfer] = None
    nbytes, seconds = 0, 0
    for line in lines:
        m = RE_IPERF_LINE.search(line)
        if not m:
            continue
        start, end, mbyte = int(m.group(1)), int(m.group(2)), float(m.group(3))
        if start == 0 and end == time_s and end > 1:
            whole = Transfer(int(mbyte * 1e6), float(end))
        elif end - start == 1:
            nbytes += int(mbyte * 1e6)
            seconds += 1
    if whole is not None:
        return whole
    return Transfer(nbytes, float(seconds)) if seconds else None


def find_iperf(path: Optional[str] = None, run: Callable = subprocess.run) -> str:
    """Return the iperf 2 program to use; raise IperfError if there is none."""
    candidates = [path] if path else ["iperf", "iperf2", "iperf.exe"]
    for name in candidates:
        exe = shutil.which(name) if name else None
        if not exe:
            continue
        out = run([exe, "-v"], capture_output=True, text=True, timeout=10)
        text = (out.stdout or "") + (out.stderr or "")
        if "iperf version 2" in text:
            return exe
        raise IperfError(f"{exe} is not iperf 2 ({text.strip()[:60]}); install iperf 2, not iperf 3")
    raise IperfError("iperf 2 not found: install it (macOS: brew install iperf) or pass --iperf <path>")


def local_ip_towards(remote_ip: str) -> str:
    """The PC's own address on the route to the board (no packet is sent)."""
    with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as s:
        s.connect((remote_ip, 5001))
        return s.getsockname()[0]


class _Proc:
    """A PC iperf process whose output lines are collected by a thread."""

    def __init__(self, args: List[str], popen: Callable):
        self.lines: List[str] = []
        self.proc = popen(args, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, bufsize=1)
        self._reader = threading.Thread(target=self._read, daemon=True)
        self._reader.start()

    def _read(self) -> None:
        for line in self.proc.stdout:
            self.lines.append(line.rstrip("\n"))

    def wait(self, timeout_s: float) -> None:
        self.proc.wait(timeout=timeout_s)
        self._reader.join(timeout=2)

    def stop(self) -> None:
        if self.proc.poll() is None:
            self.proc.terminate()
            try:
                self.proc.wait(timeout=5)
            except subprocess.TimeoutExpired:
                self.proc.kill()
        self._reader.join(timeout=2)


class IperfRunner:
    SLACK_S = 2
    def __init__(self, board: BoardConsole, iperf: str, pc_ip: str, board_ip: str, time_s: int = 30,
                 udp_mbps: int = 50, port: int = 5001, popen: Optional[Callable] = None,
                 sleep: Optional[Callable[[float], None]] = None):
        self.board, self.iperf, self.pc_ip, self.board_ip = board, iperf, pc_ip, board_ip
        self.time_s, self.udp_mbps, self.port = time_s, udp_mbps, port
        self._popen = popen or subprocess.Popen
        self._sleep = sleep or time.sleep

    def run(self, test: str) -> WifiResult:
        if test not in TESTS:
            raise IperfError(f"unknown test {test}")
        return getattr(self, test)()

    # board -> PC ---------------------------------------------------------------------------------

    def _stop_board_iperf(self) -> None:
        """After a failed test: make sure the board's iperf is not left running for the next one."""
        try:
            self.board.send("iperf -a")
            # A TCP server stops within 1 s; a UDP server only at its 30 s receive timeout.
            self.board.wait_for([RE_IPERF_EXIT], 35)
        except Exception:  # noqa: BLE001 - best effort while already handling an error
            pass

    def _board_client(self, udp: bool) -> WifiResult:
        name = "udp_tx" if udp else "tcp_tx"
        seen: List[str] = []
        server = _Proc([self.iperf, "-s", "-p", str(self.port), "-i", "1", "-y", "C"] + (["-u"] if udp else []),
                       self._popen)
        try:
            self._sleep(1.0)
            self.board.send(f"iperf -c {self.pc_ip} -p {self.port} -t {self.time_s} -i 1"
                            + (f" -u -b {self.udp_mbps}" if udp else ""))
            idx, _, _ = self.board.wait_for([RE_IPERF_EXIT, RE_IPERF_RUNNING], self.time_s + 30, seen)
            if idx == 1:
                raise IperfError("the board's iperf is still running (iperf -a stops it)")
            self._sleep(1.5)
        except BoardError:
            self._stop_board_iperf()
            raise
        finally:
            server.stop()
        got = summarize_csv(server.lines)
        board = parse_board_report(seen, self.time_s)
        if got is None:
            raise IperfError(f"{name}: the PC received nothing (firewall on the PC? board and PC on one network?)")
        return WifiResult(name, got.mbps, self.time_s, got.loss_pct, board.nbytes if board else None,
                          got.nbytes, board.mbps if board else None)

    def tcp_tx(self) -> WifiResult:
        return self._board_client(udp=False)

    def udp_tx(self) -> WifiResult:
        return self._board_client(udp=True)

    # PC -> board ---------------------------------------------------------------------------------

    def _board_server(self, udp: bool) -> WifiResult:
        """The board's server times from its first packet; SLACK_S more lets the client's last second in.
        Its whole-run line then covers time_s + SLACK_S, and the rate is its bytes over the client's time."""
        name = "udp_rx" if udp else "tcp_rx"
        board_time = self.time_s + self.SLACK_S
        seen: List[str] = []
        client: Optional[_Proc] = None
        try:
            self.board.send(f"iperf -s -p {self.port} -t {board_time} -i 1" + (" -u" if udp else ""))
            self.board.wait_for([RE_SERVER_LISTEN], 10, seen)
            self._sleep(0.5)
            args = [self.iperf, "-c", self.board_ip, "-p", str(self.port), "-t", str(self.time_s), "-i", "1",
                    "-y", "C"]
            if udp:
                args += ["-u", "-b", f"{self.udp_mbps}M", "-l", "1470"]
            client = _Proc(args, self._popen)
            try:
                client.wait(self.time_s + 30)
            except subprocess.TimeoutExpired as exc:
                raise IperfError(f"{name}: the PC iperf client did not finish") from exc
            self.board.wait_for([RE_IPERF_EXIT], board_time + 15, seen)
        except (BoardError, IperfError):
            self._stop_board_iperf()
            raise
        finally:
            if client is not None:
                client.stop()
        sent = summarize_csv(client.lines)
        got = parse_board_report(seen, board_time)
        received = Transfer(got.nbytes, float(self.time_s)) if got else None
        if sent is None:
            raise IperfError(f"{name}: the PC iperf client reported nothing: " + " | ".join(client.lines[-3:]))
        if not udp:
            return WifiResult(name, sent.mbps, self.time_s, None, sent.nbytes, received.nbytes if received else None,
                              received.mbps if received else None)
        if received is None:
            raise IperfError("udp_rx: the board reported nothing")
        loss = max(0.0, 100.0 * (1.0 - received.nbytes / sent.nbytes)) if sent.nbytes else None
        return WifiResult(name, received.mbps, self.time_s, loss, sent.nbytes, received.nbytes, received.mbps,
                          note=f"offered {self.udp_mbps} Mbit/s")

    def tcp_rx(self) -> WifiResult:
        return self._board_server(udp=False)

    def udp_rx(self) -> WifiResult:
        return self._board_server(udp=True)
