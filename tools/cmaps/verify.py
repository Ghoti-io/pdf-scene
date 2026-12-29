#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-only
#
# Copyright (C) 2026 Corey Pennycuff
#
# This file is part of Ghoti.io PDF Scene.
"""Check that the library reads data/cmaps.bin as Adobe's files say.

Every code of every range of every CMap is looked up through `probe`, and the
CID or characters compared with what a second, line-by-line reading of the
source file gives.  The data is also made again and compared byte for byte.
"""
import pathlib
import re
import subprocess
import sys
import tempfile

HEX = r"<([0-9a-fA-F]+)>"


def cid_map(path, directory):
    """code -> CID, keyed by (width, code), with what it builds on."""
    table, mode, vertical = {}, None, None
    for line in path.read_text("latin-1").split("\n"):
        line = line.split("%")[0].strip()
        used = re.match(r"/(\S+) usecmap", line)
        if used:
            table, vertical = cid_map(directory / used.group(1), directory)
        elif re.match(r"/WMode (\d)", line):
            vertical = line.split()[1] == "1"
        elif line.endswith(("begincidrange", "begincidchar")):
            mode = "range" if line.endswith("range") else "char"
        elif line.startswith("end"):
            mode = None
        elif mode:
            codes = re.findall(HEX, line)
            cid = int(line.split()[-1])
            low, high = codes[0], codes[-1]
            width = len(low) // 2
            for i, code in enumerate(range(int(low, 16), int(high, 16) + 1)):
                table[width, code] = cid + i
    return table, bool(vertical)


def unicode_map(path):
    table, mode = {}, None

    def text(value, step):
        data = bytes.fromhex(value)
        units = data[:-2] + ((int.from_bytes(data[-2:], "big") + step)
                             & 0xFFFF).to_bytes(2, "big")
        return [ord(c) for c in units.decode("utf-16-be", "surrogatepass")]

    for line in path.read_text("latin-1").split("\n"):
        line = line.split("%")[0].strip()
        if line.endswith(("beginbfrange", "beginbfchar")):
            mode = line.split("begin")[1]
        elif line.startswith("end"):
            mode = None
        elif mode:
            values = re.findall(HEX, line)
            if mode == "bfchar":
                table[int(values[0], 16)] = text(values[1], 0)
            else:
                for i, code in enumerate(range(int(values[0], 16),
                                               int(values[1], 16) + 1)):
                    table[code] = text(values[2], i)
    return table


def main():
    probe, data, sources = sys.argv[1], pathlib.Path(sys.argv[2]), \
        pathlib.Path(sys.argv[3])
    here = pathlib.Path(__file__).parent
    cmaps = sources / "cmap-resources"
    mappings = sources / "mapping-resources-pdf"
    if not cmaps.is_dir() or not mappings.is_dir():
        sys.exit("check-cmaps: run tools/cmaps/fetch.sh first")
    with tempfile.TemporaryDirectory() as scratch:
        again = pathlib.Path(scratch) / "cmaps.bin"
        subprocess.run([sys.executable, "-I", here / "generate.py", cmaps,
                        mappings, again], check=True, capture_output=True)
        if again.read_bytes() != data.read_bytes():
            sys.exit("check-cmaps: %s is not what the sources make" % data)
    asked, expected = [], []
    codes = maps = 0
    for directory in sorted(cmaps.glob("Adobe-*/CMap")):
        if directory.parent.name.startswith(("Adobe-Identity",
                                             "Adobe-Manga")):
            continue
        for path in sorted(directory.iterdir()):
            if path.name.startswith("Identity-"):
                continue
            table, vertical = cid_map(path, directory)
            maps += 1
            asked.append("cid %s" % path.name)
            expected.append("vertical %d" % vertical)
            for (width, code), cid in sorted(table.items()):
                asked.append("%0*x" % (width * 2, code))
                expected.append(str(cid))
                codes += 1
    for path in sorted((mappings / "pdf2unicode").iterdir()):
        maps += 1
        asked.append("unicode %s" % path.name)
        expected.append("ok")
        for code, characters in sorted(unicode_map(path).items()):
            asked.append("%x" % code)
            expected.append(" ".join(map(str, characters)))
            codes += 1
    done = subprocess.run([probe, data], input="\n".join(asked) + "\n",
                          capture_output=True, text=True)
    got = done.stdout.split("\n")[:-1]
    if done.returncode or len(got) != len(expected):
        sys.exit("check-cmaps: the probe answered %d of %d" %
                 (len(got), len(expected)))
    wrong = [(a, e, g) for a, e, g in zip(asked, expected, got) if e != g]
    if wrong:
        sys.exit("check-cmaps: %d of %d differ; first: %s wants %s, got %s" %
                 ((len(wrong), len(asked)) + wrong[0]))
    print("check-cmaps: %d maps, %d codes as the sources give them" %
          (maps, codes))


if __name__ == "__main__":
    main()
