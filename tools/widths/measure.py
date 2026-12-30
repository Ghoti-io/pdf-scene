#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-only
# Copyright (C) 2026 Corey Pennycuff
"""Write src/text/widths.c: the advance widths of Helvetica and Times, as PDF
readers lay text out in them.

    measure.py <empty working directory> > src/text/widths.c

A page that names one of the standard fonts and states no widths leaves them to
the reader.  This writes such pages, one character and then an H to a line, and
takes each character's width from where three readers put what follows it:
PDFium (pypdfium2), MuPDF (mutool) and Poppler (pdftotext), which must be
installed.  No font file is read.

A reader that lacks a character gives it the space's width or none, so such an
answer counts only where no reader says otherwise.  Then a width two readers
agree on is kept, and where none do, Poppler's, or else MuPDF's.  Every
disagreement is listed on standard error.
"""
import collections
import html
import math
import re
import subprocess
import sys

FAMILIES = ["Helvetica", "Helvetica-Bold", "Helvetica-Oblique",
            "Helvetica-BoldOblique", "Times-Roman", "Times-Bold",
            "Times-Italic", "Times-BoldItalic"]
COURIERS = ["Courier", "Courier-Bold", "Courier-Oblique",
            "Courier-BoldOblique"]

# In MacRomanEncoding, and no part of the standard fonts' character set.
OUTSIDE = {0x3A9, 0x3C0, 0x220F, 0x221E, 0x222B, 0x2248, 0xF8FF}

# The codes where PDF's MacRomanEncoding is not the Macintosh's own.
NOT_MAC_ROMAN = {"mac_roman": OUTSIDE | {0x20AC, 0x2202, 0x2206, 0x2211,
                                         0x221A, 0x2260, 0x2264, 0x2265,
                                         0x25CA}}

SIZE, LEFT, PITCH, PER_PAGE, TALL = 100, 100, 150, 90, 14000

# The glyphs of the standard Latin set that no base encoding holds, by the
# names the Adobe glyph list gives them.
EXTRAS = """
Amacron 100 amacron 101 Abreve 102 abreve 103 Aogonek 104 aogonek 105
Cacute 106 cacute 107 Ccaron 10C ccaron 10D Dcaron 10E dcaron 10F
Dcroat 110 dcroat 111 Emacron 112 emacron 113 Edotaccent 116 edotaccent 117
Eogonek 118 eogonek 119 Ecaron 11A ecaron 11B Gbreve 11E gbreve 11F
Gcommaaccent 122 gcommaaccent 123 Imacron 12A imacron 12B Iogonek 12E
iogonek 12F Idotaccent 130 Kcommaaccent 136 kcommaaccent 137 Lacute 139
lacute 13A Lcommaaccent 13B lcommaaccent 13C Lcaron 13D lcaron 13E
Nacute 143 nacute 144 Ncommaaccent 145 ncommaaccent 146 Ncaron 147
ncaron 148 Omacron 14C omacron 14D Ohungarumlaut 150 ohungarumlaut 151
Racute 154 racute 155 Rcommaaccent 156 rcommaaccent 157 Rcaron 158
rcaron 159 Sacute 15A sacute 15B Scedilla 15E scedilla 15F Tcommaaccent 162
tcommaaccent 163 Tcaron 164 tcaron 165 Umacron 16A umacron 16B Uring 16E
uring 16F Uhungarumlaut 170 uhungarumlaut 171 Uogonek 172 uogonek 173
Zacute 179 zacute 17A Zdotaccent 17B zdotaccent 17C Scommaaccent 218
scommaaccent 219 Delta 2206 partialdiff 2202 summation 2211 radical 221A
notequal 2260 lessequal 2264 greaterequal 2265 lozenge 25CA minus 2212
""".split()

# StandardEncoding, where it is not ASCII.
STANDARD_HIGH = dict(zip(
    [0x27, 0x60] + list(range(0xA1, 0xB0)) + [0xB1, 0xB2, 0xB3, 0xB4, 0xB6,
    0xB7, 0xB8, 0xB9, 0xBA, 0xBB, 0xBC, 0xBD, 0xBF] + list(range(0xC1, 0xC9))
    + [0xCA, 0xCB, 0xCD, 0xCE, 0xCF, 0xD0, 0xE1, 0xE3, 0xE8, 0xE9, 0xEA,
    0xEB, 0xF1, 0xF5, 0xF8, 0xF9, 0xFA, 0xFB],
    "\u2019\u2018\u00a1\u00a2\u00a3\u2044\u00a5\u0192\u00a7\u00a4'"
    "\u201c\u00ab\u2039\u203a\ufb01\ufb02\u2013\u2020\u2021\u00b7\u00b6\u2022"
    "\u201a\u201e\u201d\u00bb\u2026\u2030\u00bf`\u00b4\u02c6\u02dc\u00af\u02d8"
    "\u02d9\u00a8\u02da\u00b8\u02dd\u02db\u02c7\u2014\u00c6\u00aa\u0141\u00d8"
    "\u0152\u00ba\u00e6\u0131\u0142\u00f8\u0153\u00df"))


def passes():
    """Each encoding to measure: its entry, and the characters of its codes."""
    for name, codec in (("WinAnsiEncoding", "cp1252"),
                        ("MacRomanEncoding", "mac_roman")):
        codes = {}
        for code in range(0x20, 0x100):
            try:
                c = bytes([code]).decode(codec)
            except UnicodeDecodeError:
                continue
            # A space and a hyphen stand in for their other forms.
            if (code != 0x7F and ord(c) not in NOT_MAC_ROMAN.get(codec, ())
                    and not (codec == "cp1252" and code in (0xA0, 0xAD))):
                codes[code] = ord(c)
        yield "/" + name, codes
    standard = {c: c for c in range(0x20, 0x7F)}
    standard.update({k: ord(v) for k, v in STANDARD_HIGH.items()})
    yield "/StandardEncoding", standard
    names, codes = [], {}
    for i in range(0, len(EXTRAS), 2):
        codes[0x80 + i // 2] = int(EXTRAS[i + 1], 16)
        names.append("/" + EXTRAS[i])
    codes[ord("H")] = ord("H")
    yield "<</Differences [72 /H 128 %s]>>" % " ".join(names), codes


def document(font):
    """The test pages of `font`, and what each line of each page shows."""
    pages, lines, encodings = [], [], []
    for index, (encoding, codes) in enumerate(passes()):
        encodings.append(encoding)
        # HH first, which tells how wide the H after each character is.
        shown = [(ord("H"), ord("H"))] + sorted(codes.items())
        for start in range(0, len(shown), PER_PAGE):
            pages.append(index)
            lines.append(shown[start:start + PER_PAGE])
    objects = ["<</Type /Catalog /Pages 2 0 R>>", None]
    for encoding in encodings:
        objects.append("<</Type /Font /Subtype /Type1 /BaseFont /%s "
                       "/Encoding %s>>" % (font, encoding))
    kids = []
    for index, page in zip(pages, lines):
        body = "".join(
            "BT /F %d Tf %d %d Td <%02X48> Tj ET\n"
            % (SIZE, LEFT, TALL - PITCH * (k + 1), code)
            for k, (code, _) in enumerate(page))
        kids.append("%d 0 R" % (len(objects) + 1))
        objects.append("<</Type /Page /Parent 2 0 R /MediaBox [0 0 600 %d] "
                       "/Contents %d 0 R /Resources <</Font <</F %d 0 R>>>>>>"
                       % (TALL, len(objects) + 2, 3 + index))
        objects.append("<</Length %d>>\nstream\n%s\nendstream"
                       % (len(body), body))
    objects[1] = "<</Type /Pages /Kids [%s] /Count %d>>" % (" ".join(kids),
                                                           len(kids))
    out, offsets = b"%PDF-1.7\n", []
    for i, o in enumerate(objects):
        offsets.append(len(out))
        out += b"%d 0 obj\n%s\nendobj\n" % (i + 1, o.encode("ascii"))
    table = len(out)
    out += b"xref\n0 %d\n0000000000 65535 f \n" % (len(objects) + 1)
    out += b"".join(b"%010d 00000 n \n" % o for o in offsets)
    out += b"trailer\n<</Size %d /Root 1 0 R>>\nstartxref\n%d\n%%%%EOF\n" % (
        len(objects) + 1, table)
    return out, lines


def pdfium(path, lines):
    """Where each line's H begins, by page and line."""
    import ctypes
    import pypdfium2
    import pypdfium2.raw as raw
    document = pypdfium2.PdfDocument(path)
    found = {}
    for p in range(len(lines)):
        text = document[p].get_textpage()
        x, y = ctypes.c_double(), ctypes.c_double()
        for i in range(text.count_chars()):
            if raw.FPDFText_GetUnicode(text.raw, i) != ord("H"):
                continue
            raw.FPDFText_GetCharOrigin(text.raw, i, x, y)
            key = (p, round((TALL - y.value) / PITCH) - 1)
            found[key] = max(found.get(key, 0), x.value)
    return {k: v - LEFT for k, v in found.items()}


def mupdf(path, lines):
    out = subprocess.run(["mutool", "draw", "-q", "-F", "stext", path],
                         check=True, capture_output=True).stdout.decode()
    found = {}
    for p, page in enumerate(out.split("<page ")[1:]):
        for m in re.finditer(r'<char [^>]*?x="([-\d.]+)" y="([-\d.]+)"[^>]*?'
                             r'c="([^"]*)"', page):
            if html.unescape(m.group(3)) == "H":
                key = (p, round(float(m.group(2)) / PITCH) - 1)
                found[key] = max(found.get(key, 0), float(m.group(1)))
    return {k: v - LEFT for k, v in found.items()}


def poppler(path, lines):
    """Poppler places words, not characters: a line's word ends after the
    character and the H, unless the character left a gap and the H is a word
    of its own."""
    out = subprocess.run(["pdftotext", "-bbox", path, "-"], check=True,
                         capture_output=True).stdout.decode()
    words = {}
    for p, page in enumerate(out.split("<page ")[1:]):
        for m in re.finditer(r'<word xMin="([-\d.]+)" yMin="([-\d.]+)" '
                             r'xMax="([-\d.]+)" yMax="([-\d.]+)">([^<]*)<', page):
            middle = (float(m.group(2)) + float(m.group(4))) / 2
            key = (p, round(middle / PITCH) - 1)
            words.setdefault(key, []).append(
                (float(m.group(1)), float(m.group(3)), html.unescape(m.group(5))))
    found = {}
    h = max((x1 - x0) / 2 for x0, x1, word in words[(0, 0)] if word == "HH")
    for key, got in words.items():
        x0, x1, word = max(got)
        if word == "H" and x0 - LEFT > 1:
            found[key] = x0 - LEFT
        else:
            found[key] = x1 - LEFT - h
    return found


READERS = [("PDFium", pdfium), ("MuPDF", mupdf), ("Poppler", poppler)]


def measure(font, directory):
    """The width of each character the readers settle, in thousandths."""
    data, lines = document(font)
    path = "%s/%s.pdf" % (directory, font)
    with open(path, "wb") as f:
        f.write(data)
    got = [(name, read(path, lines)) for name, read in READERS]
    answers = {}
    for p, page in enumerate(lines):
        for k, (_, character) in enumerate(page):
            for name, widths in got:
                if (p, k) in widths:
                    width = math.floor(widths[(p, k)] * 1000 / SIZE + 0.5)
                    before = answers.setdefault(character, {}).setdefault(
                        name, width)
                    if before != width:
                        sys.stderr.write("%s U+%04X: %s gives %d and %d\n"
                                         % (font, character, name, before,
                                            width))
    space = answers[0x20]
    settled = {}
    for character, said in sorted(answers.items()):
        if character in OUTSIDE:
            continue
        counted = {name: w for name, w in said.items()
                   if w and (character < 0x7F or w != space.get(name))}
        counted = counted or {name: w for name, w in said.items() if w}
        common = collections.Counter(counted.values()).most_common(1)
        if common and common[0][1] >= 2:
            width = common[0][0]
        else:
            width = counted.get("Poppler", counted.get("MuPDF", 0))
        if len(set(said.values())) != 1 or len(said) != len(READERS):
            sys.stderr.write("%s U+%04X %s -> %d\n"
                             % (font, character, said, width))
        if width:
            settled[character] = width
    return settled


HEADER = """/*
 * SPDX-License-Identifier: LGPL-3.0-only
 *
 * Copyright (C) 2026 Corey Pennycuff
 *
 * This file is part of Ghoti.io PDF Scene.
 *
 * Ghoti.io PDF Scene is free software: you can redistribute it and/or modify it under
 * the terms of the GNU Lesser General Public License version 3 as published by
 * the Free Software Foundation.
 *
 * Ghoti.io PDF Scene is distributed in the hope that it will be useful, but WITHOUT
 * ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS
 * FOR A PARTICULAR PURPOSE.  See the GNU Lesser General Public License for more
 * details.
 *
 * You should have received a copy of the GNU Lesser General Public License
 * along with this program.  If not, see <https://www.gnu.org/licenses/>.
 */

/* Generated by tools/widths/measure.py; do not edit. */

#include "widths.h"

#include <string.h>

/* Thousandths of the size, by character: Helvetica's upright, bold, oblique
 * and bold oblique, then Times' roman, bold, italic and bold italic.  0 where
 * the readers did not settle one. */
static const struct {
  uint16_t character;
  uint16_t width[8];
} WIDTHS[] = {
"""

FOOTER = """};

/* The names a font goes by, and which of the twelve it is.  The names after
 * the standard ones are those Windows gives the fonts drawn to replace them,
 * which readers take for the same. */
static const struct {
  const char * name;
  int style;
} NAMES[] = {
    {"Helvetica", 0}, {"Helvetica-Bold", 1}, {"Helvetica-Oblique", 2},
    {"Helvetica-BoldOblique", 3}, {"Times-Roman", 4}, {"Times-Bold", 5},
    {"Times-Italic", 6}, {"Times-BoldItalic", 7}, {"Courier", 8},
    {"Courier-Bold", 9}, {"Courier-Oblique", 10},
    {"Courier-BoldOblique", 11}, {"Arial", 0}, {"ArialMT", 0},
    {"Arial,Bold", 1}, {"Arial-BoldMT", 1}, {"Arial,Italic", 2},
    {"Arial-ItalicMT", 2}, {"Arial,BoldItalic", 3},
    {"Arial-BoldItalicMT", 3}, {"TimesNewRoman", 4},
    {"TimesNewRomanPSMT", 4}, {"TimesNewRoman,Bold", 5},
    {"TimesNewRomanPS-BoldMT", 5}, {"TimesNewRoman,Italic", 6},
    {"TimesNewRomanPS-ItalicMT", 6}, {"TimesNewRoman,BoldItalic", 7},
    {"TimesNewRomanPS-BoldItalicMT", 7}, {"CourierNew", 8},
    {"CourierNewPSMT", 8}, {"CourierNew,Bold", 9},
    {"CourierNewPS-BoldMT", 9}, {"CourierNew,Italic", 10},
    {"CourierNewPS-ItalicMT", 10}, {"CourierNew,BoldItalic", 11},
    {"CourierNewPS-BoldItalicMT", 11},
};

int gpdfscene_standard_font(const uint8_t * name, size_t length) {
  for (size_t i = 0; i < sizeof NAMES / sizeof *NAMES; i++) {
    if (strlen(NAMES[i].name) == length &&
        !memcmp(NAMES[i].name, name, length)) {
      return NAMES[i].style;
    }
  }
  return -1;
}

uint16_t gpdfscene_standard_width(int font, uint32_t character) {
  size_t low = 0, high = sizeof WIDTHS / sizeof *WIDTHS;
  while (low < high) {
    const size_t middle = low + (high - low) / 2;
    if (WIDTHS[middle].character < character) {
      low = middle + 1;
    } else {
      high = middle;
    }
  }
  if (low == sizeof WIDTHS / sizeof *WIDTHS ||
      WIDTHS[low].character != character) {
    return 0;
  }
  /* Every character of Courier is as wide as every other. */
  return font >= 8 ? 600 : WIDTHS[low].width[font];
}
"""


def main():
    fonts = [measure(name, sys.argv[1]) for name in FAMILIES]
    for name in COURIERS:
        other = set(measure(name, sys.argv[1]).values())
        if other != {600}:
            sys.stderr.write("%s is not 600 throughout: %s\n" % (name, other))
    # The other forms of the space and the hyphen.
    for widths in fonts:
        widths[0xA0], widths[0xAD] = widths[0x20], widths[0x2D]
    out = [HEADER]
    for c in sorted(set().union(*fonts)):
        out.append("    {0x%04X, {%s}},\n"
                   % (c, ", ".join(str(f.get(c, 0)) for f in fonts)))
    out.append(FOOTER)
    sys.stdout.write("".join(out))


if __name__ == "__main__":
    main()
