#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-only
#
# Copyright (C) 2026 Corey Pennycuff
#
# This file is part of Ghoti.io PDF Scene.
"""Score the library over the pinned corpora.

Every file a manifest pins is in the denominator, a refused one included.  A
file that is missing or is not as pinned fails the run: a score over whatever
happens to be there measures nothing.  --list writes one line per pinned file.
"""
import argparse
import concurrent.futures
import os
import subprocess
import sys

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), ".."))
import pins  # noqa: E402

COLUMNS = ("corpus", "files", "unopened", "crashed", "pages", "rendered", "refused")


def verdict(probe, path):
    """(state, pages, rendered); state is opened, unopened, unread or crashed."""
    try:
        r = subprocess.run([probe, path], stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, timeout=60)
    except subprocess.TimeoutExpired:
        return ("crashed", 0, 0)
    if r.returncode == 0:
        words = r.stdout.split()
        if len(words) == 2 and all(w.isdigit() for w in words):
            return ("opened", int(words[0]), int(words[1]))
        return ("crashed", 0, 0)
    return ({1: "unopened", 2: "unread"}.get(r.returncode, "crashed"), 0, 0)


def score(probe, manifests, corpus):
    """(rows, per-file list); raises SystemExit on a missing or altered file."""
    rows, listing = [], []
    for src in pins.sources(manifests):
        name = src["name"]
        root = os.path.join(corpus, name)
        entries = [e for e in pins.manifest(manifests, name)]
        bad = pins.problems(root, entries)
        if bad:
            for line in bad[:10]:
                print("score: " + line, file=sys.stderr)
            sys.exit("score: %s: %d of %d pinned files are not there as pinned; run tools/corpus/fetch.sh"
                     % (name, len(bad), len(entries)))
        files = [rel for rel, _, _ in entries if rel.lower().endswith(".pdf")]
        if not files:
            sys.exit("score: %s pins no PDF file" % name)
        with concurrent.futures.ThreadPoolExecutor(max_workers=os.cpu_count() or 4) as ex:
            verdicts = list(ex.map(lambda rel: verdict(probe, os.path.join(root, rel)), files))
        states = [v[0] for v in verdicts]
        if "unread" in states:
            sys.exit("score: %s: the probe could not read %s" % (name, files[states.index("unread")]))
        listing += ["%s\t%d\t%d\t%s\t%s" % (v + (name, rel)) for rel, v in zip(files, verdicts)]
        pages = sum(v[1] for v in verdicts)
        rendered = sum(v[2] for v in verdicts)
        rows.append((name, len(files), states.count("unopened"), states.count("crashed"),
                     pages, rendered, pages - rendered))
    total = tuple(["total"] + [sum(r[i] for r in rows) for i in range(1, len(COLUMNS))])
    return rows + [total], listing


def table(rows):
    return "".join("%-10s %7s %9s %8s %7s %9s %8s\n" % tuple(r) for r in [COLUMNS] + rows)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--probe", required=True)
    ap.add_argument("--manifests", required=True)
    ap.add_argument("--corpus", required=True)
    ap.add_argument("--list", default="build/score.tsv")
    a = ap.parse_args()
    rows, listing = score(a.probe, a.manifests, a.corpus)
    os.makedirs(os.path.dirname(a.list) or ".", exist_ok=True)
    with open(a.list, "w", encoding="utf-8") as f:
        f.write("\n".join(listing) + "\n")
    sys.stdout.write(table(rows))
    print("every file: " + a.list)


if __name__ == "__main__":
    main()
