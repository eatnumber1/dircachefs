# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
# Shared helpers for the dcfs QEMU guest test scripts (test/qemu/guest/*.sh).
#
# Installed at /tests/lib.sh beside each guest script that names it (the
# archive of that test's scripts: qemu_test.bzl, scripts_cpio), but has no
# qemu_test target of its own, so it is never picked up as a test to run by
# itself; guest/init only ever runs the script named by dcfs_test=.
#
# Every guest script runs as /tests/<name>.sh (see guest/init), so
#   . "$(dirname "$0")/lib.sh"
# resolves the same way whether run directly or chrooted under a
# dcfs_rootfs= Debian tree (guest/init copies /tests/ into the chroot too).
#
# Callers are expected to set FAILED=0 before using pass/fail, and
# SRC/DB/MNT before using start_daemon/restart_daemon. dcfs is run as
# $MOUNT_DCFS (default /sbin/mount.dcfs, a link to the dcfs binary: it
# dispatches on argv[0]).

pass() { echo "TEST $1 PASS"; }
fail() { echo "TEST $1 FAIL ($2)"; FAILED=1; }
skip() { echo "TEST $1 SKIP ($2)"; }
# wait_ok SUBCOMMAND ARGUMENT...: `testutil SUBCOMMAND ARGUMENT...`, a wait
# on the daemon (waitcount, waithandles). If it fails, which it does as soon
# as a process it watches ends, the check wait-SUBCOMMAND FAILs with the last
# line it said (the pid and the count that can no longer be reached) and the
# run ends: no later cell would give a cause. (A script does not stop on an
# error, so a failed wait would otherwise go on, a cp of the counters skipped
# and a wait on stale ones passing.)
wait_ok() { wo_out=$(testutil "$@" 2>&1) ||
	{ fail "wait-$1" "$(echo "$wo_out" | tail -n 1)"; exit "$FAILED"; }; }
# require_commands NAME...: FAILs the run (check guest-commands) naming
# every NAME that is not a command here. A script whose command is missing
# would otherwise only print "<name>: not found" and carry on: the guests'
# busybox has no usleep, and 34 test logs said so for weeks while every
# quiesce_daemon returned at once.
require_commands() {
	rc_missing=""
	for rc_name in "$@"; do
		command -v "$rc_name" >/dev/null 2>&1 || rc_missing="$rc_missing $rc_name"
	done
	if [ -n "$rc_missing" ]; then
		fail guest-commands "not in this guest:$rc_missing"
	fi
}

# require_no_reclaim NAME: FAILs the check NAME if the guest's kernel has
# reclaimed memory (kswapd or direct reclaim scanned any pages) since
# guest/init started its sampler (RECLAIM_BASE), else passes it. For a test
# whose meaning depends on nothing being evicted (inodes held by dcfs's
# descriptors, a FORGET that must come from the test's own action): reclaim
# sends FORGETs and drops caches nobody asked for, and MemAvailable does not
# show it. Call it at the end, over the whole run; the fix is the test's
# `mem=` (test/qemu/README.md, "Guest memory"; the failure says so in the
# form of a refusal, "WHAT; fix: ...; see ..."). Step 23.7: destroy_test
# lost 30% of its held descriptors to it at 832 MiB.
require_no_reclaim() {
	if rnr=$(testutil reclaim-check "${RECLAIM_BASE%% *}"); then
		echo "require_no_reclaim: $1: $rnr"
		pass "$1"
	else
		fail "$1" "${rnr#KERNEL-OOPS: }"
	fi
}

# dmesg_oom_lines: the kernel log's OOM-killer lines as MEM-OOM: lines, and
# kernel_oops (guest/kernel_oops.h) prints the kernel's failures as
# KERNEL-OOPS: lines (with the log around the first), which the host's verdict
# (run-qemu.sh) fails a boot on. The console runs at loglevel=3 and shows only
# the worst of these, so a boot that is killed before guest/init's own scan at
# its end (the first boot of a power cut, guest/fault_power.sh) prints them
# itself before it is cut. The OOM pattern is guest/init's (mem_report), which
# has it for the guests with no lib.sh; //test/qemu:run_qemu_verdict_test
# checks that the two agree.
dmesg_oom_lines() {
	dmesg 2>/dev/null | grep -i -E 'out of memory|oom-kill|killed process' |
		head -n 10 | sed 's/^/MEM-OOM: /'
}

# snapshot DIR [atime]: one line per entry under DIR (lost+found left out),
# sorted: "<path> <type> <size> <mode> <links>" and, for a regular file, the
# md5sum of its contents. What two trees must agree on to be the same tree:
# dcfs's served one and the backing filesystem's (guest/fault_power.sh,
# guest/fault_ace.sh, guest/fault_freeze.sh, guest/fault_recover.sh).
#
# With "atime" (step 23.8), also every entry's access time to the nanosecond,
# except a directory's or a symlink's: dcfs serves files' from the backing
# filesystem, and stamps directories' and symlinks' in its own database only
# (README "Limitations"), so those are the only two left out of "served
# equals backing". The files are read with O_NOATIME (testutil catnoatime,
# which busybox cannot do), so that the snapshot moves no access time: not
# the backing tree's, not the served tree's through dcfs (which passes the
# flag to the backing file), and so the two snapshots, and a snapshot taken
# after a power cut and the one before it, compare whatever the clock or
# relatime does. (Reads that moved atimes made the comparison depend on the
# guest clock: a second boot's clock can be behind the ctime of files the
# first boot made, and relatime then moves the atime at every read, step
# 26.21.) The other columns come first, before any read: a read through dcfs
# reopens the file and so re-reads its attributes, which would hide an
# out-of-band change the comparison's self-checks make.
snapshot() {
	(cd "$1" && find . -path ./lost+found -prune -o -print | sort |
		while IFS= read -r sn_p; do
			sn_line=$(stat -c '%n %F %s %a %h' "$sn_p" 2>&1) || sn_line="$sn_p stat failed: $sn_line"
			sn_md5=""
			if [ -f "$sn_p" ] && [ ! -L "$sn_p" ]; then
				sn_md5=" $("${TESTUTIL:-/bin/testutil}" catnoatime "$sn_p" 2>&1 | md5sum | cut -d' ' -f1)"
			fi
			if [ "$2" = atime ] && [ ! -L "$sn_p" ] && [ ! -d "$sn_p" ]; then
				sn_line="$sn_line atime=$(stat -c %x "$sn_p" 2>&1)"
			fi
			echo "$sn_line$sn_md5"
		done)
}

# The commands the guest scripts run, as busybox applets of the
# initramfs (/bin/busybox), checked whenever a script sources this file
# there. The
# dcfs_rootfs= Debian chroot (nfs_test) is a different set (no sed: its
# packages are not Debian's essential set, third_party/debian/README.md),
# so its script names what it runs itself.
GUEST_COMMANDS="awk basename cat chgrp chmod chown chroot cmp cp cut date dd
diff dirname dmesg find grep head ln ls md5sum mkdir mkfifo mknod mount mv
readlink rm rmdir sed sleep sort stat sync tail timeout touch tr truncate
umount uname uniq wc"
if [ -x /bin/busybox ]; then
	# shellcheck disable=SC2086 # one word per command
	require_commands $GUEST_COMMANDS
fi

# disabled NAME REASON CHECK [ARGS...]: a check that fails for a reason
# outside dcfs (a kernel limitation) and is kept, googletest-style, so the
# day it starts passing shows in the log. Runs CHECK ARGS (exit status 0:
# pass; its output is the detail) and reports "TEST DISABLED_NAME DISABLED
# (REASON)" either way, never failing the run, then its would-be verdict on
# the next line: "would PASS" or "would FAIL (detail)".
disabled() {
	d_name=$1
	d_reason=$2
	shift 2
	d_verdict="would FAIL"
	d_detail=$("$@" 2>&1) && d_verdict="would PASS"
	echo "TEST DISABLED_$d_name DISABLED ($d_reason)"
	echo "  $d_verdict${d_detail:+ ($d_detail)}"
}

is_mounted() { grep -q " $1 " /proc/mounts; }

# list_names DIR: the names in DIR, sorted, one per line (not . and ..). When
# readdir fails it prints what testutil said ("ERR ENOSPC") and fails. This,
# not ls or find: busybox ls ends a listing at a readdir error without saying
# so, rc 0 and nothing printed.
list_names() {
	ln_out=$("${TESTUTIL:-/bin/testutil}" readdir-ino "$1") ||
		{ echo "$ln_out"; return 1; }
	echo "$ln_out" | awk '$1 != "." && $1 != ".." {print $1}' | sort
}

# daemon_cleanup LOG: the EXIT trap of a script that mounts dcfs at $MNT with
# start_daemon (trap 'daemon_cleanup "$LOG"' EXIT): when the script is leaving
# with a failure, the daemon's log; then the unmount, if $MOUNTED, and the
# daemon's end, if it still runs. Every command is `|| true`-guarded: this must
# run to completion whatever state the script is in, an exit by the `set -e` of
# init's `sh -e` included, and a failure in it must not hide the first one.
daemon_cleanup() {
	dc_rc=$?
	if [ "$dc_rc" -ne 0 ] || [ "$FAILED" -ne 0 ]; then
		echo "--- dcfs stderr ---"
		cat "$1" 2>/dev/null
	fi
	[ "$MOUNTED" -eq 1 ] && umount "$MNT" 2>/dev/null || true
	if [ -n "$DAEMON_PID" ] && kill -0 "$DAEMON_PID" 2>/dev/null; then
		kill "$DAEMON_PID" 2>/dev/null || true
		wait "$DAEMON_PID" 2>/dev/null || true
	fi
}

# no_out_of_band NAME LOG: the check NAME that dcfs, whose stderr is LOG, logged
# no "out-of-band" warning. dcfs (backing.cc's ReconcileAttrs and
# VerifyBackingIdentity, step 4.6) warns of any change on the backing file
# system that it did not make itself. A test that reaches the backing file
# system only through the mount, or in directories dcfs has no row for, must
# see none: one is a false positive of dcfs's own detection. Prints the count.
no_out_of_band() {
	noob_count=$(grep -c "out-of-band" "$2" 2>/dev/null || true)
	[ -n "$noob_count" ] || { fail "$1" "no readable stderr log $2"; return; }
	echo "$(basename "$0"): dcfs stderr out-of-band warning count: $noob_count"
	if [ "$noob_count" -gt 0 ]; then
		grep "out-of-band" "$2"
		fail "$1" "$noob_count out-of-band warning(s) in dcfs stderr, see above: this test changes the backing file system only through the mount, so each is a false positive of dcfs"
	else
		pass "$1"
	fi
}

# backing_fstype PATH: the filesystem type backing PATH -- "ext4", "xfs",
# "btrfs", or the raw hex magic (unrecognized) -- for guest scripts that run
# against all three backing filesystems (step 5.2: qemu_test_matrix) and
# need to branch on genuine per-filesystem semantics (generation/ACL/xattr/
# statx differences -- see README.md's "tested on" line and
# docs/conformance.md). Keyed on the statfs(2) magic number (busybox `stat
# -f -c %t`), not the type name `stat -f -c %T` prints: busybox/coreutils
# both print "ext2/ext3" for ext4's magic (0xef53 is shared by ext2/ext3/
# ext4; statfs(2) cannot tell them apart), which is useless for picking
# "ext4" back out by name.
backing_fstype() {
	case "$(stat -f -c %t "$1")" in
	ef53) echo ext4 ;;
	58465342) echo xfs ;;
	9123683e) echo btrfs ;;
	*) stat -f -c %t "$1" ;;
	esac
}

# block_sysfs DEV: the sysfs directory of the block device DEV, a path or a name
# under /dev (vdb), found from the node's major and minor number, not its name:
# a RAM disk (qemu_test's ram_disks) is a loop device that /dev/vdb is a second
# node for, which sysfs knows as loopN, and a device-mapper device is a node
# under /dev/mapper (no udev makes a symlink to dm-N here). Fails if there is
# none.
block_sysfs() {
	bs_node=/dev/$1
	case "$1" in /*) bs_node=$1 ;; esac
	bs_mm=$(printf '%d:%d' "0x$(stat -L -c %t "$bs_node")" "0x$(stat -L -c %T "$bs_node")") &&
		[ -d "/sys/dev/block/$bs_mm" ] && echo "/sys/dev/block/$bs_mm"
}

# disk_kernel_name NODE: the kernel's name for the disk of the device node NODE
# (/dev/vdb is vdb under virtio-blk and ubdb under UML, where it is a link):
# the name /proc/diskstats and /sys/block use; fails if there is no such node.
disk_kernel_name() {
	dn=$(readlink -f "$1") && [ -e "$dn" ] && echo "${dn##*/}"
}

# blocked_in_kernel STATUS: the /proc/PID/status file STATUS says the process
# is in state D (uninterruptible: a read of the disk that has not come back).
blocked_in_kernel() { grep -q '^State:.D' "$1"; }

# device_sectors DEV: the size of the block device DEV in 512-byte sectors (by
# the device, for the same reason as block_sysfs).
device_sectors() { blockdev --getsz "$1"; }

# sectors_read DEV: the "sectors read" counter of DEV (a name under /dev, vdb,
# or a path, /dev/mapper/NAME), to confirm a re-read was served from dcfs's own cache rather than the disk.
# A device with no counter would make "before" and "after" the same empty
# string and every "nothing was read" comparison pass, so that stops the
# script (SIGTERM to the shell the command substitution runs in), saying why:
# the same words as a failed check, which run-qemu.sh looks for.
sectors_read() {
	if sr_dir=$(block_sysfs "$1") && read -r line <"$sr_dir/stat"; then
		set -- $line
		echo "$3"
	else
		echo "TEST sectors-read-$(basename "$1") FAIL (no block statistics for ${1:-an empty name}: a comparison of two empty counters would pass)" >&2
		kill -TERM "$$"
		return 1
	fi
}

drop_caches() {
	sync
	"$(dirname "${TESTUTIL:-/bin/testutil}")/drop_caches" || fail drop-caches "$?"
}

# quiesce_backing: drains any backing-filesystem work the PREVIOUS mutation
# left running in the background before a zero-backing-reads baseline is
# taken. (Moved here from rename.sh; every zero-reads baseline uses it via
# drop_caches_quiesced, review L12.)
#
# xfs defers the on-disk half of removing an inode (freeing its extents and
# AG metadata -- "inode inactivation"/inodegc) to a background workqueue so
# that unlink/rmdir/a replacing rename don't have to wait for it; under
# heavy host load that workqueue can still be mid-run (reading AG metadata
# from vdb) when the baseline sectors_read is taken moments later, so the
# read lands inside the measured window and looks like a cache miss it is
# not (confirmed by reading fs/xfs/xfs_icache.c: xfs_inodegc_stop(), the
# only thing that drains it, runs nowhere except freeze and unmount).
# The same freeze also covers xfs's log synchronously: otherwise
# xfs_log_worker (every fs.xfs.xfssyncd_centisecs, 30 s) writes two dummy
# superblock transactions to the device, one per tick, the first 30-60 s
# after the last write (idle.sh measured +2 writes at ~34 s and +2 at ~65 s
# after boot, with and without dcfs running, and nothing after that).
# FIFREEZE forces exactly that drain (xfs_fs_freeze -> xfs_fs_sync_fs's
# SB_FREEZE_PAGEFAULT stage -> xfs_inodegc_stop) synchronously before it
# returns; FITHAW re-enables it with nothing left queued, so it cannot
# introduce a read of its own. Both ioctls are plain VFS freeze_super/
# thaw_super, supported the same way on ext4 and btrfs, so this runs
# unconditionally rather than branching on backing_fstype. Called before
# the baseline, not between it and the check, so a backing read genuinely
# caused by serving the check itself still falls inside the window and is
# still caught.
#
# A freeze that fails leaves nothing frozen (ignored, as before); a thaw
# that fails after a successful freeze leaves $SRC frozen and the next
# mutation would hang until the harness timeout, so that is a FAIL.
quiesce_backing() {
	if "${TESTUTIL:-/bin/testutil}" fsfreeze "$SRC" freeze >/dev/null 2>&1; then
		if ! "${TESTUTIL:-/bin/testutil}" fsfreeze "$SRC" thaw >/dev/null 2>&1; then
			fail quiesce-thaw "thaw of $SRC failed after a successful freeze; $SRC may still be frozen"
		fi
	fi
}

# drop_caches_quiesced: drop_caches; quiesce_backing; drop_caches. The
# second drop catches an inode released by the first (FORGET, then dcfs
# closes a backing fd) whose cleanup would otherwise land after the
# quiesce, inside the measured window. With a daemon running it then waits
# for the FORGETs (the last one of a written file makes dcfs re-read its
# attributes, step 23.1) to land before a zero-reads baseline: the checking
# daemon's lookup_nodes ($DCFS_COUNTERS_FILE) settles at N, the dcfs inodes
# the script still holds; a wrong N hangs to Bazel's timeout. A production
# daemon (stress_long, idle_long, readdir_boundary) writes no counters file:
# its wait is quiesce_daemon's guess.
drop_caches_quiesced() {
	drop_caches
	quiesce_backing
	drop_caches
	kill -0 "${DAEMON_PID:-}" 2>/dev/null || return 0
	[ -e "$DCFS_COUNTERS_FILE" ] || { quiesce_daemon "$DAEMON_PID"; return; }
	wait_ok waitcount $DCFS_COUNTERS_FILE lookup_nodes==$1 -- $DAEMON_PID
}

# --- daemon activity probes (write.sh) -----------------------------------
#
# Shared so every "the kernel, not dcfs, moved the bytes" check measures the
# same way (step 6.2: counting dcfs's FUSE wakeups, not its CPU ticks).

# utime (field 14) + stime (field 15) of pid $1, in clock ticks -- see
# proc(5).
cpu_ticks() { awk '{print $14 + $15}' "/proc/$1/stat"; }

# daemon_wakeups PID: sets WAKEUPS to the voluntary context switches of the
# (single-threaded) daemon so far -- one per FUSE request it blocks waiting
# for (see the write-large-passthrough comment in write.sh).
daemon_wakeups() {
	WAKEUPS=$(awk '/^voluntary_ctxt_switches:/ {print $2}' "/proc/$1/status")
}

# daemon_fd_count [PID]: the open-descriptor count of the daemon (PID, by
# default $DAEMON_PID) right now, less the one a checking daemon holds on
# $DCFS_COUNTERS_FILE(.tmp) while it rewrites it around each request. Fails,
# ls saying which /proc/PID/fd, if that cannot be read (a daemon that is gone,
# an empty DAEMON_PID): the count is then 0, and callers stop on the failure
# (`|| exit 1`) instead of comparing 0 with 0.
daemon_fd_count() { ls -l "/proc/${1:-$DAEMON_PID}/fd" |
	grep -v -e "> ${DCFS_COUNTERS_FILE:-/-}\(.tmp\)\?$" | grep -c ' -> '; }

# uptime_ms_of UPTIME: UPTIME ("SECONDS.CC", as /proc/uptime prints it) in
# milliseconds, in 10 ms steps (busybox date has no %N).
uptime_ms_of() {
	_cs=${1#*.}
	# A leading zero would make the shell read the hundredths as octal.
	_cs=${_cs#0}
	echo "$((${1%.*} * 1000 + ${_cs:-0} * 10))"
}

# uptime_ms: milliseconds since boot.
uptime_ms() {
	read -r up _ </proc/uptime
	uptime_ms_of "$up"
}

# wait_exit PID...: blocks until each process has exited, on its pidfd
# (testutil waitexit; a process that is gone already counts): an event, not a
# poll, and no timeout of its own: a hung daemon is bounded by the test's
# timeout (Bazel's, and run-qemu.sh's allowance from it), which says "hung" and
# never "slow". Works for a process that is not a child, which `wait` cannot:
# a daemon that failed to start or was killed, which umount.fuse.dcfs cannot
# wait for.
wait_exit() {
	[ "$#" -eq 0 ] || testutil waitexit "$@"
}

# cell NAME CMD: runs CMD (sh -c) with a limit of $CELL_LIMIT seconds (30) as
# a hang guard, not a verdict on time: sets CELL_OUT (its output) and CELL_RC
# (its status), and FAILs NAME, returning 1, when CMD did not return in time.
# The limit is timeout's: busybox's exits 143 (TERM) on expiry, coreutils'
# 124, and no command of a cell ends by TERM or 124 of its own accord.
cell() {
	CELL_OUT=$(timeout "${CELL_LIMIT:-30}" sh -c "$2" 2>&1)
	CELL_RC=$?
	case $CELL_RC in
	124 | 143) fail "$1" "did not return (rc $CELL_RC)"; return 1 ;;
	esac
}

# quiesce_daemon PID: waits (up to 10s) until the daemon has had no wakeup
# for 0.3s. drop_caches makes the kernel send a FORGET for every cached inode
# and dentry, asynchronously and in batches, and opening a file makes dcfs
# commit to its SQLite database; each wakeup would otherwise be counted
# against the write that happens to be running then. A daemon blocked in the
# kernel (state D: a read of the backing disk that has not come back) has had
# no wakeup because it has not run, so the wait for it to leave that state
# does not sleep: under time travel a sleeping guest's clock jumps to the next
# timer without waiting for the host-side I/O, and the wait would end with
# the read still to come.
quiesce_daemon() {
	daemon_wakeups "$1"
	q_last=$WAKEUPS
	q_stable=0 q_n=0
	while [ "$q_stable" -lt 3 ] && [ "$q_n" -lt 100 ]; do
		sleep 0.1
		while blocked_in_kernel "/proc/$1/status"; do :; done
		daemon_wakeups "$1"
		if [ "$WAKEUPS" = "$q_last" ]; then
			q_stable=$((q_stable + 1))
		else
			q_stable=0
			q_last=$WAKEUPS
		fi
		q_n=$((q_n + 1))
	done
}

# dcfs_options [--flag[=value]...]: the -o string of a foreground
# mount of $DB, with each flag as an option
# (phase 15: the plain --source command line is gone). No sync point puts
# its syncfs in a count that the test holds: dcfs's follow the quiet
# kernel's writeback, which is off, and its expiry, a day (test/qemu/README.md,
# "A quiet kernel"); a test that needs one at a given moment makes its
# request under testutil sync-point.
dcfs_options() {
	do_opts="cache_db=$DB,foreground"
	for do_flag in "$@"; do
		do_opts="$do_opts,${do_flag#--}"
	done
	echo "$do_opts"
}

# start_daemon LOG [extra dcfs flags...]: starts dcfs against $SRC/$DB,
# mounted at $MNT, with each extra flag as a mount option; waits
# for the mount to appear: `testutil waitmount` polls the kernel's mount table
# (no interval, no timeout: the caller cancels) and watches the daemon, so a
# daemon that exits without mounting ends the wait at once. Sets DAEMON_PID
# and MOUNTED (1 if the mount appeared, 0 if the daemon exited first) and
# returns 0/1 to match. The daemon stays in the foreground
# (foreground), so DAEMON_PID is dcfs.
start_daemon() {
	log=$1
	shift
	# $COST_EXEC (guest/init) starts it in the cgroup its CPU time is counted in,
	# and is empty in a guest that systemd starts (nothing counts there).
	${COST_EXEC:-} "${MOUNT_DCFS:-/sbin/mount.dcfs}" -o "$(dcfs_options "$@")" "$SRC" "$MNT" >"$log" 2>&1 &
	DAEMON_PID=$!
	MOUNTED=0
	if "${TESTUTIL:-/bin/testutil}" waitmount "$MNT" present "$DAEMON_PID"; then
		MOUNTED=1
		return 0
	fi
	return 1
}

# restart_daemon NAME LOG: SIGTERMs the current daemon (DAEMON_PID), unmounts
# the dead mount it leaves at $MNT, then start_daemon's it back
# up with no extra flags; reports "$NAME-unmount"/"$NAME-mount".
restart_daemon() {
	kill -TERM "$DAEMON_PID" 2>/dev/null || true
	wait "$DAEMON_PID" 2>/dev/null || true
	DAEMON_PID=""
	# dcfs never unmounts itself: its mount, dead, is unmounted here.
	umount "$MNT" 2>/dev/null || true
	if is_mounted "$MNT"; then
		fail "$1-unmount" "mountpoint still mounted after kill+umount"
		MOUNTED=1
	else
		pass "$1-unmount"
		MOUNTED=0
	fi
	if start_daemon "$2"; then
		pass "$1-mount"
		return 0
	fi
	fail "$1-mount" "daemon did not remount within 10s"
	return 1
}
