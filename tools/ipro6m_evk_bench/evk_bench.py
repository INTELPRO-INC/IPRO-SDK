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

"""IPRO6M EVK bench tool: Wi-Fi throughput and power states, with the bench firmware on the board.

  python3 evk_bench.py ports
  python3 evk_bench.py info  --port <console>
  python3 evk_bench.py wifi  --port <console> --ssid <ssid> [--password <pw>]
  python3 evk_bench.py power --port <console> --meter ppk2 --ppk2-port <ppk2> --ssid <ssid> [--password <pw>]

The password can also come from the environment variable IPRO_WIFI_PASSWORD. Results go to
results/<date_time>/ (Markdown, CSV, JSON and the board's console log). See README.md.
"""
from __future__ import annotations

import argparse
import datetime
import os
import subprocess
import sys
from typing import Dict, List, Optional

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)

from bench_board import BoardConsole, BoardError, BoardInfo  # noqa: E402
from bench_iperf import TESTS, IperfError, IperfRunner, find_iperf, local_ip_towards  # noqa: E402
from bench_power import (DEFAULT_STATES, ManualMeter, NoMeter, PowerRun, Ppk2Meter, check_states,  # noqa: E402
                         needs_ssid)
from bench_report import (fmt_current, power_markdown, power_rows, wifi_markdown, wifi_rows,  # noqa: E402
                          write_all, write_trace)

TOOL_VERSION = "1.0.0"


def list_ports() -> int:
    from serial.tools import list_ports as lp

    ports = sorted(lp.comports(), key=lambda p: p.device)
    if not ports:
        print("no serial ports found")
    for p in ports:
        print(f"{p.device:32s} {p.description or ''} {('SN ' + p.serial_number) if p.serial_number else ''}")
    return 0


def out_dir(args) -> str:
    if args.out:
        return args.out
    return os.path.join("results", datetime.datetime.now().strftime("%Y%m%d_%H%M%S"))


def read_wifi_file(path: str) -> tuple:
    """Line 1 = SSID, line 2 = password (missing or empty = open network). '#' lines are comments."""
    with open(path, encoding="utf-8") as f:
        lines = [ln.rstrip("\r\n") for ln in f if not ln.startswith("#")]
    lines = [ln for ln in lines if ln.strip()] if lines else []
    if not lines:
        raise ValueError(f"{path}: no SSID on the first line")
    return lines[0].strip(), (lines[1] if len(lines) > 1 else "")


def apply_wifi_file(args) -> None:
    if getattr(args, "wifi_file", None):
        ssid, pw = read_wifi_file(args.wifi_file)
        args.ssid = args.ssid or ssid
        if args.password is None:
            args.password = pw


def password(args) -> Optional[str]:
    return args.password if args.password is not None else os.environ.get("IPRO_WIFI_PASSWORD")


def open_board(args, folder: Optional[str]) -> BoardConsole:
    log = os.path.join(folder, "console.log") if folder else None
    if folder:
        os.makedirs(folder, exist_ok=True)
    echo = (lambda line: print(f"    | {line}")) if args.verbose else None
    return BoardConsole.open(args.port, log_path=log, echo=echo)


def board_meta(info: BoardInfo) -> Dict[str, str]:
    meta = {
        "date": datetime.datetime.now().strftime("%Y-%m-%d %H:%M"),
        "tool": f"evk_bench.py {TOOL_VERSION}",
        "firmware": f"IPRO6M EVK bench firmware {info.firmware}",
        "board": f"{info.chip}, {info.package}, flash {info.flash}, MAC {info.mac}",
    }
    if info.link.up:
        meta["wifi"] = (f"{info.link.ssid}, channel {info.link.channel}, RSSI {info.link.rssi_dbm} dBm, "
                        f"board IP {info.link.ip}")
    return meta


def ensure_link(board: BoardConsole, args, info: BoardInfo) -> BoardInfo:
    if info.link.up and (not args.ssid or info.link.ssid == args.ssid):
        return info
    if not args.ssid:
        raise BoardError("the board is not on a network: pass --ssid (and --password)")
    print(f"joining {args.ssid} ...")
    board.join(args.ssid, password(args))
    return board.info()


def cmd_info(args) -> int:
    board = open_board(args, None)
    try:
        info = board.info()
    finally:
        board.close()
    for k, v in board_meta(info).items():
        print(f"{k:9s} {v}")
    if not info.link.up:
        print("wifi      not connected" if info.wifi_ready else "wifi      starting")
    return 0


def cmd_join(args) -> int:
    board = open_board(args, None)
    try:
        board.wait_wifi_ready()
        link = board.join(args.ssid, password(args))
    finally:
        board.close()
    print(f"joined {link.ssid}: channel {link.channel}, RSSI {link.rssi_dbm} dBm, IP {link.ip}, gateway {link.gateway}")
    return 0


def cmd_wifi(args) -> int:
    tests = [t.strip() for t in args.tests.split(",") if t.strip()]
    bad = [t for t in tests if t not in TESTS]
    if bad:
        print(f"unknown test(s): {', '.join(bad)} (known: {', '.join(TESTS)})")
        return 2
    iperf = find_iperf(args.iperf)
    version = subprocess.run([iperf, "-v"], capture_output=True, text=True, timeout=10)
    folder = out_dir(args)
    board = open_board(args, folder)
    results: List = []
    meta: Dict[str, str] = {}
    try:
        board.wait_wifi_ready()
        info = ensure_link(board, args, board.info())
        pc_ip = args.pc_ip or local_ip_towards(info.link.ip)
        meta = board_meta(info)
        meta.update({"pc": f"{pc_ip}, {(version.stdout or version.stderr).strip()}",
                     "test": f"{args.time} s per test, UDP offered {args.udp_rate} Mbit/s"})
        print(f"board {info.link.ip} on {info.link.ssid} (channel {info.link.channel}, "
              f"RSSI {info.link.rssi_dbm} dBm), PC {pc_ip}")
        runner = IperfRunner(board, iperf, pc_ip, info.link.ip, time_s=args.time, udp_mbps=args.udp_rate)
        for test in tests:
            print(f"- {test} ({args.time} s) ...")
            res = runner.run(test)
            loss = f", loss {res.loss_pct:.2f} %" if res.loss_pct is not None else ""
            print(f"  {res.mbps:.2f} Mbit/s{loss}")
            results.append(res)
    finally:
        board.close()
        if results:  # also the tests that finished before an error or Ctrl+C
            for path in write_all(folder, "wifi", wifi_markdown(results, meta), wifi_rows(results), meta):
                print(f"wrote {path}")
    return 0


def make_meter(args):
    if args.meter == "ppk2":
        if not args.ppk2_port:
            raise ValueError("--meter ppk2 needs --ppk2-port (see: evk_bench.py ports)")
        return Ppk2Meter(args.ppk2_port)
    if args.meter == "manual":
        return ManualMeter()
    return NoMeter()


def cmd_power(args) -> int:
    states = check_states([s.strip() for s in args.states.split(",") if s.strip()])
    meter = make_meter(args)
    folder = out_dir(args)
    board = open_board(args, folder)
    results: List = []
    meta: Dict[str, str] = {}
    try:
        board.wait_wifi_ready()
        info = board.info()
        if needs_ssid(states, info.link.up) and not args.ssid:
            raise ValueError("these states include connected ones (rx, ps, dtim<n>) after the board leaves the "
                             "network: pass --ssid / --wifi-file")
        meta = board_meta(info)
        meta.update({"meter": args.meter, "hold": f"{args.seconds} s per state, average without the first "
                                                  f"{args.settle:g} s and the last {args.guard:g} s"})

        def join():
            return board.join(args.ssid, password(args))

        run = PowerRun(board, meter, seconds=args.seconds, settle_s=args.settle, guard_s=args.guard,
                       join=join if args.ssid else None, linked=info.link.up,
                       on_trace=lambda state, trace: write_trace(folder, state, trace))
        if args.meter == "manual":
            print("read the average on your meter during each hold; the tool asks for it when the hold ends")
        meter.begin()
        try:
            for state in states:
                res = run.run_state(state)
                avg = fmt_current(res.stats.avg_ua) if res.stats else "-"
                print(f"  {'ok' if res.ok else 'FAIL'}  average {avg}  {res.detail}")
                results.append(res)
        finally:
            meter.end()
    finally:
        board.close()
        if results:  # also what was measured before an error or Ctrl+C
            for path in write_all(folder, "power", power_markdown(results, meta), power_rows(results), meta):
                print(f"wrote {path}")
    return 0 if results and all(r.ok for r in results) else 1


def build_parser() -> argparse.ArgumentParser:
    p = argparse.ArgumentParser(description="IPRO6M EVK Wi-Fi throughput and power measurement")
    p.add_argument("--version", action="version", version=TOOL_VERSION)
    sub = p.add_subparsers(dest="cmd", required=True)
    sub.add_parser("ports", help="list the serial ports")

    def common(sp, network=False):
        sp.add_argument("--port", required=True, help="the board's console (the probe's UART port)")
        sp.add_argument("--verbose", action="store_true", help="also print every line the board prints")
        if network:
            sp.add_argument("--ssid", help="2.4 GHz network for the board")
            sp.add_argument("--password", help="its password (or set IPRO_WIFI_PASSWORD)")
            sp.add_argument("--wifi-file", help="text file: SSID on line 1, password on line 2")
        return sp

    common(sub.add_parser("info", help="what the board runs and its Wi-Fi link"))
    common(sub.add_parser("join", help="join a network"), network=True)
    sp = common(sub.add_parser("wifi", help="TCP / UDP throughput with iperf 2"), network=True)
    sp.add_argument("--tests", default=",".join(TESTS), help="comma list of " + ", ".join(TESTS))
    sp.add_argument("--time", type=int, default=30, help="seconds per test (default 30)")
    sp.add_argument("--udp-rate", type=int, default=50, help="UDP rate offered, Mbit/s (default 50)")
    sp.add_argument("--iperf", help="path of the PC's iperf 2 program")
    sp.add_argument("--pc-ip", help="this PC's address the board should send to (default: found)")
    sp.add_argument("--out", help="result folder (default results/<date_time>)")
    sp = common(sub.add_parser("power", help="hold each power state and measure it"), network=True)
    sp.add_argument("--meter", choices=("ppk2", "manual", "none"), default="manual")
    sp.add_argument("--ppk2-port", help="the PPK2's serial port")
    sp.add_argument("--states", default=",".join(DEFAULT_STATES), help="comma list (default %(default)s)")
    sp.add_argument("--seconds", type=int, default=30, help="hold per state (default 30)")
    sp.add_argument("--settle", type=float, default=3.0, help="seconds left out at the start (default 3)")
    sp.add_argument("--guard", type=float, default=1.0, help="seconds left out at the end (default 1)")
    sp.add_argument("--out", help="result folder (default results/<date_time>)")
    return p


def main(argv: Optional[List[str]] = None) -> int:
    args = build_parser().parse_args(argv)
    try:
        apply_wifi_file(args)
    except (OSError, ValueError) as exc:
        print(f"error: {exc}")
        return 2
    if args.cmd == "join" and not args.ssid:
        print("join needs --ssid")
        return 2
    try:
        if args.cmd == "ports":
            return list_ports()
        return {"info": cmd_info, "join": cmd_join, "wifi": cmd_wifi, "power": cmd_power}[args.cmd](args)
    except (BoardError, IperfError, ValueError, RuntimeError) as exc:
        print(f"error: {exc}")
        return 1
    except KeyboardInterrupt:
        print("stopped")
        return 1


if __name__ == "__main__":
    sys.exit(main())
