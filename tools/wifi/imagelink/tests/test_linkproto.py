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

"""Tests for linkproto.py: the same datagram format and reassembly rules as the firmware
(apps/platform/ipro6m_evk_imagelink/src/link_proto.c and its host test)."""

import os
import sys
import unittest

sys.path.insert(0, os.path.join(os.path.dirname(__file__), ".."))

import linkproto as lp  # noqa: E402


def frame(fid, size, flags=lp.FLAG_VFLIP):
    data = bytes((i * 7 + 3) & 0xFF for i in range(size))
    return data, lp.split(data, fid, 320, 176, flags)


class Format(unittest.TestCase):
    def test_counts(self):
        self.assertEqual(lp.frag_count(0), 0)
        self.assertEqual(lp.frag_count(1), 1)
        self.assertEqual(lp.frag_count(lp.MAX_PAYLOAD), 1)
        self.assertEqual(lp.frag_count(lp.MAX_PAYLOAD + 1), 2)
        self.assertEqual(lp.frag_count(lp.MAX_PAYLOAD * lp.MAX_FRAGS), lp.MAX_FRAGS)
        self.assertEqual(lp.frag_count(lp.MAX_PAYLOAD * lp.MAX_FRAGS + 1), 0)

    def test_header_bytes_match_the_firmware(self):
        data, pkts = frame(0xBEEF, 9000, flags=1)
        p = pkts[2]
        self.assertEqual(p[:3], b"\x49\x4c\x01")
        self.assertEqual(p[4:6], b"\xbe\xef")
        self.assertEqual(p[6], 2)
        self.assertEqual(p[7], 7)
        self.assertEqual(p[8:12], (9000).to_bytes(4, "big"))
        self.assertEqual(len(p), lp.HDR_BYTES + lp.MAX_PAYLOAD)
        self.assertEqual(len(pkts[6]), lp.HDR_BYTES + 9000 - 6 * lp.MAX_PAYLOAD)
        h = lp.parse(p)
        self.assertEqual((h.frame_id, h.frag_idx, h.frag_cnt, h.frame_len, h.width, h.height, h.flags),
                         (0xBEEF, 2, 7, 9000, 320, 176, 1))

    def test_bad_datagrams(self):
        _, pkts = frame(1, 3000)
        self.assertIsNone(lp.parse(b"\x00" + pkts[0][1:]))
        self.assertIsNone(lp.parse(pkts[0][:15]))
        self.assertIsNone(lp.parse(pkts[0][:-1]))


class Reassembly(unittest.TestCase):
    def test_in_order(self):
        data, pkts = frame(1, 9000)
        r = lp.Reassembler()
        out = [r.feed(p) for p in pkts]
        self.assertEqual(out[:-1], [None] * (len(pkts) - 1))
        self.assertEqual(out[-1][1], data)
        self.assertEqual(r.frames, 1)

    def test_any_order_and_duplicates(self):
        data, pkts = frame(5, 6000)
        r = lp.Reassembler()
        for i in (3, 0, 3, 4, 2):
            self.assertIsNone(r.feed(pkts[i]))
        self.assertEqual(r.dup, 1)
        self.assertEqual(r.feed(pkts[1])[1], data)

    def test_loss_and_late(self):
        _, a = frame(10, 9000)
        r = lp.Reassembler()
        for p in a[:-1]:
            r.feed(p)
        data, b = frame(11, 3000)
        self.assertIsNone(r.feed(b[0]))
        self.assertEqual(r.dropped, 1)
        self.assertIsNone(r.feed(a[-1]))
        self.assertEqual(r.late, 1)
        r.feed(b[1])
        self.assertEqual(r.feed(b[2])[1], data)

    def test_wrap_and_restart(self):
        r = lp.Reassembler()
        self.assertIsNotNone(r.feed(frame(0xFFFF, 1000)[1][0]))
        self.assertIsNotNone(r.feed(frame(0, 1000)[1][0]))
        r = lp.Reassembler()
        self.assertIsNotNone(r.feed(frame(5000, 1000)[1][0]))
        shown = None
        for fid in range(40):
            shown = r.feed(frame(fid, 1000)[1][0])
            if shown:
                break
        self.assertIsNotNone(shown)
        self.assertLessEqual(r.late, lp.RESYNC_LATE)


class RestartMidFrame(unittest.TestCase):
    def test_resync_from_a_half_collected_frame(self):
        r = lp.Reassembler()
        self.assertIsNotNone(r.feed(frame(4999, 1000)[1][0]))
        self.assertIsNone(r.feed(frame(5000, 3000)[1][0]))
        self.assertTrue(r.active)
        shown, n = None, 0
        for fid in range(40):
            n += 1
            shown = r.feed(frame(fid, 1000)[1][0])
            if shown:
                break
        self.assertIsNotNone(shown)
        self.assertLessEqual(n, lp.RESYNC_LATE)
        self.assertEqual(r.resyncs, 1)
        self.assertEqual(r.dropped, 1)


class Hello(unittest.TestCase):
    def test_hello_matches_the_firmware(self):
        self.assertEqual(lp.HELLO, b"IL-HELLO")
        self.assertTrue(lp.is_hello(lp.HELLO))
        self.assertFalse(lp.is_hello(lp.HELLO[:-1]))
        self.assertFalse(lp.is_hello(lp.HELLO + b"\x00"))
        self.assertFalse(lp.is_hello(b"IL-HELLP"))

    def test_hello_is_not_a_frame_and_the_reverse(self):
        _, pkts = frame(1, 1000)
        self.assertFalse(lp.is_hello(pkts[0]))
        r = lp.Reassembler()
        self.assertIsNone(r.feed(lp.HELLO))
        self.assertEqual(r.bad, 1)


if __name__ == "__main__":
    unittest.main()
