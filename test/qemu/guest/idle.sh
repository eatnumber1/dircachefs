#!/bin/sh
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
# dcfs phase 10: the idle test. With dcfs mounted on a warm cache and only
# the activity a quiet server sees (statfs, as df does it -- busybox has no
# df, `stat -f` makes the same call --, stat and ls of cached paths, dcfs's
# own timers, sync points and database checkpoints), the backing device's
# I/O counters (/proc/diskstats: reads and writes completed) must
# not move for IDLE_SECS seconds.
#
# "Warm" means dcfs's database has every entry (a `find` through the
# mount); the kernel's caches (page, dentry, inode, FUSE) are then dropped
# so that everything the quiet server does afterwards has to be answered
# from dcfs's cache, and the counters are sampled right after the drop: the
# very first stat after a drop counts too. The backing filesystem's own
# writeback is out of the picture because nothing is dirty: the tree is
# synced before dcfs mounts, and the activity below never writes.
#
# The warm-up also quiesces the backing filesystem (drop_caches_quiesced,
# lib.sh). `sync` alone leaves xfs two timer ticks of log covering to do:
# xfs_log_worker runs every fs.xfs.xfssyncd_centisecs (30 s) and, when the
# log is idle but not yet "covered", commits a dummy superblock
# transaction (xfs_log_cover -> xfs_sync_sb) and forces the log; it takes
# two such transactions to cover the log, so without the quiesce the window
# sees +2 writes at about 30 s and +2 at about 60 s after the mount, then
# nothing more (measured in the guest, 240 s window, with and without dcfs
# running: Phase 6.2 log). That is xfs settling after the tree was written,
# not dcfs I/O, and a freeze/thaw does the covering synchronously.
#
# Step 23.6: the window also contains the last FORGET of a file written
# through dcfs, whose backing inode the kernel dropped from its caches
# meanwhile. dcfs re-reads a written file's attributes at its last FORGET
# (a shared writable mapping may have stored to it after the last close:
# design.md, "mmap after close"); it does so through a descriptor it has
# held since the last close, which keeps the backing inode in memory, so
# that costs no backing read either. (A statx by handle there, step 23.1,
# read the inode back from the disk.) A process holding an O_PATH
# descriptor on the file keeps the kernel from forgetting it until the
# window has begun.
#
# idle_short.sh and idle_long.sh set IDLE_SECS (medium and large tiers).
# Not covered: an NFS client idling on an export (needs the Debian rootfs
# of nfs_test; see docs/plan/phases/10-benchmarks.md).
FAILED=0
. "$(dirname "$0")/lib.sh"

BENCH=/bin/dcfs_bench
TESTUTIL=/bin/testutil
SRC=/src
MNT=/mnt
DB=/cache/dcfs.db
LOG=/tmp/dcfs.log
DEV=$(disk_kernel_name /dev/vdb)

IDLE_SECS=${IDLE_SECS:-60}
ENTRIES=${ENTRIES:-2000}
BIG=${BIG:-500}

DAEMON_PID="" MOUNTED=0
# The checking daemon's counters, which the wait for its FORGETs reads.
export DCFS_COUNTERS_FILE=/tmp/counters

cleanup() {
	rc=$?
	if [ "$rc" -ne 0 ] || [ "$FAILED" -ne 0 ]; then
		echo "--- dcfs stderr ---"
		cat "$LOG" 2>/dev/null
	fi
	if [ "$MOUNTED" -eq 1 ]; then
		umount "$MNT" 2>/dev/null || umount -l "$MNT" 2>/dev/null || true
	fi
	if [ -n "$DAEMON_PID" ] && kill -0 "$DAEMON_PID" 2>/dev/null; then
		kill "$DAEMON_PID" 2>/dev/null || true
		wait "$DAEMON_PID" 2>/dev/null || true
	fi
}
trap cleanup EXIT

# io_counts DISKSTATS: "<reads completed> <writes completed>" of $DEV in the
# file DISKSTATS (/proc/diskstats), once the disk has no request in flight;
# fails when it has no line for $DEV (the callers
# then fail their checks by name). Under time travel the guest's clock may
# jump while a host-side request is still outstanding, so the counters of the
# moment are read when the disk is quiet, never after a sleep; the loop does
# not sleep, because a sleeping guest would jump again.
io_counts() {
	io_in=$1; while :; do
		io_line=$(grep " $DEV " "$io_in")
		[ -n "$io_line" ] || return 1
		set -- $io_line
		[ "${12}" -eq 0 ] && { echo "$4 $8"; return; }
	done
}

# One second's worth of what a quiet server sees.
quiet_activity() {
	stat -f "$MNT" >/dev/null || return 1
	stat "$MNT" "$MNT/t/000/00/f00" "$MNT/t/000/00/f01" \
		"$MNT/deep/l1/l2/l3/l4/l5/l6/leaf" >/dev/null || return 1
	ls "$MNT/t/000/00" "$MNT/big" >/dev/null || return 1
}

echo "idle.sh: kernel $(uname -r), IDLE_SECS=$IDLE_SECS ENTRIES=$ENTRIES"

/bin/nfs_backing mount /dev/$DEV $SRC || { fail mount-backing "cannot mount /dev/$DEV"; exit 1; }
"$BENCH" mktree "$SRC" "$ENTRIES" "$BIG" || {
	fail mktree "could not make the tree"
	exit 1
}
sync

mkdir -p /cache /mnt
if start_daemon "$LOG"; then
	pass mount
else
	fail mount "daemon did not mount within 10s"
	exit "$FAILED"
fi

find "$MNT" >/dev/null
pass warm-find

# Written through dcfs, then held (no FORGET) across the warm-up's drop of
# every cache, which evicts its backing inode unless dcfs holds it.
echo written >"$MNT/written"
stat "$MNT/written" >/dev/null
# The create made the dirty set non-empty: let a sync point (a request with
# the kernel's expiry at zero, testutil sync-point) empty it now, so that its
# syncfs (on ext4, a cache flush the counters show as a write) does not land
# in the window.
"$TESTUTIL" sync-point "$MNT" -- ls "$MNT" >/dev/null
"$TESTUTIL" opath-hold "$MNT/written" >/tmp/hold.out 2>&1 &
HOLD_PID=$!
"$TESTUTIL" waitline /tmp/hold.out READY "$HOLD_PID" || true
sync

# Held: the written file, by the O_PATH holder (measured: 1). The production
# daemon of idle_long writes no counters file; the wait there is the guess.
drop_caches_quiesced 1
set -- $(io_counts /proc/diskstats)
r0=$1 w0=$2
echo "idle.sh: counters after warm-up: reads=$r0 writes=$w0 up_ms=$(uptime_ms)"

# Inside the window: let go of the written file; the kernel forgets it.
# dcfs holds one descriptor on it until then (design.md "mmap after
# close"), so its count drops by one exactly when the FORGET came: without
# that, the window would pass without testing the FORGET at all.
fds_held=$(daemon_fd_count) || exit 1
kill "$HOLD_PID" 2>/dev/null || true
wait "$HOLD_PID" 2>/dev/null || true
# Twice: an unused dentry that was recently referenced survives the first
# pass (the LRU's second chance), and the FORGET comes only with the
# inode's eviction.
echo 2 >/proc/sys/vm/drop_caches
echo 2 >/proc/sys/vm/drop_caches
# written-forgotten reads the FORGET's effect. The script holds no dcfs inode
# now (the O_PATH holder is dead, no working directory on $MNT), so every node
# the daemon had is forgotten, the root's too. Only the checking daemon
# publishes the counters file (at its start).
# F1536: the production daemon writes no counters
if [ -e "$DCFS_COUNTERS_FILE" ]; then
	wait_ok waitcount "$DCFS_COUNTERS_FILE" lookup_nodes==0 -- "$DAEMON_PID"
else quiesce_daemon "$DAEMON_PID"; fi
fds_forgotten=$(daemon_fd_count) || exit 1
if [ "$fds_forgotten" -eq $((fds_held - 1)) ]; then
	pass written-forgotten
else
	fail written-forgotten "daemon descriptors $fds_held before the FORGET, $fds_forgotten after (want one fewer: the written file's FORGET did not come)"
fi

elapsed=0
while [ "$elapsed" -lt "$IDLE_SECS" ]; do
	if ! quiet_activity; then
		fail quiet-activity "a quiet-server command failed after ${elapsed}s"
		break
	fi
	sleep 1
	elapsed=$((elapsed + 1))
done

set -- $(io_counts /proc/diskstats)
r1=$1 w1=$2
up1=$(uptime_ms)
echo "idle.sh: counters after ${elapsed}s: reads=$r1 writes=$w1 up_ms=$up1"
if [ "$r1" -eq "$r0" ] && [ "$w1" -eq "$w0" ]; then
	pass backing-idle
else
	fail backing-idle "backing device I/O during ${elapsed}s idle: reads +$((r1 - r0)), writes +$((w1 - w0))"
fi

if kill -0 "$DAEMON_PID" 2>/dev/null; then
	pass daemon-still-alive
else
	fail daemon-still-alive "daemon exited"
fi

# The counters must be able to move at all: with the caches dropped again,
# reading the backing directory directly has to cost disk reads. (Guards
# against a test that passes because /proc/diskstats is not watching the
# right device or everything is pinned in memory.)
drop_caches
set -- $(io_counts /proc/diskstats)
before_direct=$1
ls -l "$SRC/t/000/00" "$SRC/big" >/dev/null
set -- $(io_counts /proc/diskstats)
if [ "$1" -gt "$before_direct" ]; then
	pass counters-live
else
	fail counters-live "a cold direct read of the backing directory did not move the read counter"
fi

require_no_reclaim no-reclaim
exit "$FAILED"
