#!/bin/sh
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
# dcfs step 22.1: the cancellation inventory's measurements. How long each
# request path that can wait on the backing filesystem takes when every
# backing I/O is slow: the backing filesystem is on a device-mapper delay
# target (every read and write takes DELAY_MS, a spinning disk's seek), the
# cache database on a fast disk. Each line "inventory: NAME MS ms" is the
# wall time of one operation through dcfs, the kernel's and the backing
# filesystem's caches dropped first where the line says "cold". The verdict
# is that every step ran, that two boots of the guest print the same times
# (under the time-travel UML guest the clock is virtual, so a time is a
# function of the workload and of what dcfs does for it, and each is also
# printed as a TT-LOG line, which uml_runner compares across the boots) and
# that the times, and the disk requests of the whole run, are the ones of
# test/qemu/guest/cancel_inventory.expected for the build (test/qemu/README.md,
# "A UML guest with time travel" and "Expected numbers"): a change of dcfs's
# I/O fails the target with the lines to paste there. The numbers are in a
# file of the host, not in this script: the host measures the disks' totals
# (the guest cannot see them) and compares once both boots have agreed.
#
# A spin-up (the first I/O to a sleeping disk: seconds) is not something a
# delay target can make; it adds once to the first cold line after idling.
#
# Run as /tests/cancel_inventory.sh by guest/init when booted with
# dcfs_test=cancel_inventory.sh.
FAILED=0
. "$(dirname "$0")/lib.sh"

DCFS=/bin/dcfs
BENCH=/bin/dcfs_bench
DELAY_MS=${DELAY_MS:-10}
ENTRIES=${ENTRIES:-2000}
BIG=${BIG:-20000}
FILES=${FILES:-500}

SRC=/src
MNT=/mnt
DB=/cache/dcfs.db
LOG=/tmp/dcfs-inventory.log
DAEMON_PID=""
MOUNTED=0

cleanup() {
	rc=$?
	if [ "$rc" -ne 0 ] || [ "$FAILED" -ne 0 ]; then
		echo "--- dcfs stderr ---"
		tail -50 "$LOG" 2>/dev/null
	fi
	if is_mounted "$MNT"; then
		umount "$MNT" 2>/dev/null || umount -l "$MNT" 2>/dev/null || true
	fi
	if [ -n "$DAEMON_PID" ] && kill -0 "$DAEMON_PID" 2>/dev/null; then
		kill "$DAEMON_PID" 2>/dev/null || true
		wait "$DAEMON_PID" 2>/dev/null || true
	fi
	umount "$SRC" 2>/dev/null || true
}
trap cleanup EXIT

# die NAME WHY: fails the check and ends the run.
die() { fail "$1" "$2"; exit 1; }

# report NAME MS [CHECK]: prints the time, as a line to read and as a TT-LOG
# line for the boots to be compared on, and passes CHECK (NAME unless given):
# the step ran.
report() {
	echo "inventory: $1 $2 ms"
	echo "TT-LOG cancel_inventory $1 $2 ms"
	pass "${3:-$1}"
}

# timed NAME CMD...: runs CMD, reports its wall time.
timed() {
	name=$1
	shift
	t0=$(uptime_ms)
	"$@" >/dev/null 2>&1 || { fail "$name" "$* failed"; return; }
	report "$name" $(($(uptime_ms) - t0))
}

# timed_cold NAME CMD...: timed, the kernel's and the backing filesystem's
# caches dropped first.
timed_cold() {
	drop_caches
	timed "$@"
}

# start_timed NAME: starts dcfs and reports the time until it is mounted (the
# same event wait as start_daemon's: testutil waitmount).
start_timed() {
	t0=$(uptime_ms)
	"${MOUNT_DCFS:-/sbin/mount.dcfs}" \
		-o "$(dcfs_options)" "$SRC" "$MNT" >>"$LOG" 2>&1 &
	DAEMON_PID=$!
	"${TESTUTIL:-/bin/testutil}" waitmount "$MNT" present "$DAEMON_PID" ||
		die "$1" "dcfs did not mount"
	MOUNTED=1
	report "$1" $(($(uptime_ms) - t0))
}

echo "cancel_inventory.sh: kernel $(uname -r), DELAY_MS=$DELAY_MS ENTRIES=$ENTRIES BIG=$BIG FILES=$FILES"
mkdir -p /prep "$SRC" "$MNT" /cache
mount /dev/vdb /cache || die mount-cache "could not mount /dev/vdb"
# The tree is made at full speed, then seen through the delay target.
mount /dev/vdc /prep || die mount-prep "could not mount /dev/vdc"
"$BENCH" mktree /prep "$ENTRIES" "$BIG" || die mktree "could not make the tree"
mkdir -p /prep/w
umount /prep
slow_dev=$("$BENCH" dm-delay slow /dev/vdc "$DELAY_MS") ||
	die dm-delay "could not create the delay device"
mount "$slow_dev" "$SRC" || die mount-slow "could not mount $slow_dev"
drop_caches

# Start-up with a new cache (StartRun, InitRoot: the root's probe).
start_timed start-new-cache

# LOOKUP of a name in an uncached directory three levels down: each level
# is populated (getdents64, then a probe of every name: openat O_PATH,
# statx, name_to_handle_at, generation, listxattr), 100 entries at the last.
timed_cold cold-lookup-depth3 stat "$MNT/t/000/00/f00"
# The same directory's neighbour: answered from the cache.
timed_cold warm-lookup stat "$MNT/t/000/00/f01"
# READDIR of a BIG-entry directory never listed: one population (find
# reads the names only: getdents64, no stat).
timed_cold cold-populate-big find "$MNT/big" -maxdepth 1 -name nomatch
# For comparison, the backing filesystem's own share: the same names and a
# stat of each, straight on the (delayed) backing filesystem, cold.
timed_cold backing-only-cold-ls-l-big ls -l "$SRC/big"
# Listed again with every entry's attributes (READDIRPLUS, then a stat of
# each), from the cache (the kernel's caches dropped).
timed_cold warm-readdirplus-stat-big ls -l "$MNT/big"
# OPEN (and read) of a file whose backing inode is not cached.
timed_cold cold-open-read cat "$MNT/t/000/01/f02"
# CREATE, UNLINK, RENAME in a cached directory, backing caches dropped.
ls "$MNT/t/000/02" >/dev/null
timed_cold create sh -c ": >$MNT/t/000/02/new"
timed_cold rename mv "$MNT/t/000/02/new" "$MNT/t/000/02/renamed"
timed_cold unlink rm "$MNT/t/000/02/renamed"
# Writes go through passthrough (the kernel); FSYNC is the backing fsync
# and the cache's durable point (step 25.28b: a sync point with no syncfs).
timed write-32m dd if=/dev/zero of="$MNT/w/a" bs=1M count=32
timed fsync-after-32m dd if=/dev/zero of="$MNT/w/b" bs=4096 count=1 conv=fsync
timed write-fsync-32m dd if=/dev/zero of="$MNT/w/c" bs=1M count=32 conv=fsync
# The 32 MiB file written above, read back cold, sequentially: the kernel's
# read-ahead of a passthrough file from the delayed backing disk.
timed_cold cold-read-32m cat "$MNT/w/a"

# DESTROY with FILES written files to reconcile, then FinishRun's checkpoint
# (no sync of the backing): SIGTERM to exit.
mkdir -p "$MNT/w/many"
i=0
while [ "$i" -lt "$FILES" ]; do
	echo x >"$MNT/w/many/f$i"
	i=$((i + 1))
done
# (RELEASE is asynchronous: give the last ones time to arrive, or the
# writable opens still outstanding make the shutdown unclean.)
sleep 2
t0=$(uptime_ms)
kill -TERM "$DAEMON_PID"
wait "$DAEMON_PID"
t1=$(uptime_ms)
DAEMON_PID=""
report "destroy-finishrun-$FILES" $((t1 - t0)) destroy
umount "$MNT" 2>/dev/null || true

# Start-up after a clean shutdown (its dirty rows carried), cold.
drop_caches
start_timed start-clean

# Start-up after a crash with FILES creations unsynced, and the FILES rows
# carried from before the clean shutdown (the dirty set):
# RecoverDirty, the sweep, and 12.4b's probe of every recovered inode by
# handle, backing caches cold (a power loss's case; a daemon crash's has
# them warm).
mkdir -p "$MNT/w/dirty"
i=0
while [ "$i" -lt "$FILES" ]; do
	: >"$MNT/w/dirty/f$i"
	i=$((i + 1))
done
kill -KILL "$DAEMON_PID"
wait "$DAEMON_PID" 2>/dev/null || true
DAEMON_PID=""
umount "$MNT" 2>/dev/null || umount -l "$MNT" 2>/dev/null || true
drop_caches
start_timed start-after-crash-$FILES-dirty
grep -E "recovered|forgot" "$LOG" | tail -3

require_no_reclaim no-reclaim; exit "$FAILED"
