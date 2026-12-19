#!/bin/sh
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
# dcfs step 15.1 acceptance test: the mount.dcfs wrapper (phase 15).
#
# mount(8) runs `mount.dcfs SOURCE MOUNTPOINT [-sfnv] [-N ns] -o OPTIONS` for
# a `dcfs` mount. This test runs the wrapper as mount(8) does, on the ext4
# image vdb, and checks: the tree is served (the FUSE mount's source is the
# spec as written, umount stops dcfs, a SIGKILLed dcfs releases the
# superblock); the option split (native options are refused, dcfs.ro is
# dcfs's, remount changes only the dcfs mount, a bogus dcfs. option mounts
# nothing and says why); daemonization (the wrapper returns when dcfs answers
# FUSE_INIT, a failure after the fork is the wrapper's exit status and
# message, a daemonized dcfs has no stdio and logs to syslog, dcfs.foreground
# stays in the foreground); a file mounted below the source is served as
# the file it covers; a
# non-root caller refused with the reason.
#
# Not here (later steps of phase 15): the instance identity and cache path
# (15.3), stubs for submounts (15.4), fsck.dcfs and exports (15.5), systemd
# and fstab with util-linux's mount (15.6: this guest's busybox mount does
# not do everything mount(8) does), xfs, btrfs and NFS fixtures.
#
# Run as /tests/mount_dcfs.sh by guest/init; one "TEST ... PASS/FAIL/SKIP"
# line per check.
FAILED=0
. "$(dirname "$0")/lib.sh"
. "$(dirname "$0")/fault_lib.sh"

MOUNT_DCFS=/sbin/mount.dcfs
DEV=/dev/vdb
SRC=/src
MNT=/mnt
CACHE=/cache
OUT=/tmp/out

require_commands flock logread pidof setsid syslogd
[ -x "$MOUNT_DCFS" ] || fail wrapper-installed "$MOUNT_DCFS is not an executable"

cleanup() {
	rc=$?
	if [ "$rc" -ne 0 ] || [ "$FAILED" -ne 0 ]; then
		echo "--- last wrapper output ---"
		cat "$OUT" 2>/dev/null
		echo "--- syslog ---"
		logread 2>/dev/null | tail -n 40
	fi
	for pid in $(pidof mount.dcfs 2>/dev/null); do
		kill -KILL "$pid" 2>/dev/null || true
	done
	umount -l "$MNT" 2>/dev/null || true
	umount -l "$SRC" 2>/dev/null || true
	umount -l "$SRC/file_0.txt" 2>/dev/null || true
}
trap cleanup EXIT


# verdict STATUS NAME DETAIL: passes NAME if STATUS, the check's $?, is 0,
# else fails it with DETAIL (expanded after STATUS, either way).
verdict() { if [ "$1" -eq 0 ]; then pass "$2"; else fail "$2" "$3"; fi; }
# --- helpers ---------------------------------------------------------------

# The number of mountinfo lines whose mount point is exactly $1.
mount_count() {
	awk -v mp="$1" '$5 == mp { n++ } END { print n + 0 }' /proc/self/mountinfo
}

# The filesystem type (field after "-") and the mount source of the topmost
# mount at $1, as "TYPE SOURCE".
mount_type_source() {
	awk -v mp="$1" '$5 == mp { for (i = 6; i <= NF; i++) if ($i == "-") { t = $(i + 1); s = $(i + 2) } }
		END { print t, s }' /proc/self/mountinfo
}

# The per-mount options (field 6) of the topmost mount at $1.
mount_options_of() {
	awk -v mp="$1" '$5 == mp { o = $6 } END { print o }' /proc/self/mountinfo
}

# How many mountinfo lines name $1 as their mount source.
source_count() {
	awk -v dev="$1" '{ for (i = 6; i <= NF; i++) if ($i == "-") { if ($(i + 2) == dev) n++ } }
		END { print n + 0 }' /proc/self/mountinfo
}

# wrapper ARGS...: runs mount.dcfs (the way mount(8) does: SOURCE MOUNTPOINT
# -o OPTIONS), output in $OUT, status in WRC; bounded, since a wrapper that
# hangs would hold the guest until its timeout.
wrapper() {
	timeout 60 "$MOUNT_DCFS" "$@" >"$OUT" 2>&1
	WRC=$?
}

# Whether the last wrapper run was a refusal: it ran (127 is the shell's not
# found, which would make every refusal check pass without a wrapper) and
# failed.
refused() { [ "$WRC" -ne 0 ] && [ "$WRC" -ne 127 ]; }

# The pids of the running dcfs daemons: not a zombie, which has exited and waits
# for its parent to reap it (wait_exit returns at the exit, before that).
daemons() {
	for d_pid in $(pidof mount.dcfs 2>/dev/null); do
		grep -q '^State:[[:space:]]*Z' "/proc/$d_pid/status" 2>/dev/null || echo "$d_pid"
	done
}

# unmount_check NAME DIR: umount DIR, then the daemon (the pid in DPID) is gone.
# The `stat -f` before each unmount here is a request queued behind the RELEASE
# of every file closed before it (a close sends FUSE_RELEASE in the background
# on a plain fuse mount: fs/fuse/file.c fuse_file_put, v6.12 and v6.18), so
# its reply means the daemon served them: the unmount aborts the connection
# (fs/fuse/inode.c fuse_conn_destroy -> fuse_abort_conn) and ends a RELEASE
# not read yet, which makes DESTROY find the file open on some runs only
# (F1553). The list fiq->pending is FIFO (fs/fuse/dev.c) and dcfs serves one
# request at a time (dcfs/session_loop.cc).
unmount_check() {
	stat -f "$2" >/dev/null 2>&1; umount "$2" 2>"$OUT"
	urc=$?
	if [ "$urc" -eq 0 ] && wait_exit "$DPID"; then
		pass "$1"
	else
		fail "$1" "umount rc=$urc, dcfs $DPID still running: $(cat "$OUT")"
		kill -KILL "$DPID" 2>/dev/null || true
		umount -l "$2" 2>/dev/null || true
	fi
}

# only_one_daemon: sets DPID to the pid of the single running daemon, or "".
only_one_daemon() {
	set -- $(daemons)
	if [ "$#" -eq 1 ]; then DPID=$1; else DPID=""; fi
}

# Nothing of dcfs left: no mount at $1, no daemon.
nothing_left() {
	wait_exit $(daemons)
	[ "$(mount_count "$1")" -eq 0 ] && [ -z "$(daemons)" ]
}

# --- the tree on vdb -------------------------------------------------------

mkdir -p "$CACHE" "$MNT" "$SRC" /tmp/other
mount "$DEV" "$SRC"
mkdir -p "$SRC/d1/d2"
i=0
while [ "$i" -lt 5 ]; do
	echo "content $i" >"$SRC/file_$i.txt"
	i=$((i + 1))
done
echo deep >"$SRC/d1/d2/deep.txt"
# Keep $SRC mounted: dcfs serves directories in place
# umount "$SRC"

syslogd -C256
testutil waitpath /dev/log # syslogd has bound its socket

# --- a non-root caller is refused with the reason (decision 12) ---------------

testutil runas 1000 1000 - -- "$MOUNT_DCFS" \
	-o "dcfs.cache_db=$CACHE/nonroot.db" "$SRC" "$MNT" >"$OUT" 2>&1
rc=$?
if [ "$rc" -eq 1 ] && grep -q 'root' "$OUT" && grep -q 'CAP_SYS_ADMIN' "$OUT" &&
	nothing_left "$MNT"; then
	pass non-root-refused
else
	fail non-root-refused "rc=$rc out=$(cat "$OUT")"
fi

# --- options -----------------------------------------------------------------

# dcfs.ro is dcfs's: the dcfs mount is read-only, the backing is not.
wrapper -o "dcfs.ro,dcfs.cache_db=$CACHE/dro.db" "$SRC" "$MNT"
only_one_daemon
if [ "$WRC" -eq 0 ]; then
	touch "$MNT/new_file" 2>"$OUT"
	if grep -q 'Read-only file system' "$OUT"; then
		pass option-dcfs-ro-erofs
	else
		fail option-dcfs-ro-erofs "touch said: $(cat "$OUT")"
	fi
	case ",$(mount_options_of "$MNT")," in
	*,ro,*) pass option-dcfs-ro-mount-ro ;;
	*) fail option-dcfs-ro-mount-ro "mount options $(mount_options_of "$MNT")" ;;
	esac
	[ -n "$DPID" ] && unmount_check option-dcfs-ro-umount "$MNT"
else
	fail option-dcfs-ro-erofs "rc=$WRC out=$(cat "$OUT")"
fi

# A dcfs. option dcfs does not know: refused, named, nothing mounted.
wrapper -o "dcfs.bogus,dcfs.cache_db=$CACHE/bogus.db" "$SRC" "$MNT"
[ "$WRC" -eq 1 ] && grep -q 'dcfs.bogus' "$OUT" && nothing_left "$MNT"
verdict $? option-unknown-dcfs-refused "rc=$WRC out=$(cat "$OUT") left=$(daemons)"

# -f mounts nothing.
wrapper -f -o "dcfs.cache_db=$CACHE/fake.db" "$SRC" "$MNT"
[ "$WRC" -eq 0 ] && nothing_left "$MNT"
verdict $? fake-mounts-nothing "rc=$WRC out=$(cat "$OUT") left=$(daemons)"

# A mount point that is a file is refused, naming it.
echo x >/tmp/regular-file
wrapper -o "dcfs.cache_db=$CACHE/fileMP.db" "$SRC" /tmp/regular-file
if refused && grep -q '/tmp/regular-file' "$OUT" && nothing_left /tmp/regular-file; then
	pass mountpoint-file-refused
else
	fail mountpoint-file-refused "rc=$WRC out=$(cat "$OUT") left=$(daemons)"
fi

# --- mount -t dcfs: through mount(8) -------------------------------------------

mount -t dcfs -o "dcfs.cache_db=$CACHE/mount_t.db" "$SRC" "$MNT" 2>"$OUT"
rc=$?
only_one_daemon
if [ "$rc" -eq 0 ] && [ -n "$DPID" ] && [ "$(cat "$MNT/file_4.txt" 2>&1)" = "content 4" ]; then
	pass mount-t-dcfs
	unmount_check mount-t-dcfs-umount "$MNT"
else
	fail mount-t-dcfs "rc=$rc out=$(cat "$OUT") mounts=$(grep "$MNT" /proc/self/mountinfo)"
fi

# --- remount changes only the dcfs mount (decision 10) -------------------------


wrapper -o "dcfs.cache_db=$CACHE/remount.db" "$SRC" "$MNT"
only_one_daemon
if [ "$WRC" -eq 0 ]; then
	wrapper -o remount,dcfs.ro "$SRC" "$MNT"
	rc_ro=$WRC
	touch "$MNT/rm_file" 2>"$OUT"
	grep -q 'Read-only file system' "$OUT" && dcfs_ro=1 || dcfs_ro=0
	if touch "$SRC/rm_backing" 2>/dev/null; then backing_rw=1; else backing_rw=0; fi
	if [ "$rc_ro" -eq 0 ] && [ "$dcfs_ro" -eq 1 ] && [ "$backing_rw" -eq 1 ]; then
		pass remount-dcfs-ro-only-dcfs
	else
		fail remount-dcfs-ro-only-dcfs "rc=$rc_ro dcfs_ro=$dcfs_ro backing_rw=$backing_rw"
	fi
	wrapper -o remount "$SRC" "$MNT"
	if [ "$WRC" -eq 0 ] && touch "$MNT/rm_file" 2>"$OUT"; then
		pass remount-back-to-rw
	else
		fail remount-back-to-rw "rc=$WRC touch: $(cat "$OUT")"
	fi
	# A remount of something that is not a dcfs mount is refused, and leaves
	# that mount alone.
	wrapper -o remount,dcfs.ro /tmp/other /tmp/other
	if refused; then
		pass remount-refuses-non-dcfs
	else
		fail remount-refuses-non-dcfs "rc=$WRC out=$(cat "$OUT")"
	fi
	[ -n "$DPID" ] && unmount_check remount-umount "$MNT"
else
	fail remount-dcfs-ro-only-dcfs "mount failed rc=$WRC out=$(cat "$OUT")"
fi

# --- daemonization -------------------------------------------------------------

wrapper -o "dcfs.stderrthreshold=0,dcfs.cache_db=$CACHE/daemon.db" "$SRC" "$MNT"
only_one_daemon
if [ -n "$DPID" ]; then
	fds=$(ls -l "/proc/$DPID/fd/0" "/proc/$DPID/fd/1" "/proc/$DPID/fd/2" 2>&1 | awk '{ print $NF }' | tr '\n' ' ')
	if [ "$fds" = "/dev/null /dev/null /dev/null " ]; then
		pass daemon-stdio-is-dev-null
	else
		fail daemon-stdio-is-dev-null "fds: $fds"
	fi
	[ "$(readlink "/proc/$DPID/cwd")" = "/" ] && pass daemon-cwd-is-root || fail daemon-cwd-is-root "cwd $(readlink "/proc/$DPID/cwd")"
	sid=$(awk '{ print $6 }' "/proc/$DPID/stat")
	[ "$sid" = "$DPID" ] && pass daemon-leads-its-session || fail daemon-leads-its-session "session $sid, pid $DPID"
	# Its log went to syslog, none of it to the (closed) stderr.
	if logread | grep -q "dcfs\[$DPID\].*starting" && [ ! -s "$OUT" ]; then
		pass daemon-logs-to-syslog
	else
		fail daemon-logs-to-syslog "no start line of pid $DPID in syslog, or output: $(cat "$OUT"); $(logread | tail -n 5)"
	fi
	unmount_check daemon-umount "$MNT"
	# At the default threshold (WARNING) the INFO narrative stays out of
	# syslog: the one knob, dcfs.stderrthreshold, governs it.
	wrapper -o "dcfs.cache_db=$CACHE/quiet.db" "$SRC" "$MNT"
	only_one_daemon
	if [ -n "$DPID" ]; then
		if logread | grep -q "dcfs\[$DPID\].*starting"; then
			fail daemon-syslog-follows-threshold "INFO lines of pid $DPID reached syslog: $(logread | grep "dcfs\[$DPID\]")"
		else
			pass daemon-syslog-follows-threshold
		fi
		unmount_check daemon-quiet-umount "$MNT"
	else
		fail daemon-syslog-follows-threshold "no daemon: rc=$WRC out=$(cat "$OUT")"
	fi
else
	fail daemon-stdio-is-dev-null "no daemon: rc=$WRC out=$(cat "$OUT")"
fi

# A failure after the fork (the cache database's writer lock is held): the
# wrapper reports it with a non-zero status and message, nothing mounted.
: >"$CACHE/locked.db"
testutil sqlite-lock "$CACHE/locked.db" 25 >/tmp/lock.out 2>&1 &
LOCKER=$!
testutil waitline /tmp/lock.out READY "$LOCKER" || true
wrapper -o "dcfs.cache_db=$CACHE/locked.db" "$SRC" "$MNT"
if [ "$WRC" -eq 32 ] && grep -qi 'locked' "$OUT" && nothing_left "$MNT"; then
	pass daemon-late-failure-reported
else
	fail daemon-late-failure-reported "rc=$WRC out=$(cat "$OUT") left=$(daemons)"
fi
kill "$LOCKER" 2>/dev/null
wait "$LOCKER" 2>/dev/null

# dcfs.foreground: no fork, the process stays, the log reaches stderr as well
# as syslog.
"$MOUNT_DCFS" -o "dcfs.foreground,dcfs.stderrthreshold=0,dcfs.cache_db=$CACHE/fg.db" \
	"$SRC" "$MNT" >"$OUT" 2>&1 &
FG=$!
testutil waitmount "$MNT" present "$FG" || true
if [ "$(mount_count "$MNT")" -eq 1 ] && kill -0 "$FG" 2>/dev/null; then
	pass foreground-stays
	if grep -q 'starting' "$OUT"; then
		pass foreground-logs-to-stderr
	else
		fail foreground-logs-to-stderr "stderr: $(cat "$OUT")"
	fi
	if logread | grep -q "dcfs\[$FG\]"; then
		fail foreground-no-syslog "a foreground dcfs logged to syslog: $(logread | grep "dcfs\[$FG\]")"
	else
		pass foreground-no-syslog
	fi
	# SIGTERM: exit 0, and the mount left dead (dcfs never unmounts itself;
	# russ, 2026-12-11: "Yes, on a signal just leave a dead mount."), which
	# an umount then ends.
	kill -TERM "$FG"
	wait "$FG"
	rc=$?
	n=$(mount_count "$MNT")
	[ "$rc" -eq 0 ] && [ "$n" -eq 1 ] && ! ls "$MNT" >/dev/null 2>&1 &&
		umount "$MNT" && [ "$(mount_count "$MNT")" -eq 0 ]
	verdict $? foreground-sigterm-leaves-a-dead-mount \
		"rc=$rc mounts before umount: $n, now: $(grep "$MNT" /proc/self/mountinfo)"
else
	fail foreground-stays "no mount or exited: $(cat "$OUT")"
	kill -KILL "$FG" 2>/dev/null
fi

# A file mounted below SOURCE: dcfs starts and serves the file it covers,
# since it reads SOURCE through a clone of its mount without the mounts below
# it (CloneSource).
mount -o bind "$SRC/file_1.txt" "$SRC/file_0.txt"
wrapper -o "dcfs.cache_db=$CACHE/nonefile.db" "$SRC" "$MNT"
[ "$WRC" -eq 0 ] && [ "$(cat "$MNT/file_0.txt" 2>&1)" = "content 0" ] &&
	[ "$(cat "$SRC/file_0.txt" 2>&1)" = "content 1" ]
verdict $? bind-file-below-covered-served "rc=$WRC out=$(cat "$OUT") served=$(cat "$MNT/file_0.txt" 2>&1)"
only_one_daemon
[ -n "$DPID" ] && unmount_check bind-file-below-umount "$MNT"
umount "$SRC/file_0.txt"

# --- the bind form: SOURCE, a directory, opened in place (step 15.9: was none) --

wrapper -o "dcfs.cache_db=$CACHE/none.db" "$SRC" "$MNT"
only_one_daemon
set -- $(mount_type_source "$MNT")
if [ "$WRC" -eq 0 ] && [ "$(cat "$MNT/file_0.txt" 2>&1)" = "content 0" ] &&
	[ "$1" = "fuse.dcfs" ] && [ "$2" = "$SRC" ]; then
	pass bind-to-another-path
else
	fail bind-to-another-path "rc=$WRC type=$1 source=$2 out=$(cat "$OUT")"
fi
# No backing mount in the table: the clone dcfs reads through is in a mount
# namespace of its own, so $SRC has just its one mount, which dcfs keeps busy
# by the descriptor it holds on it.
[ -n "$DPID" ] && [ "$(mount_count "$SRC")" -eq 1 ] && pass bind-no-extra-mount || fail bind-no-extra-mount "$(grep "$SRC" /proc/self/mountinfo)"
# (By device: busybox's umount takes /src for the FUSE mount's source, which
# is also spelled /src, and unmounts that.)
umount "$DEV" 2>"$OUT.busy"
if [ "$(mount_count "$SRC")" -eq 1 ] && grep -qi 'busy' "$OUT.busy"; then
	pass bind-keeps-the-real-mount-busy
else
	fail bind-keeps-the-real-mount-busy "$(cat "$OUT.busy") mounts=$(mount_count "$SRC")"
fi
# The administrator's mount is remounted with its own options, and dcfs sees
# the filesystem go read-only: writes through dcfs fail with EROFS.
mount -o remount,ro "$SRC" 2>"$OUT"
touch "$MNT/after_ro" 2>>"$OUT"
if grep -q 'Read-only file system' "$OUT"; then
	pass bind-remount-ro-gives-erofs
else
	fail bind-remount-ro-gives-erofs "$(cat "$OUT")"
fi
mount -o remount,rw "$SRC" 2>/dev/null
[ -n "$DPID" ] && unmount_check bind-umount "$MNT"

wrapper -o "dcfs.cache_db=$CACHE/noneover.db" "$SRC" "$SRC"
only_one_daemon
if [ "$WRC" -eq 0 ] && [ "$(mount_count "$SRC")" -eq 2 ] && [ "$(cat "$SRC/file_2.txt" 2>&1)" = "content 2" ]; then
	pass bind-over-source
else
	fail bind-over-source "rc=$WRC mounts=$(grep "$SRC" /proc/self/mountinfo) out=$(cat "$OUT")"
fi
[ -n "$DPID" ] && unmount_check bind-over-source-umount "$SRC"

# A source that is not there or not a directory is refused naming it.
wrapper -o "dcfs.cache_db=$CACHE/missing.db" /nonexistent "$MNT"
if refused && grep -q '/nonexistent' "$OUT" && nothing_left "$MNT"; then
	pass bind-missing-source-refused
else
	fail bind-missing-source-refused "rc=$WRC out=$(cat "$OUT")"
fi

# --- relative paths: the daemon's chdir("/") must not change their meaning ---

mkdir -p /tmp/rel_mnt
(cd /tmp && "$MOUNT_DCFS" -o "dcfs.cache_db=rel.db" ../src rel_mnt) >"$OUT" 2>&1
WRC=$?
only_one_daemon
if [ "$WRC" -eq 0 ] && [ "$(cat /tmp/rel_mnt/file_0.txt 2>&1)" = "content 0" ] && [ -f /tmp/rel.db ]; then
	pass relative-paths-in-daemon-mode
else
	fail relative-paths-in-daemon-mode "rc=$WRC out=$(cat "$OUT") db=$(ls /tmp/rel.db /rel.db 2>&1)"
fi
[ -n "$DPID" ] && unmount_check relative-paths-umount /tmp/rel_mnt

# --- native options are refused (decision 6) ----------------------------

wrapper -o "ro,dcfs.cache_db=$CACHE/noneopts.db" "$SRC" "$MNT"
if [ "$WRC" -eq 1 ] && grep -q 'ro' "$OUT" && nothing_left "$MNT"; then
	pass bind-refuses-native-options
else
	fail bind-refuses-native-options "rc=$WRC out=$(cat "$OUT") left=$(daemons)"
fi
# allow_other is always on (step 15.8): naming it, either way, is a usage
# error (exit 1) that says so, and nothing is mounted.
for allow in dcfs.allow_other dcfs.allow_other=0 allow_other; do
	wrapper -o "$allow,dcfs.cache_db=$CACHE/ao.db" "$SRC" "$MNT"
	if [ "$WRC" -eq 1 ] && grep -q 'always allows other users' "$OUT" && grep -q 'remove it' "$OUT" && nothing_left "$MNT"; then
		pass "refuses-$allow"
	else
		fail "refuses-$allow" "rc=$WRC out=$(cat "$OUT") left=$(daemons)"
	fi
done
# The sync interval must be positive and finite (step 25.28b): it is the
# cadence of the sync points, so none of 0, a negative, NaN or an infinite
# one (no periodic sync point ever) means anything. What counts is the
# duration the seconds become: 1e300 is finite as a number but past
# absl::Duration's range, so infinite, and 1e-300 rounds to zero.
for interval in 0 -1 nan inf 1e300 1e-300; do
	wrapper -o "dcfs.sync_interval_sec=$interval,dcfs.cache_db=$CACHE/si.db" "$SRC" "$MNT"
	if [ "$WRC" -eq 1 ] && grep -q 'sync_interval_sec must be positive' "$OUT" && nothing_left "$MNT"; then
		pass "refuses-sync-interval-$interval"
	else
		fail "refuses-sync-interval-$interval" "rc=$WRC out=$(cat "$OUT") left=$(daemons)"
	fi
done
# A mount does reach other users: a world-readable file reads as nobody.
wrapper -o "dcfs.cache_db=$CACHE/ao2.db" "$SRC" "$MNT"
only_one_daemon
if [ "$WRC" -eq 0 ] && testutil runas 65534 65534 - -- cat "$MNT/file_0.txt" >"$OUT.ao" 2>&1 && [ "$(cat "$OUT.ao")" = "content 0" ]; then
	pass other-users-reach-the-mount
else
	fail other-users-reach-the-mount "rc=$WRC: $(cat "$OUT") $(cat "$OUT.ao" 2>&1)"
fi
[ -n "$DPID" ] && unmount_check other-users-umount "$MNT"
# What libmount adds to a helper's options (rw or ro, fstab's nofail, _netdev,
# ...) is not an error for the bind form.
wrapper -o "rw,nofail,_netdev,noauto,defaults,dcfs.cache_db=$CACHE/rm2.db" "$SRC" "$MNT"
only_one_daemon
if [ "$WRC" -eq 0 ]; then
	pass bind-accepts-libmount-options
else
	fail bind-accepts-libmount-options "rc=$WRC out=$(cat "$OUT")"
fi
# A remount cannot change the underlying mount: a native option that libmount
# merged in from fstab is ignored, with a warning naming it. ro is the VFS
# flag, as for mount(8) on any filesystem: the dcfs mount goes read-only, and
# rw makes it writable again.
ok=; wrapper -o remount,ro,noatime,nofail "$SRC" "$MNT"; first=$WRC
grep -q "s noatime" "$OUT" && touch "$MNT/x" 2>&1 | grep -q Read-only && ok=1
wrapper -o remount,rw "$SRC" "$MNT"
if [ "$first$WRC$ok" = 001 ] && touch "$MNT/rw"; then pass remount-ro-then-rw
else fail remount-ro-then-rw "rc=$first,$WRC ok=$ok out=$(cat "$OUT")"
fi
[ -n "$DPID" ] && unmount_check remount-native-umount "$MNT"

umount "$SRC" 2>/dev/null

# --- the helper's other names and its usage ------------------------------------

# libmount looks for mount.<type> with the type of the mountinfo line
# (fuse.dcfs) on a remount.
if [ -x /sbin/mount.fuse.dcfs ] && /sbin/mount.fuse.dcfs -V 2>&1 | grep -q '^mount.dcfs (dcfs '; then
	pass mount-fuse-dcfs-name
else
	fail mount-fuse-dcfs-name "$(/sbin/mount.fuse.dcfs -V 2>&1)"
fi
"$MOUNT_DCFS" -x >"$OUT" 2>&1
if [ "$?" -eq 1 ] && grep -q 'usage: mount.dcfs' "$OUT"; then
	pass usage-exits-one
else
	fail usage-exits-one "$(cat "$OUT")"
fi

# --- umount.fuse.dcfs and umount.fuse (step 15.6b) ------------------------------

# The helpers umount(8) runs to unmount a dcfs mount (dcfs/mount_dcfs.h has
# which name when): each runs `umount -i` with the options it was given and,
# for a dcfs mount whose superblock this unmount ended, then waits (no timeout)
# for the daemon to exit, so that "unmounted" means "stopped". The kernel says
# whether the superblock ended in fusectl, which this guest mounts below. This
# guest's umount is busybox's, which has no -i: /bin/umount is made a script
# that drops it. A daemon is made slow to exit with a backing device whose
# writes take SLOW_WRITE_MS once the test says so: a write through dcfs leaves
# dirty pages on the backing filesystem, and the daemon's last act, the syncfs
# of the backing filesystem, then takes seconds after the unmount has returned.
UMOUNT_HELPER=/sbin/umount.fuse.dcfs
rm -f /bin/umount
cat >/bin/umount <<'EOF_UMOUNT'
#!/bin/sh
# What util-linux's `umount -i` is, for busybox's umount.
args=
for a in "$@"; do
	[ "$a" = -i ] || args="$args $a"
done
exec /bin/busybox umount $args
EOF_UMOUNT
chmod +x /bin/umount
SLOW_WRITE_MS=2000
FUSECTL=/sys/fs/fuse/connections
mount -t fusectl fusectl "$FUSECTL"

# slow_writes MS: the writes of the "slow" device take MS milliseconds from now
# on (0: none).
slow_writes() {
	sw_sectors=$(device_sectors "$DEV")
	"$DMSETUP" suspend --nolockfs --noudevsync slow &&
		"$DMSETUP" load slow --table "0 $sw_sectors delay $DEV 0 0 $DEV 0 $1" &&
		"$DMSETUP" resume --noudevsync slow
}

# uptime_ms: the guest's uptime in milliseconds.
uptime_ms() { awk '{ printf "%d", $1 * 1000 }' /proc/uptime; }

# mount_device DIR: "major:minor" of the topmost mount at DIR.
mount_device() {
	awk -v mp="$1" '$5 == mp { d = $3 } END { print d }' /proc/self/mountinfo
}

# wait_daemon_exit DEVICE: blocks until the daemon of the mount that had
# DEVICE has exited: its lock (dcfs/umount_helper.h) is released when it
# does. For the checks that did not unmount with the helper.
wait_daemon_exit() {
	flock "/run/dcfs/$(echo "$1" | tr : _).lock" true
}

# daemon_finished DEVICE: the daemon of the mount that had DEVICE has done its
# last act, the removal of its lock file (dcfs/umount_helper.h), so what the
# helper waited for is over: the lock itself is released when the process
# closes its files a moment before it becomes a zombie, which a check of the
# process would race with.
daemon_finished() {
	[ ! -e "/run/dcfs/$(echo "$1" | tr : _).lock" ]
}

for helper in umount.fuse.dcfs umount.fuse; do
	if [ ! -x "/sbin/$helper" ]; then
		fail "$helper-installed" "/sbin/$helper is not an executable"
	else
		"/sbin/$helper" -V >"$OUT" 2>&1
		vrc=$?
		if [ "$vrc" -eq 0 ] && grep -q '^umount.fuse.dcfs (dcfs ' "$OUT"; then
			pass "$helper-name"
		else
			fail "$helper-name" "$(cat "$OUT")"
		fi
	fi
done

if ! fault_wrap slow "$DEV"; then
	fail umount-helper-fixture "cannot wrap $DEV in a dm device"
else
	SLOW=$(fault_dev slow)
	mkdir -p /tmp/slow_raw
	mount "$SLOW" /tmp/slow_raw

	# The fixture: the daemon of a plain `umount` is still running when umount
	# returns (it is syncing, with a slow backing disk): the race the helper
	# closes.
	wrapper -o "dcfs.cache_db=$CACHE/slow1.db" /tmp/slow_raw "$MNT"
	only_one_daemon
	FIXTURE_PID=$DPID
	FIXTURE_DEV=$(mount_device "$MNT")
	echo dirty >"$MNT/umount_dirty"; stat -f "$MNT" >/dev/null 2>&1
	slow_writes "$SLOW_WRITE_MS"
	umount "$MNT" 2>"$OUT"
	if [ -n "$FIXTURE_PID" ] && [ -d "/proc/$FIXTURE_PID" ] && [ "$(mount_count "$MNT")" -eq 0 ]; then
		pass umount-helper-fixture-daemon-outlives-umount
	else
		fail umount-helper-fixture-daemon-outlives-umount "pid '$FIXTURE_PID' rc: $(cat "$OUT")"
	fi
	wait_daemon_exit "$FIXTURE_DEV"
	slow_writes 0

	# The helper waits for the daemon: it is gone when the helper returns, so
	# a mount of the same instance right after it finds the cache database
	# free.
	wrapper -o "dcfs.cache_db=$CACHE/slow2.db" /tmp/slow_raw "$MNT"
	only_one_daemon
	WAIT_PID=$DPID
	WAIT_DEV=$(mount_device "$MNT")
	echo dirty >"$MNT/umount_dirty"; stat -f "$MNT" >/dev/null 2>&1
	slow_writes "$SLOW_WRITE_MS"
	started=$(uptime_ms)
	"$UMOUNT_HELPER" "$MNT" >"$OUT" 2>&1
	hrc=$?
	elapsed=$(($(uptime_ms) - started))
	if [ "$hrc" -eq 0 ] && [ "$(mount_count "$MNT")" -eq 0 ] && [ "$elapsed" -ge 1000 ] && daemon_finished "$WAIT_DEV"; then
		pass umount-helper-waits-for-the-daemon
	else
		fail umount-helper-waits-for-the-daemon "rc=$hrc, took $elapsed ms, mounts=$(mount_count "$MNT"), daemon $WAIT_PID ($WAIT_DEV): $(cat "$OUT")"
	fi
	slow_writes 0
	wrapper -o "dcfs.cache_db=$CACHE/slow2.db" /tmp/slow_raw "$MNT"
	if [ "$WRC" -eq 0 ] && [ "$(cat "$MNT/umount_dirty" 2>&1)" = dirty ]; then
		pass umount-helper-then-mount-at-once
	else
		fail umount-helper-then-mount-at-once "rc=$WRC: $(cat "$OUT")"
	fi

	# Through a symbolic link to the mount point (the helper resolves it only
	# when nothing is mounted at the path as given), and by the other name.
	ln -sf "$MNT" /tmp/mnt_link
	echo dirty2 >"$MNT/umount_dirty2"; stat -f "$MNT" >/dev/null 2>&1
	only_one_daemon
	LINK_PID=$DPID
	LINK_DEV=$(mount_device "$MNT")
	slow_writes "$SLOW_WRITE_MS"
	/sbin/umount.fuse /tmp/mnt_link >"$OUT" 2>&1
	hrc=$?
	if [ "$hrc" -eq 0 ] && [ "$(mount_count "$MNT")" -eq 0 ] && daemon_finished "$LINK_DEV"; then
		pass umount-helper-through-a-symlink-as-umount-fuse
	else
		fail umount-helper-through-a-symlink-as-umount-fuse "rc=$hrc mounts=$(mount_count "$MNT") daemon $LINK_PID ($LINK_DEV): $(cat "$OUT")"
	fi
	slow_writes 0

	wrapper -o "dcfs.cache_db=$CACHE/slow3.db" /tmp/slow_raw "$MNT"
	only_one_daemon
	CRASH_DEV=$(mount_device "$MNT")
	kill -KILL "$DPID"
	"$UMOUNT_HELPER" "$MNT" >"$OUT" 2>&1
	hrc=$?
	wait_daemon_exit "$CRASH_DEV"
	if [ "$hrc" -eq 0 ] && [ "$(mount_count "$MNT")" -eq 0 ]; then
		pass umount-helper-daemon-already-gone
	else
		fail umount-helper-daemon-already-gone "rc=$hrc mounts=$(mount_count "$MNT"): $(cat "$OUT")"
	fi
	wrapper -o "dcfs.cache_db=$CACHE/slow3.db" /tmp/slow_raw "$MNT"
	if [ "$WRC" -eq 0 ]; then
		pass umount-helper-crashed-instance-mounts-again
	else
		fail umount-helper-crashed-instance-mounts-again "rc=$WRC: $(cat "$OUT")"
	fi

	# An unmount that does not end the superblock does not wait: the daemon
	# serves the mount still. A bind mount of it, then `-r` on a busy mount,
	# then a copy in another mount namespace. (A helper that waited for the
	# daemon here would wait for something the unmount did not do; the test
	# would hang until its own timeout.)
	only_one_daemon
	KEEP_PID=$DPID
	KEEP_DEV=$(mount_device "$MNT")
	echo keep >"$MNT/keep.txt"
	mkdir -p /tmp/bindcopy
	mount --bind "$MNT" /tmp/bindcopy
	"$UMOUNT_HELPER" "$MNT" >"$OUT" 2>&1
	hrc=$?
	if [ "$hrc" -eq 0 ] && [ "$(mount_count "$MNT")" -eq 0 ] && [ -d "/proc/$KEEP_PID" ] &&
		[ "$(cat /tmp/bindcopy/keep.txt 2>&1)" = keep ]; then
		pass umount-helper-bind-copy-keeps-the-daemon
	else
		fail umount-helper-bind-copy-keeps-the-daemon "rc=$hrc mounts=$(mount_count "$MNT"): $(cat "$OUT")"
	fi
	# The last copy ends it: now it waits, and the daemon is gone. The
	# connection's directory in fusectl is what tells the helper: there while
	# a copy is mounted, removed with the superblock.
	conn_before=no
	[ -d "$FUSECTL/${KEEP_DEV#*:}" ] && conn_before=yes
	slow_writes "$SLOW_WRITE_MS"
	echo more >/tmp/bindcopy/more.txt; stat -f /tmp/bindcopy >/dev/null 2>&1
	started=$(uptime_ms)
	"$UMOUNT_HELPER" /tmp/bindcopy >"$OUT" 2>&1
	hrc=$?
	elapsed=$(($(uptime_ms) - started))
	conn_after=yes
	[ -d "$FUSECTL/${KEEP_DEV#*:}" ] || conn_after=no
	if [ "$hrc" -eq 0 ] && daemon_finished "$KEEP_DEV" && [ "$conn_before" = yes ] && [ "$conn_after" = no ] && [ "$elapsed" -ge 1000 ]; then
		pass umount-helper-last-copy-waits
	else
		fail umount-helper-last-copy-waits "rc=$hrc daemon $KEEP_PID ($KEEP_DEV) fusectl entry before=$conn_before after=$conn_after, took $elapsed ms: $(cat "$OUT")"
	fi
	slow_writes 0

	wrapper -o "dcfs.cache_db=$CACHE/slow6.db" /tmp/slow_raw "$MNT"
	only_one_daemon
	NS_PID=$DPID
	NS_DEV=$(mount_device "$MNT")
	rm -f /tmp/ns.fifo /tmp/ns_in.fifo
	mkfifo /tmp/ns.fifo /tmp/ns_in.fifo
	unshare -m sh -c 'echo in >/tmp/ns_in.fifo; exec cat /tmp/ns.fifo >/dev/null' &
	read -r ns_says </tmp/ns_in.fifo
	exec 8>/tmp/ns.fifo
	"$UMOUNT_HELPER" "$MNT" >"$OUT" 2>&1
	hrc=$?
	if [ "$hrc" -eq 0 ] && [ "$(mount_count "$MNT")" -eq 0 ] && [ -d "/proc/$NS_PID" ]; then
		pass umount-helper-copy-in-another-namespace-keeps-the-daemon
	else
		fail umount-helper-copy-in-another-namespace-keeps-the-daemon "rc=$hrc mounts=$(mount_count "$MNT") daemon $NS_PID: $(cat "$OUT")"
	fi
	exec 8>&-
	wait_daemon_exit "$NS_DEV" # the namespace ends with its last process

	# A busy mount: -l detaches now and does not wait (the daemon exits when
	# the last user lets go); without -l the unmount fails with umount's own
	# status and nothing changes; -r (remount read-only if busy) is an unmount
	# that ended nothing.
	wrapper -o "dcfs.cache_db=$CACHE/slow5.db" /tmp/slow_raw "$MNT"
	only_one_daemon
	BUSY_PID=$DPID
	BUSY_DEV=$(mount_device "$MNT")
	rm -f /tmp/hold.fifo /tmp/in.fifo
	mkfifo /tmp/hold.fifo /tmp/in.fifo
	(cd "$MNT" && echo in >/tmp/in.fifo && exec cat /tmp/hold.fifo >/dev/null) &
	read -r busy_says </tmp/in.fifo
	exec 9>/tmp/hold.fifo
	/bin/umount "$MNT" >"$OUT.native" 2>&1
	native_rc=$?
	"$UMOUNT_HELPER" "$MNT" >"$OUT" 2>&1
	hrc=$?
	if [ "$native_rc" -ne 0 ] && [ "$hrc" -eq "$native_rc" ] && grep -qi 'busy' "$OUT" && [ "$(mount_count "$MNT")" -eq 1 ] && [ -d "/proc/$BUSY_PID" ]; then
		pass umount-helper-busy-fails-with-umounts-status
	else
		fail umount-helper-busy-fails-with-umounts-status "umount rc=$native_rc, helper rc=$hrc mounts=$(mount_count "$MNT"): $(cat "$OUT")"
	fi
	"$UMOUNT_HELPER" -r "$MNT" >"$OUT" 2>&1
	hrc=$?
	if [ "$hrc" -eq 0 ] && [ "$(mount_count "$MNT")" -eq 1 ] && [ -d "/proc/$BUSY_PID" ]; then
		pass umount-helper-r-on-a-busy-mount-returns-with-the-daemon-alive
	else
		fail umount-helper-r-on-a-busy-mount-returns-with-the-daemon-alive "rc=$hrc mounts=$(mount_count "$MNT"): $(cat "$OUT")"
	fi
	"$UMOUNT_HELPER" -l "$MNT" >"$OUT" 2>&1
	hrc=$?
	if [ "$hrc" -eq 0 ] && [ "$(mount_count "$MNT")" -eq 0 ] && [ -d "/proc/$BUSY_PID" ]; then
		pass umount-helper-lazy-detaches-and-does-not-wait
	else
		fail umount-helper-lazy-detaches-and-does-not-wait "rc=$hrc mounts=$(mount_count "$MNT") daemon=$([ -d "/proc/$BUSY_PID" ] && echo alive || echo gone): $(cat "$OUT")"
	fi
	exec 9>&-
	# The daemon exits once the last user is gone (one that never did would
	# hang here until the test's own timeout).
	wait_daemon_exit "$BUSY_DEV"
	pass umount-helper-lazy-daemon-exits-when-released

	# -f aborts the connection: an idle mount unmounts and the daemon goes.
	wrapper -o "dcfs.cache_db=$CACHE/slow4.db" /tmp/slow_raw "$MNT"
	"$UMOUNT_HELPER" -f "$MNT" >"$OUT" 2>&1
	hrc=$?
	if [ "$hrc" -eq 0 ] && [ "$(mount_count "$MNT")" -eq 0 ]; then
		pass umount-helper-force
	else
		fail umount-helper-force "rc=$hrc: $(cat "$OUT")"
	fi

	# Without fusectl the helper cannot tell whether the unmount ended the
	# superblock, and does not wait: the daemon is still syncing when it
	# returns.
	umount "$FUSECTL"
	wrapper -o "dcfs.cache_db=$CACHE/slow7.db" /tmp/slow_raw "$MNT"
	only_one_daemon
	NOCTL_PID=$DPID
	NOCTL_DEV=$(mount_device "$MNT")
	echo dirty3 >"$MNT/umount_dirty3"; stat -f "$MNT" >/dev/null 2>&1
	slow_writes "$SLOW_WRITE_MS"
	"$UMOUNT_HELPER" "$MNT" >"$OUT" 2>&1
	hrc=$?
	if [ "$hrc" -eq 0 ] && [ "$(mount_count "$MNT")" -eq 0 ] && [ -d "/proc/$NOCTL_PID" ]; then
		pass umount-helper-without-fusectl-does-not-wait
	else
		fail umount-helper-without-fusectl-does-not-wait "rc=$hrc daemon $NOCTL_PID: $(cat "$OUT")"
	fi
	wait_daemon_exit "$NOCTL_DEV"
	slow_writes 0
	mount -t fusectl fusectl "$FUSECTL"

	# A usage mistake is 1; a mount that is not dcfs's is simply unmounted
	# (umount -i), with umount's status; options the helper does not know go to
	# umount.
	"$UMOUNT_HELPER" >"$OUT" 2>&1
	rc_none=$?
	"$UMOUNT_HELPER" -f >"$OUT.2" 2>&1
	rc_flags=$?
	"$UMOUNT_HELPER" "$MNT" /tmp >"$OUT.3" 2>&1
	rc_two=$?
	if [ "$rc_none" -eq 1 ] && [ "$rc_flags" -eq 1 ] && [ "$rc_two" -eq 1 ] && grep -q 'usage: umount.fuse.dcfs' "$OUT"; then
		pass umount-helper-usage-errors-exit-1
	else
		fail umount-helper-usage-errors-exit-1 "none=$rc_none flags=$rc_flags two=$rc_two: $(cat "$OUT")"
	fi
	mkdir -p /tmp/tm
	mount -t tmpfs tmpfs /tmp/tm
	/sbin/umount.fuse -n /tmp/tm >"$OUT" 2>&1
	rc_plain=$?
	if [ "$rc_plain" -eq 0 ] && [ "$(mount_count /tmp/tm)" -eq 0 ]; then
		pass umount-helper-unmounts-what-is-not-dcfs
	else
		fail umount-helper-unmounts-what-is-not-dcfs "rc=$rc_plain: $(cat "$OUT")"
	fi
	"$UMOUNT_HELPER" /tmp/not-mounted >"$OUT" 2>&1
	rc_not=$?
	if [ "$rc_not" -ne 0 ]; then
		pass umount-helper-passes-umounts-failure-on
	else
		fail umount-helper-passes-umounts-failure-on "rc=0 for something that is not mounted"
	fi
	umount /tmp/slow_raw
	fault_unwrap slow
fi

# --- fsck.dcfs (step 15.5) -------------------------------------------------------
#
# fsck(8) and systemd-fsck run `fsck.dcfs FLAGS DEVICE` for a line with a
# passno. It finds its line's options through findmnt (util-linux: the systemd
# guest covers that), or takes them with -o, which is what this guest does: no
# findmnt here.
FSCK=/sbin/fsck.dcfs

if [ ! -x "$FSCK" ]; then
	fail fsck-installed "$FSCK is not an executable"
else
	"$FSCK" -V >"$OUT" 2>&1
	if [ $? -eq 0 ] && grep -q '^fsck.dcfs (dcfs ' "$OUT"; then
		pass fsck-version
	else
		fail fsck-version "$(cat "$OUT")"
	fi

	# A cache that is not a database.
	garbage_cache() { head -c 8192 /dev/zero | tr '\0' x >"$1"; }

	# A directory, no device to check; the cache is.
	rm -f "$CACHE/fs1.db"
	"$FSCK" -n -o "dcfs.cache_db=$CACHE/fs1.db" "$SRC" >"$OUT" 2>&1
	if [ $? -eq 0 ] && grep -q 'no device to check' "$OUT" && [ ! -e "$CACHE/fs1.db" ]; then
		pass fsck-bind-has-no-device-and-creates-nothing
	else
		fail fsck-bind-has-no-device-and-creates-nothing "rc=$? $(cat "$OUT")"
	fi

	# The cache: -n reports (4), -y rebuilds (1).
	garbage_cache "$CACHE/fs3.db"
	"$FSCK" -n -o "dcfs.cache_db=$CACHE/fs3.db" "$SRC" >"$OUT" 2>&1
	rc_n=$?
	if [ "$rc_n" -eq 4 ] && grep -q 'is corrupt' "$OUT" && [ -e "$CACHE/fs3.db" ]; then
		pass fsck-n-reports-a-corrupt-cache
	else
		fail fsck-n-reports-a-corrupt-cache "rc=$rc_n $(cat "$OUT")"
	fi
	"$FSCK" -y -o "dcfs.cache_db=$CACHE/fs3.db" "$SRC" >"$OUT" 2>&1
	rc_y=$?
	if [ "$rc_y" -eq 1 ] && grep -q 'starts cold' "$OUT" && [ ! -e "$CACHE/fs3.db" ]; then
		pass fsck-y-rebuilds-a-corrupt-cache
	else
		fail fsck-y-rebuilds-a-corrupt-cache "rc=$rc_y $(cat "$OUT")"
	fi
	# A daemon serves $SRC and needs its filesystem's FS_IOC_GETFSUUID: a
	# tmpfs has it, the ramfs that is the root of a UML guest does not (the
	# root of a QEMU guest is a tmpfs, so there this changes nothing). That
	# root has no relatime either, so this one is strictatime: the strict
	# access-time rule of dcfs/backing.cc, InitRoot, is read from it.
	rm -f "$CACHE/fs3.db" && mount -t tmpfs -o strictatime tmpfs "$SRC"

	# A database a daemon holds is reported, never waited for or touched.
	wrapper -o "dcfs.cache_db=$CACHE/fs4.db" "$SRC" "$MNT"
	only_one_daemon
	FSCK_HELD_PID=$DPID
	"$FSCK" -y -o "dcfs.cache_db=$CACHE/fs4.db" "$SRC" >"$OUT" 2>&1
	rc_h=$?
	if [ "$rc_h" -eq 8 ] && grep -q 'in use by a running dcfs' "$OUT" && [ -e "$CACHE/fs4.db" ] && [ -d "/proc/$FSCK_HELD_PID" ]; then
		pass fsck-held-cache-is-reported-not-touched
	else
		fail fsck-held-cache-is-reported-not-touched "rc=$rc_h $(cat "$OUT")"
	fi
	[ -n "$FSCK_HELD_PID" ] && unmount_check fsck-held-daemon-unmounts "$MNT"
	# And once unmounted the same database checks clean.
	"$FSCK" -n -o "dcfs.cache_db=$CACHE/fs4.db" "$SRC" >"$OUT" 2>&1
	[ $? -eq 0 ] && grep -q ': clean' "$OUT" && pass fsck-unmounted-cache-is-clean || fail fsck-unmounted-cache-is-clean "$(cat "$OUT")"

	# Usage and operational errors: 16, and 8 (no fstab line: findmnt is not here).
	"$FSCK" >"$OUT" 2>&1
	rc_u1=$?
	"$FSCK" /dev/a /dev/b >"$OUT" 2>&1
	rc_u2=$?
	"$FSCK" -o >"$OUT" 2>&1
	rc_u3=$?
	if [ "$rc_u1" -eq 16 ] && [ "$rc_u2" -eq 16 ] && [ "$rc_u3" -eq 16 ] && grep -q 'usage: fsck.dcfs' "$OUT"; then
		pass fsck-usage-errors-are-16
	else
		fail fsck-usage-errors-are-16 "$rc_u1 $rc_u2 $rc_u3: $(cat "$OUT")"
	fi
	"$FSCK" -n /dev/nowhere >"$OUT" 2>&1
	rc_o=$?
	[ "$rc_o" -eq 8 ] && grep -q 'fstab' "$OUT" && pass fsck-no-fstab-line-is-8 || fail fsck-no-fstab-line-is-8 "rc=$rc_o $(cat "$OUT")"
	"$FSCK" -n -o "dcfs.ro" "$SRC" >"$OUT" 2>&1
	rc_o=$?
	[ "$rc_o" -eq 8 ] && grep -q 'dcfs.cache_db' "$OUT" && pass fsck-no-cache-db-is-8 || fail fsck-no-cache-db-is-8 "rc=$rc_o $(cat "$OUT")"
fi

require_no_reclaim no-reclaim
exit "$FAILED"
