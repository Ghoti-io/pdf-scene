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

Only `pdf` and `shape-scene` are used so far.

## Testing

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
