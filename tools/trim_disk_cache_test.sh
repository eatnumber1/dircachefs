#!/bin/bash
# SPDX-License-Identifier: MIT
# Self-check of .github/ci/trim-disk-cache.sh: over a disk cache whose entries
# have known sizes and mtimes, the least recently used files go first until
# the cache fits the limit, Bazel's own order (DiskCacheGarbageCollector:
# oldest mtime first, ties by path); a cache under the limit, an empty one and
# a missing one are left alone. CI's disk cache grew to 8.30 GB compressed
# (run 40418654162) because the flag that trims it only acts while Bazel idles.
set -euo pipefail

script=$(realpath "$1")

work=$(mktemp -d)
trap 'rm -rf "${work}"' EXIT

# make_entry NAME BYTES MTIME: a file of BYTES bytes under cas/ at MTIME
# (touch -d form).
make_entry() {
  mkdir -p "$(dirname "${cache}/$1")"
  head -c "$2" /dev/zero >"${cache}/$1"
  touch -d "$3" "${cache}/$1"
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

# 1. Over the limit: 40 bytes in four entries, limit 25. The two oldest go
# (40 -> 30 -> 20); the a-before-b tie of mtimes is broken by path.
cache=${work}/over
make_entry cas/aa/old 10 '2026-01-01 00:00:00'
make_entry cas/bb/tie-b 10 '2026-01-02 00:00:00'
make_entry cas/aa/tie-a 10 '2026-01-02 00:00:00'
make_entry ac/cc/new 10 '2026-01-03 00:00:00'
"${script}" "${cache}" 25
expect_absent cas/aa/old
expect_absent cas/aa/tie-a
expect_present cas/bb/tie-b
expect_present ac/cc/new

# 2. At the limit nothing goes.
cache=${work}/exact
make_entry cas/aa/x 10 '2026-01-01 00:00:00'
make_entry cas/bb/y 10 '2026-01-02 00:00:00'
"${script}" "${cache}" 20
expect_present cas/aa/x
expect_present cas/bb/y

# 3. A hit refreshes the mtime (Bazel's DiskCacheClient.refresh), so an old
# file that was read last survives.
cache=${work}/refreshed
make_entry cas/aa/hit 10 '2026-01-01 00:00:00'
make_entry cas/bb/miss 10 '2026-01-02 00:00:00'
touch "${cache}/cas/aa/hit"
"${script}" "${cache}" 10
expect_present cas/aa/hit
expect_absent cas/bb/miss

# 4. The directories Bazel keeps beside the entries (its GC lock, scratch)
# are not entries and are not counted.
cache=${work}/others
make_entry cas/aa/x 10 '2026-01-01 00:00:00'
make_entry gc/lock 100 '2026-01-01 00:00:00'
"${script}" "${cache}" 10
expect_present cas/aa/x
expect_present gc/lock

# 5. An empty cache and a missing one are fine (the first run of a key).
mkdir "${work}/empty"
"${script}" "${work}/empty" 10
"${script}" "${work}/missing" 10

# 6. Arguments are required and the limit is a number.
if "${script}" 2>/dev/null; then fail "no arguments passed"; fi
if "${script}" "${work}/empty" lots 2>/dev/null; then
  fail "a non-numeric limit passed"
fi

echo PASS
