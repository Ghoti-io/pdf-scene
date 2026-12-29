# SPDX-License-Identifier: LGPL-3.0-only
#
# Copyright (C) 2026 Corey Pennycuff
#
# This file is part of Ghoti.io PDF Scene.
#
# Ghoti.io PDF Scene is free software: you can redistribute it and/or modify it under
# the terms of the GNU Lesser General Public License version 3 as published by
# the Free Software Foundation.
#
# Ghoti.io PDF Scene is distributed in the hope that it will be useful, but WITHOUT
# ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS
# FOR A PARTICULAR PURPOSE.  See the GNU Lesser General Public License for more
# details.
#
# You should have received a copy of the GNU Lesser General Public License
# along with this program.  If not, see <https://www.gnu.org/licenses/>.
"""Write random functions of the four types, twice: as a PDF for the library
and as PostScript for Ghostscript, with the inputs to try them at.

    make.py DIRECTORY [SEED]
"""

import random
import re
import sys

COUNT = 400
POINTS = 12


def num(value):
    return f"{value:.6f}".rstrip("0").rstrip(".") if value % 1 else str(int(value))


def numbers(values):
    return "[" + " ".join(num(v) for v in values) + "]"


def dyadic(rng, low=-4, high=4):
    """A value both programs hold exactly."""
    return rng.randrange(low * 16, high * 16 + 1) / 16


class Function:
    """A function's dictionary in both writings."""

    def __init__(self, pdf, ps, inputs, stream=None):
        self.pdf, self.ps, self.inputs, self.stream = pdf, ps, inputs, stream


def exponential(rng, outputs=None):
    outputs = outputs or rng.randint(1, 4)
    n = rng.choice([1, 2, 3, 0.5, 1.5, 0.25])
    text = (f"/FunctionType 2 /Domain [0 1] /N {num(n)}"
            f" /C0 {numbers([dyadic(rng) for _ in range(outputs)])}"
            f" /C1 {numbers([dyadic(rng) for _ in range(outputs)])}")
    return Function(f"<<{text}>>", f"<<{text}>>", 1)


def stitched(rng):
    parts = rng.randint(2, 4)
    outputs = rng.randint(1, 14)
    bounds = sorted(rng.sample(range(1, 16), parts - 1))
    inner = " ".join(exponential(rng, outputs).pdf for _ in range(parts))
    encode = []
    for _ in range(parts):
        encode += rng.choice([[0, 1], [1, 0], [0.25, 0.75]])
    text = (f"/FunctionType 3 /Domain [0 1] /Functions [{inner}]"
            f" /Bounds {numbers([b / 16 for b in bounds])}"
            f" /Encode {numbers(encode)}")
    return Function(f"<<{text}>>", f"<<{text}>>", 1)


def sampled(rng):
    inputs = rng.choice([1, 1, 2, 3])
    outputs = rng.randint(1, 4)
    bits = rng.choice([1, 2, 4, 8, 12, 16, 24, 32])
    size = [rng.randint(2, 5) for _ in range(inputs)]
    count = outputs
    for s in size:
        count *= s
    packed = 0
    for _ in range(count):
        packed = packed << bits | rng.getrandbits(bits)
    pad = -count * bits % 8
    data = (packed << pad).to_bytes((count * bits + pad) // 8, "big")
    text = (f"/FunctionType 0 /Domain {numbers([0, 1] * inputs)}"
            f" /Range {numbers([-4, 4] * outputs)} /Size {numbers(size)}"
            f" /BitsPerSample {bits}")
    if rng.random() < 0.4:
        encode = []
        for s in size:
            encode += rng.choice([[s - 1, 0], [0, s - 1], [0.5, s - 1]])
        text += f" /Encode {numbers(encode)}"
    if rng.random() < 0.4:
        text += f" /Decode {numbers([dyadic(rng) for _ in range(2 * outputs)])}"
    return Function(text, f"<<{text} /DataSource <{data.hex()}>>>", inputs,
                    data)


def program(rng, depth, stack, steps):
    """Words over a stack of reals only, of the depth given; returns the words
    and the depth after.

    Two forms are left out, on which Ghostscript 10.05 departs from the
    PostScript reference: `not` of a boolean, which it takes as of an integer,
    and `cvi` of a number out of range, which it takes as the nearest."""
    words = []
    for _ in range(steps):
        kind = rng.randrange(8 if depth < 1 else 7)
        if stack == 0:
            kind = 0
        if kind == 0 and stack < 12:
            words.append(num(dyadic(rng)))
            stack += 1
        elif kind == 1:
            words.append(rng.choice(
                ["neg", "abs", "floor", "ceiling", "round", "truncate",
                 "cvi", "cvr", "sin", "cos", "abs sqrt", "abs 1 add ln",
                 "abs 1 add log"]))
        elif kind == 2 and stack >= 2:
            words.append(rng.choice(
                ["add", "sub", "mul", "exch atan", "abs 1 add div",
                 "cvi exch cvi exch and", "cvi exch cvi exch or",
                 "cvi exch cvi exch xor", "cvi abs 1 add exch cvi exch idiv",
                 "cvi abs 1 add exch cvi exch mod"]))
            stack -= 1
        elif kind == 3:
            words.append(rng.choice(
                ["cvi 2 bitshift", "cvi abs -2 bitshift", "cvi not",
                 "abs 2 exp", "10 mul round", "4 div"]))
        elif kind == 4:
            choice = rng.choice(["dup", "exch", "pop", "copy", "index",
                                 "roll"])
            if choice == "dup" and stack < 12:
                words.append("dup")
                stack += 1
            elif choice == "exch" and stack >= 2:
                words.append("exch")
            elif choice == "pop" and stack >= 2:
                words.append("pop")
                stack -= 1
            elif choice == "copy" and stack >= 2 and stack < 10:
                words.append("2 copy")
                stack += 2
            elif choice == "index" and stack < 12:
                words.append(f"{rng.randrange(stack)} index")
                stack += 1
            elif choice == "roll" and stack >= 2:
                n = rng.randint(2, stack)
                words.append(f"{n} {rng.randint(-3, 3)} roll")
        elif kind == 5:
            words.append("dup " + rng.choice(
                ["0 gt", "0 ge", "1 lt", "1 le", "0 eq", "0 ne",
                 ])
                + " { 1 add } { 2 mul } ifelse")
        elif kind == 6:
            words.append("dup 0 gt { neg } if")
        else:
            test = "dup " + num(dyadic(rng)) + " gt"
            one, a = program(rng, depth + 1, stack, 3)
            two, b = program(rng, depth + 1, stack, 3)
            # Both ways must leave as many.
            level = min(a, b)
            one += " pop" * (a - level)
            two += " pop" * (b - level)
            words.append(f"{test} {{ {one} }} {{ {two} }} ifelse")
            stack = level
    return " ".join(words), stack


def calculator(rng):
    inputs = rng.randint(1, 14)
    words, depth = program(rng, 0, inputs, rng.randint(1, 14))
    if depth == 0:
        words, depth = words + " 1", 1
    outputs = min(depth, 4)
    body = f"{{ {words} }}"
    text = (f"/FunctionType 4 /Domain {numbers([-4, 4] * inputs)}"
            f" /Range {numbers([-1000, 1000] * outputs)}")
    return Function(text, f"<<{text} /Function {body}>>", inputs,
                    body.encode())


def main():
    directory = sys.argv[1]
    ranges = []
    rng = random.Random(int(sys.argv[2]) if len(sys.argv) > 2 else 1)
    out = bytearray(b"%PDF-1.7\n1 0 obj\n<</Type /Catalog>>\nendobj\n")
    offsets = [9]
    points = []
    script = []
    for index in range(COUNT):
        number = index + 2
        kind = index % 4
        f = (sampled, exponential, stitched, calculator)[kind](rng)
        offsets.append(len(out))
        out += f"{number} 0 obj\n".encode()
        if f.stream is None:
            out += f.pdf.encode()
        else:
            out += f"<<{f.pdf} /Length {len(f.stream)}>>\nstream\n".encode()
            out += f.stream + b"\nendstream"
        out += b"\nendobj\n"
        # Ghostscript has a limit on the size of a calculator's program.
        script.append(f"/f null def {{ /f {f.ps} .buildfunction def }} "
                      "stopped { clear } if")
        found = re.search(r"/Range \[([^]]*)\]", f.pdf)
        ranges.append(f"{number} {found.group(1) if found else ''}")
        low, high = (-4, 4) if kind == 3 else (0, 1)
        for _ in range(POINTS):
            values = [rng.randrange(low * 16, high * 16 + 1) / 16
                      for _ in range(f.inputs)]
            if kind == 2:
                # Not on a bound, which Ghostscript gives to the part below
                # and ISO 32000-1 7.10.4 to the part above.
                values = [(rng.randrange(16) * 2 + 1) / 32]
            text = " ".join(num(v) for v in values)
            points.append(f"{number} {text}")
            script.append(f"/f load null eq {{ ({number} refused\\n) print }} {{ "
                          f"{{ ({number}) print [ {text} f ] {{ ( ) print "
                          "=only } forall (\\n) print } stopped "
                          "{ ( error\\n) print } if clear } ifelse")
    at = len(out)
    out += f"xref\n0 {len(offsets) + 1}\n0000000000 65535 f \n".encode()
    for offset in offsets:
        out += f"{offset:010} 00000 n \n".encode()
    out += (f"trailer\n<</Size {len(offsets) + 1} /Root 1 0 R>>\n"
            f"startxref\n{at}\n%%EOF\n").encode()
    with open(f"{directory}/functions.pdf", "wb") as file:
        file.write(out)
    with open(f"{directory}/ranges", "w") as file:
        file.write("\n".join(ranges) + "\n")
    with open(f"{directory}/points", "w") as file:
        file.write("\n".join(points) + "\n")
    with open(f"{directory}/functions.ps", "w") as file:
        file.write("\n".join(script) + "\nquit\n")


if __name__ == "__main__":
    main()
