# SPDX-License-Identifier: LGPL-3.0-only
#
# Copyright (C) 2026 Corey Pennycuff
#
# This file is part of Ghoti.io PDF Scene.
#
# Ghoti.io PDF Scene is free software: you can redistribute it and/or modify it under
# the terms of the GNU Lesser General Public License version 3 as published by
# the Free Software Foundation.
#
# Ghoti.io PDF Scene is distributed in the hope that it will be useful, but WITHOUT
# ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS
# FOR A PARTICULAR PURPOSE.  See the GNU Lesser General Public License for more
# details.
#
# You should have received a copy of the GNU Lesser General Public License
# along with this program.  If not, see <https://www.gnu.org/licenses/>.
"""Compare what `make functions` computed with Ghostscript, which holds reals
in single precision.

    compare.py DIRECTORY
"""

import subprocess
import sys


def close(a, b):
    return abs(a - b) <= 2e-4 * max(1.0, abs(a), abs(b))


def clamped(text, limits, index):
    value = float(text)
    if limits:
        value = min(max(value, limits[2 * index]), limits[2 * index + 1])
    return value


def main():
    directory = sys.argv[1]
    ours = open(f"{directory}/ours").read().splitlines()
    points = open(f"{directory}/points").read().splitlines()
    theirs = subprocess.run(
        ["gs", "-q", "-dNODISPLAY", "-dBATCH", "-dNOSAFER", "-dDELAYBIND",
         f"{directory}/functions.ps"],
        capture_output=True, text=True, check=True).stdout.splitlines()
    if not len(ours) == len(points) == len(theirs):
        print(f"functions-check: {len(points)} points, {len(ours)} of ours, "
              f"{len(theirs)} of Ghostscript's")
        return 1
    # Ghostscript leaves bringing values into Range to whoever calls.
    ranges = {}
    for line in open(f"{directory}/ranges").read().splitlines():
        number, *values = line.split()
        ranges[number] = [float(v) for v in values]
    same = 0
    different = []
    refused = set()
    for point, a, b in zip(points, ours, theirs):
        x, y = a.split(), b.split()
        if y[1:] == ["refused"]:
            refused.add(y[0])
            continue
        limits = ranges[x[0]]
        if x == y or (len(x) == len(y) and "error" not in x + y
                      and all(close(float(p), clamped(q, limits, i))
                              for i, (p, q) in enumerate(zip(x[1:], y[1:])))):
            same += 1
        else:
            different.append((point, a, b))
    for point, a, b in different[:30]:
        print(f"at {point}: ours {a.split(' ', 1)[1]}, "
              f"Ghostscript {b.split(' ', 1)[1]}")
    print(f"functions-check: {same} values the same as Ghostscript, "
          f"{len(different)} different; it refuses {len(refused)} functions")
    return 1 if different else 0


sys.exit(main())
