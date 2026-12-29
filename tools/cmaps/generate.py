#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-only
#
# Copyright (C) 2026 Corey Pennycuff
#
# This file is part of Ghoti.io PDF Scene.
"""Make data/cmaps.bin from Adobe's CMap resources.

The format, little-endian:

  "GPCM", u32 version (1), u32 count
  count times: u32 name offset, u32 name length, u32 body offset,
  u32 body length, u32 kind; sorted by name

A body of kind 0 is a CID map: u8 flags (1: writes downwards), u8 length of
the name of the map it builds on and that name, then the codespace ranges and
the CID ranges, each list preceded by its count.  A codespace range is u8
width, then the low and high bytes.  A CID range is u8 head (bits 0-1: width
less one; 4: a notdef range; 8: one code), the low code's distance from one
past the range before, high less low unless one code, and the CID's distance
from one past the CIDs of the range before.  Numbers are base-128, the low
digit first, the high bit of a byte saying another follows; distances are
zig-zag coded.

A body of kind 1 is the text of a CMap, without its comments: the maps from a
character collection's CIDs to Unicode.
"""
import pathlib
import re
import struct
import sys

COLLECTIONS = ("Adobe-CNS1-7", "Adobe-GB1-6", "Adobe-Japan1-7",
               "Adobe-Korea1-2", "Adobe-KR-9")
UNICODE_MAPS = ("Adobe-CNS1-UCS2", "Adobe-GB1-UCS2", "Adobe-Japan1-UCS2",
                "Adobe-Korea1-UCS2", "Adobe-KR-UCS2")
# Built into the library.
BUILT_IN = ("Identity-H", "Identity-V")

TOKEN = re.compile(rb"<[0-9a-fA-F\s]*>|<<|>>|\(.*?\)|/[^\s()<>\[\]{}/%]*"
                   rb"|[^\s()<>\[\]{}/%]+|[\[\]{}]", re.S)


def tokens(data):
    return TOKEN.findall(re.sub(rb"%[^\r\n]*", b"", data))


def number(value):
    out = bytearray()
    while True:
        out.append(value & 0x7F | (0x80 if value > 0x7F else 0))
        value >>= 7
        if not value:
            return bytes(out)


def distance(value):
    return number(value * 2 if value >= 0 else -value * 2 - 1)


def code(token):
    digits = re.sub(rb"\s", b"", token[1:-1])
    return int(digits, 16), (len(digits) + 1) // 2


def parse(path):
    """The vertical flag, the parent, the spaces and the ranges of a CMap."""
    words = tokens(path.read_bytes())
    vertical, parent, spaces, ranges = False, b"", [], []
    i = 0
    while i < len(words):
        word = words[i]
        if word == b"usecmap":
            parent = words[i - 1][1:]
        elif word == b"/WMode" and words[i + 2] == b"def":
            vertical = words[i + 1] == b"1"
        elif word == b"begincodespacerange":
            i += 1
            while words[i] != b"endcodespacerange":
                (low, width), (high, _) = code(words[i]), code(words[i + 1])
                spaces.append((width, low, high))
                i += 2
        elif word in (b"begincidrange", b"beginnotdefrange",
                      b"begincidchar", b"beginnotdefchar"):
            single = word.endswith(b"char")
            end = b"end" + word[5:]
            i += 1
            while words[i] != end:
                low, width = code(words[i])
                high = low if single else code(words[i + 1])[0]
                i += 1 if single else 2
                ranges.append((width, low, high, int(words[i]),
                               b"notdef" in word))
                i += 1
        i += 1
    return vertical, parent, spaces, ranges


def cid_body(path):
    vertical, parent, spaces, ranges = parse(path)
    out = bytearray([vertical, len(parent)]) + parent + number(len(spaces))
    for width, low, high in spaces:
        out += bytes([width]) + low.to_bytes(width, "big")
        out += high.to_bytes(width, "big")
    out += number(len(ranges))
    next_code = next_cid = 0
    for width, low, high, cid, notdef in ranges:
        single = low == high
        out.append(width - 1 | (4 if notdef else 0) | (8 if single else 0))
        out += distance(low - next_code)
        if not single:
            out += number(high - low)
        out += distance(cid - next_cid)
        next_code = high + 1
        next_cid = cid if notdef else cid + high - low + 1
    return bytes(out)


def pack(entries):
    entries = sorted(entries)
    at = 12 + 20 * len(entries)
    directory, bodies = bytearray(), bytearray()
    for name, kind, body in entries:
        directory += struct.pack("<IIIII", at, len(name), at + len(name),
                                 len(body), kind)
        bodies += name + body
        at += len(name) + len(body)
    return (b"GPCM" + struct.pack("<II", 1, len(entries)) + directory +
            bodies)


def main():
    if len(sys.argv) != 4:
        sys.exit("usage: generate.py CMAP-RESOURCES MAPPING-RESOURCES OUT")
    cmaps, mappings = pathlib.Path(sys.argv[1]), pathlib.Path(sys.argv[2])
    entries = []
    for collection in COLLECTIONS:
        for path in sorted((cmaps / collection / "CMap").iterdir()):
            if path.name not in BUILT_IN:
                entries.append((path.name.encode(), 0, cid_body(path)))
    for name in UNICODE_MAPS:
        text = (mappings / "pdf2unicode" / name).read_bytes()
        stripped = re.sub(rb"%[^\n]*\n", b"", text)
        entries.append((name.encode(), 1, stripped))
    pathlib.Path(sys.argv[3]).write_bytes(pack(entries))
    print("cmaps: %d maps" % len(entries))


if __name__ == "__main__":
    main()
