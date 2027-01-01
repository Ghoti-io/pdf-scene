# Design

This library turns what is on a PDF page into a display list, and display lists
into page content. No page can be drawn yet.

## What it is for

- Draw a page of a document that [PDF](https://github.com/Ghoti-io/pdf) has
  opened into a [Shape Scene](https://github.com/Ghoti-io/shape-scene) display
  list, which any of the suite's renderers can then paint.
- Extract a page's text.
- Write a display list into a PDF, and make the appearance of annotations and
  form fields.
- Report everything not honored. Nothing is dropped silently.

The document itself (opening, saving, encrypting, signing) is PDF's job.

## Not goals

- Running anything a file contains.
- Opening a file or a network connection that a page names.
- Painting. This library builds scenes and never includes or links a renderer.

## Dependencies

| Library | Used for |
| --- | --- |
| `pdf` | the document, its pages and its streams |
| `shape-scene` | the display list |
| `shape-geometry` | paths |
| `font` | fonts and glyphs |
| `image` | image streams |
| `color` | color spaces |
| `unicode` | text extraction |
| `math` | numbers that convert to the same bits on every host |
| `cutil` | allocator and containers |

`pdf`, `shape-scene`, `shape-geometry` and `cutil` are used so far. The tests
also link `shape-cpu`, to look at the pixels of what was drawn.

## Drawing a page

A page is drawn into the caller's display list in the units of the page as it
is shown: points times `/UserUnit`, after `/Rotate`, with the crop box's top
left corner at the origin and y downward. The page is clipped to the crop box.
The list is left open, so a caller may add to it.

What cannot be drawn is counted by kind in the report and the drawing goes
on: a page with text still has its lines and fills. A page is *drawn* for the
score only when every count is zero. CMYK with no profile is converted by
arithmetic that is not how a calibrated reader shows it, and is counted as
approximated.

A form XObject is drawn under its `/Matrix`, clipped to its `/BBox`, with
the state in force where it is drawn and with its own resources, or the
page's where it has none. It becomes a picture in the list: one for each
state it is drawn in that would change what it draws, placed by an instance
each time. A form is so read once however often it is drawn. Forms stop at
32 deep, a form that draws itself is left there, and a page whose forms run
more than ten million operators, or whose pictures pass the list's limits,
is `GPDFSCENE_ERR_LIMIT`.

Optional content is shown as the document's layers stand when the page is
drawn (`gpdf_doc_layer_set()`, `gpdf_doc_layers_apply()`). What is off is not
painted and not counted; its clips and state changes still apply.

The list also says where something is missing, with a placeholder of
shape-scene's `PDF` source, which draws nothing and which a sink reports as
refused; a strict render therefore refuses such a page. An image, or a
form that cannot be drawn, has a box where it would have been: the form's
`/BBox` under its `/Matrix`, or an image's unit square. Text, shadings, colors and damage have one placeholder of
each kind for the page and no box, since where they would have fallen is not
known without fonts and shading dictionaries; so do forms and images past the
first 64, and those that cannot be read.

Text can also be a clip (`Tr` 4 to 7). Its outlines are not known, and
painting what it should have masked over the whole of the current clip would
be wrong, so nothing further is drawn until the `Q` that would have restored
the clip.

A form's `/BBox` may be far larger than any page, and a matrix that enlarges it
would then take its corners past the coordinates a rasterizer works in. A box
past 100,000 units is cut, at each placement, to what of it can show there, so
such a form is recorded once for every placement rather than once.

A filled subpath that encloses no area is drawn as a line one device pixel
wide, not anti-aliased (8.5.3.3 and 10.6.4). Rules in tables are often drawn
this way. A stroke of width 0 is one device pixel too.

## Writing

`write.h` is the other direction: a closed display list in, PDF out. It is a
sink of the display list's contract, so a render reports what it refused or
approximated as every sink does, and it includes nothing of the reading half
(`make check-writer-edges`).

- A list's units are the target's, y down. The page's content starts with the
  one matrix that turns that into PDF's points, y up. Coordinates are written
  through their maps, to six decimals.
- Lines, cubics and closes are written as they are. Quadratics become cubics
  exactly; conic arcs and elliptical arcs become cubics within the tolerance,
  and the report marks each fill, stroke or clip with one as approximated.
- A stroke is written with PDF's own stroke operators when PDF can state it:
  miter, round and bevel joins, the three caps, dashes, a width in local or
  device units. Anything else (other joins, inside and outside alignment,
  width profiles, a square cap on a subpath of no length) is written as the
  filled outline of the same region. Outside alignment with the nonzero rule
  is refused: PDF states "outside a path" only by even-odd.
- A width in device units is in CSS pixels of the output, 0.75 points each.
- A group is a transparency group XObject, drawn with its opacity and blend
  mode. The compositing operators that PDF does not have are refused.
- A picture placed by instances is a form XObject, written once and drawn
  again. One whose strokes have a width in device units is written in place,
  since a form's matrix would scale the width.
- Colors are written as DeviceRGB, taken to be sRGB; a color given in another
  space is converted.
- Glyph runs are filled as paths, whether they carry their outlines or name a
  font's glyphs, so their text cannot be extracted.
- Hatches, filtered groups, and whatever else the writer cannot say among
  fills, strokes and groups are refused, unless the caller gives a fallback.
  The library renders nothing, so the caller does: it is handed the one item,
  a group with what is in it, in a list of its own, with the map to the pixels
  of a picture of the page at a stated resolution (150 an inch unless the
  options say otherwise). What it draws is cut to what is not clear, written
  as an image where the item was, and reported as approximated. The page's
  clips and enclosing groups stay PDF's, and so do the item's own opacity and
  blend where it is a group, so those are not applied twice. The cost is what
  an image costs: its edges are those of the pixels, its text is not text, and
  each placement of a picture that holds such an item is written by itself.
  A filter of the backdrop is refused even so, since a picture of the group
  alone has nothing under it, and so is what is inside a tiling pattern or a
  mask, which has no page to take a picture of.
- The same list gives the same bytes.

### Tagged documents

A writer given a structure (`gpdfscene_writer_set_structure()`) writes a
tagged document (ISO 32000-1 14.7 and 14.8). The list says which element each
item is content of, by its tag, and the caller keeps the tree: an array of
elements, each after its parent. The array's order is the order of reading,
which painting order need not be, so floats and positioned boxes are read where
the structure puts them; an element's own content goes before the first of its
children painted after it.

Each run of fills and strokes of one element is a marked content sequence, and
what has no tag is an artifact. A sequence ends at every change of clip or
group. What a group or a picture draws is marked inside its form, which then
has its own entry in the parent tree; a picture with no tags of its own is
still written once, and each placement is marked where it is drawn. Tiles and
masks are not content and are not marked. A group drawn by the fallback is one
image, content of the first element in it, so the structure inside it is lost.

This is the structure only. It does not make a PDF/UA file: nothing checks that
the types are standard ones or nested as they may be, that figures have
alternate text, or that fonts map to Unicode.

The tests read the written files back with this library where it can read what
is in them, and `make write-check` compares them in three other renderers, one
pixel of tolerance at edges. The differences left are how each smooths an edge.

A linear or radial gradient is written as an axial or radial shading, painted
through the outline as a clip. A shading blends the colors it is given,
straight and in sRGB. A gradient that blends in another color space, or
premultiplied between alphas that differ, is given enough sRGB stops to lie
within half an 8-bit step of the list's color, each stretch between two stops
halved at most six times. Stops
that show through are a second shading, of their alphas in gray, set as a
luminosity soft mask around the first; not on a stroke aligned inside or
outside its path. The shading's line is cut to run from the first stop to
the last. An end that repeats or reflects is written by running the line on
across the outline's bounds, its function a copy of the color line to each
length, turned about where it reflects. That is not done, and the gradient
refused, for circles of which neither holds the other, a stroke whose width is
in device units, and a color line that would take more than 256 functions with
its copies, which is what a reader takes of one. A gradient that says anything else
is refused.

An image paint is written as an image: the samples of its window, at 8 bits or
else 16, its alpha as a soft mask. An alpha-only image of
two values is a stencil in the tint's color; any other is the tint under a soft
mask. An image XObject does not continue past its edges, so where the outline
leaves an image that pads, repeats or reflects, the image is drawn again in a
form: a copy to each length, turned over where it reflects, or its edge samples
stretched where it pads, to at most 4096 pieces. A stroke's outline is filled
the same way, one with a width in device units only where the image does not
continue. Samples in another color space are written as sRGB ones, clipped to
what sRGB has.

A tiling pattern is written as a PDF tiling pattern whose one operator draws
the tile, itself a form. PDF repeats both ways, so along a way that does not,
the next copy is put a million target units off. A tile that is not clipped to
its cell has for its box all that it draws. An uncolored
pattern is its tint wherever its tile marks, whatever the tile draws in, so it
is written as the tint filled over the cell under the tile as an alpha soft
mask. A tile that holds something that is not written makes its pattern
refused.

A group's soft mask is set in the graphics state the group is drawn under: an
alpha or luminosity mask whose group is a form drawing the mask's picture at its
place, with the backdrop and an exponential or sampled transfer. A mask acting on
shape, another luminance than PDF's, a stitched transfer and a picture holding
something unwritten refuse the group.

A sweep gradient is written as Coons patches, each a wedge no wider than a
twelfth of a turn whose straight sides carry the color of their angle, cut
where the color line has a stop, repeats or ends. Across a patch the color
runs evenly with the arc, which is a cubic and so within a small part of the
angle. An end that draws nothing has no patch.

A mesh paint is written as a type 4, 6 or 7 shading, each element whole, with
a color at each corner or a function for its color line. Alphas below one are
the same mesh in gray, set as a soft mask. Colors to be interpolated
premultiplied, where alphas differ, are followed: a color line by enough stops,
and corner colors by cutting each element into 64, a Coons patch as a tensor
patch. A parameter or stop outside `[0, 1]`, or more than 4096 elements to cut,
refuse the mesh. Poppler draws such a mask nearly opaque; MuPDF and Ghostscript draw what
was meant.

A run with a glyph that has no outline to read is written without it, and the
report names why.

Glyphs from a font are written as text. The writer collects the glyphs each
program draws, across lists and pages, and when the document is asked for
embeds one subset of it that keeps glyph ids, with its widths and a `ToUnicode`
map. Where a run's characters are not one cluster to each glyph, or a glyph
stands for something other than it did before, the run carries them as
`/ActualText`. A run with no text takes what the font's `cmap` says. A list made from a PDF
page carries each run's text as the page's own maps and replacement texts give it,
so reading it back after writing says the same. A run the page does not fill,
such as an invisible OCR layer or stroked text, carries it on a fill of zero
alpha, which in a knockout group goes under a clip of nothing, since even that
fill would erase what is under it. A damaged
program that cannot be cut down is embedded whole. A font's embedding
permission bits are not enforced. What cannot be embedded (a Type 1 or bare
CFF program, a face that gives no bytes), and even-odd runs, are written as
outlines; where the run has text, it is written over them in invisible glyphs
of a `Type3` font that draws nothing, standing where the run's glyphs stand. A
rewritten page is then searchable, and stays so when it is rewritten again.

### The writer's unit

A writer's lengths are points unless its options name another unit of
`GSHSCENE_Target`: a painter's lists are often in CSS pixels, and drawing them
at a device-pixel ratio of 0.75 instead would snap borders to the wrong grid.

### Links and the outline

The writer takes both beside the lists, in the lists' own coordinates (points,
y down from the page's top), and only for pages already added.
`gpdfscene_writer_add_link()` makes a link annotation with no border, leading to
an address or to a point of a page; in a tagged document it can name its
element, which then holds it as an object reference, and the parent tree names
the element back. `gpdfscene_writer_set_outline()` takes the entries in reading
order with their depth, and writes them all shown open.
`gpdfscene_writer_set_destinations()` names points of pages, once, in a name
tree of one node; a link may lead to a name given before it, and a reader
opening the file may be sent to one.

### PDF/A

`GPDFSCENE_Write_Options.conformance` makes the writer's file a PDF/A-1 (A or
B), PDF/A-2 (A, B or U), PDF/A-3 (A, B or U) or PDF/A-4 one. It adds what the standard asks of
the document as a whole, an sRGB output intent and the identification in the
XMP, and keeps to what it forbids: no encryption, no image smoothing, and no
text that names a font's `.notdef` (such a run is filled as outlines, with its
text invisible over it). Under levels U and A a save with a glyph that maps to
no text is refused; under level A also one with no structure and language, or
with private use characters, for which the writer has no replacement text to
give. Part 4 is written as PDF 2.0 without an information dictionary.

Part 1 is written as PDF 1.4: a cross-reference table, a version 2 output
profile, a set of CIDs for each embedded font, and CFF programs bare rather
than in an OpenType wrapper. It has no transparency, and by default a save of
pages that need it is refused, naming the first of them. Two things are rewritten
instead of refused, since they draw the same: an image mask that only shows or
hides becomes a stencil mask, and the transparency group of a page or form that
holds nothing transparent is taken off. The finished document is then walked
for what else PDF 1.4 does not allow (8 bits a sample, and the limits of its
Annex C) rather than each being checked where it is made, so that a new way of
making objects is held to them too. The depth of saved states is held for
parts 2 and 3 as well.

With `flatten_transparency` the caller asks for such pages to be flattened
instead, which loses something and so is never done unasked. The page is first
written into a document that is thrown away, to learn whether what it would
draw is seen through; that is one test, of the objects written, and not a
second reading of the list. A page that is becomes one picture, drawn by the
fallback and laid over white, as an artifact; the page is then walked again for
its text alone, written unseen over the picture with the marks of its
structure. Content of an element that has no text, a figure, marks a path that
paints nothing, so that the element still has its place. Text that a clip hid
is there to be found, as it is on a page not flattened. The whole page is
pictured, not only what is seen through: cutting the transparent regions out
of a page and keeping the rest as drawing is much more work, and seams between
the two show. `gpdfscene_writer_flattened()` names the pages, since the report
has no reason that says this. PDF/A-2 allows transparency, and is the better
answer where the level may be chosen.

What the writer draws is otherwise within the standard already: every font it
names is embedded, and its annotations are links flagged to be printed. veraPDF
accepts what this writes of the pages of the pdf.js test files. A sink takes no
conformance: it writes one page stream into another's document.

`gpdfscene_check()` checks a document against any level `gpdf_check()` knows,
PDF/A-1 to PDF/A-4, PDF/UA-1 and PDF/UA-2: its rules, and those that need the text of
the pages and the font programs — embedding, glyphs present, widths (a Type 3
glyph's own included), CharSet and CIDSet, the `cmap` of a TrueType font and
the names of its differences, `.notdef`, and where the level asks, what each
glyph says.  Each standard numbers these rules its own way.  As there, each was
established by veraPDF's verdicts.  On the 1,157 files of its PDF/A-1a, 1b,
2a, 3b, 4, 4e and 4f folders the two agree about these rules on all but two
deliberately broken TrueType files; on its 1,008 level 2B and 2U files and its
297 PDF/UA-1 and 138 PDF/UA-2 files they agree on all.

### PDF/UA

`accessible` in the options asks for PDF/UA-1, alone or with a PDF/A level,
or with `pdfua_part` for part 2.
The writer refuses what would make the claim false where a machine can tell:
the structure's types and where they are, heading levels, table rows and header
scopes, alternate text, link descriptions, the title, the language, glyphs with
no text, and encryption that shuts out readers' tools.  It adds what the caller
need not think about: the identification, the request to show the title, the
tab order and the notes' identifiers.  A table's cells, their spans counted,
must fill its rows alike.  A cell may name the cells that head it where its
row and column do not say.  `gpdfscene_writer_refusal()` says which rule a
refusal was for.

`pdfua_part` 2 asks for PDF/UA-2, alone or with PDF/A-4, the only PDF/A of
the same PDF 2.0.  The file says version 2.0, has no information dictionary,
and puts the elements of PDF 2.0's types in its standard namespace; the types
only PDF 1.7 has (`TOC`, `TOCI`, `Reference`, `BibEntry`, `Code`, `Quote`,
`BlockQuote`, `Art`, `Index`, `Private`) are left in the default one.  The tree
is one `Document` at the root.

What may hold what is a table of every pair of types, with which of them may
hold content and which may not group once they do; `Part`, `Div` and
`NonStruct` are looked through.  The table was made by asking veraPDF about a
hand-built file for each pair, and checked by writing each pair with this
writer: it passes every file the writer makes of them.  Content is judged when
the document is saved, since only then is it known.

Three things join elements, and the writer guesses none.  An element's
`references` are its `Ref`, mirrored only where one side is an `FENote`, which
must be referred back to.  A list says its `numbering`.  A link, an outline
entry and a named destination name the element they go to, and are written
with a structure destination (`SD`) beside the page's.

Text for a person may have no private use characters, so the writer refuses
them in alternate and actual text, languages, the title, outline titles, link
descriptions and the text of the pages.  That last is more than the standard
asks: a private use glyph with replacement text on its element would do, and
the writer does not yet look for it, so an icon font's glyph is refused.

The writer also keeps PDF/UA-1's rule that heading levels are not skipped, and
asks a `TH` for its scope, though veraPDF asks neither of part 2.  It does not
ask that links to different places be in different elements.

Whether a paragraph was tagged as a paragraph, whether content tagged 0 is
really decoration, and whether alternate text says what a picture shows are a
person's to judge.  No ISO 14289 or ISO/TS 32005 text is held; the rules rest
on what veraPDF says, and veraPDF passes 279 pages of other documents written
this way as part 1, and 273 as part 2.

## Color

Colors reach the list as sRGB doubles, converted through
[Color](https://github.com/Ghoti-io/color).

- CalGray, CalRGB and Lab are converted from XYZ or L\*a\*b\* under their white
  point. An ICC profile is converted through, under the intent `ri` states. A
  profile that cannot be used falls back on its `Alternate`, then on the device
  space of as many components, and the report says so.
- Indexed, Separation and DeviceN go through their base or alternate space,
  and a tint function is evaluated as [below](#functions). The `All` colorant
  is shown as that much less than white; `None` marks nothing.
- A `DefaultGray`, `DefaultRGB` or `DefaultCMYK` of the resources stands for
  its device space.
- DeviceCMYK is converted by the first of these: a `DefaultCMYK` space; the
  CMYK profile of the document's output intent; the profile the caller gives
  in `GPDFSCENE_Render_Options`; the arithmetic of ISO 32000-1 10.3.5. The
  report's `cmyk` says which.
- Pattern spaces are not painted yet. Overprint is not simulated, and transfer
  functions are reported and not applied.

## Functions

The four function types of ISO 32000-1 7.10 are in `function.h`, for the
color spaces and shadings still to come. All arithmetic is the math library's,
in double precision, so a function gives the same bits on every host.

- A calculator is compiled when it is loaded, its blocks becoming jumps that
  only go forward, so it ends. Its program is held to 8192 words, its braces to
  32 deep and its stack to 100 values. An operator given the wrong types, a
  division by zero or a `cvi` out of range leaves it without a value, which is
  reported.
- A stitched function gives a bound to the part above it, as the
  specification's half-open intervals say. Ghostscript gives it to the part
  below.
- A sampled function of order 3 is interpolated linearly, since the
  specification does not say which cubic spline it means, and
  `gpdfscene_function_approximated()` says so.

## Text

A font dictionary is read once for a page. Its embedded program becomes a
face in the caller's store, which owns it for as long as a display list does.
Each code of a simple font is mapped to a glyph when the font is read:

| Font | How a code finds its glyph |
| --- | --- |
| Type 1, CFF | The name the dictionary's encoding gives it; through (3,1) where the program has no such name. With no encoding stated, the program's own. |
| TrueType, stated encoding, not symbolic | The name's character in (3,1) or a Unicode-platform map; its MacRoman code in (1,0); the name in `post`; `gN` as glyph N; the code in (1,0). |
| TrueType, otherwise | The code in (3,0) under its pages, (1,0), a Unicode map; then the dictionary's name. With no map at all, the code is the glyph. |

A font the dictionary calls TrueType follows the TrueType rows whatever its
outlines are, when it has a character map. Positions come from the PDF's
`/Widths` and text state, never from shaping; a font with no widths moves by
its program's advances. Glyphs are unhinted. A stroked glyph's outline is
carried into user space, so that the line width is measured there.

A composite font's string is cut into codes by its CMap, and each code's CID
is the glyph: through the program's table of CIDs where it is CID-keyed CFF,
through `/CIDToGIDMap` where one is given, and as it is otherwise. Widths come
from `/W` and `/DW`; a vertical CMap moves down the page by `/W2` and `/DW2`.
The CMaps read are embedded ones and `Identity-H` and `-V`; a code outside
every codespace passes over as many bytes as the space matching most of its
leading bytes has, and is CID 0.

A glyph stored out of order in a TrueType program is still read.

A Type 3 glyph is a content stream, recorded as a form is and placed by the
font's matrix.  One that begins with `d1` takes the color the text is filled
in, for its strokes too, and its own color operators are ignored.  A glyph's
stream records no run, so a shown string's text is kept on a run of the
glyphs' boxes that paints nothing, under a clip of nothing in a knockout
group.

The clipping modes gather the text object's glyph runs, and `ET` clips to all
of them together.  Text that cannot be had, a Type 3 glyph's among it, is
reported, and nothing is painted after it until `Q`, since painting all over
what it would have clipped is worse.

A simple font with no program that can be read is drawn with one the caller
gives (`find_font` in the options), asked once for each such font (a composite
one is described under "Fonts that are not embedded").  Its codes
name glyphs as the encoding says, StandardEncoding where a nonsymbolic font
states none, and those are looked for in the stand-in by name and character.
The stated widths place the glyphs, or the stand-in's where none are stated.
The report names each substitution.  The
library reads no files and holds no fonts, so which font stands in for which
is the caller's choice.

## Transparency

The constant alphas are the paints' alphas.  An object that blends or carries a
soft mask is a group of one.  A form with a transparency group is a group of
the display list, isolated and knockout as it says; its content starts opaque,
and the state's alpha, blend mode and mask apply to the whole.  A path filled
and stroked at once is a knockout group where either shows through.

A soft mask's group is recorded as a picture and placed where its `gs` is met.
A transfer function is sampled at 256 points.

The waist blends in the target's space.  Where a group states a space of four
components, what composites in it is reported approximated.

## Images

XObjects and inline images become images of the store: eight bits a sample in
the target's space, converted through the color space, with `Decode`, an
index, and a soft mask, matte, explicit mask or color key applied.  A stencil
is an alpha-only image painted with the fill color.  An explicit mask that does
not say it is a stencil, as 8.9.6.3 has it, is read for alpha, which is what
PDFium, Poppler and MuPDF do.  An image is shrunk by
averaging.  It is enlarged smoothly where it says `Interpolate`, or has at
least 48 texels to the inch of the page; a coarser one keeps hard edges.
PDFium, Poppler and MuPDF smooth a moderate enlargement whatever the file
says and Ghostscript does not; 8.9.5.3 leaves it to the reader.  An XObject is
read once for each intent and resource dictionary it is drawn with.

An image of more than 2^26 pixels is not drawn, unless the caller raises
`max_image_pixels`.  JPEG, fax, JBIG2 and JPEG 2000 data are read by
`image`.

A JBIG2 image takes the symbols it shares from `JBIG2Globals`.  A page shorter
than the image leaves the rest white, which is reported; a narrower one is not
drawn.

A JPEG 2000 image says its own depth, and `BitsPerComponent` and `Decode` are
ignored unless it is a stencil (7.4.9).  The image's `ColorSpace` stands in
place of the data's.  Without one, the data's color specifications are tried
in order: sRGB, gray, CMYK, sYCC, CIELab or an ICC profile; where none can be
used, the number of channels names a device space.  Its opacity channel is the
soft mask where `SMaskInData` asks, and what was blended with a background is
taken back out of it, the background being `Matte` or else samples of zero.
PDFium does not apply that opacity and MuPDF leaves the blend in.  A
transparent color the file names cuts out as a color key does.  Where `Width`
and `Height` are not the data's, the data's are drawn and it is reported.
ROMM RGB and the e-sRGB spaces are passed over for the next specification.

Not yet drawn, and reported: fonts that are not embedded where no stand-in is
given, composite ones among them.

## Shadings

Axial and radial shadings, painted with `sh` or as a pattern, become
gradients.  The function is sampled at 32 even steps and each step is halved,
to eight times, while the color in its middle is more than 1/512 from the
straight line between its ends, so a shading is within that of what its
function states, converted to sRGB.  A function-based shading is sampled into
a 256 by 256 image over its domain, painted through its matrix, and reported as
approximated; a document is read for at most 64 of them.  A shading
pattern's `BBox` clips what the pattern paints.  

A mesh shading (types 4 to 7) becomes the scene's mesh paint. Edge flags and
lattice rows are resolved into whole triangles and patches here. With a
`Function` each corner keeps its place on a color line sampled over the last
pair of `/Decode`, so the function is applied after interpolation; without one,
the corner colors are converted to sRGB and interpolated there, which differs
from interpolating in a shading's own CMYK or Lab. Data that ends mid-element
paints what came before it. A mesh of more than 131072 elements is cut there.

A tiling pattern's cell is recorded once as a picture, from the state a
content stream starts with, and repeated by a pattern paint at its steps; an
uncolored one is given the color it is named with as a tint.

## Reading a page's text

`gpdfscene_extract_text()` runs the interpreter that draws the page and gives
a collector every glyph it shows, so a glyph is read where it is drawn.  Text
of forms is read at each place the form is drawn, and that of annotations'
appearances where the options ask for annotations; text of patterns, soft
masks and Type 3 glyph descriptions is not read.  A glyph's box
runs along its advance, between the descriptor's `Ascent` and `Descent` (800
and -200 thousandths where it states none).

A glyph's characters come from the first of these that says: the
`/ActualText` of the outermost marked sequence around it, given once to the
sequence's first glyph; the font's `/ToUnicode`; the name of the code's glyph.
A glyph nothing names is U+FFFD, and every glyph says which source was used.
Where neither the dictionary nor the program names a code, the standard
encoding, or Symbol's or ZapfDingbats' own, does.
Where nothing else names a glyph, the embedded program's Unicode `cmap` is
read backwards; a composite font with neither is not named.  Optional content
that is off, invisible text and text clipped away are read, and say so; a
clip is judged by the box of its path, and clips made by text or soft masks are
not looked at.

`gpdfscene_text_layout()` puts the glyphs into reading order by where they
are.  Glyphs whose baselines run the same way and whose heights overlap make a
line; a gap of more than 1.5 heights splits it, and one of more than 0.2 makes
a word.  The pieces are ordered by cutting the page at its widest gaps, so
columns are read one after the other, and each region that cannot be cut is a
block.  A line whose letters are mostly right-to-left is read from the right,
left-to-right runs in it from their own left.  Hidden optional content and a
glyph drawn twice in one place are left out; invisible text is kept.

Each glyph of a tagged page also says where the structure tree puts its marked
content (`order`, from `gpdf_doc_page_structure()`; content stated in a form is
matched with that form, not with the page's).  Unless `by_geometry` is set, the
lines are sorted by the earliest such place among their glyphs, a line with
none staying behind the one it followed, so running heads and the like keep
their places.  Lines are still made by geometry.  A tree that cannot be read
orders nothing.

Search (`gpdfscene_layout_find()`) runs over the laid-out UTF-8, comparing
compatibility decompositions, case-folded unless asked otherwise, with a
line-end hyphen optional.  A selection is a byte range of that text:
`gpdfscene_layout_quads()` gives the areas it covers, and
`gpdfscene_layout_offset_at()` the offset nearest a point.

A transfer function (`/TR2`, or `/TR`) is applied to painted colors, gradient
stops and shading backgrounds as they are recorded.  An image painted under one
keeps its samples and is reported.

## Predefined CMaps

A composite font may name one of Adobe's CMaps instead of carrying it.  Those,
and the maps from each character collection's CIDs to Unicode, are in
`data/cmaps.bin`, made by `tools/cmaps/generate.py` from Adobe's
`cmap-resources` and `mapping-resources-pdf` (BSD-3-Clause, `cmaps.LICENSE`).
The library reads no files: the caller passes the bytes in the render options.
Without them such a font's text is left out and reported.  `make check-cmaps`
needs the sources (`tools/cmaps/fetch.sh`), makes the data again, and compares
every code of every map with a second reading of the source.

## Fonts that are not embedded

Helvetica, Times and Courier, in their four styles each, may be named without
widths (ISO 32000-1 9.6.2.2).  The library holds theirs, so that such text takes
its room, and can be centered, with no font at hand.  The names Windows gives
the fonts drawn to replace them are taken for the same.  Only the advances are
held, by character, and were measured from readers: `tools/widths/measure.py`
writes pages that state none and takes each width from where PDFium, MuPDF and
Poppler put what follows the character; its comment says what it does where they
differ.  No font file is read.  Widths the file states, or an embedded
program's, come first.  Symbol's and ZapfDingbats' are not held.

The caller's `find_font` is asked for each.  A simple font's codes name glyphs,
which the stand-in is searched for.  A composite font's codes are CIDs, which
mean nothing in another font, so it is asked for only where the characters are
known (`/ToUnicode`, or the collection's map in `cmaps.bin`), and the glyphs are
found by character; one the stand-in lacks is reported.  In vertical writing
the stand-in's vertical form of the character is taken, where it has one.  Each stand-in glyph is widened or narrowed to
the width the document states, within a quarter and four times.
`examples/system_fonts.c` is a finder over the fonts installed on a system.

## Annotations

With the `annotations` option, each annotation's normal appearance is drawn
over the page after its content, in the order of `Annots`, starting from the
initial graphics state (12.5.5).  The appearance's box, under its matrix, is
carried onto the annotation's rectangle.  Where there is one appearance for
each state, `AS` names it.  Hidden and `NoView` annotations, popups, and those
in a layer that is off are not shown; one marked `NoRotate` stays upright
about its upper left corner.  An annotation with no appearance is reported,
except a link, and one other than a note whose rectangle has no size.  No appearance is made for one that
states none, and `NeedAppearances` is not honored: that is a change to the
document, which a caller makes first.

`gpdfscene_make_appearances` makes that change for form fields (12.7.3.3,
12.7.4): text, combo and list fields are laid out from `DA`, `Q`, `MaxLen` and
the widget's `MK` and `BS`, and check boxes and radio buttons are given both
states, drawn as paths so that no font is asked for.  A widget that has an
appearance keeps it, unless the caller asks otherwise or the form says
`NeedAppearances`; a button's states are always kept.  A character is written
as the byte the font gives it (its encoding and differences, or its
`/ToUnicode`); one the font says nothing about goes as `WinAnsiEncoding` has it
where the font states that encoding and in ASCII otherwise, unless the font
gives that byte to another character.  What is left becomes `?` and is
counted.  A push button that has no
appearance is given its caption; one that has keeps it, since it may be an
icon.  A composite font is written where what its codes stand for is known
(its `/ToUnicode`, or its CMap), with codes of one byte or two as that CMap
has them, and a character it has no code for becomes `?` as well.  Longer
codes are not looked for.  Text that runs downward, other composite fonts,
signatures and widgets written inline are left and counted.

With the `markup` option, highlights, underlines, squiggles, strike-outs,
squares, circles, lines, polygons, polylines and ink that state no appearance
are given one from `C`, `IC`, `CA`, `BS`, `RD` and their points.  A
quadrilateral's first two points are taken as its top edge, as readers write
them, not as the specification orders them.  Every line ending is drawn, six
times as large as the line is thick, and leader lines and cloudy borders (`BE`)
too.  A positive `LL` puts the line to the left of the way from its first point
to its second: the specification says clockwise, and Poppler and MuPDF both
draw it the other way.  A line's caption (`Cap`) is its `Contents` in 9
point Helvetica and the line's color, on one line, in a gap of the line or, for
`CP` `Top`, above it; `CO` moves it, and the text and that offset run as the
line does, so a line given leftward has its caption upside down, as Poppler and
MuPDF draw it.  The specification states no size.  Rich
text (`RC`) is not read for it, and notes, free
text and stamps are left.

## Testing

`make functions` evaluates 400 generated functions, and `make functions-check`
compares them with Ghostscript.

A score over a pinned set of sample files counts how many of their pages are
drawn. A refused page stays in the denominator. The files are fetched by
`tools/corpus/fetch.sh` and never committed:

| Set | License | Files |
| --- | --- | --- |
| [veraPDF corpus](https://github.com/veraPDF/veraPDF-corpus) | CC BY 4.0 | all but the Isartor suite, whose terms allow checking PDF/A validators only |
| [PDF 2.0 examples](https://github.com/pdf-association/pdf20examples) | CC BY-SA 4.0 | all |
| [pdf.js tests](https://github.com/mozilla/pdf.js) | Apache-2.0 for the repository; single files come from bug reports, so their origin varies | the committed PDF files |

Other PDF software is used as an oracle for its behavior only. No source of
another implementation is read or ported.

`make pixels-check` draws every page nothing is left out of, at two pixels to
a point, and compares it with PDFium's drawing with annotations, and with
MuPDF's where that one differs: matching either is matching. A pixel
differs when nothing within one pixel of it in the other drawing is within 64
of 255 in each channel, and a page differs when more than 0.2% of its pixels
do. The pages that neither draws as we do are listed with reasons in
`tools/pixels/expected.txt`. Where an operator is given more operands than
it takes, the last ones are used, as the notation reads and Poppler does;
PDFium and MuPDF take the first.
