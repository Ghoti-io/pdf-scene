#!/bin/sh
# SPDX-License-Identifier: LGPL-3.0-only
#
# Copyright (C) 2026 Corey Pennycuff
#
# This file is part of Ghoti.io PDF Scene.
#
# Fetch the pinned Adobe CMap resources that data/cmaps.bin is made from
# (both BSD-3-Clause) into third_party/cmaps, or the directory named.
set -eu
to=${1:-third_party/cmaps}

pinned() {
  if [ "$(git -C "$to/$1" rev-parse HEAD 2>/dev/null || true)" != "$2" ]; then
    mkdir -p "$to/$1"
    git -C "$to/$1" init -q
    git -C "$to/$1" fetch -q --depth 1 "https://github.com/adobe-type-tools/$1.git" "$2"
    git -C "$to/$1" checkout -q FETCH_HEAD
  fi
}

pinned cmap-resources f5cf3bca7fdfeaceb77aa82847e974f2306c20b4
pinned mapping-resources-pdf 2dd5e53fb74a01718b9dfd448a0d1cce6fff2aa5
