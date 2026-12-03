#!/bin/bash
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
# Self-check of .github/ci/trim-disk-cache.sh: over a disk cache whose entries
# have known sizes and mtimes, the least recently used files go first until
# the cache fits the limit, Bazel's own order (DiskCacheGarbageCollector:
# oldest mtime first, ties by path); a cache under the limit, an empty one and
# a missing one are left alone; the bound is the blocks the files occupy. CI's
# disk cache grew to 8.30 GB compressed (run 40418654162) because the flag that
# trims it only acts while Bazel idles.
set -euo pipefail

script=$(realpath "$1")

work=$(mktemp -d)
trap 'rm -rf "${work}"' EXIT

# The script bounds the blocks the files occupy (find -printf '%b', 512-byte
# units), since a restore needs that much disk, not the files' apparent sizes.
# `unit` is what a 1-byte file occupies on this file system (a block: 512 bytes
# or more); the sizes and limits below count units, so that they mean the same
# on any file system.
head -c 1 /dev/zero >"${work}/probe"
unit=$(($(find "${work}/probe" -printf '%b') * 512))
if [ "${unit}" -lt 512 ]; then
  echo "FAIL: a 1-byte file occupies ${unit} bytes" >&2
  exit 1
fi
rm "${work}/probe"

# make_entry NAME UNITS MTIME: a file of UNITS units under cas/ at MTIME
# (touch -d form), so that it occupies exactly UNITS * unit bytes.
make_entry() {
  mkdir -p "$(dirname "${cache}/$1")"
  head -c "$(($2 * unit))" /dev/zero >"${cache}/$1"
  touch -d "$3" "${cache}/$1"
}

# trim LIMIT_UNITS: run the script over ${cache}, the limit in units.
trim() {
  "${script}" "${cache}" "$(($1 * unit))"
}

fail() {
  echo "FAIL: $*" >&2
  exit 1
}

expect_present() {
  [ -e "${cache}/$1" ] || fail "$1 was deleted"
}

expect_absent() {
  [ ! -e "${cache}/$1" ] || fail "$1 was kept"
}

# 1. Over the limit: 40 units in four entries, limit 25. The two oldest go
# (40 -> 30 -> 20); the a-before-b tie of mtimes is broken by path.
cache=${work}/over
make_entry cas/aa/old 10 '2026-01-01 00:00:00'
make_entry cas/bb/tie-b 10 '2026-01-02 00:00:00'
make_entry cas/aa/tie-a 10 '2026-01-02 00:00:00'
make_entry ac/cc/new 10 '2026-01-03 00:00:00'
trim 25
expect_absent cas/aa/old
expect_absent cas/aa/tie-a
expect_present cas/bb/tie-b
expect_present ac/cc/new

# 2. At the limit nothing goes.
cache=${work}/exact
make_entry cas/aa/x 10 '2026-01-01 00:00:00'
make_entry cas/bb/y 10 '2026-01-02 00:00:00'
trim 20
expect_present cas/aa/x
expect_present cas/bb/y

# 3. A hit refreshes the mtime (Bazel's DiskCacheClient.refresh), so an old
# file that was read last survives.
cache=${work}/refreshed
make_entry cas/aa/hit 10 '2026-01-01 00:00:00'
make_entry cas/bb/miss 10 '2026-01-02 00:00:00'
touch "${cache}/cas/aa/hit"
trim 10
expect_present cas/aa/hit
expect_absent cas/bb/miss

# 4. The directories Bazel keeps beside the entries (its GC lock, scratch)
# are not entries and are not counted.
cache=${work}/others
make_entry cas/aa/x 10 '2026-01-01 00:00:00'
make_entry gc/lock 100 '2026-01-01 00:00:00'
trim 10
expect_present cas/aa/x
expect_present gc/lock

# 5. The bound is the blocks the files occupy, not their apparent sizes: five
# 1-byte files add up to 5 bytes, far under a limit of two units, but occupy
# five units, so the three oldest go.
cache=${work}/small
mkdir -p "${cache}/cas/aa"
for n in 1 2 3 4 5; do
  head -c 1 /dev/zero >"${cache}/cas/aa/small-${n}"
  touch -d "2026-01-0${n} 12:00:00" "${cache}/cas/aa/small-${n}"
done
trim 2
expect_absent cas/aa/small-1
expect_absent cas/aa/small-2
expect_absent cas/aa/small-3
expect_present cas/aa/small-4
expect_present cas/aa/small-5

# 6. An empty cache and a missing one are fine (the first run of a key).
mkdir "${work}/empty"
"${script}" "${work}/empty" 10
"${script}" "${work}/missing" 10

# 7. Arguments are required and the limit is a number.
if "${script}" 2>/dev/null; then fail "no arguments passed"; fi
if "${script}" "${work}/empty" lots 2>/dev/null; then
  fail "a non-numeric limit passed"
fi
# An empty DIR is a usage error (exit 2), not "no cache here": it would
# otherwise look under /ac and /cas.
status=0
"${script}" "" 10 2>/dev/null || status=$?
[ "${status}" = 2 ] || fail "an empty DIR exited ${status}, not 2"

echo PASS
