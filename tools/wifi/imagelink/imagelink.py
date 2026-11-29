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

"""PC side of the IPRO6M EVK image link (apps/platform/ipro6m_evk_imagelink).

    recv  stand in for the receiver board: take frames from a camera board, check every JPEG, print
          the rate and losses, save frames. On a LAN: `link tx lan <this PC>` on the camera. On the
          camera's own soft-AP (this PC joined to IPRO6M-LINK): add --hello 192.168.4.1
    send  stand in for the camera board: replay saved frames to a receiver board (`link rx lan`)

Standard library only. The board and this PC must be on the same network.
"""

from __future__ import annotations

import argparse
import glob
import os
import socket
import sys
import time

import linkproto as lp


def is_jpeg(data: bytes) -> bool:
    return len(data) > 4 and data[:2] == b"\xff\xd8" and data[-2:] == b"\xff\xd9"


def cmd_recv(args: argparse.Namespace) -> int:
    sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    sock.setsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF, 1 << 20)
    sock.bind(("0.0.0.0", args.port))
    sock.settimeout(0.2)
    hello_t = 0.0
    if args.save:
        os.makedirs(args.save, exist_ok=True)
    r = lp.Reassembler()
    start = last = time.monotonic()
    frames = good = saved = nbytes = 0
    mark_frames = mark_bytes = 0
    sender = None
    if args.hello:
        print(f"listening on UDP {args.port}, saying hello to the camera at {args.hello}", flush=True)
    else:
        print(f"listening on UDP {args.port}; on the camera board: link tx lan <this PC's address>", flush=True)
    while args.seconds <= 0 or time.monotonic() - start < args.seconds:
        if args.hello and time.monotonic() - hello_t >= lp.HELLO_S:
            sock.sendto(lp.HELLO, (args.hello, args.port))
            hello_t = time.monotonic()
        try:
            pkt, addr = sock.recvfrom(2048)
        except socket.timeout:
            pkt = None
        if pkt and not lp.is_hello(pkt):
            done = r.feed(pkt)
            if done:
                hdr, jpeg = done
                sender = addr[0]
                frames += 1
                nbytes += len(jpeg)
                if is_jpeg(jpeg):
                    good += 1
                    if args.save and saved < args.keep:
                        with open(os.path.join(args.save, f"frame_{saved:05d}.jpg"), "wb") as f:
                            f.write(jpeg)
                        saved += 1
        now = time.monotonic()
        if now - last >= 1.0:
            f = frames - mark_frames
            kb = (nbytes - mark_bytes) / f / 1024 if f else 0
            print(f"{now - start:6.1f} s  from {sender}  {f / (now - last):5.1f} fps  {kb:5.1f} KB  "
                  f"lost {r.dropped}  late {r.late}  bad {r.bad}  not JPEG {frames - good}", flush=True)
            last, mark_frames, mark_bytes = now, frames, nbytes
    elapsed = time.monotonic() - start
    print(f"total: {frames} frames in {elapsed:.1f} s ({frames / elapsed:.1f} fps), "
          f"{good} valid JPEG, avg {nbytes / frames / 1024 if frames else 0:.1f} KB, "
          f"lost {r.dropped} (of {r.dropped + r.frames}), late {r.late}, dup {r.dup}, bad {r.bad}, "
          f"saved {saved}{' to ' + args.save if args.save else ''}")
    return 0 if frames and good == frames else 1


def cmd_send(args: argparse.Namespace) -> int:
    files = sorted(glob.glob(os.path.join(args.dir, "*.jpg")))
    if not files:
        print(f"no .jpg in {args.dir} (save some with: recv --save {args.dir})", file=sys.stderr)
        return 2
    jpegs = []
    for name in files:
        with open(name, "rb") as f:
            jpegs.append(f.read())
    sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    flags = 0 if args.no_vflip else lp.FLAG_VFLIP
    period = 1.0 / args.fps
    start = next_t = time.monotonic()
    sent = fid = 0
    print(f"sending {len(jpegs)} frames in a loop to {args.to}:{args.port} at {args.fps} fps", flush=True)
    while args.seconds <= 0 or time.monotonic() - start < args.seconds:
        for pkt in lp.split(jpegs[sent % len(jpegs)], fid, args.width, args.height, flags):
            sock.sendto(pkt, (args.to, args.port))
        sent += 1
        fid = (fid + 1) & 0xFFFF
        next_t += period
        delay = next_t - time.monotonic()
        if delay > 0:
            time.sleep(delay)
    elapsed = time.monotonic() - start
    print(f"sent {sent} frames in {elapsed:.1f} s ({sent / elapsed:.1f} fps)")
    return 0


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest="cmd", required=True)
    r = sub.add_parser("recv", help="take frames from a camera board")
    r.add_argument("--port", type=int, default=lp.PORT)
    r.add_argument("--seconds", type=float, default=0, help="stop after this long (0: until Ctrl-C)")
    r.add_argument("--save", help="directory for the received JPEG frames")
    r.add_argument("--keep", type=int, default=300, help="frames to save at most")
    r.add_argument("--hello", metavar="CAMERA_IP",
                   help="say hello to the camera every second (needed on the camera's soft-AP: 192.168.4.1)")
    r.set_defaults(func=cmd_recv)
    s = sub.add_parser("send", help="replay saved frames to a receiver board")
    s.add_argument("--to", required=True, help="the receiver board's address (`link rx lan` prints it)")
    s.add_argument("--dir", required=True, help="directory of .jpg frames made by the board (recv --save)")
    s.add_argument("--port", type=int, default=lp.PORT)
    s.add_argument("--fps", type=float, default=30.0)
    s.add_argument("--seconds", type=float, default=0)
    s.add_argument("--width", type=int, default=320)
    s.add_argument("--height", type=int, default=176)
    s.add_argument("--no-vflip", action="store_true", help="the frames are upright (the board's are not)")
    s.set_defaults(func=cmd_send)
    args = ap.parse_args(argv)
    try:
        return args.func(args)
    except KeyboardInterrupt:
        return 130


if __name__ == "__main__":
    sys.exit(main())
