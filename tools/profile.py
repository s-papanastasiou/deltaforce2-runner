#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Group DF_PROFILE samples by function.

    tools/profile.py profile.txt [build/functions.txt] [-n 40]

functions.txt comes from `tools/ghidra/run.py DFFunctions.java`. Samples
outside every known function are listed by address.
"""
import argparse
import bisect
import collections


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("samples")
    ap.add_argument("functions", nargs="?", default="build/functions.txt")
    ap.add_argument("-n", type=int, default=40, help="rows to show")
    a = ap.parse_args()

    ranges = []
    with open(a.functions) as f:
        for line in f:
            p = line.split()
            if len(p) >= 3:
                ranges.append((int(p[0], 16), int(p[1], 16), p[2]))
    ranges.sort()
    starts = [r[0] for r in ranges]

    by_fn = collections.Counter()
    total = 0
    with open(a.samples) as f:
        for line in f:
            pc, n = line.split()
            pc, n = int(pc, 16), int(n)
            total += n
            i = bisect.bisect_right(starts, pc) - 1
            if i >= 0 and ranges[i][0] <= pc <= ranges[i][1]:
                by_fn[ranges[i][2]] += n
            else:
                by_fn["?%08x" % pc] += n
    print("%d samples" % total)
    acc = 0
    for name, n in by_fn.most_common(a.n):
        acc += n
        print("%6.2f%% %6.2f%%  %s" % (100 * n / total, 100 * acc / total, name))


if __name__ == "__main__":
    main()
