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
score only when every count is zero. CMYK is converted by the arithmetic of
ISO 32000-1 10.3.5, which is not how a calibrated reader shows it, and is
counted as approximated.

The list also says where something is missing, with a placeholder of
shape-scene's `PDF` source, which draws nothing and which a sink reports as
refused; a strict render therefore refuses such a page. A form or image has a
box where it would have been: the form's `/BBox` under its `/Matrix`, or an
image's unit square. Text, shadings, colors and damage have one placeholder of
each kind for the page and no box, since where they would have fallen is not
known without fonts and shading dictionaries; so do forms and images past the
first 64, and those that cannot be read. Transparency and optional content are
drawn (opaque, and whether on or off), so they have none.

Text can also be a clip (`Tr` 4 to 7). Its outlines are not known, and
painting what it should have masked over the whole of the current clip would
be wrong, so nothing further is drawn until the `Q` that would have restored
the clip.

A filled subpath that encloses no area is drawn as a line one device pixel
wide, not anti-aliased (8.5.3.3 and 10.6.4). Rules in tables are often drawn
this way. A stroke of width 0 is one device pixel too.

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
a point, and compares it with PDFium's drawing without annotations. A pixel
differs when nothing within one pixel of it in the other drawing is within 64
of 255 in each channel, and a page differs when more than 0.2% of its pixels
do. The pages that differ are listed with reasons in
`tools/pixels/expected.txt`. Where an operator is given more operands than
it takes, the last ones are used, as the notation reads and Poppler does;
PDFium and MuPDF take the first.
