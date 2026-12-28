#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-only
#
# Copyright (C) 2026 Corey Pennycuff
#
# This file is part of Ghoti.io PDF Scene.
"""Fetch third-party files by pin, and check them.

    python3 tools/pins.py fetch DIR DEST      fetch what DIR/sources.txt names into DEST
    python3 tools/pins.py verify DIR DEST     fail unless DEST holds every pinned file as pinned
    python3 tools/pins.py pin DIR DEST        (maintainer) rewrite the manifests from DEST

DIR/sources.txt has one source per line, tab-separated:

    name  kind  url  commit  patterns

``kind`` is ``file`` (one download; commit and patterns are ``-``) or ``git``
(one commit of a repository; ``patterns`` are comma-separated sparse-checkout
patterns, ``!`` excludes).  DIR/NAME.sha256 pins every file of a source, one
``sha256  size  path`` per line.  Only the pins are committed, never the files.
"""
import hashlib
import os
import shutil
import subprocess
import sys
import urllib.request

AGENT = "pinned-fetch"


def die(msg):
    sys.exit("pins: " + msg)


def sources(d):
    path = os.path.join(d, "sources.txt")
    out = []
    with open(path, encoding="utf-8") as f:
        for line in f:
            line = line.rstrip("\n")
            if not line.strip() or line.startswith("#"):
                continue
            fields = line.split("\t")
            if len(fields) != 5:
                die("%s: not five tab-separated fields: %r" % (path, line))
            out.append(dict(zip(("name", "kind", "url", "commit", "patterns"), fields)))
    if not out:
        die("%s lists no source" % path)
    return out


def manifest(d, name):
    path = os.path.join(d, name + ".sha256")
    out = []
    with open(path, encoding="utf-8") as f:
        for line in f:
            digest, size, rel = line.rstrip("\n").split("  ", 2)
            out.append((rel, int(size), digest))
    if not out:
        die("%s pins no file" % path)
    return out


def digest_of(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for block in iter(lambda: f.read(1 << 20), b""):
            h.update(block)
    return h.hexdigest()


def problems(root, entries):
    """What is wrong with the files under root, one line each."""
    bad = []
    for rel, size, digest in entries:
        path = os.path.join(root, rel)
        if not os.path.isfile(path):
            bad.append("missing: " + path)
        elif os.path.getsize(path) != size or digest_of(path) != digest:
            bad.append("not as pinned: " + path)
    return bad


def git(root, *args):
    subprocess.run(["git", "-C", root] + list(args), check=True)


def fetch_one(src, root):
    shutil.rmtree(root, ignore_errors=True)
    os.makedirs(root)
    if src["kind"] == "file":
        name = src["url"].rsplit("/", 1)[1]
        req = urllib.request.Request(src["url"], headers={"User-Agent": AGENT})
        with urllib.request.urlopen(req, timeout=120) as r, open(os.path.join(root, name), "wb") as out:
            shutil.copyfileobj(r, out)
        return
    if src["kind"] != "git":
        die("unknown kind " + src["kind"])
    git(root, "init", "-q")
    git(root, "config", "core.autocrlf", "false")
    git(root, "remote", "add", "origin", src["url"])
    git(root, "sparse-checkout", "set", "--no-cone", *src["patterns"].split(","))
    git(root, "fetch", "-q", "--depth", "1", "--filter=blob:none", "origin", src["commit"])
    git(root, "checkout", "-q", "FETCH_HEAD")
    shutil.rmtree(os.path.join(root, ".git"))


def files_under(root):
    for dirpath, dirs, names in os.walk(root):
        dirs[:] = [x for x in dirs if x != ".git"]
        for n in names:
            path = os.path.join(dirpath, n)
            if os.path.isfile(path) and not os.path.islink(path):
                yield os.path.relpath(path, root).replace(os.sep, "/")


def main(argv):
    if len(argv) != 4 or argv[1] not in ("fetch", "verify", "pin"):
        die("usage: pins.py fetch|verify|pin DIR DEST")
    _, verb, d, dest = argv
    status = 0
    for src in sources(d):
        root = os.path.join(dest, src["name"])
        if verb == "pin":
            if not os.path.isdir(root):
                fetch_one(src, root)
            rels = sorted(files_under(root))
            if not rels:
                die("nothing to pin under " + root)
            with open(os.path.join(d, src["name"] + ".sha256"), "w", encoding="utf-8", newline="\n") as f:
                for rel in rels:
                    path = os.path.join(root, rel)
                    f.write("%s  %d  %s\n" % (digest_of(path), os.path.getsize(path), rel))
            print("pinned  %-12s %d files" % (src["name"], len(rels)))
            continue
        entries = manifest(d, src["name"])
        bad = problems(root, entries)
        if bad and verb == "fetch":
            print("fetch   %s" % src["name"], flush=True)
            fetch_one(src, root)
            bad = problems(root, entries)
            if bad:
                shutil.rmtree(root)
        if bad:
            status = 1
            for line in bad[:20]:
                print("pins: " + line, file=sys.stderr)
            print("pins: %s: %d of %d files wrong" % (src["name"], len(bad), len(entries)), file=sys.stderr)
        else:
            print("have    %-12s %d files" % (src["name"], len(entries)))
    return status


if __name__ == "__main__":
    sys.exit(main(sys.argv))
