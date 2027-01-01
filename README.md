# Ghoti.io PDF Scene

**This library handles only part of a page so far.** Reading, it draws paths:
lines, curves, fills, strokes and clipping, in every color space but patterns,
forms, layers that are on or off, and text in embedded Type 1, TrueType and
CFF fonts, simple and composite,
and in Type 3 fonts, and clipping to text, with the caller's fonts standing
in for those not embedded; transparency; images; shadings; the appearances
annotations state. What is not drawn is left out, and counted for the caller.
Writing, it turns paths, strokes, clips, solid colors, groups, text, and the
gradients, meshes, images, patterns and masks PDF can state into PDF; the rest
are refused, and reported, unless the caller gives a fallback that draws them
as pictures. Given a tree of structure elements, and a list whose items say
which they belong to, it writes a tagged PDF. Links and an outline (bookmarks)
can be added to what it writes, and a document can be written as PDF/A-1, 2, 3 or
4, or as PDF/UA-1 or 2. PDF/A-1 has no transparency: a page that uses it is
refused, or flattened to a picture with its text kept where the caller asks.

It also extracts a page's text, searches it and maps it to places on the page,
and adds the glyph rules to PDF's PDF/A and PDF/UA checks.

It is meant to turn PDF pages into pictures and text, and drawings into PDF
pages. It is written in C17, works from C++, and is part of the
[Ghoti.io suite](https://github.com/Ghoti-io/suite). Opening and saving the
files is the job of [PDF](https://github.com/Ghoti-io/pdf).

## What's planned

- The rest of what a page holds.

The [design](documentation/design.md) has the details, and what is left out.

## What's there today

The library has not had its first release, so all of this can still change.

- The version: `gpdfscene_version_string()` and `gpdfscene_version_number()` in
  [`core.h`](include/ghoti.io/pdf-scene/core.h).
- Result codes and their text: `gpdfscene_result_string()` in
  [`core.h`](include/ghoti.io/pdf-scene/core.h).
- PDF functions, `gpdfscene_function_load()` and
  `gpdfscene_function_evaluate()` in
  [`function.h`](include/ghoti.io/pdf-scene/function.h): all four types, with
  the calculator checked and bounded.
- Drawing a page, `gpdfscene_render_page()` in
  [`render.h`](include/ghoti.io/pdf-scene/render.h). It appends to a
  [Shape Scene](https://github.com/Ghoti-io/shape-scene) display list and
  fills in a report of what it left out; `gpdfscene_report_complete()` says
  whether that was nothing. `gpdfscene_page_size()` gives the page's size.
- A page's text, in [`text.h`](include/ghoti.io/pdf-scene/text.h):
  `gpdfscene_extract_text()` gives each glyph with its characters and box,
  `gpdfscene_text_layout()` puts them into words and lines, and
  `gpdfscene_layout_find()` and `gpdfscene_layout_quads()` search them and give
  the places to highlight.
- Checking a document against PDF/A or PDF/UA, `gpdfscene_check()` in
  [`check.h`](include/ghoti.io/pdf-scene/check.h): PDF's check with the font
  and glyph rules added.
- Writing display lists as PDF, in
  [`write.h`](include/ghoti.io/pdf-scene/write.h): `gpdfscene_writer_add_page()`
  builds a document a page at a time, and `gpdfscene_sink_create()` makes a
  [Shape Scene](https://github.com/Ghoti-io/shape-scene) sink that writes one
  page. What a list holds that is not written is in the render's report.
  Beside the pages a writer takes structure elements for a tagged document
  (`gpdfscene_writer_set_structure()`), links
  (`gpdfscene_writer_add_link()`) and an outline
  (`gpdfscene_writer_set_outline()`).
- The [operator list](documentation/operators.md): what is done with each
  content stream operator.

This program prints the version:

```c
#include <ghoti.io/pdf-scene/pdf-scene.h>
#include <stdio.h>

int main(void) {
  printf("%s\n", gpdfscene_version_string());
  return 0;
}
```

```
0.0.0
```

To build it, follow the [suite's instructions](https://github.com/Ghoti-io/suite)
to install the libraries, then run:

```bash
cc -o version version.c $(pkg-config --cflags --libs ghoti.io-pdf-scene-0)
```

## Working on PDF Scene

The tests need [GoogleTest](https://github.com/google/googletest), Python 3 and
Git, and read about 4,000 sample files from other projects, which are fetched
once and never committed. From the directory that holds `suite/` and `libs/`,
after a local install:

```bash
export PKG_CONFIG_PATH="$PWD/.local/share/pkgconfig"
sh libs/pdf-scene/tools/corpus/fetch.sh
make -C libs/pdf-scene test PREFIX="$PWD/.local"
```

`make score` prints how many of the files' pages the library draws with
nothing left out. `make pixels` draws those pages, and `make pixels-check`
compares them with PDFium's and MuPDF's, in a container built from PDF's
`tools/oracle/containers`. `make write` writes a set of drawings, and
`make write-check` compares each in PDFium, MuPDF and Poppler with the list it
was written from, in the same container. `make help` lists everything else.

## License

LGPL-3.0-only. See [COPYING.LESSER](COPYING.LESSER) for the license, and
[COPYING](COPYING) for the GPL text it is written as additional permissions
on top of.

Contributions are not being accepted at this time; see
[CONTRIBUTING.md](CONTRIBUTING.md) for what is useful instead.
