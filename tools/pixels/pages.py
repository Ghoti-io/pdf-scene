#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-only
#
# Copyright (C) 2026 Corey Pennycuff
#
# This file is part of Ghoti.io PDF Scene.
"""Write pages that draw with paths alone, one feature or two to a page."""
import os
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


def page(content, extra):
    objects = ["<</Type /Catalog /Pages 2 0 R>>",
               "<</Type /Pages /Kids [3 0 R] /Count 1>>",
               "<</Type /Page /Parent 2 0 R /MediaBox [0 0 200 100] "
               "/Contents 4 0 R %s>>" % extra,
               "<</Length %d>>\nstream\n%s\nendstream" % (len(content), content)]
    out = "%PDF-1.7\n"
    offsets = []
    for i, body in enumerate(objects):
        offsets.append(len(out))
        out += "%d 0 obj\n%s\nendobj\n" % (i + 1, body)
    at = len(out)
    out += "xref\n0 5\n0000000000 65535 f \n"
    out += "".join("%010d 00000 n \n" % o for o in offsets)
    return out + "trailer\n<</Size 5 /Root 1 0 R>>\nstartxref\n%d\n%%%%EOF\n" % at


def main():
    directory = sys.argv[1]
    os.makedirs(directory, exist_ok=True)
    for name, content in PAGES.items():
        extras = {"": ""}
        if name == "rotated":
            extras = {"-%d" % a: "/Rotate %d" % a for a in (90, 180, 270)}
            extras["-crop"] = "/CropBox [5 5 150 90] /UserUnit 1.5"
        for suffix, extra in extras.items():
            with open(os.path.join(directory, name + suffix + ".pdf"), "w",
                      encoding="ascii", newline="\n") as f:
                f.write(page(content, extra))


if __name__ == "__main__":
    main()
