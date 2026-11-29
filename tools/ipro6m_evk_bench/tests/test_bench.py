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

"""Unit tests of the PC tool (no board, PPK2 or iperf needed): python3 -m pytest tests"""
from __future__ import annotations

import os
import sys

import pytest

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.dirname(HERE))
sys.path.insert(0, HERE)

import bench_iperf as bi  # noqa: E402
import bench_power as bp  # noqa: E402
import bench_report as br  # noqa: E402
from bench_board import BoardConsole, BoardError, parse_info  # noqa: E402
from fakes import FakeClock, FakePpk2Api, FakeProc, FakeSerial, INFO_LINES, LINK_UP, board_handlers  # noqa: E402

# Real iperf 2.2.1 lines (macOS, loopback, 2026-11-28)
TCP_SERVER = [
    "20261128090106,127.0.0.1,62858,127.0.0.1,5801,1,0.0-1.0,13066633072,104533064576",
    "20261128090107,127.0.0.1,62858,127.0.0.1,5801,1,1.0-2.0,13030260736,104242085888",
    "20261128090106,127.0.0.1,62858,127.0.0.1,5801,1,0.0-2.0,26097877056,104387959033",
]
UDP_SERVER = [
    "20261128090118,127.0.0.1,58075,127.0.0.1,5802,1,0.0-1.0,2622480,20979840,0.001,0,1784,0.000,0",
    "20261128090119,127.0.0.1,58075,127.0.0.1,5802,1,1.0-2.0,2621010,20968080,0.001,3,1783,0.168,0",
]
UDP_CLIENT_SUMMARY = "20261128090118,127.0.0.1,58075,127.0.0.1,5802,1,0.0-2.0,5246430,20975337,nan,0,-1,-0.000,0"
BOARD_REPORT = [
    "[ ID] Interval       Transfer     Bandwidth",
    "[ 54]  0.0- 1.0 sec  3.10 MByte  24.80 Mbits/sec",
    "[ 54]  1.0- 2.0 sec  3.00 MByte  24.00 Mbits/sec",
    "[ 54]  0.0- 2.0 sec  6.10 MByte  24.40 Mbits/sec",
]


def make_board(handlers, log=None, lines_per_read=3):
    serial = FakeSerial(handlers, lines_per_read=lines_per_read)
    return BoardConsole(serial, log_path=log, clock=FakeClock()), serial


# --- iperf parsing ------------------------------------------------------------------------------

def test_tcp_whole_run_line_is_used():
    t = bi.summarize_csv(TCP_SERVER)
    assert t.nbytes == 26097877056 and t.seconds == 2.0
    assert t.mbps == pytest.approx(26097877056 * 8 / 2 / 1e6)
    assert t.loss_pct is None


def test_udp_intervals_are_summed_when_no_whole_run_line():
    t = bi.summarize_csv(UDP_SERVER)
    assert t.nbytes == 2622480 + 2621010 and t.seconds == 2.0
    assert t.lost == 3 and t.total == 1784 + 1783
    assert t.loss_pct == pytest.approx(100 * 3 / 3567)


def test_udp_client_summary_without_server_report():
    rec = bi.parse_csv_line(UDP_CLIENT_SUMMARY)
    assert rec.nbytes == 5246430 and rec.total is None
    assert bi.summarize_csv([UDP_CLIENT_SUMMARY]).loss_pct is None


@pytest.mark.parametrize("line", ["", "----", "Server listening on TCP port 5001", "a,b,c,d,e,f,g,h,i"])
def test_non_report_lines_are_ignored(line):
    assert bi.parse_csv_line(line) is None
    assert bi.summarize_csv([line]) is None


def test_board_report_takes_the_whole_run_line():
    t = bi.parse_board_report(BOARD_REPORT, 2)
    assert t.nbytes == 6_100_000 and t.mbps == pytest.approx(24.4)


def test_board_report_adds_up_seconds_when_the_tcp_server_stopped_early():
    # Real tail of a TCP RX run (2026-11-28): the client closed, the server stopped without a 0.0-T line.
    lines = ["[  0] 28.0-29.0 sec  0.22 MByte  1.73 Mbits/sec", "[  0] 29.0-30.0 sec  0.43 MByte  3.47 Mbits/sec",
             "[iperf] tcp server recv error, error code: 128, reason: Socket is not connected", "iperf exit"]
    t = bi.parse_board_report(lines, 32)
    assert t.nbytes == 650_000 and t.seconds == 2.0
    assert bi.parse_board_report(["iperf exit"], 32) is None


def test_find_iperf_refuses_iperf3(monkeypatch):
    monkeypatch.setattr(bi.shutil, "which", lambda name: "/usr/bin/" + name)

    class Out:
        stdout, stderr = "iperf 3.17", ""

    with pytest.raises(bi.IperfError, match="not iperf 2"):
        bi.find_iperf(run=lambda *a, **k: Out())


def test_find_iperf_accepts_iperf2(monkeypatch):
    monkeypatch.setattr(bi.shutil, "which", lambda name: "/opt/" + name)

    class Out:
        stdout, stderr = "", "iperf version 2.2.1 (4 Nov 2024) pthreads"

    assert bi.find_iperf(run=lambda *a, **k: Out()) == "/opt/iperf"


# --- board console ------------------------------------------------------------------------------

def test_info_parses_firmware_chip_and_link():
    board, _ = make_board(board_handlers(linked=[True]))
    info = board.info()
    assert info.firmware == "1.0.0" and info.chip == "IPRO6M" and info.package == "QFN56"
    assert info.link.up and info.link.ssid == "HomeAP" and info.link.channel == 6 and info.link.rssi_dbm == -42
    assert info.link.ip == "192.168.68.80"


def test_info_refuses_other_firmware():
    board, _ = make_board({"bench info": lambda c: ["bench: link down"]})
    with pytest.raises(BoardError, match="bench firmware"):
        board.info()


def test_join_keeps_the_password_out_of_the_log(tmp_path):
    log = tmp_path / "console.log"
    board, serial = make_board(board_handlers(), log=str(log))
    link = board.join("My AP", "s3cret-pass")
    board.close()
    assert link.up and serial.written[-1] == 'bench join "My AP" s3cret-pass'
    text = log.read_text()
    assert "s3cret-pass" not in text and "********" in text


def test_password_split_across_reads_is_still_masked(tmp_path):
    log = tmp_path / "console.log"
    serial = FakeSerial(board_handlers(), split=5)
    board = BoardConsole(serial, log_path=str(log), clock=FakeClock())
    board.join("HomeAP", "s3cret-pass")
    board.close()
    assert "s3cret" not in log.read_text() and "********" in log.read_text()


def test_join_quotes_a_password_with_spaces_and_refuses_double_quotes():
    board, serial = make_board(board_handlers())
    board.join("HomeAP", "two words")
    assert serial.written[-1] == 'bench join HomeAP "two words"'
    with pytest.raises(BoardError, match="double quote"):
        board.join("HomeAP", 'a"b')


def test_two_lines_in_one_read_are_both_seen():
    board, _ = make_board({"x": lambda c: ["bench: pwr pds end 10003 ms ok", "bench: pwr pds pds_wakes 1"]},
                          lines_per_read=5)
    board.send("x")
    board.wait_for([__import__("bench_board").RE_PWR_END], 1.0)
    idx, m, _ = board.wait_for([__import__("bench_board").RE_PWR_DETAIL], 1.0)
    assert m.group(2) == "pds_wakes 1"


def test_join_failure_raises():
    board, _ = make_board({"bench join": lambda c: ["bench: join failed: no IP address in 30 s (...)"]})
    with pytest.raises(BoardError, match="no IP address"):
        board.join("x", None)


def test_pwr_returns_board_time_and_detail():
    board, _ = make_board(board_handlers(linked=[True]))
    starts = []
    res = board.pwr("dtim10", 20, on_start=starts.append)
    assert res.ok and res.board_ms == 20003 and res.detail == "pds_wakes 29 parks 2"
    assert starts == [res.t_start] and res.t_end > res.t_start


def test_pwr_link_error_raises():
    board, _ = make_board(board_handlers(linked=[False]))
    with pytest.raises(BoardError, match="needs a Wi-Fi link"):
        board.pwr("rx", 10)


def test_pwr_hbn_waits_for_the_restart():
    board, _ = make_board(board_handlers())
    res = board.pwr("hbn", 10)
    assert res.ok and res.board_ms is None and res.detail == "woke and restarted"


def test_parse_info_without_link_line():
    info = parse_info(INFO_LINES)
    assert info.mac == "c2:74:15:00:01:20" and not info.link.up


# --- power --------------------------------------------------------------------------------------

def test_bins_average_only_the_window():
    # Two chunks of 1000 samples at 100 kS/s (10 ms each), arriving at t = 1.010 and 1.020.
    b = bp.Bins()
    b.add(1.010, [100.0] * 1000)
    b.add(1.020, [300.0] * 999 + [900.0])
    assert len(b.t) == 20
    s = b.stats(1.010005, 1.030)  # only the second chunk's 10 bins
    assert s.samples == 1000 and s.avg_ua == pytest.approx(300.6) and s.min_ua == 300 and s.max_ua == 900
    s = b.stats(1.0, 1.030)
    assert s.samples == 2000 and s.avg_ua == pytest.approx(200.3) and s.min_ua == 100
    assert b.stats(5.0, 6.0) is None
    tr = b.trace()
    assert tr[0] == (0.0, 100.0) and tr[-1][1] == pytest.approx(306.0)


def test_bins_carry_a_partial_bin_into_the_next_chunk():
    b = bp.Bins()
    b.add(1.0, [10.0] * 150)
    b.add(1.001, [20.0] * 50)
    assert b.mean == [10.0, 15.0]


@pytest.mark.parametrize("text,ua", [("85", 85.0), ("85 uA", 85.0), ("12 µA", 12.0), ("32.1 mA", 32100.0),
                                     ("0.5mA", 500.0), ("", None), ("  ", None)])
def test_parse_current(text, ua):
    assert bp.parse_current(text) == ua


def test_parse_current_rejects_text():
    with pytest.raises(ValueError):
        bp.parse_current("abc")


def test_check_states():
    assert bp.check_states(["idle", "dtim3"]) == ["idle", "dtim3"]
    with pytest.raises(ValueError, match="dtim11"):
        bp.check_states(["dtim11"])
    assert bp.needs_link("dtim10") and bp.needs_link("rx") and not bp.needs_link("pds")


def test_power_run_joins_before_link_states_and_after_unlinked_ones():
    handlers = board_handlers(linked=[False])
    board, serial = make_board(handlers)
    joins = []

    def join():
        joins.append(1)
        return board.join("HomeAP", "pw")

    run = bp.PowerRun(board, bp.NoMeter(), seconds=10, join=join, say=lambda s: None)
    results = run.run(["idle", "rx", "dtim10", "pds", "ps", "hbn"])
    assert [r.state for r in results] == ["idle", "rx", "dtim10", "pds", "ps", "hbn"]
    assert all(r.ok for r in results)
    assert len(joins) == 2  # before rx, and again before ps (pds left the network)
    assert results[2].detail == "pds_wakes 29 parks 2"


def test_power_run_without_ssid_records_a_failed_state():
    board, _ = make_board(board_handlers(linked=[False]))
    run = bp.PowerRun(board, bp.NoMeter(), seconds=10, say=lambda s: None)
    results = run.run(["idle", "rx", "pds"])
    assert [r.ok for r in results] == [True, False, True]
    assert "--ssid" in results[1].detail


def test_power_run_joins_again_after_a_failed_link_state():
    linked = [True]
    handlers = board_handlers(linked=linked)
    original = handlers["bench pwr"]

    def pwr(cmd):
        lines = original(cmd)
        if "dtim3" in cmd:
            linked[0] = False
            lines = [l.replace("ok", "fail").replace("parks 2", "parks 1 link lost") for l in lines]
        return lines

    handlers["bench pwr"] = pwr
    board, serial = make_board(handlers)
    joins = []
    run = bp.PowerRun(board, bp.NoMeter(), seconds=10, say=lambda s: None, linked=True,
                      join=lambda: joins.append(1) or board.join("HomeAP", None))
    results = run.run(["dtim3", "dtim10"])
    assert not results[0].ok and "link lost" in results[0].detail
    assert results[1].ok and joins == [1]


def test_needs_ssid():
    assert bp.needs_ssid(["idle", "rx"], linked=True)
    assert bp.needs_ssid(["rx"], linked=False)
    assert not bp.needs_ssid(["rx", "dtim10", "idle", "pds", "hbn"], linked=True)
    assert not bp.needs_ssid(["idle", "cpu"], linked=False)


def test_manual_meter_is_not_asked_for_a_failed_state():
    board, _ = make_board(board_handlers(linked=[False]))
    asked = []
    meter = bp.ManualMeter(ask=lambda prompt: asked.append(prompt) or "")
    run = bp.PowerRun(board, meter, seconds=10, say=lambda s: None)
    run.run(["rx"])
    assert asked == []


def test_power_run_rejects_a_hold_shorter_than_the_trim():
    board, _ = make_board(board_handlers())
    with pytest.raises(ValueError):
        bp.PowerRun(board, bp.NoMeter(), seconds=4, settle_s=3, guard_s=1)


def test_manual_meter_asks_again_after_bad_input():
    answers = iter(["oops", "92.5 uA"])
    meter = bp.ManualMeter(ask=lambda prompt: next(answers))
    s = meter.stop("dtim10", 0.0, 26.0)
    assert s.avg_ua == 92.5 and s.window_s == 26.0


def test_ppk2_meter_measures_in_ampere_mode():
    api = {}

    class Ser:
        closed = False

        def close(self):
            Ser.closed = True

    def factory(port):
        api["obj"] = FakePpk2Api(port, ua_per_chunk=[500.0, 80.0, 80.0, 80.0])
        api["obj"].ser = Ser()
        return api["obj"]

    clock = FakeClock(step=0.0)
    meter = bp.Ppk2Meter("/dev/ppk2", api_factory=factory, clock=clock)
    meter.begin()
    meter.start(0.0)
    import time as _t
    _t.sleep(0.05)
    stats = meter.stop("idle", clock.t - 1.0, clock.t + 1.0)
    assert api["obj"].calls[:3] == ["get_modifiers", "use_ampere_meter", "start"]
    assert api["obj"].calls[-1] == "stop"
    assert stats is not None and stats.samples >= 1000
    trace = meter.trace_ms()
    assert trace and trace[0][1] == pytest.approx(500.0)
    meter.start(0.0)  # a state that fails half-way: end() must still stop and release the PPK2
    meter.end()
    assert api["obj"].calls[-1] == "stop" and Ser.closed


# --- iperf runner with fake processes -----------------------------------------------------------

def test_iperf_runner_tcp_tx_uses_the_pc_server_figure():
    procs = []

    def popen(args, **kw):
        procs.append(args)
        return FakeProc(TCP_SERVER)

    handlers = {"iperf -c": lambda c: BOARD_REPORT + ["iperf exit"]}
    board, serial = make_board(handlers)
    runner = bi.IperfRunner(board, "iperf", "192.168.68.10", "192.168.68.80", time_s=2, popen=popen,
                            sleep=lambda s: None)
    res = runner.run("tcp_tx")
    assert procs[0][:2] == ["iperf", "-s"] and "-u" not in procs[0]
    assert serial.written[-1] == "iperf -c 192.168.68.10 -p 5001 -t 2 -i 1"
    assert res.mbps == pytest.approx(26097877056 * 8 / 2 / 1e6) and res.board_mbps == pytest.approx(24.4)


def test_iperf_runner_udp_rx_uses_what_the_board_received():
    def popen(args, **kw):
        return FakeProc([
            "20261128090118,192.168.68.10,5,192.168.68.80,5001,1,0.0-2.0,6500000,26000000,nan,0,-1,-0.000,0"])

    # The board's server runs 2 s longer than the client (it times from its first packet).
    board_lines = ["[ 54]  0.0- 1.0 sec  3.10 MByte  24.80 Mbits/sec", "[ 54]  0.0- 4.0 sec  6.10 MByte  12.20 Mbits/sec"]
    handlers = {"iperf -s": lambda c: ["Server listening on UDP port 5001"] + board_lines + ["iperf exit"]}
    board, serial = make_board(handlers)
    runner = bi.IperfRunner(board, "iperf", "192.168.68.10", "192.168.68.80", time_s=2, udp_mbps=26,
                            popen=popen, sleep=lambda s: None)
    res = runner.run("udp_rx")
    assert serial.written[0] == "iperf -s -p 5001 -t 4 -i 1 -u"
    assert res.mbps == pytest.approx(24.4) and res.loss_pct == pytest.approx(100 * (1 - 6.1 / 6.5))


def test_iperf_runner_stops_the_board_after_a_failure():
    handlers = {"iperf -s": lambda c: ["something else"]}
    board, serial = make_board(handlers)
    board.wait_for = lambda *a, **k: (_ for _ in ()).throw(BoardError("no answer"))
    runner = bi.IperfRunner(board, "iperf", "1.1.1.1", "2.2.2.2", time_s=2, popen=lambda a, **k: FakeProc([]),
                            sleep=lambda s: None)
    with pytest.raises(BoardError):
        runner.run("tcp_rx")
    assert serial.written[-1] == "iperf -a"


def test_iperf_runner_reports_nothing_received():
    handlers = {"iperf -c": lambda c: ["iperf exit"]}
    board, _ = make_board(handlers)
    runner = bi.IperfRunner(board, "iperf", "1.1.1.1", "2.2.2.2", time_s=2, popen=lambda a, **k: FakeProc([]),
                            sleep=lambda s: None)
    with pytest.raises(bi.IperfError, match="firewall"):
        runner.run("udp_tx")


# --- report -------------------------------------------------------------------------------------

def test_reports_are_written(tmp_path):
    wifi = [bi.WifiResult("tcp_tx", 24.5, 30, None, 1, 2, 24.0)]
    power = [bp.PowerResult("dtim10", 30, True, bp.Stats(92.4, 40.0, 120000.0, 100, 26.0), "pds_wakes 29", "ppk2"),
             bp.PowerResult("idle", 30, True, None, "", "none")]
    meta = {"date": "2026-11-28"}
    paths = br.write_all(str(tmp_path), "wifi", br.wifi_markdown(wifi, meta), br.wifi_rows(wifi), meta)
    paths += br.write_all(str(tmp_path), "power", br.power_markdown(power, meta), br.power_rows(power), meta)
    assert all(os.path.exists(p) for p in paths) and len(paths) == 6
    md = (tmp_path / "power.md").read_text()
    assert "| dtim10 |" in md and "92.4 uA" in md and "120 mA" not in md and "120.0 mA" in md


@pytest.mark.parametrize("ua,text", [(None, "-"), (5.25, "5.2 uA"), (92.44, "92.4 uA"), (350.0, "350 uA"),
                                     (1250.0, "1.25 mA"), (32100.0, "32.1 mA")])
def test_fmt_current(ua, text):
    assert br.fmt_current(ua) == text


def test_pwr_pds_waits_for_the_restart_and_keeps_the_detail():
    board, _ = make_board(board_handlers(), lines_per_read=8)
    res = board.pwr("pds", 10)
    assert res.ok and res.detail == "pds_wakes 1" and res.board_ms == 10003
