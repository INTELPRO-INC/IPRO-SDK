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

"""Result tables: Markdown for people, CSV for spreadsheets, JSON for scripts."""
from __future__ import annotations

import csv
import json
import os
from dataclasses import asdict
from typing import Dict, List, Optional, Sequence

from bench_iperf import WifiResult
from bench_power import PowerResult, describe

WIFI_TITLES = {
    "tcp_tx": ("TCP", "board -> PC"),
    "tcp_rx": ("TCP", "PC -> board"),
    "udp_tx": ("UDP", "board -> PC"),
    "udp_rx": ("UDP", "PC -> board"),
}


def _fmt(value: Optional[float], digits: int = 1) -> str:
    return "-" if value is None else f"{value:.{digits}f}"


def fmt_current(ua: Optional[float]) -> str:
    """85.3 uA, 1.25 mA, 32.1 mA: three significant figures."""
    if ua is None:
        return "-"
    if abs(ua) >= 1000:
        ma = ua / 1000
        return f"{ma:.2f} mA" if ma < 10 else f"{ma:.1f} mA"
    return f"{ua:.1f} uA" if ua < 100 else f"{ua:.0f} uA"


def header_lines(meta: Dict[str, str]) -> List[str]:
    return [f"- {k}: {v}" for k, v in meta.items()]


def wifi_markdown(results: Sequence[WifiResult], meta: Dict[str, str]) -> str:
    lines = ["# IPRO6M EVK Wi-Fi throughput", ""] + header_lines(meta) + ["",
             "| Test | Protocol | Direction | Throughput (Mbit/s) | UDP loss (%) | Board's own figure (Mbit/s) | Note |",
             "|---|---|---|---:|---:|---:|---|"]
    for r in results:
        proto, direction = WIFI_TITLES.get(r.test, ("?", "?"))
        lines.append(f"| {r.test} | {proto} | {direction} | {r.mbps:.2f} | {_fmt(r.loss_pct, 2)} | "
                     f"{_fmt(r.board_mbps, 2)} | {r.note} |")
    return "\n".join(lines) + "\n"


def power_markdown(results: Sequence[PowerResult], meta: Dict[str, str]) -> str:
    lines = ["# IPRO6M EVK power (VDD_SOC at JP_IDD, 3.3 V)", ""] + header_lines(meta) + ["",
             "| State | What runs | Hold (s) | Average | Min | Max | Board | Note |",
             "|---|---|---:|---:|---:|---:|---|---|"]
    for r in results:
        s = r.stats
        lines.append(f"| {r.state} | {describe(r.state)} | {r.seconds} | {fmt_current(s.avg_ua if s else None)} | "
                     f"{fmt_current(s.min_ua if s and s.samples else None)} | "
                     f"{fmt_current(s.max_ua if s and s.samples else None)} | {'ok' if r.ok else 'fail'} | "
                     f"{r.detail} |")
    return "\n".join(lines) + "\n"


def write_all(out_dir: str, name: str, markdown: str, rows: List[dict], meta: Dict[str, str]) -> List[str]:
    os.makedirs(out_dir, exist_ok=True)
    paths = []
    md = os.path.join(out_dir, f"{name}.md")
    with open(md, "w", encoding="utf-8") as f:
        f.write(markdown)
    paths.append(md)
    if rows:
        path = os.path.join(out_dir, f"{name}.csv")
        with open(path, "w", newline="", encoding="utf-8") as f:
            writer = csv.DictWriter(f, fieldnames=list(rows[0].keys()))
            writer.writeheader()
            writer.writerows(rows)
        paths.append(path)
    path = os.path.join(out_dir, f"{name}.json")
    with open(path, "w", encoding="utf-8") as f:
        json.dump({"meta": meta, "results": rows}, f, indent=2)
    paths.append(path)
    return paths


def wifi_rows(results: Sequence[WifiResult]) -> List[dict]:
    return [asdict(r) for r in results]


def power_rows(results: Sequence[PowerResult]) -> List[dict]:
    rows = []
    for r in results:
        s = r.stats
        rows.append({
            "state": r.state, "description": describe(r.state), "seconds": r.seconds, "ok": r.ok,
            "avg_ua": None if s is None else round(s.avg_ua, 3),
            "min_ua": None if s is None or not s.samples else round(s.min_ua, 3),
            "max_ua": None if s is None or not s.samples else round(s.max_ua, 3),
            "samples": None if s is None else s.samples,
            "window_s": None if s is None else round(s.window_s, 3),
            "meter": r.meter, "detail": r.detail,
        })
    return rows


def write_trace(out_dir: str, state: str, trace: Sequence[tuple]) -> Optional[str]:
    if not trace:
        return None
    os.makedirs(out_dir, exist_ok=True)
    path = os.path.join(out_dir, f"trace_{state}.csv")
    with open(path, "w", newline="", encoding="utf-8") as f:
        writer = csv.writer(f)
        writer.writerow(["t_s", "current_ua"])
        writer.writerows((f"{t:.3f}", f"{ua:.2f}") for t, ua in trace)
    return path
