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

"""Power states of the bench firmware, measured with a PPK2, read off any meter, or only timed.

Wiring (all meters): R_IDD removed, the meter in series at JP_IDD (pin 1 = 3V3, pin 2 = VDD_SOC).
For the Nordic PPK2: ampere-meter mode, VIN to JP_IDD pin 1, VOUT to pin 2, GND to the board GND.
The average of each state skips the first `settle` and the last `guard` seconds of the hold.
"""
from __future__ import annotations

import threading
import time
from dataclasses import dataclass
from typing import Callable, List, Optional, Sequence, Tuple

from bench_board import BoardConsole, BoardError, LinkInfo

DEFAULT_STATES = ("idle", "cpu", "pds", "rx", "ps", "dtim1", "dtim3", "dtim10", "hbn")
LINK_STATES = ("rx", "ps") + tuple(f"dtim{n}" for n in range(1, 11))
ALL_STATES = ("idle", "cpu", "pds", "hbn") + LINK_STATES
PPK2_RATE_HZ = 100_000

DESCRIPTIONS = {
    "idle": "Wi-Fi not connected, CPU idle",
    "cpu": "Wi-Fi not connected, CPU busy at 240 MHz",
    "pds": "Wi-Fi not connected, PDS sleep, then restart",
    "rx": "connected, power save off (receiver on)",
    "ps": "connected, Wi-Fi power save, no PDS",
    "hbn": "hibernate",
}


def describe(state: str) -> str:
    if state.startswith("dtim"):
        return f"connected, DTIM standby, wakes every {state[4:]} beacon(s)"
    return DESCRIPTIONS.get(state, state)


def needs_link(state: str) -> bool:
    return state in LINK_STATES


def needs_ssid(states: Sequence[str], linked: bool) -> bool:
    """True if some connected state comes while the board is (or will be) off the network."""
    for state in states:
        if needs_link(state) and not linked:
            return True
        linked = linked if needs_link(state) else False
    return False


def check_states(states: Sequence[str]) -> List[str]:
    bad = [s for s in states if s not in ALL_STATES]
    if bad:
        raise ValueError(f"unknown state(s): {', '.join(bad)} (known: {', '.join(ALL_STATES)})")
    return list(states)


@dataclass(frozen=True)
class Stats:
    avg_ua: float
    min_ua: float
    max_ua: float
    samples: int
    window_s: float


@dataclass(frozen=True)
class PowerResult:
    state: str
    seconds: int
    ok: bool
    stats: Optional[Stats]
    detail: str
    meter: str


class Bins:
    """PPK2 samples folded into 1 ms bins as they arrive: (time of the bin's last sample, mean, min, max).
    Keeps 1/100 of the data (an hour is 3.6 M bins), and the average over whole bins is exact."""

    PER_BIN = PPK2_RATE_HZ // 1000

    def __init__(self) -> None:
        self.t: List[float] = []
        self.mean: List[float] = []
        self.lo: List[float] = []
        self.hi: List[float] = []
        self._acc, self._n = 0.0, 0
        self._lo, self._hi = float("inf"), float("-inf")

    def add(self, t_arrival: float, samples: Sequence[float], rate_hz: float = PPK2_RATE_HZ) -> None:
        """A chunk of samples (uA); the last one was taken at t_arrival."""
        count = len(samples)
        for i, ua in enumerate(samples):
            self._acc += ua
            self._n += 1
            self._lo = min(self._lo, ua)
            self._hi = max(self._hi, ua)
            if self._n == self.PER_BIN:
                self.t.append(t_arrival - (count - 1 - i) / rate_hz)
                self.mean.append(self._acc / self.PER_BIN)
                self.lo.append(self._lo)
                self.hi.append(self._hi)
                self._acc, self._n = 0.0, 0
                self._lo, self._hi = float("inf"), float("-inf")

    def stats(self, t0: float, t1: float) -> Optional[Stats]:
        """Statistics of the bins that end between t0 and t1."""
        idx = [i for i, t in enumerate(self.t) if t0 <= t <= t1]
        if not idx:
            return None
        return Stats(sum(self.mean[i] for i in idx) / len(idx), min(self.lo[i] for i in idx),
                     max(self.hi[i] for i in idx), len(idx) * self.PER_BIN, t1 - t0)

    def trace(self) -> List[Tuple[float, float]]:
        """(seconds from the first bin, mean uA) per 1 ms."""
        if not self.t:
            return []
        t_first = self.t[0]
        return [(t - t_first, m) for t, m in zip(self.t, self.mean)]


def parse_current(text: str) -> Optional[float]:
    """'123', '123 uA', '0.5 mA', '12 µA' -> uA. Blank -> None."""
    text = text.strip().lower().replace("µ", "u")
    if not text:
        return None
    scale = 1.0
    for suffix, factor in (("ma", 1000.0), ("ua", 1.0), ("a", 1e6)):
        if text.endswith(suffix):
            text, scale = text[: -len(suffix)].strip(), factor
            break
    return float(text) * scale


class NoMeter:
    name = "none"

    def begin(self) -> None:
        pass

    def start(self, t: float) -> None:
        pass

    def stop(self, state: str, t0: float, t1: float) -> Optional[Stats]:
        return None

    def abort(self) -> None:
        """The state failed: drop the capture without asking or computing anything."""

    def end(self) -> None:
        pass


class ManualMeter(NoMeter):
    """Any meter with averaging: the tool holds each state, you type the average you read."""

    name = "manual"

    def __init__(self, ask: Callable[[str], str] = input):
        self._ask = ask

    def stop(self, state: str, t0: float, t1: float) -> Optional[Stats]:
        while True:
            text = self._ask(f"  average current of {state} (e.g. 85 uA or 32.1 mA, blank = skip): ")
            try:
                ua = parse_current(text)
            except ValueError:
                print("  not a number, try again")
                continue
            return None if ua is None else Stats(ua, ua, ua, 0, t1 - t0)


class Ppk2Meter(NoMeter):
    """Nordic PPK2 in ampere-meter mode through the ppk2-api package (pip install ppk2-api)."""

    name = "ppk2"

    def __init__(self, port: str, api_factory: Optional[Callable] = None, clock: Callable[[], float] = time.monotonic):
        self._port, self._factory, self._clock = port, api_factory, clock
        self._ppk = None
        self._bins = Bins()
        self._running = threading.Event()
        self._thread: Optional[threading.Thread] = None

    def begin(self) -> None:
        factory = self._factory
        if factory is None:
            try:
                from ppk2_api.ppk2_api import PPK2_API  # type: ignore
            except ImportError as exc:
                raise RuntimeError("the PPK2 needs the ppk2-api package: pip install ppk2-api") from exc
            factory = PPK2_API
        self._ppk = factory(self._port)
        self._ppk.get_modifiers()
        self._ppk.use_ampere_meter()

    def _read(self) -> None:
        while self._running.is_set():
            data = self._ppk.get_data()
            if data:
                samples = self._ppk.get_samples(data)
                if isinstance(samples, tuple):  # ppk2-api >= 0.9 returns (samples, digital)
                    samples = samples[0]
                if samples:
                    self._bins.add(self._clock(), samples)
            else:
                time.sleep(0.005)

    def start(self, t: float) -> None:
        self._bins = Bins()
        self._ppk.start_measuring()
        self._running.set()
        self._thread = threading.Thread(target=self._read, daemon=True)
        self._thread.start()

    def _halt(self) -> None:
        if self._running.is_set():
            self._running.clear()
            if self._thread:
                self._thread.join(timeout=2)
            self._ppk.stop_measuring()

    def stop(self, state: str, t0: float, t1: float) -> Optional[Stats]:
        self._halt()
        return self._bins.stats(t0, t1)

    def abort(self) -> None:
        self._halt()

    def end(self) -> None:
        """Also after an error in the middle of a hold: stop the reader and release the PPK2."""
        if self._ppk is None:
            return
        self._halt()
        close = getattr(getattr(self._ppk, "ser", None), "close", None)
        if close:
            close()
        self._ppk = None

    def trace_ms(self) -> List[Tuple[float, float]]:
        """The last capture as 1 ms averages: (seconds from the first bin, uA)."""
        return self._bins.trace()


class PowerRun:
    """Hold each state on the board while the meter measures it."""

    def __init__(self, board: BoardConsole, meter, seconds: int = 30, settle_s: float = 3.0, guard_s: float = 1.0,
                 join: Optional[Callable[[], LinkInfo]] = None, say: Callable[[str], None] = print,
                 on_trace: Optional[Callable[[str, list], None]] = None, linked: bool = False):
        if seconds <= settle_s + guard_s:
            raise ValueError(f"--seconds must be more than settle + guard ({settle_s + guard_s:.0f} s)")
        self.board, self.meter, self.seconds = board, meter, seconds
        self.settle_s, self.guard_s = settle_s, guard_s
        self._join, self._say, self._on_trace = join, say, on_trace
        self._linked = linked

    def _ensure_link(self, state: str) -> None:
        if self._linked:
            return
        if self._join is None:
            raise BoardError(f"{state} needs a Wi-Fi link: pass --ssid (and --password)")
        link = self._join()
        self._say(f"  joined {link.ssid}, channel {link.channel}, RSSI {link.rssi_dbm} dBm, IP {link.ip}")
        self._linked = True

    def run_state(self, state: str) -> PowerResult:
        """Hold one state. A board error becomes a failed result, so the states before it are kept."""
        try:
            if needs_link(state):
                self._ensure_link(state)
            self._say(f"- {state}: {describe(state)}, {self.seconds} s")
            res = self.board.pwr(state, self.seconds, on_start=self.meter.start)
        except BoardError as exc:
            self.meter.abort()
            self._linked = False  # not known any more: join again before the next connected state
            return PowerResult(state, self.seconds, False, None, str(exc), self.meter.name)
        if not needs_link(state) or not res.ok or "link lost" in res.detail:
            self._linked = False  # idle, cpu, pds and hbn leave the network; a failed state may have lost it
        stats = self.meter.stop(state, res.t_start + self.settle_s, res.t_end - self.guard_s)
        if self._on_trace and hasattr(self.meter, "trace_ms"):
            self._on_trace(state, self.meter.trace_ms())
        if state in ("hbn", "pds"):  # both end with a restart
            self.board.wait_wifi_ready(30.0)
        return PowerResult(state, self.seconds, res.ok, stats, res.detail, self.meter.name)

    def run(self, states: Sequence[str]) -> List[PowerResult]:
        self.meter.begin()
        try:
            return [self.run_state(s) for s in states]
        finally:
            self.meter.end()
