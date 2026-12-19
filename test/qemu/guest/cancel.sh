#!/bin/sh
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
# dcfs Phase 22: request cancellation (docs/design.md, "Cancellation").
#
# The backing filesystem is on a device-mapper delay target (every read and
# write takes DELAY_MS), with a BIG-entry directory never listed through
# dcfs: its population is one request of many seconds (cancel_inventory_test
# measured 13.6-19.5 s for 20000 entries at 10 ms before Phase 22). The
# kernel waits for dcfs's reply even for a SIGKILLed caller, so without
# interruption points an interrupted `ls` waits for the whole population.
#
#   - `timeout -s INT 1 ls` of it returns having read a small part of the
#     directory;
#   - `kill -9` of a `find` blocked in another such directory (k/big, so
#     the first one's population, complete when interruption points are
#     missing, cannot make it pass) returns after a small part more;
#   - dcfs serves a stat elsewhere afterwards;
#   - a full listing then completes, and equals the backing directory's
#     (an interrupted population recorded nothing wrong).
#
# Run as /tests/cancel.sh by guest/init when booted with dcfs_test=cancel.sh.
FAILED=0
. "$(dirname "$0")/lib.sh"

DCFS=/bin/dcfs
BENCH=/bin/dcfs_bench
DELAY_MS=${DELAY_MS:-10}
BIG=${BIG:-20000}
# "Small" is counted, not timed: every read of the delay device takes
# DELAY_MS, so the reads it has completed say how far a population got,
# whatever the clock, the load or the accelerator. An interrupted call must
# do less than a quarter of the reads the complete listing then does (FULL);
# with no interruption points it does them all.
# The counts are also printed as TT-LOG lines, and the verdict includes that
# two boots of the guest print the same ones (uml_boots = 2): under the
# virtual clock a read of the delay device and the second of
# `timeout -s INT 1` are fixed spans, so the counts are a function of the
# workload and of what dcfs does for it. uml_runner also checks them, and the
# disk requests of the whole run, against test/qemu/guest/cancel.expected for
# the build (test/qemu/README.md, "Expected numbers"): a change of dcfs's I/O
# fails the target with the lines to paste there. The numbers are in a file
# of the host, not in this script: the host measures the disks' totals (the
# guest cannot see them) and compares once both boots have agreed.

SRC=/src
MNT=/mnt
DB=/cache/dcfs.db
LOG=/tmp/dcfs-cancel.log
DAEMON_PID=""
MOUNTED=0
FIND_PID=""

cleanup() {
	rc=$?
	if [ "$rc" -ne 0 ] || [ "$FAILED" -ne 0 ]; then
		echo "--- dcfs stderr ---"
		tail -50 "$LOG" 2>/dev/null
	fi
	[ -n "$FIND_PID" ] && kill -9 "$FIND_PID" 2>/dev/null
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

# slow_reads: the reads the delay device has completed.
slow_reads() {
	read -r reads _ <"/sys/block/$(basename "$(readlink -f "$slow_dev")")/stat"
	echo "$reads"
}

# small NAME READS: passes if READS is under a quarter of FULL.
small() {
	echo "cancel.sh: $1 did $2 reads of the delay device; the full listing $FULL"
	[ $(($2 * 4)) -lt "$FULL" ] && pass "$1" ||
		fail "$1" "did $2 reads, not under a quarter of $FULL"
}

# count NAME N: prints N as a TT-LOG line, which the boots are compared on.
count() { echo "TT-LOG cancel $1 $2"; }

# die NAME WHY: fails the check and ends the run.
die() { fail "$1" "$2"; exit 1; }

echo "cancel.sh: kernel $(uname -r), DELAY_MS=$DELAY_MS BIG=$BIG"
mkdir -p /prep "$SRC" "$MNT" /cache
mount /dev/vdb /cache || die mount-cache "could not mount /dev/vdb"
mount /dev/vdc /prep || die mount-prep "could not mount /dev/vdc"
mkdir -p /prep/k
"$BENCH" mktree /prep 200 "$BIG" && "$BENCH" mktree /prep/k 1 "$BIG" ||
	die mktree "could not make the tree"
umount /prep
slow_dev=$("$BENCH" dm-delay slow /dev/vdc "$DELAY_MS") ||
	die dm-delay "could not create the delay device"
mount "$slow_dev" "$SRC" || die mount-slow "could not mount $slow_dev"
start_daemon "$LOG" --stderrthreshold=0 --v=2 || die mount "dcfs did not mount"
pass mount

# SIGINT during the population: the signal comes at 1 s.
drop_caches
r0=$(slow_reads)
timeout -s INT 1 ls "$MNT/big" >/dev/null 2>/tmp/ls.err
rc=$?
LS_READS=$(($(slow_reads) - r0))
echo "cancel.sh: ls exited $rc: $(cat /tmp/ls.err)"
if [ "$rc" -ne 0 ]; then
	pass ls-interrupted
else
	fail ls-interrupted "ls finished the listing within the 1 s timeout (rc 0)"
fi
# An interrupted request is no error of dcfs's, so it is not logged at any
# default level: --v=2 shows the request with its reply.
if grep -q " -> .*Interrupted before" "$LOG"; then
	pass checkpoint-logged
else
	fail checkpoint-logged "dcfs logged no interrupted request"
fi

# dcfs serves other requests afterwards.
if stat "$MNT/t/000/00/f00" >/dev/null; then
	pass stat-after
else
	fail stat-after "stat of another directory's file failed"
fi

# SIGKILL of a find blocked in another directory's population.
drop_caches
find "$MNT/k/big" >/dev/null 2>&1 &
FIND_PID=$!
sleep 1
if kill -0 "$FIND_PID" 2>/dev/null; then
	r0=$(slow_reads)
	kill -9 "$FIND_PID"
	wait "$FIND_PID" 2>/dev/null
	FIND_READS=$(($(slow_reads) - r0))
	FIND_PID=""
else
	fail find-sigkill "find finished within 1 s: nothing to interrupt"
fi

# Uninterrupted, the listing completes, and equals the backing directory's.
drop_caches
r0=$(slow_reads)
ls "$MNT/big" | sort >/tmp/mnt.txt
FULL=$(($(slow_reads) - r0))
small ls-sigint "$LS_READS"
[ -z "${FIND_READS:-}" ] || small find-sigkill "$FIND_READS"
count ls-sigint-reads "$LS_READS"
count find-sigkill-reads "${FIND_READS:-none}"
count full-listing-reads "$FULL"
ls "$SRC/big" | sort >/tmp/src.txt
n=$(wc -l </tmp/mnt.txt)
if [ "$n" -eq "$BIG" ] && cmp -s /tmp/mnt.txt /tmp/src.txt; then
	pass full-listing
else
	fail full-listing "dcfs listed $n names; differs from the backing: $(cmp /tmp/mnt.txt /tmp/src.txt 2>&1)"
fi
# And again, from the cache.
drop_caches
ls "$MNT/big" | sort >/tmp/mnt2.txt
if cmp -s /tmp/mnt2.txt /tmp/src.txt; then
	pass cached-listing
else
	fail cached-listing "the cached listing differs from the backing"
fi

require_no_reclaim no-reclaim; exit "$FAILED"
