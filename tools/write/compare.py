#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-only
#
# Copyright (C) 2026 Corey Pennycuff
#
# This file is part of Ghoti.io PDF Scene.
"""Compare what the writer's files draw in other renderers with the list.

    compare.py DIRECTORY EXPECTED

DIRECTORY holds, for each scene, NAME.pdf as written and NAME.ppm as
shape-cpu draws the list that was written, at two pixels to a point.  PDFium,
MuPDF and Poppler each draw the file.  A pixel differs when its color is not
within what the other picture has at it and beside it, looked at both ways
round.
EXPECTED holds the differences that are understood: a line is the scene, the
renderer, the most pixels that may differ and the reason.  Any other
difference, and an expected one that is gone, is a failure.
"""

import os
import subprocess
import sys
import tempfile

import pypdfium2

# How far a color channel may be and still be close.
CLOSE = 24
# Pixels that may differ before a picture is called different.
FEW = 8


def read_ppm(path):
    with open(path, "rb") as file:
        data = file.read()
    parts = data.split(None, 4)
    width, height = int(parts[1]), int(parts[2])
    return width, height, data[len(data) - 3 * width * height:]


def unmatched(a, b, width, height):
    """The pixels of `a` that `b` does not account for.

    A renderer gives a pixel an edge crosses some mix of the colors on either
    side, and the renderers do not agree on the mix.  So a pixel is accounted
    for when each of its channels lies within what `b` has in that channel
    among the pixel and its eight neighbors.
    """
    count = 0
    stride = 3 * width
    for y in range(height):
        row = y * stride
        if a[row:row + stride] == b[row:row + stride]:
            continue
        for x in range(width):
            at = row + 3 * x
            near = [(y + dy) * stride + 3 * (x + dx)
                    for dy in (-1, 0, 1) if 0 <= y + dy < height
                    for dx in (-1, 0, 1) if 0 <= x + dx < width]
            for i in range(3):
                values = [b[o + i] for o in near]
                if not min(values) - CLOSE <= a[at + i] <= max(values) + CLOSE:
                    count += 1
                    break
    return count


def pdfium(path, scratch):
    doc = pypdfium2.PdfDocument(path)
    bitmap = doc[0].render(scale=2.0, rev_byteorder=True)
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


def mupdf(path, scratch):
    out = os.path.join(scratch, "mupdf.ppm")
    subprocess.run(["mutool", "draw", "-q", "-r", "144", "-c", "rgb",
                    "-o", out, path], check=True)
    return read_ppm(out)


def poppler(path, scratch):
    out = os.path.join(scratch, "poppler")
    subprocess.run(["pdftoppm", "-r", "144", "-singlefile", path, out],
                   check=True)
    return read_ppm(out + ".ppm")


RENDERERS = {"pdfium": pdfium, "mupdf": mupdf, "poppler": poppler}


def pdfium_text(path):
    doc = pypdfium2.PdfDocument(path)
    text = doc[0].get_textpage().get_text_range()
    doc.close()
    return text


def mupdf_text(path):
    return subprocess.run(["mutool", "draw", "-q", "-F", "txt", "-o", "-",
                           path], check=True, capture_output=True
                          ).stdout.decode("utf-8")


def poppler_text(path):
    return subprocess.run(["pdftotext", "-enc", "UTF-8", path, "-"],
                          check=True, capture_output=True
                          ).stdout.decode("utf-8")


READERS = {"pdfium": pdfium_text, "mupdf": mupdf_text,
           "poppler": poppler_text}

# What a viewer adds of its own: the spaces and line ends it guesses from
# where glyphs are, and the marks that say which way a run of text reads.
ADDED = dict.fromkeys(map(ord, " \t\r\n\f\x00\u200e\u200f\u202a\u202b\u202c"
                             "\u2066\u2067\u2069\ufeff"))


def copied(directory, path):
    """Compare what each viewer copies with what was written."""
    failures = 0
    with open(path, encoding="utf-8") as file:
        lines = [l.split() for l in file if l.strip() and l[0] != "#"]
    known = {(l[1], l[2]) for l in lines if l[0] == "differs"}
    for line in lines:
        if line[0] == "differs":
            continue
        name, *points = line
        want = "".join(chr(int(p, 16)) for p in points)
        for reader, read in READERS.items():
            got = read(os.path.join(directory, name + ".pdf"))
            got = got.translate(ADDED)
            if (name, reader) in known:
                if got == want:
                    print(f"{name} {reader}: copies as written now; "
                          "remove the differs line")
                    failures += 1
            elif got != want:
                print(f"{name} {reader}: copies {ascii(got)}, "
                      f"not {ascii(want)}")
                failures += 1
    return failures


def main():
    directory, expected_path = sys.argv[1], sys.argv[2]
    expected = {}
    with open(expected_path, encoding="utf-8") as file:
        for line in file:
            if line.strip() and not line.startswith("#"):
                name, renderer, most, reason = line.split(None, 3)
                expected[(name, renderer)] = (int(most), reason.strip())
    names = sorted(f[:-4] for f in os.listdir(directory) if f.endswith(".pdf"))
    if not names:
        sys.exit("compare: no written files in " + directory)
    failures = 0
    with tempfile.TemporaryDirectory() as scratch:
        for name in names:
            width, height, ours = read_ppm(
                os.path.join(directory, name + ".ppm"))
            for renderer, draw in RENDERERS.items():
                w, h, theirs = draw(
                    os.path.join(directory, name + ".pdf"), scratch)
                if (w, h) != (width, height):
                    print(f"{name} {renderer}: {w}x{h}, not {width}x{height}")
                    failures += 1
                    continue
                differ = max(unmatched(ours, theirs, width, height),
                             unmatched(theirs, ours, width, height))
                most, reason = expected.pop((name, renderer), (FEW, ""))
                if differ > most:
                    print(f"{name} {renderer}: {differ} pixels differ, "
                          f"{most} allowed")
                    failures += 1
                elif reason and differ <= FEW:
                    print(f"{name} {renderer}: agrees now; "
                          "remove the expected line")
                    failures += 1
                else:
                    print(f"  {name} {renderer}: {differ}")
    failures += copied(directory, os.path.join(
        os.path.dirname(os.path.abspath(__file__)), "text.txt"))
    for name, renderer in expected:
        print(f"{name} {renderer}: expected, and no such scene")
        failures += 1
    print(f"{len(names)} scenes, {len(RENDERERS)} renderers, "
          f"{failures} unexpected")
    sys.exit(1 if failures else 0)


if __name__ == "__main__":
    main()
