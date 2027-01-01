/*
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

/**
 * @file
 * Font programs small enough to state in a test: a Type 1 and a TrueType
 * whose glyphs are boxes, each in its own part of the em.
 *
 * Glyph 1 is the lower left quarter, glyph 2 the lower right, glyph 3 the
 * upper left.  Every glyph is 1000 units in 1000 and moves 500.
 */

#ifndef GPDFSCENE_TEST_FONTS_H
#define GPDFSCENE_TEST_FONTS_H

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace fonts {

using std::string;

inline const int BOXES[3][2] = {{0, 0}, {500, 0}, {0, 500}};

/* ---- Type 1 ------------------------------------------------------------- */

inline string encrypt(const string & plain, uint16_t r) {
  string out;
  for (unsigned char p : string(4, '\0') + plain) {
    const unsigned char c = p ^ (r >> 8);
    out += static_cast<char>(c);
    r = static_cast<uint16_t>((c + r) * 52845u + 22719u);
  }
  return out;
}

inline string number(int v) {
  if (v >= -107 && v <= 107) {
    return string(1, static_cast<char>(v + 139));
  }
  const int m = v < 0 ? -v - 108 : v - 108;
  return string({static_cast<char>((v < 0 ? 251 : 247) + (m >> 8)),
      static_cast<char>(m & 255)});
}

inline string box_program(int x, int y) {
  return number(0) + number(500) + "\x0d" + number(x) + number(y) + "\x15" +
      number(500) + "\x06" + number(500) + "\x07" + number(-500) + "\x06" +
      "\x09\x0e";
}

/* The glyphs are named `sq`, `b` and `c`; the program's own encoding puts
 * them at codes 65, 66 and 67. */
/* `more` glyphs follow the three, each drawing the first's box. */
inline string type1(int more = 0) {
  const char * const names[] = {"sq", "b", "c"};
  string clear = "%!PS-AdobeFont-1.0\n12 dict begin\n/FontName /T def\n"
                 "/FontType 1 def\n/PaintType 0 def\n"
                 "/FontMatrix [0.001 0 0 0.001 0 0] readonly def\n"
                 "/Encoding 256 array\n0 1 255 {1 index exch /.notdef put} "
                 "for\n";
  for (int i = 0; i < 3; i++) {
    clear += "dup " + std::to_string(65 + i) + " /" + names[i] + " put\n";
  }
  clear += "readonly def\n/FontBBox {0 0 1000 1000} readonly def\n"
           "currentdict end\ncurrentfile eexec\n";
  auto entry = [](const string & name, const string & program) {
    const string coded = encrypt(program, 4330);
    return "/" + name + " " + std::to_string(coded.size()) + " RD " + coded +
        " ND\n";
  };
  string secret =
      "dup /Private 8 dict dup begin\n"
      "/RD {string currentfile exch readstring pop} executeonly def\n"
      "/ND {noaccess def} executeonly def\n"
      "/NP {noaccess put} executeonly def\n"
      "/password 5839 def\n/lenIV 4 def\n"
      "2 index /CharStrings " + std::to_string(4 + more) + " dict dup begin\n";
  secret += entry(".notdef", number(0) + number(500) + "\x0d\x0e");
  for (int i = 0; i < 3; i++) {
    secret += entry(names[i], box_program(BOXES[i][0], BOXES[i][1]));
  }
  for (int i = 0; i < more; i++) {
    secret += entry("g" + std::to_string(i), box_program(BOXES[0][0], BOXES[0][1]));
  }
  secret += "end\nend\nreadonly put\nnoaccess put\n"
            "dup /FontName get exch definefont pop\n"
            "mark currentfile closefile\n";
  string tail = "\n";
  for (int i = 0; i < 8; i++) {
    tail += string(64, '0') + "\n";
  }
  return clear + encrypt(secret, 55665) + tail + "cleartomark\n";
}

/* ---- TrueType ----------------------------------------------------------- */

inline void put16(string & out, int v) {
  out += static_cast<char>(v >> 8);
  out += static_cast<char>(v);
}

inline void put32(string & out, uint32_t v) {
  put16(out, static_cast<int>(v >> 16));
  put16(out, static_cast<int>(v & 0xFFFF));
}

/* One subtable of a character map: what platform and encoding it states, and
 * the codes it gives glyphs. */
struct Cmap {
  int platform;
  int encoding;
  std::vector<std::pair<int, int>> codes; /* Ascending; code, glyph. */
};

inline string cmap4(const Cmap & map) {
  const int segments = static_cast<int>(map.codes.size()) + 1;
  int search = 1, selector = 0;
  while (search * 2 <= segments) {
    search *= 2;
    selector++;
  }
  string out;
  put16(out, 4);
  put16(out, 16 + 8 * segments);
  put16(out, 0);
  put16(out, 2 * segments);
  put16(out, 2 * search);
  put16(out, selector);
  put16(out, 2 * segments - 2 * search);
  for (auto & c : map.codes) {
    put16(out, c.first);
  }
  put16(out, 0xFFFF);
  put16(out, 0);
  for (auto & c : map.codes) {
    put16(out, c.first);
  }
  put16(out, 0xFFFF);
  for (auto & c : map.codes) {
    put16(out, (c.second - c.first) & 0xFFFF);
  }
  put16(out, 1);
  for (int i = 0; i < segments; i++) {
    put16(out, 0);
  }
  return out;
}

/* A `GSUB` whose `vert` feature turns one glyph into the next. */
inline string vert_gsub(int glyph) {
  string out;
  put32(out, 0x00010000);
  put16(out, 10); /* The script, feature and lookup lists. */
  put16(out, 30);
  put16(out, 44);
  put16(out, 1);
  out += "DFLT";
  put16(out, 8);
  put16(out, 4); /* The default language system, and no other. */
  put16(out, 0);
  put16(out, 0);
  put16(out, 0xFFFF);
  put16(out, 1);
  put16(out, 0);
  put16(out, 1);
  out += "vert";
  put16(out, 8);
  put16(out, 0);
  put16(out, 1);
  put16(out, 0);
  put16(out, 1);
  put16(out, 4);
  put16(out, 1); /* A single substitution, by a difference of one. */
  put16(out, 0);
  put16(out, 1);
  put16(out, 8);
  put16(out, 1);
  put16(out, 6);
  put16(out, 1);
  put16(out, 1); /* Its coverage: the one glyph. */
  put16(out, 1);
  put16(out, glyph);
  return out;
}

inline string truetype(
    const std::vector<Cmap> & maps, const string & gsub = string()) {
  string glyf, loca, hmtx;
  put32(loca, 0); /* .notdef is empty: offsets 0 and 0, in halves. */
  for (int i = 0; i < 3; i++) {
    const int x = BOXES[i][0], y = BOXES[i][1];
    put16(glyf, 1);
    put16(glyf, x);
    put16(glyf, y);
    put16(glyf, x + 500);
    put16(glyf, y + 500);
    put16(glyf, 3);
    put16(glyf, 0);
    glyf += string(4, '\x01'); /* On the curve, both as words. */
    for (int dx : {x, 500, 0, -500}) {
      put16(glyf, dx);
    }
    for (int dy : {y, 0, 500, 0}) {
      put16(glyf, dy);
    }
    put16(loca, static_cast<int>(glyf.size() / 2));
  }
  for (int i = 0; i < 4; i++) {
    put16(hmtx, 500);
    put16(hmtx, i ? BOXES[i - 1][0] : 0); /* The bearing is the box's x. */
  }
  string head;
  put32(head, 0x00010000);
  put32(head, 0x00010000);
  put32(head, 0);
  put32(head, 0x5F0F3CF5);
  put16(head, 0);
  put16(head, 1000);
  head += string(16, '\0');
  put16(head, 0);
  put16(head, 0);
  put16(head, 1000);
  put16(head, 1000);
  put16(head, 0);
  put16(head, 8);
  put16(head, 2);
  put16(head, 0); /* Short offsets. */
  put16(head, 0);
  string hhea;
  put32(hhea, 0x00010000);
  put16(hhea, 800);
  put16(hhea, -200);
  put16(hhea, 0);
  put16(hhea, 500);
  hhea += string(22, '\0');
  put16(hhea, 4);
  string maxp;
  put32(maxp, 0x00010000);
  put16(maxp, 4);
  put16(maxp, 4);
  put16(maxp, 1);
  maxp += string(4, '\0');
  put16(maxp, 1);
  maxp += string(16, '\0');
  string cmap;
  put16(cmap, 0);
  put16(cmap, static_cast<int>(maps.size()));
  size_t offset = 4 + 8 * maps.size();
  string subtables;
  for (const Cmap & map : maps) {
    put16(cmap, map.platform);
    put16(cmap, map.encoding);
    put32(cmap, static_cast<uint32_t>(offset + subtables.size()));
    subtables += cmap4(map);
  }
  cmap += subtables;

  std::vector<std::pair<string, string>> tables;
  /* The directory is in the order of the tags. */
  if (!gsub.empty()) {
    tables.push_back({"GSUB", gsub});
  }
  if (!maps.empty()) {
    tables.push_back({"cmap", cmap});
  }
  tables.insert(tables.end(),
      {{"glyf", glyf}, {"head", head}, {"hhea", hhea}, {"hmtx", hmtx},
          {"loca", loca}, {"maxp", maxp}});
  const int count = static_cast<int>(tables.size());
  int search = 1, selector = 0;
  while (search * 2 <= count) {
    search *= 2;
    selector++;
  }
  string out, body;
  put32(out, 0x00010000);
  put16(out, count);
  put16(out, search * 16);
  put16(out, selector);
  put16(out, count * 16 - search * 16);
  for (auto & table : tables) {
    out += table.first;
    put32(out, 0);
    put32(out, static_cast<uint32_t>(12 + 16 * count + body.size()));
    put32(out, static_cast<uint32_t>(table.second.size()));
    body += table.second + string((4 - table.second.size() % 4) % 4, '\0');
  }
  return out + body;
}

} // namespace fonts

#endif // GPDFSCENE_TEST_FONTS_H
