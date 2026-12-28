#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-only
#
# Copyright (C) 2026 Corey Pennycuff
#
# This file is part of Ghoti.io PDF Scene.
"""The corpus score is as committed, and the scorer is seen to fail.

First the controls, over small files made here: a complete corpus passes; a
missing file, an altered one, an empty manifest list and a probe that crashes
each make it fail or show.  Then the real corpora are scored and compared with
tools/score/expected.txt.  A story that opens files raises the numbers there, in
the commit that does it.
"""
import argparse
import contextlib
import hashlib
import io
import os
import shutil
import sys
import tempfile

import score as scoring


def fixture(work, names):
    man, corpus = os.path.join(work, "man"), os.path.join(work, "corpus")
    os.makedirs(man, exist_ok=True)
    os.makedirs(os.path.join(corpus, "c"), exist_ok=True)
    with open(os.path.join(man, "sources.txt"), "w") as f:
        f.write("c\tfile\thttps://example.invalid/x\t-\t-\n")
    with open(os.path.join(man, "c.sha256"), "w") as f:
        for n in names:
            data = ("fixture " + n).encode()
            with open(os.path.join(corpus, "c", n), "wb") as g:
                g.write(data)
            f.write("%s  %d  %s\n" % (hashlib.sha256(data).hexdigest(), len(data), n))
    return man, corpus


def outcome(probe, man, corpus):
    """The rows, or None when the scorer refused."""
    try:
        with contextlib.redirect_stderr(io.StringIO()):
            return scoring.score(probe, man, corpus)[0]
    except (SystemExit, OSError):
        return None


def controls(probe, work):
    failures = []

    def expect(label, got, want):
        if got != want:
            failures.append("%s: got %r, expected %r" % (label, got, want))

    man, corpus = fixture(work, ["a.pdf", "b.pdf"])
    expect("control", outcome(probe, man, corpus),
           [("c", 2, 2, 0, 0, 0, 0), ("total", 2, 2, 0, 0, 0, 0)])
    pages = os.path.join(work, "pages.sh")
    with open(pages, "w") as f:
        f.write("#!/bin/sh\necho 3 1\n")
    os.chmod(pages, 0o755)
    if os.name == "posix":
        expect("pages are counted", outcome(pages, man, corpus),
               [("c", 2, 0, 0, 6, 2, 4), ("total", 2, 0, 0, 6, 2, 4)])
    os.remove(os.path.join(corpus, "c", "b.pdf"))
    expect("a missing file", outcome(probe, man, corpus), None)
    with open(os.path.join(corpus, "c", "b.pdf"), "wb") as f:
        f.write(b"fixture c.pdf")
    expect("an altered file", outcome(probe, man, corpus), None)
    expect("a missing corpus", outcome(probe, man, os.path.join(work, "nowhere")), None)
    empty = os.path.join(work, "empty")
    os.makedirs(empty)
    open(os.path.join(empty, "sources.txt"), "w").close()
    expect("no corpus listed", outcome(probe, empty, corpus), None)
    crasher = os.path.join(work, "crash.sh")
    with open(crasher, "w") as f:
        f.write("#!/bin/sh\nkill -SEGV $$\n")
    os.chmod(crasher, 0o755)
    man, corpus = fixture(work, ["a.pdf", "b.pdf"])
    if os.name == "posix":
        expect("a probe that crashes", outcome(crasher, man, corpus), [("c", 2, 0, 2, 0, 0, 0), ("total", 2, 0, 2, 0, 0, 0)])
    return failures


def main():
    ap = argparse.ArgumentParser()
    for name in ("--probe", "--manifests", "--corpus", "--expected"):
        ap.add_argument(name, required=True)
    a = ap.parse_args()
    probe = os.path.abspath(a.probe)
    work = tempfile.mkdtemp()
    try:
        failures = controls(probe, work)
    finally:
        shutil.rmtree(work)
    for f in failures:
        print("check-score: FAIL: " + f, file=sys.stderr)
    if failures:
        return 1
    rows, _ = scoring.score(probe, a.manifests, a.corpus)
    got = scoring.table(rows)
    with open(a.expected, encoding="utf-8") as f:
        want = f.read()
    if got != want:
        print("check-score: FAIL: the score differs from %s\n--- expected\n%s--- got\n%s" % (a.expected, want, got),
              file=sys.stderr)
        return 1
    print("check-score: %d files scored as expected; the scorer refuses a missing or altered corpus" % rows[-1][1])
    return 0


if __name__ == "__main__":
    sys.exit(main())
