#!/bin/sh
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
# Usage: trim-disk-cache.sh DIR MAX_BYTES
# Deletes the least recently used entries of Bazel's disk cache DIR (ac/, cas/)
# until they occupy at most MAX_BYTES on disk (stat's %b, 512-byte blocks: a
# restore needs the blocks, not the apparent sizes); the workflow runs it
# before a save. Bazel's own limit acts only while its server idles, which no
# job does before it saves: the cache reached 8.30 GB compressed in run
# 40418654162 (see ci.yml).
# Bazel's order, from its master branch (the pin is 9.2.0): oldest mtime first,
# ties by path (DiskCacheGarbageCollector), an mtime being the last store or
# read (DiskCacheClient.refresh).

# POSIX sh and options busybox has (no find -printf, no xargs -d): the
# executors' busybox runs this script too.
set -eu

case ${2:-} in
'' | *[!0-9]*) max_is_number=0 ;;
*) max_is_number=1 ;;
esac
if [ "$#" != 2 ] || [ -z "$1" ] || [ "$max_is_number" = 0 ]; then
	echo "usage: $0 DIR MAX_BYTES" >&2
	exit 2
fi
dir=$1
max=$2

set --
for sub in ac cas; do
	if [ -d "$dir/$sub" ]; then
		set -- "$@" "$dir/$sub"
	fi
done
[ "$#" -gt 0 ] || exit 0

scratch=$(mktemp -d)
trap 'rm -rf "$scratch"' EXIT
tab=$(printf '\t')

# Each file as `seconds|blocks|time with nanoseconds|path` (stat -c; the path
# is last, as it may hold any byte but a newline). Entry names are hex digests:
# no tab, '|' or newline in a path.
find "$@" -type f -exec stat -c '%Y|%b|%y|%n' {} + >"$scratch/stat"

# One command per stage, each writing a file, so that `set -e` sees every
# status: in a pipeline sh has only the last one (no pipefail), and a failing
# sort (no room for its temporary files on a full runner) would leave awk with
# no input, no deletion and a zero status: a trim that failed must block the
# save.
# `seconds<TAB>nanoseconds<TAB>path<TAB>blocks` per file. %b is in 512-byte
# blocks (stat(1)), whatever the file system's own block size.
while IFS='|' read -r seconds blocks time path; do
	nanoseconds=${time#*.}
	nanoseconds=${nanoseconds%% *}
	printf '%s\t%s\t%s\t%s\n' "$seconds" "$nanoseconds" "$path" "$blocks"
done <"$scratch/stat" >"$scratch/keyed"

# Bazel's order: LC_ALL=C makes the ties sort by byte order, whatever the
# locale.
LC_ALL=C sort -t "$tab" -k1,1n -k2,2n -k3,3 "$scratch/keyed" >"$scratch/sorted"

awk -F '\t' -v max="$max" '
	{ path[NR] = $3; size[NR] = $4 * 512; total += $4 * 512 }
	END {
		for (i = 1; i <= NR && total > max; i++) {
			print path[i]
			total -= size[i]
		}
		printf "trim-disk-cache.sh: kept %d bytes on disk (limit %d)\n", \
			total, max > "/dev/stderr"
	}' "$scratch/sorted" >"$scratch/doomed"

# rm in batches of 500 paths, one rm per batch (a rm per file is slow for tens
# of thousands of entries). Relies on a path having no newline: entry names
# are hex digests under fixed directories. Positional parameters hold the
# batch, so a path may hold any other byte, spaces and quotes included.
set --
while IFS= read -r path; do
	set -- "$@" "$path"
	if [ "$#" -ge 500 ]; then
		rm -f -- "$@"
		set --
	fi
done <"$scratch/doomed"
if [ "$#" -gt 0 ]; then
	rm -f -- "$@"
fi
