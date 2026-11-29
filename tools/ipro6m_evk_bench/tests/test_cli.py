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

"""End-to-end runs of evk_bench.py main() against the fake board: python3 -m pytest tests"""
from __future__ import annotations

import json
import os
import sys

import pytest

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.dirname(HERE))
sys.path.insert(0, HERE)

import evk_bench  # noqa: E402
from bench_board import BoardConsole  # noqa: E402
from fakes import FakeClock, FakeProc, FakeSerial, board_handlers  # noqa: E402
from test_bench import BOARD_REPORT, TCP_SERVER  # noqa: E402


@pytest.fixture
def fake_board(monkeypatch):
    linked = [False]
    handlers = board_handlers(linked=linked)
    handlers["iperf -c"] = lambda c: BOARD_REPORT + ["iperf exit"]
    handlers["iperf -s"] = lambda c: ["Server listening on TCP port 5001"] + BOARD_REPORT + ["iperf exit"]
    serials = []

    def open_(device, log_path=None, echo=None):
        serial = FakeSerial(handlers)
        serials.append(serial)
        return BoardConsole(serial, log_path=log_path, clock=FakeClock(), echo=echo)

    monkeypatch.setattr(BoardConsole, "open", staticmethod(open_))
    return serials, linked


def test_info(fake_board, capsys):
    assert evk_bench.main(["info", "--port", "x"]) == 0
    out = capsys.readouterr().out
    assert "bench firmware 1.0.0" in out and "IPRO6M, QFN56" in out and "not connected" in out


def test_join_needs_ssid(fake_board, capsys):
    assert evk_bench.main(["join", "--port", "x"]) == 2


def test_join(fake_board, capsys, monkeypatch):
    monkeypatch.setenv("IPRO_WIFI_PASSWORD", "envpass")
    assert evk_bench.main(["join", "--port", "x", "--ssid", "HomeAP"]) == 0
    serials, _ = fake_board
    assert serials[0].written[-1] == "bench join HomeAP envpass"
    assert "joined HomeAP: channel 6" in capsys.readouterr().out


def test_power_with_no_meter_writes_the_tables(fake_board, tmp_path, capsys):
    out = tmp_path / "res"
    rc = evk_bench.main(["power", "--port", "x", "--meter", "none", "--ssid", "HomeAP", "--password", "pw",
                         "--states", "idle,dtim10,hbn", "--seconds", "10", "--out", str(out)])
    assert rc == 0
    data = json.loads((out / "power.json").read_text())
    assert [r["state"] for r in data["results"]] == ["idle", "dtim10", "hbn"]
    assert data["results"][1]["detail"] == "pds_wakes 29 parks 2"
    assert "pw" not in (out / "console.log").read_text().split("bench join")[1].split("\n")[0]


def test_power_rejects_unknown_state(fake_board, capsys):
    assert evk_bench.main(["power", "--port", "x", "--states", "deep"]) == 1
    assert "unknown state" in capsys.readouterr().out


def test_power_ppk2_needs_its_port(fake_board, capsys):
    assert evk_bench.main(["power", "--port", "x", "--meter", "ppk2"]) == 1
    assert "--ppk2-port" in capsys.readouterr().out


def test_wifi_tcp(fake_board, tmp_path, monkeypatch, capsys):
    serials, linked = fake_board
    linked[0] = True

    class Version:
        stdout, stderr = "", "iperf version 2.2.1 (4 Nov 2024) pthreads"

    monkeypatch.setattr(evk_bench, "find_iperf", lambda path: "iperf")
    monkeypatch.setattr(evk_bench.subprocess, "run", lambda *a, **k: Version())
    monkeypatch.setattr(evk_bench, "local_ip_towards", lambda ip: "192.168.68.10")
    import bench_iperf

    monkeypatch.setattr(bench_iperf.subprocess, "Popen", lambda args, **kw: FakeProc(TCP_SERVER))
    monkeypatch.setattr(bench_iperf.time, "sleep", lambda s: None)  # resolved when the runner is made
    out = tmp_path / "w"
    rc = evk_bench.main(["wifi", "--port", "x", "--tests", "tcp_tx,tcp_rx", "--time", "2", "--out", str(out)])
    assert rc == 0
    md = (out / "wifi.md").read_text()
    assert "| tcp_tx | TCP | board -> PC |" in md and "| tcp_rx | TCP | PC -> board |" in md
    assert "iperf version 2.2.1" in md and "HomeAP, channel 6" in md


def test_wifi_unknown_test(fake_board, monkeypatch):
    monkeypatch.setattr(evk_bench, "find_iperf", lambda path: "iperf")
    assert evk_bench.main(["wifi", "--port", "x", "--tests", "tcp_both"]) == 2


def test_wifi_without_network(fake_board, monkeypatch, capsys, tmp_path):
    class Version:
        stdout, stderr = "iperf version 2.2.1", ""

    monkeypatch.setattr(evk_bench, "find_iperf", lambda path: "iperf")
    monkeypatch.setattr(evk_bench.subprocess, "run", lambda *a, **k: Version())
    assert evk_bench.main(["wifi", "--port", "x", "--out", str(tmp_path / "w")]) == 1
    assert "--ssid" in capsys.readouterr().out


def test_wifi_file(fake_board, tmp_path):
    f = tmp_path / "wifi.txt"
    f.write_text("# comment\nMy AP\npass word\n")
    assert evk_bench.main(["join", "--port", "x", "--wifi-file", str(f)]) == 0
    serials, _ = fake_board
    assert serials[0].written[-1] == 'bench join "My AP" "pass word"'


def test_wifi_file_missing(fake_board, tmp_path, capsys):
    assert evk_bench.main(["join", "--port", "x", "--wifi-file", str(tmp_path / "nope.txt")]) == 2


def test_power_refuses_connected_states_without_ssid_up_front(fake_board, capsys):
    assert evk_bench.main(["power", "--port", "x", "--meter", "none", "--states", "idle,rx"]) == 1
    serials, _ = fake_board
    assert not any(w.startswith("bench pwr") for w in serials[0].written)
    assert "--ssid" in capsys.readouterr().out
