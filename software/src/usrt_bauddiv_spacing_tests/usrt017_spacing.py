#!/usr/bin/env python3
"""Offline reduction for MEGASOC-USRT-017 (record only, A35).

Reads the bench beat lines printed with +EXTIO_CH1_LOG / +EXTIO_CH0_LOG
(BENCH.md "USRT bench support"):
    [EXTIO_STALL] chN beat 0x<hh> idx <i> cyc <c> t=<time>
and prints one MEGASOC_USRT_CLK line per (instance, BAUDDIV) burst of
usrt_bauddiv_spacing_tests: min/max/mean COM_CLK cycles between successive
beats of the burst. Bursts are found by their byte values:
    USRT1 (ch1): 0x30..0x3F BAUDDIV 0, 0x40..0x4F 1, 0x50..0x5F 3,
                 0x60..0x6F 0x10, 0x70..0x7F 0x100
    USRT0 (ch0): 'A'..'P' BAUDDIV 0x10, 'a'..'p' BAUDDIV 3 (16 consecutive beats)
A burst that stalled has fewer than 16 beats (recorded as stalled=1).
Usage: python3 usrt017_spacing.py simulate/sim/usrt_bauddiv_spacing_tests/logs/run_usrt_bauddiv_spacing_tests.log
"""
import re
import sys

BEAT = re.compile(r"\[EXTIO_STALL\] ch([01]) beat 0x([0-9a-fA-F]{2}) idx \d+ cyc (\d+)")


def stats(cyc):
    d = [b - a for a, b in zip(cyc, cyc[1:])]
    if not d:
        return "spacing_min=NA spacing_max=NA spacing_mean=NA"
    return "spacing_min=%d spacing_max=%d spacing_mean=%.1f" % (min(d), max(d), sum(d) / len(d))


def main(path):
    beats = {"0": [], "1": []}
    with open(path, errors="replace") as f:
        for line in f:
            m = BEAT.search(line)
            if m:
                beats[m.group(1)].append((int(m.group(2), 16), int(m.group(3))))
    for j, bd in enumerate((0x0, 0x1, 0x3, 0x10, 0x100)):
        base = 0x30 + 0x10 * j
        cyc = [c for b, c in beats["1"] if base <= b < base + 16]
        print("MEGASOC_USRT_CLK inst=usrt1 bauddiv=0x%05x beats=%d stalled=%d %s"
              % (bd, len(cyc), int(len(cyc) < 16), stats(cyc)))
    seq0 = [b for b, _ in beats["0"]]
    for bd, first in ((0x10, ord("A")), (0x3, ord("a"))):
        want = list(range(first, first + 16))
        cyc = []
        for i in range(len(seq0) - 15):
            if seq0[i:i + 16] == want:
                cyc = [c for _, c in beats["0"][i:i + 16]]
                break
        print("MEGASOC_USRT_CLK inst=usrt0 bauddiv=0x%05x beats=%d stalled=%d %s"
              % (bd, len(cyc), int(len(cyc) < 16), stats(cyc)))
    print("MEGASOC_USRT_CLK note: COM_CLK cycles at the bench target (4 ns); EXTIO serialisation is included")


if __name__ == "__main__":
    main(sys.argv[1] if len(sys.argv) > 1 else
         "simulate/sim/usrt_bauddiv_spacing_tests/logs/run_usrt_bauddiv_spacing_tests.log")
