#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-only
#
# Copyright (C) 2026 Corey Pennycuff
#
# This file is part of Ghoti.io PDF Scene.
"""Measure how the words of `dump`'s text agree with Poppler's and MuPDF's.

A page's score against another extractor is the words the two have in common,
counted as often as both have them, twice over, as a share of the words of
both.  Words are compared after compatibility normalization, so that a
ligature and its letters are one word.  The measure says nothing of order.
This reports; it does not pass or fail.
"""
import collections
import multiprocessing
import os
import subprocess
import sys
import unicodedata


def words(text):
    return collections.Counter(unicodedata.normalize("NFKC", text).split())


def run(command):
    try:
        done = subprocess.run(command, capture_output=True, timeout=60,
                              check=True)
    except (subprocess.SubprocessError, OSError):
        return None
    return words(done.stdout.decode("utf-8", "replace"))


def score(a, b):
    total = sum(a.values()) + sum(b.values())
    return 2 * sum((a & b).values()) / total if total else 1.0


def judge(job):
    directory, number, page, path = job
    with open(os.path.join(directory, number + ".txt"), encoding="utf-8",
              errors="replace") as f:
        ours = words(f.read())
    at = str(page + 1)
    poppler = run(["pdftotext", "-q", "-enc", "UTF-8", "-f", at, "-l", at,
                   path, "-"])
    mupdf = run(["mutool", "draw", "-q", "-F", "txt", path, at])
    if poppler is None or mupdf is None:
        return path, page, None
    if not (ours or poppler or mupdf):
        return path, page, None
    return path, page, (max(score(ours, poppler), score(ours, mupdf)),
                        score(poppler, mupdf))


def main():
    directory = sys.argv[1]
    jobs = []
    with open(os.path.join(directory, "pages"), encoding="utf-8") as f:
        for line in f:
            number, page, path = line.rstrip("\n").split("\t", 2)
            jobs.append((directory, number, int(page), path))
    with multiprocessing.Pool(min(8, os.cpu_count() or 1)) as pool:
        results = [r for r in pool.imap(judge, jobs) if r[2] is not None]
    if not results:
        sys.exit("text-compare: no page with text")
    count = len(results)
    for name, index in (("ours, against the nearer of the two", 0),
                        ("the two against each other", 1)):
        scores = [r[2][index] for r in results]
        print("%-38s mean %.4f, at least 0.99: %d, at least 0.9: %d, "
              "below 0.5: %d of %d" %
              (name, sum(scores) / count, sum(s >= 0.99 for s in scores),
               sum(s >= 0.9 for s in scores), sum(s < 0.5 for s in scores),
               count))
    # Where the two agree and we do not, something is ours to look at.
    behind = sorted(results, key=lambda r: r[2][0] - r[2][1])
    for path, page, (mine, theirs) in behind[:40]:
        print("BEHIND\t%.3f\t%.3f\t%s\t%d" % (mine, theirs, path, page))


if __name__ == "__main__":
    main()
