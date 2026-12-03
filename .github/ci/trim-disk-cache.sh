#!/bin/bash
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
# Usage: trim-disk-cache.sh DIR MAX_BYTES
# Deletes the least recently used entries of Bazel's disk cache DIR (ac/, cas/)
# until they occupy at most MAX_BYTES on disk (find's %b, 512-byte blocks: a
# restore needs the blocks, not the apparent sizes); the workflow runs it before
# a save. Bazel's own limit acts only while its server idles, which no job does
# before it saves: the cache reached 8.30 GB compressed in run 40418654162
# (see ci.yml).
# Bazel's order, from its master branch (the pin is 9.2.0): oldest mtime first,
# ties by path (DiskCacheGarbageCollector), an mtime being the last store or
# read (DiskCacheClient.refresh).
set -euo pipefail

if [ "$#" != 2 ] || [ -z "$1" ] || ! [[ "$2" =~ ^[0-9]+$ ]]; then
	echo "usage: $0 DIR MAX_BYTES" >&2
	exit 2
fi
dir=$1
max=$2

entries=()
for sub in ac cas; do
	if [ -d "$dir/$sub" ]; then
		entries+=("$dir/$sub")
	fi
done
[ "${#entries[@]}" -gt 0 ] || exit 0

# Entry names are hex digests: no tab or newline in a path; LC_ALL=C makes the
# ties sort by byte order, whatever the locale. %b is in 512-byte
# blocks (find(1), -printf), whatever the file system's own block size.
find "${entries[@]}" -type f -printf '%T@\t%p\t%b\n' |
	LC_ALL=C sort -t $'\t' -k1,1n -k2,2 |
	awk -F '\t' -v max="$max" '
		{ path[NR] = $2; size[NR] = $3 * 512; total += $3 * 512 }
		END {
			for (i = 1; i <= NR && total > max; i++) {
				print path[i]
				total -= size[i]
			}
			printf "trim-disk-cache.sh: kept %d bytes on disk (limit %d)\n", \
				total, max > "/dev/stderr"
		}' |
	xargs -r -d '\n' rm -f --
