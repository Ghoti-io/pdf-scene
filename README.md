# Ghoti.io PDF Scene

**This library draws only part of a page so far.** It draws paths: lines,
curves, fills, strokes and clipping, in gray, RGB and CMYK. Text, images,
forms, shadings and other color spaces are left out, and counted for the
caller.

It is meant to turn PDF pages into pictures and text, and drawings into PDF
pages. It is written in C17, works from C++, and is part of the
[Ghoti.io suite](https://github.com/Ghoti-io/suite). Opening and saving the
files is the job of [PDF](https://github.com/Ghoti-io/pdf).

## What's planned

- The rest of what a page holds, and extracting its text.
- Writing display lists into PDF files.
- Making the appearance of annotations and form fields.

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
compares them with PDFium's drawing, in a container built from PDF's
`tools/oracle/containers`. `make help` lists everything else.

## License

LGPL-3.0-only. See [COPYING.LESSER](COPYING.LESSER) for the license, and
[COPYING](COPYING) for the GPL text it is written as additional permissions
on top of.

Contributions are not being accepted at this time; see
[CONTRIBUTING.md](CONTRIBUTING.md) for what is useful instead.
