#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-only
#
# Copyright (C) 2026 Corey Pennycuff
#
# This file is part of Ghoti.io PDF Scene.
"""Compare what `draw` made with PDFium's and MuPDF's drawings of the pages.

A pixel differs when nothing near it in the other drawing, within one pixel
each way, is close to it: the two rasterizers weigh a pixel an edge crosses
differently, and place a hairline either side of one.  A page differs when
more than a small share of its pixels do.  A page that either of the two
draws as we do is the same: they smooth the edges of small text differently
from each other.  Every page that neither does must be listed, with the
reason, in the file given.
"""
import multiprocessing
import os
import subprocess
import sys
import tempfile

import pypdfium2

CLOSE = 64          # Of 255, in any one channel.
SWATCH = 6          # The same, on the pages that compare color spaces.
SHARE = 0.002       # Of a page's pixels.
# Tiles a fraction of a point apart, which PDFium and MuPDF paint one by one
# for minutes.
TOO_SLOW = ("tiling-pattern-tiny-steps.pdf",
            "tiling-pattern-tiny-steps-large.pdf")


def read_ppm(path):
    with open(path, "rb") as f:
        data = f.read()
    magic, size, most, pixels = data.split(b"\n", 3)
    assert magic == b"P6" and most == b"255"
    width, height = (int(v) for v in size.split())
    return width, height, pixels


def unmatched(a, b, width, height, close=CLOSE):
    """The pixels of `a` that nothing near in `b` is close to."""
    count = 0
    stride = 3 * width
    for y in range(height):
        row = y * stride
        if a[row:row + stride] == b[row:row + stride]:
            continue
        for x in range(width):
            at = row + 3 * x
            r, g, bl = a[at], a[at + 1], a[at + 2]
            found = False
            for dy in (0, -1, 1):
                if not 0 <= y + dy < height:
                    continue
                for dx in (0, -1, 1):
                    if not 0 <= x + dx < width:
                        continue
                    o = (y + dy) * stride + 3 * (x + dx)
                    if (abs(r - b[o]) <= close and abs(g - b[o + 1]) <= close
                            and abs(bl - b[o + 2]) <= close):
                        found = True
                        break
                if found:
                    break
            count += not found
    return count


def theirs(path, index, scale=2.0):
    """PDFium's drawing of a page, as width, height and RGB rows."""
    doc = pypdfium2.PdfDocument(path)
    doc.init_forms()  # Widgets are drawn only through the form environment.
    bitmap = doc[index].render(scale=scale, may_draw_forms=True,
                               draw_annots=True, rev_byteorder=True)
    width, height, stride = bitmap.width, bitmap.height, bitmap.stride
    step = bitmap.n_channels
    data = bytes(bitmap.buffer)
    out = bytearray(3 * width * height)
    for y in range(height):
        row = data[y * stride:y * stride + width * step]
        for c in range(3):
            out[y * 3 * width + c:(y + 1) * 3 * width:3] = row[c::step]
    doc.close()
    return width, height, bytes(out)


def share_of(ours, width, height, other, w, h, close):
    """The share of pixels that differ; 1 for pages of another size."""
    if abs(w - width) > 1 or abs(h - height) > 1:
        return 1.0
    rows, columns = min(h, height), min(w, width)
    a = b"".join(ours[3 * width * y:3 * (width * y + columns)]
                 for y in range(rows))
    b = b"".join(other[3 * w * y:3 * (w * y + columns)] for y in range(rows))
    worst = max(unmatched(a, b, columns, rows, close),
                unmatched(b, a, columns, rows, close))
    return worst / (rows * columns)


def mupdf(path, index, scratch):
    """MuPDF's drawing of a page, or None where it has none."""
    out = os.path.join(scratch, "page.ppm")
    try:
        subprocess.run(["mutool", "draw", "-q", "-r", "144", "-c", "rgb",
                        "-o", out, path, str(index + 1)], check=True,
                       timeout=120, stdout=subprocess.DEVNULL,
                       stderr=subprocess.DEVNULL)
        return read_ppm(out)
    except (subprocess.SubprocessError, OSError, ValueError,
            AssertionError):
        return None
    finally:
        if os.path.exists(out):
            os.remove(out)


def judge(job):
    """What one drawn page comes to: its key, its file, whether PDFium draws
    it, and the share of its pixels that neither reference draws as we do."""
    directory, number, page, path = job
    key = (os.path.basename(path), page)
    width, height, ours = read_ppm(os.path.join(directory, number + ".ppm"))
    if key[0] in TOO_SLOW:
        return key, path, None
    try:
        w, h, other = theirs(path, page)
        # PDFium does not apply a page's /UserUnit: draw it that much larger.
        unit = width / w
        if (abs(width - w) > 2 and unit > 1
                and abs(unit - height / h) < 0.02 * unit):
            w, h, other = theirs(path, page, 2.0 * unit)
    except pypdfium2.PdfiumError:
        return key, path, None
    if os.environ.get("PIXELS_DEBUG") and (w, h) != (width, height):
        print("SIZE", key[0], (width, height), (w, h))
    # The swatch pages are flat squares, where a color differs or does not.
    close = SWATCH if key[0].startswith("color-") else CLOSE
    share = share_of(ours, width, height, other, w, h, close)
    if share > SHARE:
        with tempfile.TemporaryDirectory() as scratch:
            second = mupdf(path, page, scratch)
        if second:
            share = min(share, share_of(ours, width, height, second[2],
                                        second[0], second[1], close))
    return key, path, share


def main():
    directory, expected_path = sys.argv[1], sys.argv[2]
    expected = {}
    with open(expected_path, encoding="utf-8") as f:
        for line in f:
            if line.strip() and not line.startswith("#"):
                name, page = line.rstrip("\n").split("\t")[:2]
                expected[(name, int(page))] = False
    jobs = []
    with open(os.path.join(directory, "pages"), encoding="utf-8") as f:
        for line in f:
            number, page, path = line.rstrip("\n").split("\t", 2)
            jobs.append((directory, number, int(page), path))
    same = differ = unexpected = refused = 0
    # A page's two drawings and their copies are some tens of megabytes.
    with multiprocessing.Pool(min(8, os.cpu_count() or 1)) as pool:
        for key, path, share in pool.imap(judge, jobs):
            if share is None:
                refused += 1
                continue
            if share <= SHARE:
                same += 1
                continue
            differ += 1
            if key in expected:
                expected[key] = True
            else:
                unexpected += 1
                print("NEW\t%s\t%d\t%.4f\t%s" % (key + (share, path)),
                      flush=True)
    stale = [k for k, seen in expected.items() if not seen]
    for name, page in stale:
        print("GONE\t%s\t%d" % (name, page))
    print("pixels-check: %d pages the same, %d differ (%d unexpected), "
          "%d PDFium would not draw, %d stale" %
          (same, differ, unexpected, refused, len(stale)))
    sys.exit(1 if unexpected or stale or not same else 0)


if __name__ == "__main__":
    main()
