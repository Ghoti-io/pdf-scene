# Content operators

Every operator of a content stream (ISO 32000-1 Annex A), and what
`gpdfscene_render_page()` does with it. A test holds this table to the one in
the source.

| Operator | What is done |
| --- | --- |
| `q` | Saved. |
| `Q` | Restored, with the clips made since. |
| `cm` | Applied. |
| `w` | Applied; 0 is a hairline. |
| `J` | Applied. |
| `j` | Applied. |
| `M` | Applied. |
| `d` | Applied. |
| `ri` | Applied to colors converted through a profile. |
| `i` | Ignored: a tolerance for flattening. |
| `gs` | Line width, cap, join, miter limit and dashes applied; transparency and transfer functions reported. |
| `m` | Drawn. |
| `l` | Drawn. |
| `c` | Drawn. |
| `v` | Drawn. |
| `y` | Drawn. |
| `h` | Drawn. |
| `re` | Drawn. |
| `S` | Drawn. |
| `s` | Drawn. |
| `f` | Drawn. |
| `F` | Drawn, as `f`. |
| `f*` | Drawn. |
| `B` | Drawn. |
| `B*` | Drawn. |
| `b` | Drawn. |
| `b*` | Drawn. |
| `n` | The path ended without painting. |
| `W` | Clipped. |
| `W*` | Clipped. |
| `g` | Applied. |
| `G` | Applied. |
| `rg` | Applied. |
| `RG` | Applied. |
| `k` | Applied; converted by a profile or the simple formula. |
| `K` | Applied; converted by a profile or the simple formula. |
| `cs` | Applied; painting with a tiling pattern is reported. |
| `CS` | Applied; painting with a tiling pattern is reported. |
| `sc` | Applied in the space in force. |
| `SC` | Applied in the space in force. |
| `scn` | Applied in the space in force. |
| `SCN` | Applied in the space in force. |
| `BT` | Begins a text object. |
| `ET` | Clips to the text shown in a clipping mode. |
| `Tc` | Applied. |
| `Tw` | Applied. |
| `Tz` | Applied. |
| `TL` | Applied. |
| `Tf` | An embedded Type 1, TrueType or CFF font, simple or composite, or a Type 3 font; text in any other is reported. |
| `Tr` | Applied. |
| `Ts` | Applied. |
| `Td` | Applied. |
| `TD` | Applied. |
| `Tm` | Applied. |
| `T*` | Applied. |
| `Tj` | Drawn. |
| `'` | Drawn. |
| `"` | Drawn. |
| `TJ` | Drawn. |
| `d0` | A colored Type 3 glyph; ignored elsewhere. |
| `d1` | A Type 3 glyph in the color it is shown in; ignored elsewhere. |
| `Do` | Forms and images drawn. |
| `BI` | Drawn. |
| `sh` | Axial and radial applied; others reported. |
| `MP` | Ignored: marks a point. |
| `DP` | Ignored: marks a point. |
| `BMC` | Marks a sequence: nothing is drawn differently. |
| `BDC` | Optional content that is off is not painted. |
| `EMC` | Ends a marked sequence. |
| `BX` | Operators not in this table are passed over in silence. |
| `EX` | Ends `BX`. |
