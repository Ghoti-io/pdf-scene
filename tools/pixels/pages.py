#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-only
#
# Copyright (C) 2026 Corey Pennycuff
#
# This file is part of Ghoti.io PDF Scene.
"""Write pages that draw with paths alone, one feature or two to a page."""
import os
import struct
import sys

PAGES = {
    "fills": "1 0 0 rg 10 10 80 60 re f 0 0.5 0 rg 60 40 90 50 re f "
             "0 0 1 rg 100 10 m 140 90 l 180 10 l f",
    "even-odd": "20 10 m 100 90 l 180 10 l 20 65 l 180 65 l f* ",
    "nonzero": "20 10 m 100 90 l 180 10 l 20 65 l 180 65 l f ",
    "curves": "0.2 g 10 10 m 30 120 70 -20 100 50 c 130 120 150 20 v f "
              "3 w 10 50 m 60 100 90 50 y S",
    "widths": "".join("%g w 10 %d m 190 %d l S " % (w, y, y) for w, y in
                      ((0.5, 10), (1, 20), (2, 30), (4, 45), (8, 65), (12, 85))),
    "joins": "8 w 0 j 10 20 m 30 80 l 50 20 l S 1 j 70 20 m 90 80 l 110 20 l "
             "S 2 j 130 20 m 150 80 l 170 20 l S",
    "miter": "6 w 2 M 10 20 m 30 80 l 50 20 l S 20 M 70 20 m 90 80 l 110 20 "
             "l S",
    "caps": "10 w 0 J 20 20 m 180 20 l S 1 J 20 50 m 180 50 l S 2 J 20 80 m "
            "180 80 l S",
    "dashes": "4 w [12 6] 0 d 10 20 m 190 20 l S [12 6] 5 d 10 40 m 190 40 l S "
              "[5] 0 d 10 60 m 190 60 l S [9 3 2] 0 d 10 80 m 190 80 l S",
    "matrix": "q 2 0 0 1 10 10 cm 6 w 0 0 m 40 70 l 80 0 l S Q q 0.866 0.5 "
              "-0.5 0.866 150 10 cm 0 0 30 30 re f Q",
    "clip": "q 100 50 m 130 95 l 170 70 l 160 10 l 110 5 l W n 0 g 0 0 200 "
            "100 re f Q q 10 10 60 60 re W n 1 0 0 rg 40 40 80 80 re f Q",
    "stroke-and-fill": "1 1 0 rg 0 0 1 RG 5 w 30 20 60 60 re B 120 20 m 180 20 "
                       "l 150 80 l b",
    "rotated": "0 g 10 10 40 20 re f 2 w 0 0 m 100 80 l S",
    "no-area": "10 20 180 0 re f 100 10 0 80 re f 10 50 m 190 90 l f",
}


def s15(value):
    return struct.pack(">i", int(round(value * 65536)))


def profile(space, pcs, tags):
    """An ICC version 2 profile of `tags`, a list of signature and bytes."""
    table = struct.pack(">I", len(tags))
    body = b""
    offset = 128 + 4 + 12 * len(tags)
    for signature, data in tags:
        table += signature + struct.pack(">II", offset + len(body), len(data))
        body += data + b"\0" * (-len(data) % 4)
    size = 128 + len(table) + len(body)
    header = struct.pack(">I4sI4s4s4s", size, b"", 0x02400000, b"mntr", space,
                         pcs)
    header += bytes(12) + b"acsp"
    header += bytes(68 - len(header)) + s15(0.9642) + s15(1) + s15(0.8249)
    return header + bytes(128 - len(header)) + table + body


def xyz(x, y, z):
    return b"XYZ " + bytes(4) + s15(x) + s15(y) + s15(z)


def gamma(value):
    return b"curv" + bytes(4) + struct.pack(">IH", 1, int(round(value * 256)))


def rgb_profile():
    """sRGB's colorants, adapted to the profile's white, and a plain power."""
    return profile(b"RGB ", b"XYZ ", [
        (b"wtpt", xyz(0.9642, 1, 0.8249)),
        (b"rXYZ", xyz(0.4361, 0.2225, 0.0139)),
        (b"gXYZ", xyz(0.3851, 0.7169, 0.0971)),
        (b"bXYZ", xyz(0.1431, 0.0606, 0.7142)),
        (b"rTRC", gamma(2.2)), (b"gTRC", gamma(2.2)), (b"bTRC", gamma(1.8))])


def gray_profile():
    return profile(b"GRAY", b"XYZ ", [(b"wtpt", xyz(0.9642, 1, 0.8249)),
                                      (b"kTRC", gamma(1.8))])


def cmyk_profile():
    """An `mft1` table of two points a side into L*a*b*: each ink takes some
    lightness, and cyan and magenta pull the color their own way."""
    tag = b"mft1" + bytes(4) + bytes((4, 3, 2, 0))
    tag += b"".join(s15(1 if i % 4 == 0 else 0) for i in range(9))
    tag += bytes(range(256)) * 4
    for corner in range(16):
        c, m, y, k = (corner >> 3 & 1, corner >> 2 & 1, corner >> 1 & 1,
                      corner & 1)
        light = max(0, 255 - 70 * c - 80 * m - 30 * y - 180 * k)
        tag += bytes((light, 128 - 40 * c + 60 * m, 128 - 50 * c + 70 * y))
    tag += bytes(range(256)) * 3
    return profile(b"CMYK", b"Lab ", [(b"A2B0", tag)])


def stream(data, entries=""):
    hexed = data.hex() + ">"
    return "<<%s /Filter /ASCIIHexDecode /Length %d>>\nstream\n%s\nendstream" % (
        entries, len(hexed), hexed)


def calculator(program, domain, range_):
    return ("<</FunctionType 4 /Domain [%s] /Range [%s] /Length %d>>\n"
            "stream\n%s\nendstream" % (domain, range_, len(program), program))


def swatches(values):
    """A row of squares for each of `values`, in the space `/S`."""
    out = "/S cs "
    for i, value in enumerate(values):
        out += "%s sc %d %d 20 20 re f " % (value, 10 + 23 * (i % 8),
                                             70 - 25 * (i // 8))
    return out


WHITE = "/WhitePoint [0.9505 1 1.089]"
UNIT = ["0", "0.2", "0.35", "0.5", "0.65", "0.8", "0.9", "1"]
THREE = ["0 0 0", "1 1 1", "1 0 0", "0 1 0", "0 0 1", "0.5 0.5 0.5",
         "0.8 0.4 0.1", "0.1 0.6 0.7"]
FOUR = ["0 0 0 0", "1 0 0 0", "0 1 0 0", "0 0 1 0", "0 0 0 1",
        "0.5 0.5 0 0", "0.2 0.4 0.6 0.1", "1 1 1 1"]

# Name: the space as `/S`, the colors, and the objects from 5 on.
SPACES = {
    "color-calgray": ("[/CalGray <<%s /Gamma 2.2>>]" % WHITE, UNIT, []),
    "color-calrgb": ("[/CalRGB <<%s /Gamma [2.2 2.2 2.2] /Matrix [0.4124 "
                     "0.2126 0.0193 0.3576 0.7152 0.1192 0.1805 0.0722 "
                     "0.9505]>>]" % WHITE, THREE, []),
    "color-lab": ("[/Lab <<%s /Range [-128 127 -128 127]>>]" % WHITE,
                  ["0 0 0", "100 0 0", "50 0 0", "53 80 67", "88 -86 83",
                   "32 79 -108", "75 20 40", "40 -30 -20"], []),
    "color-indexed": ("[/Indexed /DeviceRGB 3 <ff0000 00ff00 0000ff 808080>]",
                      ["0", "1", "2", "3"], []),
    "color-separation": ("[/Separation /Spot /DeviceRGB <</FunctionType 2 "
                         "/Domain [0 1] /C0 [1 1 1] /C1 [0.8 0.1 0.3] /N 1>>]",
                         UNIT, []),
    "color-devicen": ("[/DeviceN [/a /b] /DeviceRGB 5 0 R]",
                      ["0 0", "1 0", "0 1", "1 1", "0.5 0.5", "0.2 0.8"],
                      [calculator("{ 0.5 }", "0 1 0 1", "0 1 0 1 0 1")]),
    "color-icc-rgb": ("[/ICCBased 5 0 R]", THREE,
                      [stream(rgb_profile(), "/N 3")]),
    "color-icc-gray": ("[/ICCBased 5 0 R]", UNIT,
                       [stream(gray_profile(), "/N 1")]),
    "color-icc-cmyk": ("[/ICCBased 5 0 R]", FOUR,
                       [stream(cmyk_profile(), "/N 4")]),
}


def page(content, extra, more=()):
    objects = ["<</Type /Catalog /Pages 2 0 R>>",
               "<</Type /Pages /Kids [3 0 R] /Count 1>>",
               "<</Type /Page /Parent 2 0 R /MediaBox [0 0 200 100] "
               "/Contents 4 0 R %s>>" % extra,
               "<</Length %d>>\nstream\n%s\nendstream" % (len(content), content)]
    objects += more
    out = "%PDF-1.7\n"
    offsets = []
    for i, body in enumerate(objects):
        offsets.append(len(out))
        out += "%d 0 obj\n%s\nendobj\n" % (i + 1, body)
    at = len(out)
    count = len(objects) + 1
    out += "xref\n0 %d\n0000000000 65535 f \n" % count
    out += "".join("%010d 00000 n \n" % o for o in offsets)
    return out + ("trailer\n<</Size %d /Root 1 0 R>>\nstartxref\n%d\n%%%%EOF\n"
                  % (count, at))


def write(directory, name, text):
    with open(os.path.join(directory, name + ".pdf"), "w", encoding="ascii",
              newline="\n") as f:
        f.write(text)


def main():
    directory = sys.argv[1]
    os.makedirs(directory, exist_ok=True)
    for name, (space, values, more) in SPACES.items():
        write(directory, name, page(
            swatches(values),
            "/Resources <</ColorSpace <</S %s>>>>" % space, more))
    for name, content in PAGES.items():
        extras = {"": ""}
        if name == "rotated":
            extras = {"-%d" % a: "/Rotate %d" % a for a in (90, 180, 270)}
            extras["-crop"] = "/CropBox [5 5 150 90] /UserUnit 1.5"
        for suffix, extra in extras.items():
            write(directory, name + suffix, page(content, extra))


if __name__ == "__main__":
    main()
