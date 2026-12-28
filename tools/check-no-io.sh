#!/bin/sh
# SPDX-License-Identifier: LGPL-3.0-only
#
# Fail if a shared object imports a function that opens a file or a socket,
# starts a process, or reads a clock.
#
# The library reads and writes through streams its caller supplies, fetches
# nothing, runs nothing a file names, and takes the time from its caller. What
# is read is the dynamic symbol table, so a call hidden behind a macro or a
# builtin is still seen.
#
# Usage: check-no-io.sh <shared-object>...
#   An empty list, a file with no dynamic symbols, or a file that imports
#   nothing fails: a gate that read nothing would pass any planted call.

set -u

REFUSED='open open64 openat openat64 creat creat64 fopen fopen64 freopen freopen64 fdopen opendir tmpfile tmpfile64
socket connect bind listen accept accept4 send sendto sendmsg recv recvfrom recvmsg getaddrinfo gethostbyname
gethostbyname2 res_query system popen fork vfork execl execle execlp execv execve execvp execvpe posix_spawn
posix_spawnp dlopen dlmopen time clock clock_gettime gettimeofday timespec_get ftime localtime localtime_r
gmtime_s localtime_s getenv secure_getenv'

if [ $# -eq 0 ]; then
  printf 'check-no-io: no files given; this gate is measuring nothing\n' >&2
  exit 1
fi

NM="${NM:-nm}"
status=0
nfiles=0
nimports=0
for f in "$@"; do
  nfiles=$((nfiles + 1))
  if [ ! -f "$f" ]; then
    printf 'check-no-io: %s is not a file\n' "$f" >&2
    exit 1
  fi
  imports="$("$NM" -D --undefined-only "$f" 2>/dev/null | awk 'NF { n = $NF; sub(/@.*/, "", n); print n }' | sort -u)"
  if [ -z "$imports" ]; then
    printf 'check-no-io: read no imported symbols from %s; the gate cannot see this file\n' "$f" >&2
    exit 1
  fi
  nimports=$((nimports + $(printf '%s\n' "$imports" | wc -l)))
  for name in $REFUSED; do
    if printf '%s\n' "$imports" | grep -qx -e "$name" -e "__${name}_chk" -e "__${name}_2" -e "__isoc99_$name"; then
      printf 'check-no-io: %s imports %s\n' "$f" "$name" >&2
      status=1
    fi
  done
done
[ "$status" -eq 0 ] || exit 1
printf 'check-no-io: %d files, %d imports read, none opens a file or socket, runs a program or reads a clock\n' "$nfiles" "$nimports"
