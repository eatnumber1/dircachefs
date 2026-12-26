#!/bin/sh
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
# dcfs step 15.6 acceptance test: mount.dcfs through util-linux's mount(8),
# fstab and systemd (phase 15, decision 14).
#
# The busybox guest of mount_dcfs.sh runs the wrapper directly (its mount
# runs no mount.<type> helpers). This one is a released Debian cloud image
# with systemd as PID 1 (README.md, "The systemd guest"): util-linux's
# mount(8) and umount(8), libmount's option passing, the mount units systemd
# generates from /etc/fstab, journald. The daemons live in their mount units'
# cgroups here, as they do on a real machine.
#
# Two boots over the same disks (run-qemu.sh --boots 2). Boot 1 checks the
# command line (mount -t dcfs, remount, umount, exit statuses), fstab
# (mount -a, then the units systemd generates from it: start, status,
# restart, stop, failure) and what the daemons log to the journal; it leaves
# the fstab mounts up and reboots (guest/systemd_run.sh). Boot 2 checks what a
# reboot leaves: the mounts were made by systemd at boot, in order, with the
# cache from boot 1 (a warm tree reads nothing from the backing disk), the
# previous boot's daemons shut down cleanly, and a nofail mount of a device
# that is missing did not hold the boot.
#
# Run as /tests/mount_dcfs_systemd.sh by guest/systemd_run.sh, from the
# oneshot unit dcfs-test.service; one "TEST ... PASS/FAIL/SKIP" line per
# check.
FAILED=0
. "$(dirname "$0")/lib.sh"

BOOT=$(sed -n 's/.*\bdcfs_boot=\([^ ]*\).*/\1/p' /proc/cmdline)
BOOT=${BOOT:-1}
# The backing disks are SCSI disks behind one virtio-scsi controller: a microvm
# guest has four usable virtio-mmio devices (the fifth shares the RTC's
# interrupt and is not probed, measured 2026-10-09), and the image, the
# controller and the coverage disk of `bazel coverage` take three of them.
# They are found by LUN, as /dev/dcfs-scsi/sd<letter> (guest/init): the
# kernel's own names follow its asynchronous probes, and a reboot can swap sdb
# and sdc. The kernel mounts the xfs and the btrfs: the image has no mkfs
# tools, run-qemu.sh made them.
DEV=/dev/dcfs-scsi/sda # ext4
DEV_XFS=/dev/dcfs-scsi/sdb
DEV_BTRFS=/dev/dcfs-scsi/sdc
CACHE=/var/cache/dcfs
OUT=/tmp/out
SRC=/srv/live # the bind form's directory
# The nested dcfs line's SOURCE: a plain directory. It must have no mount
# below it: dcfs refuses a SOURCE with mounts below, and /srv/raw has them.
NESTED=/srv/nested
MNT=/mnt/m    # for the command-line checks
MISSING_UUID=0e0e0e0e-dead-4bee-8f00-000000000001

require_commands blkid findmnt fsck journalctl pgrep python3 systemctl systemd-escape umount mount awk

# --- helpers -------------------------------------------------------------

# The pids of the running dcfs daemons: the processes started as mount.dcfs
# (libmount runs /sbin/mount.dcfs; a sanitizer build runs dcfs.real through
# its loader, guest/init). One pgrep, not a walk of /proc in shell: the checks
# poll this on a slow host.
daemons() { pgrep -f '(^|/)(mount\.dcfs|dcfs\.real) ' 2>/dev/null; }

# The pid of the daemon when there is just the one, else nothing.
only_daemon() {
	set -- $(daemons)
	if [ "$#" -eq 1 ]; then echo "$1"; fi
}

# fs_of MOUNTPOINT: "FSTYPE SOURCE" of the topmost mount there.
fs_of() { findmnt -n -o FSTYPE,SOURCE -M "$1" 2>/dev/null | tail -n 1; }

# mount_count MOUNTPOINT: how many mounts there are exactly at it.
mount_count() { findmnt -rn -M "$1" -o TARGET 2>/dev/null | wc -l; }

# wait_no_daemons: until no dcfs daemon is left (for a test that has none
# running otherwise).
wait_no_daemons() { wait_exit $(daemons); }

# journal_has PATTERN JOURNALCTL-ARGS...: the journal has a line matching the
# grep pattern. journald takes the daemon's datagram asynchronously:
# `journalctl --sync` returns when everything it has received is written.
journal_has() {
	j_pat=$1
	shift
	journalctl --sync 2>/dev/null
	journalctl --no-pager -o cat "$@" 2>/dev/null | grep -q -e "$j_pat"
}

# mnt ARGS...: mount(8), output in $OUT, status in MRC (the test's own
# timeout bounds a hung mount).
mnt() {
	mount "$@" >"$OUT" 2>&1
	MRC=$?
}

# log_helper NAME: makes /sbin/NAME a script that records its arguments in
# /tmp/helper.log and runs the real one, to see which helper util-linux ran
# (restore_helpers puts the installed state back).
log_helper() {
	rm -f "/sbin/$1"
	cat >"/sbin/$1" <<EOF_LOG
#!/bin/sh
echo "$1 \$*" >>/tmp/helper.log
exec /usr/local/bin/$1 "\$@" # helper-name-ok: dcfs tools
EOF_LOG
	chmod +x "/sbin/$1"
}

# restore_helpers: the state boot 1's checks run in: umount.fuse.dcfs, the
# link guest/init installs, and umount.fuse, the opt-in (docs/manual.md,
# "Installing")
# that makes a plain `umount PATH` wait for the daemon too: libmount looks for
# umount.fuse alone on that path (see the helper checks below), and the
# checks that unmount and then mount the same instance at once need it.
restore_helpers() {
	rm -f /sbin/umount.fuse /sbin/umount.fuse.dcfs
	ln -s /usr/local/bin/umount.fuse.dcfs /sbin/umount.fuse.dcfs
	ln -s /usr/local/bin/umount.fuse /sbin/umount.fuse
}

# cursor: the journal's cursor now; journal_failures_since CURSOR prints the
# lines of dcfs and of the mount units since then that say a start or a stop
# went wrong (the flock "in use" of the restart race in particular).
cursor() {
	journalctl --sync 2>/dev/null
	journalctl --no-pager -n 0 --show-cursor 2>/dev/null | sed -n 's/^-- cursor: //p'
}
journal_failures_since() {
	journalctl --sync 2>/dev/null
	journalctl --no-pager -o cat --after-cursor "$1" 2>/dev/null |
		grep -i -e 'in use' -e 'Failed to mount' -e 'Failed with result' -e 'ERROR' || true
}

# verdict STATUS NAME DETAIL: passes NAME if STATUS, the check's $?, is 0,
# else fails it with DETAIL (expanded after STATUS, either way).
verdict() { if [ "$1" -eq 0 ]; then pass "$2"; else fail "$2" "$3"; fi; }

# cleanup_mount MOUNTPOINT: unmounts whatever a failed check left there.
cleanup_mount() {
	umount "$1" 2>/dev/null || umount -l "$1" 2>/dev/null || true
}

dump_state() {
	echo "--- state ---"
	findmnt -t fuse.dcfs 2>&1
	systemctl --no-pager --failed 2>&1 | head -n 20
	journalctl --no-pager -b -t dcfs 2>&1 | tail -n 30
}

# --- the guest ------------------------------------------------------------

echo "systemd guest: boot $BOOT, kernel $(uname -r), $(mount --version | head -n 1)"
# What the boot looked like when this script began (boot 2's nofail check
# reads them: the checks before it take a while).
START_UP=$(cut -d. -f1 /proc/uptime)
START_JOBS=$(systemctl list-jobs --no-pager 2>/dev/null)
START_MISSING=$(systemctl is-active mnt-missing.mount)
echo "up $START_UP s at the start of the script"

pid1=$(readlink /proc/1/exe)
case "$pid1" in
*/systemd) pass systemd-is-pid1 ;;
*) fail systemd-is-pid1 "pid 1 is $pid1" ;;
esac
mount --version | grep -q 'util-linux' && pass util-linux-mount || fail util-linux-mount "$(mount --version)"

# Nobody can log in on the console: the nocloud image logs root in on the
# serial console without a password; the getty templates are masked
# (guest/systemd_install.sh) and root's password is locked.
getty_state=$(systemctl is-enabled serial-getty@ttyS0.service 2>&1)
gettys=""
for g_c in /proc/[0-9]*/comm; do
	case "$(cat "$g_c" 2>/dev/null)" in agetty | login | getty) gettys="$gettys ${g_c#/proc/}" ;; esac
done
root_pw=$(getent shadow root | cut -d: -f2)
case "$root_pw" in
'!'* | '*'*) pw_locked=1 ;;
*) pw_locked=0 ;;
esac
if [ "$getty_state" = masked ] && [ -z "$gettys" ] && [ "$pw_locked" -eq 1 ]; then
	pass console-login-disabled
else
	fail console-login-disabled "serial-getty is $getty_state, login processes:$gettys, root password locked: $pw_locked"
fi

# The quiet kernel guest/init sets (step 26.14) is still set under systemd:
# nothing in the image (systemd-sysctl, tmpfiles, udev) changes those. A noisy
# guest (dcfs_noisy=1) keeps the kernel's defaults: init set nothing to lose.
quiet_ok=1
for kv in dirty_writeback_centisecs=0 dirty_expire_centisecs=8640000 laptop_mode=0 vfs_cache_pressure=100; do
	[ "$(cat "/proc/sys/vm/${kv%%=*}")" = "${kv#*=}" ] || grep -qw dcfs_noisy=1 /proc/cmdline || quiet_ok=0
done
if [ "$quiet_ok" -eq 1 ]; then
	pass quiet-kernel-sysctls-survive-systemd
else
	fail quiet-kernel-sysctls-survive-systemd "$(cd /proc/sys/vm && for f in dirty_writeback_centisecs dirty_expire_centisecs laptop_mode vfs_cache_pressure; do echo "$f=$(cat $f)"; done | tr '\n' ' ')"
fi

[ -x /sbin/mount.dcfs ] && [ -x /sbin/mount.fuse.dcfs ] ||
	fail wrapper-installed "/sbin/mount.dcfs and /sbin/mount.fuse.dcfs are not both executable"

mkdir -p -m 0700 "$CACHE"
mkdir -p "$SRC" "$NESTED" "$MNT" /data /mnt/live /mnt/missing /mnt/fail /mnt/xfs /mnt/btrfs /tmp/other /srv/raw/data /srv/raw/xfs /srv/raw/btrfs /srv/raw/missing

# restart_check MODE: systemctl restart of rp.mount, three times. MODE both
# names rp-c.mount too, so systemctl waits for both jobs and its status is
# theirs; MODE parent names only rp.mount (the child's restart is propagated by
# systemd: Requires=), and then `systemctl start rp-c.mount` waits for that
# job. That start could start a child whose restart failed and so hide the
# failure, so the journal since a cursor must show no failure line (the unit
# the start would have started again leaves one: the helper's "in use", mount's
# "Failed to mount"), and both daemons must have changed. Prints why not.
restart_check() {
	rc_mode=$1
	rc_n=0
	while [ "$rc_n" -lt 3 ]; do
		rc_n=$((rc_n + 1))
		rc_before=$(daemons | sort | tr '\n' ' ')
		# systemd's start rate limit (five starts in ten seconds, per unit)
		# counts these restarts: reset it, not wait for it (a failed restart is
		# still failed: the units are active here).
		systemctl reset-failed rp.mount rp-c.mount 2>/dev/null
		rc_cursor=$(cursor)
		if [ "$rc_mode" = both ]; then
			systemctl restart rp.mount rp-c.mount 2>/tmp/restart.err
		else
			systemctl restart rp.mount 2>/tmp/restart.err && systemctl start rp-c.mount 2>>/tmp/restart.err
		fi
		rc_status=$?
		rc_failures=$(journal_failures_since "$rc_cursor")
		if [ "$rc_status" -ne 0 ]; then
			echo "restart ($rc_mode) $rc_n failed: $(cat /tmp/restart.err); rp.mount is $(systemctl is-active rp.mount), rp-c.mount $(systemctl is-active rp-c.mount); $rc_failures"
			return 1
		fi
		rc_after=$(daemons | sort | tr '\n' ' ')
		rc_new=0
		for rc_pid in $rc_after; do
			case " $rc_before " in *" $rc_pid "*) ;; *) rc_new=$((rc_new + 1)) ;; esac
		done
		if [ "$(systemctl is-active rp.mount)" != active ] || [ "$(systemctl is-active rp-c.mount)" != active ] ||
			[ "$(cat /rp/c/rc.txt 2>&1)" != rc ] || [ "$rc_new" -ne 2 ] || [ -n "$rc_failures" ]; then
			echo "restart ($rc_mode) $rc_n left rp.mount $(systemctl is-active rp.mount), rp-c.mount $(systemctl is-active rp-c.mount), rp/c: $(cat /rp/c/rc.txt 2>&1); daemons $rc_before -> $rc_after ($rc_new new); journal: $rc_failures"
			return 1
		fi
	done
}

# reboot_clean_check: the previous boot's daemons all logged a clean
# shutdown and this boot's starts all found it clean. Prints why not.
reboot_clean_check() {
	rcc_before=$(journalctl --no-pager -b -1 -t dcfs -o cat 2>/dev/null | grep -c 'shutdown: clean')
	rcc_now=$(journalctl --no-pager -b 0 -t dcfs -o cat 2>/dev/null | grep -c 'recovery: the last run ended cleanly')
	rcc_unclean=$(journalctl --no-pager -b 0 -t dcfs -o cat 2>/dev/null | grep -c 'did not shut down cleanly')
	[ "$rcc_before" -ge 5 ] && [ "$rcc_now" -ge 5 ] && [ "$rcc_unclean" -eq 0 ] && return 0
	echo "previous boot: $rcc_before clean shutdowns; this boot: $rcc_now clean starts, $rcc_unclean unclean"
	return 1
}

# --- boot 1 ---------------------------------------------------------------

boot1() {
	# The fixtures: an ext4 on sda (a SCSI disk, as a real machine's
	# data disk) with a directory for the nested mount, a directory for the
	# bind form, one nested under it.
	restore_helpers
	mount "$DEV" /srv/raw/data || fail fixture-mount "cannot mount $DEV"
	i=0
	while [ "$i" -lt 5 ]; do
		echo "content $i" >"/srv/raw/data/file_$i.txt"
		i=$((i + 1))
	done
	mkdir -p /srv/raw/data/d1/d2 /srv/raw/data/sub
	echo deep >/srv/raw/data/d1/d2/deep.txt
	echo "under the mount point" >/srv/raw/data/sub/covered.txt
	mount "$DEV_XFS" /srv/raw/xfs || fail fixture-mount-xfs "cannot mount $DEV_XFS"
	echo "xfs content" >/srv/raw/xfs/xfs.txt
	mount "$DEV_BTRFS" /srv/raw/btrfs || fail fixture-mount-btrfs "cannot mount $DEV_BTRFS"
	echo "btrfs content" >/srv/raw/btrfs/btrfs.txt
	XFS_UUID=$(blkid -s UUID -o value "$DEV_XFS")
	BTRFS_UUID=$(blkid -s UUID -o value "$DEV_BTRFS")
	UUID=$(blkid -s UUID -o value "$DEV")
	echo live >"$SRC/live.txt"
	echo raw >"$NESTED/raw.txt"
	if [ -z "$UUID" ] || [ -z "$XFS_UUID" ] || [ -z "$BTRFS_UUID" ]; then
		fail fixture-uuid "blkid prints no UUID for $DEV ($UUID), $DEV_XFS ($XFS_UUID) or $DEV_BTRFS ($BTRFS_UUID)"
		return
	fi

	# --- mount -t dcfs through mount(8) (the helper dispatch) ---
	mnt -t dcfs -o "dcfs.cache_db=$CACHE/m1.db" "$SRC" "$MNT"
	pid=$(only_daemon)
	set -- $(fs_of "$MNT")
	if [ "$MRC" -eq 0 ] && [ -n "$pid" ] && [ "$1" = fuse.dcfs ] && [ "$2" = "$SRC" ] &&
		[ "$(cat "$MNT/live.txt" 2>&1)" = live ]; then
		pass mount-t-dcfs
	else
		fail mount-t-dcfs "rc=$MRC type=$1 source=$2 daemons=$(daemons) out=$(cat "$OUT")"
	fi
	# What libmount adds to a helper's options (rw, fstab's nofail and _netdev,
	# defaults, noauto) is the helper's business, not an error.
	umount "$MNT" 2>/dev/null
	mnt -t dcfs -o "rw,nofail,_netdev,defaults,dcfs.cache_db=$CACHE/m2.db" "$SRC" "$MNT"
	pid=$(only_daemon)
	if [ "$MRC" -eq 0 ] && [ -n "$pid" ] && [ "$(cat "$MNT/live.txt" 2>&1)" = live ]; then
		pass mount-passes-libmount-options
	else
		fail mount-passes-libmount-options "rc=$MRC out=$(cat "$OUT")"
	fi

	# --- remount through mount(8): mount.fuse.dcfs, only the dcfs mount ---
	mnt -o remount,dcfs.ro "$MNT"
	rc_ro=$MRC
	out_ro=$(cat "$OUT")
	touch "$MNT/after_ro" 2>"$OUT"
	if [ "$rc_ro" -eq 0 ] && grep -q 'Read-only file system' "$OUT" &&
		findmnt -n -o OPTIONS -M "$MNT" | grep -q -w ro; then
		pass remount-dcfs-ro
	else
		fail remount-dcfs-ro "rc=$rc_ro out=$out_ro touch: $(cat "$OUT") options: $(findmnt -n -o OPTIONS -M "$MNT")"
	fi
	if [ "$rc_ro" -eq 0 ] && findmnt -n -o OPTIONS -M "$MNT" | grep -q -w ro && touch "$SRC/backing_still_rw" 2>/dev/null; then
		pass remount-leaves-backing-rw
	else
		fail remount-leaves-backing-rw "rc=$rc_ro, the dcfs mount is $(findmnt -n -o OPTIONS -M "$MNT"), or the backing is read-only"
	fi
	mnt -o remount,rw "$MNT"
	if [ "$MRC" -eq 0 ] && touch "$MNT/after_rw" 2>"$OUT"; then
		pass remount-back-to-rw
	else
		fail remount-back-to-rw "rc=$MRC out=$(cat "$OUT") touch: $(cat "$OUT")"
	fi
	# A native option in a remount is ignored, with a WARNING mount(8) shows
	# on its stderr: the underlying mount is not reachable from here.
	mnt -o remount,dcfs.ro,noatime "$MNT"
	if [ "$MRC" -eq 0 ] && grep -q '^W[0-9]' "$OUT" && grep -q 'noatime' "$OUT" &&
		findmnt -n -o OPTIONS -M "$MNT" | grep -q -w ro; then
		pass remount-warns-about-native-options
	else
		fail remount-warns-about-native-options "rc=$MRC out=$(cat "$OUT")"
	fi
	mnt -o remount,rw "$MNT"

	# --- umount ---
	# The touch's RELEASE goes in the background: a STATFS queues behind it,
	# so the daemon has served it before the unmount (mount_dcfs.sh's barrier).
	stat -f "$MNT" >/dev/null; umount "$MNT" 2>"$OUT"
	urc=$?
	# At once: umount.fuse.dcfs returned when the daemon had exited.
	if [ "$urc" -eq 0 ] && [ -z "$(daemons)" ] && [ "$(mount_count "$MNT")" -eq 0 ]; then
		pass umount-stops-dcfs
	else
		fail umount-stops-dcfs "umount rc=$urc daemon $pid: $(cat "$OUT") $(fs_of "$MNT")"
		kill -KILL "$pid" 2>/dev/null
		cleanup_mount "$MNT"
	fi

	# --- SIGTERM: the daemon leaves its mount, dead (russ, 2026-12-11: "Yes,
	# on a signal just leave a dead mount."), and runs no /bin/umount
	# (dcfs/main.cc). The administrator's umount ends it; what
	# /run/mount/utab holds then is printed, and the point mounts and
	# unmounts again as usual. ---
	mnt -t dcfs -o "dcfs.cache_db=$CACHE/term.db" "$SRC" "$MNT"
	pid=$(only_daemon)
	kill -TERM "$pid" && wait_exit "$pid"
	n_term=$(mount_count "$MNT")
	ls "$MNT" >/dev/null 2>&1 || umount "$MNT" 2>"$OUT"
	echo "utab after a SIGTERM and an umount: $(cat /run/mount/utab 2>&1)"
	mnt -t dcfs -o "dcfs.cache_db=$CACHE/term.db" "$SRC" "$MNT"
	set -- $(fs_of "$MNT")
	umount "$MNT" 2>"$OUT"
	[ -n "$pid" ] && [ "$n_term" -eq 1 ] && [ "$MRC" -eq 0 ] && [ "$1" = fuse.dcfs ] && [ "$(mount_count "$MNT")" -eq 0 ]
	verdict $? sigterm-leaves-a-dead-mount-that-umount-ends "pid=$pid after SIGTERM $n_term mounts, remount rc=$MRC type=$1, $(fs_of "$MNT") $(cat "$OUT")"

	# --- exit statuses, as mount(8) reports them ---
	# A usage error: the wrapper exits 1, with its one ERROR line on the
	# stderr mount(8) passes through.
	mnt -t dcfs -o "dcfs.bogus,dcfs.cache_db=$CACHE/bogus.db" "$SRC" "$MNT"
	# A start that failed after the fork leaves its daemon exiting for a moment.
	wait_no_daemons
	errors=$(grep -c '^E[0-9]' "$OUT")
	if [ "$MRC" -eq 1 ] && [ "$errors" -eq 1 ] && grep -q 'dcfs.bogus' "$OUT" && [ -z "$(daemons)" ] &&
		[ "$(mount_count "$MNT")" -eq 0 ]; then
		pass exit-status-usage-error
	else
		fail exit-status-usage-error "rc=$MRC, $errors ERROR lines, out=$(cat "$OUT")"
	fi
	# A failed start after the fork (the cache database's writer lock is
	# held): 32, mount failure, and dcfs's message.
	: >"$CACHE/locked.db"
	# The locker says READY on a fifo once it holds the lock: reading it is the
	# wait.
	mkfifo /tmp/lock.fifo
	testutil sqlite-lock "$CACHE/locked.db" 30 >/tmp/lock.fifo 2>&1 &
	locker=$!
	read -r locker_says </tmp/lock.fifo
	mnt -t dcfs -o "dcfs.cache_db=$CACHE/locked.db" "$SRC" "$MNT"
	# A start that failed after the fork leaves its daemon exiting for a moment.
	wait_no_daemons
	errors=$(grep -c '^E[0-9]' "$OUT")
	if [ "$MRC" -eq 32 ] && [ "$errors" -eq 1 ] && grep -qi 'locked' "$OUT" && [ -z "$(daemons)" ] &&
		[ "$(mount_count "$MNT")" -eq 0 ]; then
		pass exit-status-failed-start
	else
		fail exit-status-failed-start "rc=$MRC, $errors ERROR lines, out=$(cat "$OUT") daemons=$(daemons)"
	fi
	kill "$locker" 2>/dev/null
	wait "$locker" 2>/dev/null
	# A native option dcfs cannot honor (noatime; ro is dcfs.ro now) is a usage
	# error.
	mnt -t dcfs -o "noatime,dcfs.cache_db=$CACHE/noneopts.db" "$SRC" "$MNT"
	# A start that failed after the fork leaves its daemon exiting for a moment.
	wait_no_daemons
	if [ "$MRC" -eq 1 ] && grep -q 'dcfs.ro makes the dcfs mount read-only' "$OUT" && [ -z "$(daemons)" ]; then
		pass exit-status-bind-refuses-native
	else
		fail exit-status-bind-refuses-native "rc=$MRC out=$(cat "$OUT")"
	fi

	# --- fstab, mount -a ---
	# One line of each kind the guest can host: an ext4 by UUID with a native
	# option and a dcfs line over it, a dcfs line nested under that one, a
	# dcfs line with _netdev over a local directory (an ordering test: network
	# backings are not supported yet), an xfs and a btrfs by UUID (the kernel
	# mounts them: the image has no xfsprogs or btrfs-progs) each with a dcfs
	# line, a nofail mount of a device that is not there with its dcfs line,
	# and (noauto) one that fails to start. Under mount -a -t dcfs the dcfs
	# /mnt/missing line mounts over a plain directory (mount -a skips the raw
	# lines); nofail on a missing device is covered at boot, in boot 2.
	cat >/etc/fstab <<EOF
UUID=$UUID /srv/raw/data ext4 noatime 0 2
/srv/raw/data /data dcfs x-systemd.requires-mounts-for=/srv/raw/data,dcfs.cache_db=$CACHE/data.db,dcfs.stderrthreshold=0 0 2
$NESTED /data/sub dcfs dcfs.ro,dcfs.cache_db=$CACHE/sub.db,dcfs.stderrthreshold=0 0 0
$SRC /mnt/live dcfs _netdev,x-systemd.requires-mounts-for=$CACHE,dcfs.cache_db=$CACHE/live.db,dcfs.stderrthreshold=0 0 0
UUID=$XFS_UUID /srv/raw/xfs xfs defaults 0 0
/srv/raw/xfs /mnt/xfs dcfs x-systemd.requires-mounts-for=/srv/raw/xfs,dcfs.cache_db=$CACHE/xfs.db,dcfs.stderrthreshold=0 0 0
UUID=$BTRFS_UUID /srv/raw/btrfs btrfs defaults 0 0
/srv/raw/btrfs /mnt/btrfs dcfs x-systemd.requires-mounts-for=/srv/raw/btrfs,dcfs.cache_db=$CACHE/btrfs.db,dcfs.stderrthreshold=0 0 0
UUID=$MISSING_UUID /srv/raw/missing ext4 nofail,x-systemd.device-timeout=10min 0 0
/srv/raw/missing /mnt/missing dcfs nofail,x-systemd.requires-mounts-for=/srv/raw/missing,dcfs.cache_db=$CACHE/missing.db 0 0
$SRC /mnt/fail dcfs noauto,dcfs.bogus,dcfs.cache_db=$CACHE/fail.db 0 0
/srv/rp /rp dcfs noauto,nofail,dcfs.cache_db=$CACHE/rp.db 0 0
/srv/rc /rp/c dcfs noauto,nofail,dcfs.cache_db=$CACHE/rc.db 0 0
/srv/ovsrc /srv/ovraw none bind,noauto,nofail 0 0
/srv/ovraw /srv/ov dcfs noauto,nofail,x-systemd.requires-mounts-for=/srv/ovraw,dcfs.cache_db=$CACHE/ov.db 0 0
EOF
	mkdir -p /srv/ovsrc /srv/ovraw /srv/ov
	echo ov >/srv/ovsrc/ov.txt
	systemctl daemon-reload

	# --- fsck through fsck(8), as the fstab's sixth field runs it (step 15.5) ---
	# `fsck /data` runs fsck.dcfs on the device (found by the fstab line: its
	# type, dcfs, names the checker), which finds the line's options through
	# findmnt, and checks the cache database. The statuses are fsck(8)'s.
	# Flags after -- go to the checker (-p: e2fsck without a mode flag wants a
	# terminal).
	rm -f "$CACHE/data.db"
	fsck /data -- -p >"$OUT" 2>&1
	rc_f=$?
	[ "$rc_f" -eq 0 ] && grep -q 'no cache database' "$OUT"
	verdict $? fsck-fstab-line-checks-backing-and-cache "rc=$rc_f $(cat "$OUT")"
	head -c 8192 /dev/zero | tr '\0' x >"$CACHE/data.db"
	fsck /data -- -n >"$OUT" 2>&1
	rc_n=$?
	[ "$rc_n" -eq 4 ] && grep -q 'is corrupt' "$OUT" && [ -e "$CACHE/data.db" ]
	verdict $? fsck-n-reports-a-corrupt-cache-status-4 "rc=$rc_n $(cat "$OUT")"
	fsck /data -- -y >"$OUT" 2>&1
	rc_y=$?
	[ "$rc_y" -eq 1 ] && grep -q 'starts cold' "$OUT" && [ ! -e "$CACHE/data.db" ]
	verdict $? fsck-y-rebuilds-a-corrupt-cache-status-1 "rc=$rc_y $(cat "$OUT")"
	fsck /data -- -n >"$OUT" 2>&1
	rc_c=$?
	[ "$rc_c" -eq 0 ] || fail fsck-clean-again-status-0 "rc=$rc_c $(cat "$OUT")"
	[ "$rc_c" -eq 0 ] && pass fsck-clean-again-status-0
	# A bind line has no device: a no-op, status 0, and the cache is checked.
	fsck /mnt/live >"$OUT" 2>&1
	rc_none=$?
	[ "$rc_none" -eq 0 ] && grep -q 'no device to check' "$OUT"
	verdict $? fsck-bind-line-is-a-no-op "rc=$rc_none $(cat "$OUT")"
	# fsck -A (what a boot script without systemd runs) with a non-zero passno
	# on a dcfs bind line runs fsck.dcfs on the directory: it says there is no
	# device and checks the cache database. -N only lists it.
	cp /etc/fstab /tmp/fstab.keep
	echo "/srv/raw/data /data dcfs x-systemd.requires-mounts-for=/srv/raw/data,dcfs.cache_db=$CACHE/data.db 0 2" >/etc/fstab
	fsck -A -N >"$OUT" 2>&1
	rc_an=$?
	[ "$rc_an" -eq 0 ] && grep -q 'fsck.dcfs /srv/raw/data' "$OUT"
	verdict $? fsck-A-N-lists-fsck-dcfs-for-a-directory-source "rc=$rc_an $(cat "$OUT")"
	fsck -A >"$OUT" 2>&1
	rc_a=$?
	[ "$rc_a" -eq 0 ] && grep -q 'no device to check' "$OUT" && grep -q 'cache database' "$OUT"
	verdict $? fsck-A-runs-fsck-dcfs-on-a-directory-source "rc=$rc_a $(cat "$OUT")"
	cp /tmp/fstab.keep /etc/fstab
	mnt -a -t dcfs
	if [ "$MRC" -eq 0 ] && [ "$(findmnt -rn -t fuse.dcfs | wc -l)" -eq 6 ]; then
		pass mount-a
	else
		fail mount-a "rc=$MRC, $(findmnt -rn -t fuse.dcfs | wc -l) dcfs mounts, out=$(cat "$OUT")"
	fi
	set -- $(fs_of /data)
	if [ "$1" = fuse.dcfs ] && [ "$2" = /srv/raw/data ] && [ "$(cat /data/file_3.txt 2>&1)" = "content 3" ]; then
		pass fstab-native-uuid-served
	else
		fail fstab-native-uuid-served "type=$1 source=$2"
	fi
	set -- $(fs_of /data/sub)
	if [ "$1" = fuse.dcfs ] && [ "$2" = "$NESTED" ] && [ "$(cat /data/sub/raw.txt 2>&1)" = raw ]; then
		pass fstab-bind-nested-served
	else
		fail fstab-bind-nested-served "type=$1 source=$2 $(ls -l /data/sub 2>&1)"
	fi
	touch /data/sub/x 2>"$OUT"
	grep -q 'Read-only file system' "$OUT"
	verdict $? fstab-bind-dcfs-ro "touch said: $(cat "$OUT")"
	# remount through mount(8) over an fstab dcfs.ro: libmount merges the line
	# after the user's options, so the helper's last dcfs.ro is the fstab's.
	LIBMOUNT_DEBUG=all mnt -o remount,rw /data/sub
	grep -h 'argv\[4\]' "$OUT" | cut -c1-150 >/tmp/rw.argv
	touch /data/sub/x2 2>/dev/null; rw_wrote=$?
	LIBMOUNT_DEBUG=all mnt -o remount,dcfs.ro=false /data/sub
	grep -h 'argv\[4\]' "$OUT" | cut -c1-150 >>/tmp/rw.argv
	touch /data/sub/x3 2>/dev/null; false_wrote=$?
	[ "$rw_wrote$false_wrote" = 10 ]
	verdict $? remount-fstab-dcfs-ro-beats-rw "$(cat /tmp/rw.argv)"
	mnt -o remount,dcfs.ro /data/sub
	set -- $(fs_of /mnt/live)
	if [ "$1" = fuse.dcfs ] && [ "$2" = "$SRC" ] && [ "$(cat /mnt/live/live.txt 2>&1)" = live ]; then
		pass fstab-bind-served
	else
		fail fstab-bind-served "type=$1 source=$2"
	fi
	set -- $(fs_of /mnt/xfs)
	if [ "$1" = fuse.dcfs ] && [ "$2" = /srv/raw/xfs ] && [ "$(cat /mnt/xfs/xfs.txt 2>&1)" = "xfs content" ]; then
		pass fstab-xfs-served
	else
		fail fstab-xfs-served "type=$1 source=$2 $(ls /mnt/xfs 2>&1)"
	fi
	set -- $(fs_of /mnt/btrfs)
	if [ "$1" = fuse.dcfs ] && [ "$2" = /srv/raw/btrfs ] && [ "$(cat /mnt/btrfs/btrfs.txt 2>&1)" = "btrfs content" ]; then
		pass fstab-btrfs-served
	else
		fail fstab-btrfs-served "type=$1 source=$2 $(ls /mnt/btrfs 2>&1)"
	fi
	n=$(daemons | wc -l)
	dbs=$(ls "$CACHE"/data.db "$CACHE"/sub.db "$CACHE"/live.db "$CACHE"/xfs.db "$CACHE"/btrfs.db "$CACHE"/missing.db 2>/dev/null | wc -l)
	[ "$n" -eq 6 ] && [ "$dbs" -eq 6 ]
	verdict $? fstab-one-instance-each "$n daemons, $dbs cache databases: $(daemons)"
	umount /data/sub /mnt/live /mnt/xfs /mnt/btrfs /mnt/missing /data 2>"$OUT"
	urc=$?
	if [ "$urc" -eq 0 ] && [ -z "$(daemons)" ] && [ "$(findmnt -rn -t fuse.dcfs | wc -l)" -eq 0 ]; then
		pass fstab-umount-leaves-nothing
	else
		fail fstab-umount-leaves-nothing "rc=$urc $(cat "$OUT") $(findmnt -rn -t fuse.dcfs) $(daemons)"
		cleanup_mount /data/sub
		cleanup_mount /mnt/live
		cleanup_mount /mnt/xfs
		cleanup_mount /mnt/btrfs
		cleanup_mount /mnt/missing
		cleanup_mount /data
	fi

	# --- the manual's recipes, with util-linux ---
	# `mount /data` takes the options of its fstab line.
	mnt /data
	pid=$(only_daemon)
	set -- $(fs_of /data)
	if [ "$MRC" -eq 0 ] && [ -n "$pid" ] && [ "$1" = fuse.dcfs ] && [ "$2" = /srv/raw/data ] &&
		tr '\0' ' ' <"/proc/$pid/cmdline" | grep -q "dcfs.cache_db=$CACHE/data.db"; then
		pass mount-mountpoint-takes-the-fstab-options
	else
		fail mount-mountpoint-takes-the-fstab-options "rc=$MRC type=$1 source=$2 out=$(cat "$OUT") cmdline=$(tr '\0' ' ' <"/proc/$pid/cmdline" 2>&1)"
	fi
	mnt -o remount,dcfs.ro /data
	if [ "$MRC" -eq 0 ] && findmnt -n -o OPTIONS -M /data | grep -q -w ro; then
		pass remount-merges-the-fstab-options
	else
		fail remount-merges-the-fstab-options "rc=$MRC out=$(cat "$OUT")"
	fi
	mnt /data/sub
	umount -R /data 2>"$OUT"
	urc=$?
	if [ "$urc" -eq 0 ] && [ "$(findmnt -rn -t fuse.dcfs | wc -l)" -eq 0 ] && [ -z "$(daemons)" ]; then
		pass umount-r-unmounts-the-tree
	else
		fail umount-r-unmounts-the-tree "rc=$urc $(cat "$OUT") $(findmnt -rn -t fuse.dcfs)"
		cleanup_mount /data/sub
		cleanup_mount /data
	fi
	# Restarting one instance without systemd: umount, then mount, at once.
	# umount(8) runs umount.fuse.dcfs, which returns when the daemon has
	# exited, so the new daemon finds the cache database free (step 15.6b).
	mnt -t dcfs -o "dcfs.cache_db=$CACHE/again.db" "$SRC" "$MNT"
	umount "$MNT"
	mnt -t dcfs -o "dcfs.cache_db=$CACHE/again.db" "$SRC" "$MNT"
	if [ "$MRC" -eq 0 ] && [ "$(cat "$MNT/live.txt" 2>&1)" = live ]; then
		pass umount-then-mount-at-once
	else
		fail umount-then-mount-at-once "rc=$MRC out=$(cat "$OUT")"
	fi
	umount "$MNT"
	# After a SIGKILL the mount is dead (ENOTCONN) until umount -l, and the
	# instance then mounts again.
	mnt -t dcfs -o "dcfs.cache_db=$CACHE/kill.db" "$SRC" "$MNT"
	pid=$(only_daemon)
	kill -KILL "$pid"
	wait_exit "$pid"
	dead=$(ls "$MNT" 2>&1)
	umount -l "$MNT" 2>/dev/null
	mnt -t dcfs -o "dcfs.cache_db=$CACHE/kill.db" "$SRC" "$MNT"
	if echo "$dead" | grep -q 'Transport endpoint is not connected' && [ "$MRC" -eq 0 ] &&
		[ "$(cat "$MNT/live.txt" 2>&1)" = live ] && [ "$(mount_count "$MNT")" -eq 1 ]; then
		pass sigkill-umount-l-then-mount
	else
		fail sigkill-umount-l-then-mount "dead mount said '$dead'; remount rc=$MRC out=$(cat "$OUT") mounts=$(mount_count "$MNT")"
	fi
	umount "$MNT"

	# --- which helper util-linux runs (dcfs/mount_dcfs.h) ---
	# libmount runs umount.<type>. `umount -c` (what systemd runs) takes the
	# type from mountinfo, fuse.dcfs, and runs umount.fuse.dcfs; a plain
	# `umount PATH` takes it from statfs, which has no subtype, and looks for
	# umount.fuse alone (docs/manual.md, "Installing"). The daemon is gone when the
	# helper returns. With umount.fuse.dcfs not installed, umount.fuse is what
	# runs for either; and `umount -N` (a mount namespace) is passed to the
	# helper, which does not wait: the unmount happens, nothing hangs.
	rm -f /sbin/umount.fuse
	: >/tmp/helper.log
	log_helper umount.fuse.dcfs
	mnt -t dcfs -o "dcfs.cache_db=$CACHE/h0.db" "$SRC" "$MNT"
	LIBMOUNT_DEBUG=all umount "$MNT" >/tmp/lm_plain.txt 2>&1
	plain_ran=$(cat /tmp/helper.log)
	plain_looked=$(grep -c '/sbin/umount.fuse  *\.\.\. not found' /tmp/lm_plain.txt)
	wait_no_daemons
	if [ -z "$plain_ran" ] && [ "$plain_looked" -ge 1 ]; then
		pass plain-umount-looks-for-umount-fuse-only
	else
		fail plain-umount-looks-for-umount-fuse-only "helper log: $plain_ran; $(grep -i 'helper\|umount\.' /tmp/lm_plain.txt | cut -c20- | head -n 10)"
	fi
	mnt -t dcfs -o "dcfs.cache_db=$CACHE/h1.db" "$SRC" "$MNT"
	umount -c "$MNT" 2>"$OUT"
	urc=$?
	if [ "$urc" -eq 0 ] && [ -z "$(daemons)" ] && grep -q "^umount.fuse.dcfs .*$MNT" /tmp/helper.log; then
		pass umount-c-runs-umount-fuse-dcfs
	else
		fail umount-c-runs-umount-fuse-dcfs "rc=$urc daemons=$(daemons) helper log: $(cat /tmp/helper.log) $(cat "$OUT")"
	fi
	rm -f /sbin/umount.fuse.dcfs
	log_helper umount.fuse
	: >/tmp/helper.log
	mnt -t dcfs -o "dcfs.cache_db=$CACHE/h2.db" "$SRC" "$MNT"
	umount "$MNT" 2>"$OUT"
	urc=$?
	if [ "$urc" -eq 0 ] && [ -z "$(daemons)" ] && grep -q "^umount.fuse .*$MNT" /tmp/helper.log; then
		pass umount-fuse-is-the-opt-in-fallback
	else
		fail umount-fuse-is-the-opt-in-fallback "rc=$urc daemons=$(daemons) helper log: $(cat /tmp/helper.log) $(cat "$OUT")"
	fi
	mnt -t dcfs -o "dcfs.cache_db=$CACHE/h3.db" "$SRC" "$MNT"
	pid=$(only_daemon)
	: >/tmp/helper.log
	umount -N 1 "$MNT" 2>"$OUT"
	urc=$?
	wait_exit "$pid"
	if [ "$urc" -eq 0 ] && [ "$(mount_count "$MNT")" -eq 0 ]; then
		pass umount-N-is-passed-on-and-unmounts
	else
		fail umount-N-is-passed-on-and-unmounts "rc=$urc mounts=$(mount_count "$MNT") helper log: $(cat /tmp/helper.log) $(cat "$OUT")"
	fi
	restore_helpers

	# --- systemd's mount units, generated from the same fstab ---
	systemctl start data.mount data-sub.mount mnt-live.mount mnt-xfs.mount mnt-btrfs.mount 2>"$OUT"
	src=$?
	units_active=1
	for u in data.mount data-sub.mount mnt-live.mount mnt-xfs.mount mnt-btrfs.mount; do
		[ "$(systemctl is-active $u)" = active ] || units_active=0
	done
	status=$(systemctl status data.mount --no-pager 2>&1)
	if [ "$src" -eq 0 ] && [ "$units_active" -eq 1 ] && echo "$status" | grep -q 'active (mounted)' &&
		echo "$status" | grep -q "What: /srv/raw/data" && echo "$status" | grep -q 'Where: /data'; then
		pass systemd-mount-units-start
	else
		fail systemd-mount-units-start "rc=$src $(cat "$OUT") $status"
	fi
	set -- $(fs_of /data)
	if [ "$1" = fuse.dcfs ] && [ "$2" = /srv/raw/data ] && [ "$(cat /data/file_4.txt 2>&1)" = "content 4" ]; then
		pass systemd-findmnt-spec-as-written
	else
		fail systemd-findmnt-spec-as-written "type=$1 source=$2"
	fi
	# x-systemd.requires-mounts-for= is recorded (the guest has no mount of
	# its own under the cache directory to order after).
	if systemctl show -p RequiresMountsFor mnt-live.mount | grep -q "$CACHE" &&
		[ "$(systemctl is-active mnt-live.mount)" = active ]; then
		pass systemd-requires-mounts-for-accepted
	else
		fail systemd-requires-mounts-for-accepted "$(systemctl show -p RequiresMountsFor mnt-live.mount)"
	fi
	# Mount units under a path require and order after the one above.
	if systemctl show -p Requires -p After data-sub.mount | grep -q 'data.mount' &&
		[ "$(systemctl is-active data-sub.mount)" = active ]; then
		pass systemd-child-requires-parent
	else
		fail systemd-child-requires-parent "$(systemctl show -p Requires -p After data-sub.mount)"
	fi
	# The daemon's log is in the journal, attributed to its mount unit, at the
	# threshold the options set (dcfs.stderrthreshold=0: INFO).
	if journal_has "starting: source=/srv/raw/data " -t dcfs _SYSTEMD_UNIT=data.mount &&
		journal_has "starting: source=$NESTED" -t dcfs _SYSTEMD_UNIT=data-sub.mount; then
		pass journal-daemon-log-by-unit
	else
		fail journal-daemon-log-by-unit "$(journalctl --no-pager -b -t dcfs -o short-full _SYSTEMD_UNIT=data.mount 2>&1 | tail -n 5; journalctl --no-pager -b -t dcfs 2>&1 | tail -n 8)"
	fi
	if journalctl --no-pager -b -u data.mount -o cat 2>/dev/null | grep -q "starting: source=/srv/raw/data "; then
		pass journal-u-unit-shows-daemon
	else
		fail journal-u-unit-shows-daemon "$(journalctl --no-pager -b -u data.mount 2>&1 | tail -n 10)"
	fi
	# Stopping the child leaves the parent; stopping the parent stops what is
	# under it.
	# systemd stops a mount with `umount WHERE -c`, which runs umount.fuse.dcfs.
	: >/tmp/helper.log
	log_helper umount.fuse.dcfs
	systemctl stop data-sub.mount
	if [ "$(systemctl is-active data-sub.mount)" != active ] && [ "$(systemctl is-active data.mount)" = active ] &&
		[ "$(cat /data/file_1.txt 2>&1)" = "content 1" ]; then
		pass systemd-stop-child-leaves-parent
	else
		fail systemd-stop-child-leaves-parent "$(systemctl is-active data-sub.mount data.mount)"
	fi
	grep -q '^umount.fuse.dcfs /data/sub' /tmp/helper.log
	verdict $? systemd-stop-runs-umount-fuse-dcfs "helper log: $(cat /tmp/helper.log)"
	restore_helpers
	systemctl start data-sub.mount
	both_up=0
	[ "$(systemctl is-active data.mount)" = active ] && [ "$(systemctl is-active data-sub.mount)" = active ] && both_up=1
	systemctl stop data.mount
	if [ "$both_up" -eq 1 ] && [ "$(systemctl is-active data.mount)" != active ] && [ "$(systemctl is-active data-sub.mount)" != active ] &&
		[ "$(mount_count /data)" -eq 0 ] && [ "$(mount_count /data/sub)" -eq 0 ]; then
		pass systemd-stop-parent-stops-child
	else
		fail systemd-stop-parent-stops-child "$(systemctl is-active data.mount data-sub.mount) $(findmnt -t fuse.dcfs)"
	fi
	systemctl start data.mount data-sub.mount
	# systemctl restart of a parent restarts its child (decision 4: restart
	# one instance with systemctl restart): first on a pair of units of its
	# own, nofail and noauto (nothing requires them, so a restart that failed
	# would not take the machine to emergency.target), then on /data, which
	# local-fs.target requires.
	mkdir -p /srv/rp/c /srv/rc /rp
	echo rc >/srv/rc/rc.txt
	systemctl start rp-c.mount
	if restart_why=$(restart_check parent); then
		pass systemd-restart-parent-restarts-child
	else
		fail systemd-restart-parent-restarts-child "$restart_why"
	fi
	if restart_why=$(restart_check both); then
		pass systemd-restart-two-named-units
	else
		fail systemd-restart-two-named-units "$restart_why"
	fi
	systemctl stop rp-c.mount rp.mount 2>/dev/null
	systemctl restart data.mount data-sub.mount 2>"$OUT"
	rrc=$?
	if [ "$rrc" -eq 0 ] && [ "$(systemctl is-active data.mount)" = active ] &&
		[ "$(systemctl is-active data-sub.mount)" = active ] && [ "$(cat /data/sub/raw.txt 2>&1)" = raw ]; then
		pass systemd-restart-required-mount
	else
		fail systemd-restart-required-mount "rc=$rrc $(systemctl is-active data.mount data-sub.mount) $(cat "$OUT")"
	fi
	# A start that fails marks the unit failed, with dcfs's message in the
	# journal under the unit.
	systemctl start mnt-fail.mount 2>"$OUT"
	frc=$?
	if [ "$frc" -ne 0 ] && [ "$(systemctl is-active mnt-fail.mount)" = failed ] && journal_has 'dcfs.bogus' -u mnt-fail.mount; then
		pass systemd-failed-start-marks-unit-failed
	else
		fail systemd-failed-start-marks-unit-failed "rc=$frc state=$(systemctl is-active mnt-fail.mount) $(journalctl --no-pager -b -u mnt-fail.mount 2>&1 | tail -n 8)"
	fi
	# The native bind recipe (dcfs(8), "The bind form and the native bind recipe"):
	# the
	# real filesystem at a raw path (here a kernel bind of a directory stands for
	# its mount unit), dcfs on the consumers' path with the raw path as SOURCE.
	# The raw mount comes first (the unit orders after the mounts its SOURCE
	# is under, and x-systemd.requires-mounts-for= says it); both paths work, the
	# raw one is the same directory and not through dcfs, and dcfs keeps it busy.
	systemctl start srv-ov.mount 2>"$OUT"
	ov_rc=$?
	set -- $(fs_of /srv/ov)
	ov_type=$1
	set -- $(fs_of /srv/ovraw)
	raw_type=$1
	raw_at=$(systemctl show -p ActiveEnterTimestampMonotonic --value srv-ovraw.mount)
	ov_at=$(systemctl show -p ActiveEnterTimestampMonotonic --value srv-ov.mount)
	umount /srv/ovraw 2>"$OUT.busy"
	if [ "$ov_rc" -eq 0 ] && [ "$ov_type" = fuse.dcfs ] && [ -n "$raw_type" ] && [ "$raw_type" != fuse.dcfs ] &&
		[ "$(cat /srv/ov/ov.txt 2>&1)" = ov ] && [ "$(cat /srv/ovraw/ov.txt 2>&1)" = ov ] &&
		[ "$raw_at" -gt 0 ] && [ "$raw_at" -le "$ov_at" ] &&
		[ "$(mount_count /srv/ovraw)" -eq 1 ] && grep -qi busy "$OUT.busy"; then
		pass native-bind-recipe-raw-path-then-dcfs-on-the-consumer-path
	else
		fail native-bind-recipe-raw-path-then-dcfs-on-the-consumer-path "rc=$ov_rc /srv/ov is '$ov_type', /srv/ovraw '$raw_type', raw up at $raw_at, dcfs at $ov_at: $(cat "$OUT") busy: $(cat "$OUT.busy")"
	fi
	systemctl stop srv-ov.mount srv-ovraw.mount 2>/dev/null
	# The same on one path, by commands: a native bind to a raw path first, then
	# dcfs over the original, which it opens before mounting and never uses a
	# path of again. (Not in fstab under systemd: the raw mount's SOURCE is under
	# the dcfs unit, and the dcfs unit requires the raw one: "Transaction order
	# is cyclic", measured.)
	mkdir -p /srv/ovraw2
	# --make-private: systemd's mounts are shared, so a bind of the original is a
	# peer of it, and dcfs mounted over the original would propagate to the raw
	# path too (measured: the raw path then shows fuse.dcfs).
	mount --bind /srv/ovsrc /srv/ovraw2
	mount --make-private /srv/ovraw2
	mnt -t dcfs -o "dcfs.cache_db=$CACHE/ov2.db" /srv/ovsrc /srv/ovsrc
	set -- $(fs_of /srv/ovsrc)
	over_type=$1
	set -- $(fs_of /srv/ovraw2)
	if [ "$MRC" -eq 0 ] && [ "$over_type" = fuse.dcfs ] && [ "$1" != fuse.dcfs ] &&
		[ "$(cat /srv/ovsrc/ov.txt 2>&1)" = ov ] && [ "$(cat /srv/ovraw2/ov.txt 2>&1)" = ov ]; then
		pass native-bind-recipe-overmount-the-original-by-commands
	else
		fail native-bind-recipe-overmount-the-original-by-commands "rc=$MRC /srv/ovsrc is '$over_type', /srv/ovraw2 '$1': $(cat "$OUT")"
	fi
	umount /srv/ovsrc
	umount /srv/ovraw2
	if [ "$(mount_count /srv/ovsrc)" -eq 0 ] && [ "$(mount_count /srv/ovraw2)" -eq 0 ] && [ "$(cat /srv/ovsrc/ov.txt 2>&1)" = ov ]; then
		pass native-bind-recipe-unmounting-dcfs-brings-the-original-back
	else
		fail native-bind-recipe-unmounting-dcfs-brings-the-original-back "$(findmnt -R /srv 2>&1)"
	fi
	# At the default threshold (WARNING) the INFO narrative stays out of the
	# journal (the fstab lines above set dcfs.stderrthreshold=0), and with the
	# threshold set it is there.
	mnt -t dcfs -o "dcfs.cache_db=$CACHE/quiet.db" "$SRC" "$MNT"
	quiet_rc=$MRC
	umount "$MNT"
	mnt -t dcfs -o "dcfs.cache_db=$CACHE/loud.db,dcfs.stderrthreshold=0" "$SRC" "$MNT"
	loud_rc=$MRC
	umount "$MNT"
	if [ "$quiet_rc" -eq 0 ] && [ "$loud_rc" -eq 0 ] && journal_has "cache_db=$CACHE/loud.db" -t dcfs &&
		! journalctl --no-pager -b -t dcfs -o cat | grep -q "cache_db=$CACHE/quiet.db"; then
		pass journal-follows-threshold
	else
		fail journal-follows-threshold "mounts rc=$quiet_rc/$loud_rc; $(journalctl --no-pager -b -t dcfs -o cat | grep -c "cache_db=$CACHE/quiet.db") INFO lines of the default-threshold daemon, $(journalctl --no-pager -b -t dcfs -o cat | grep -c "cache_db=$CACHE/loud.db") of the other"
	fi

	# The fstab mounts stay up: the reboot at the end of this boot stops them
	# through systemd, and boot 2 finds them mounted at boot. Walk the trees so
	# the cache is warm for boot 2.
	find /data /mnt/live -exec stat -c %n {} + >/dev/null
	sync
	mkdir -p /var/lib/dcfs-test
	echo "boot1 done" >/var/lib/dcfs-test/boot1
}

# only_daemon_of MOUNTPOINT: the pids of the dcfs daemons in the cgroup of
# the mount unit of MOUNTPOINT.
only_daemon_of() {
	od_unit=$(systemd-escape -p --suffix=mount "$1")
	od_cg=$(systemctl show -p ControlGroup --value "$od_unit")
	[ -n "$od_cg" ] || return 0
	od_all=" $(daemons | tr '\n' ' ') "
	for od_pid in $(cat "/sys/fs/cgroup$od_cg/cgroup.procs" 2>/dev/null); do
		case "$od_all" in *" $od_pid "*) echo "$od_pid" ;; esac
	done
}

# --- boot 2 ---------------------------------------------------------------

boot2() {
	[ -f /var/lib/dcfs-test/boot1 ] || fail boot1-state "boot 1 left no state: the disks were not kept"
	# The fstab mounts were made by systemd at boot, not by this script.
	ok=1
	for pair in "data.mount /data" "data-sub.mount /data/sub" "mnt-live.mount /mnt/live" "mnt-xfs.mount /mnt/xfs" "mnt-btrfs.mount /mnt/btrfs"; do
		set -- $pair
		[ "$(systemctl is-active "$1")" = active ] || ok=0
		[ "$(fs_of "$2" | cut -d' ' -f1)" = fuse.dcfs ] || ok=0
	done
	if [ "$ok" -eq 1 ]; then
		pass reboot-fstab-mounts-came-back
	else
		fail reboot-fstab-mounts-came-back "$(systemctl is-active data.mount data-sub.mount mnt-live.mount mnt-xfs.mount mnt-btrfs.mount) $(findmnt -t fuse.dcfs)"
	fi
	set -- $(fs_of /data)
	if [ "$2" = /srv/raw/data ] && [ "$(cat /data/file_2.txt 2>&1)" = "content 2" ]; then
		pass reboot-spec-as-written
	else
		fail reboot-spec-as-written "type=$1 source=$2"
	fi
	# In order: the parent became active before the child.
	parent_at=$(systemctl show -p ActiveEnterTimestampMonotonic --value data.mount)
	child_at=$(systemctl show -p ActiveEnterTimestampMonotonic --value data-sub.mount)
	if [ "$parent_at" -gt 0 ] && [ "$child_at" -gt "$parent_at" ]; then
		pass reboot-parent-mounted-before-child
	else
		fail reboot-parent-mounted-before-child "data.mount at $parent_at, data-sub.mount at $child_at"
	fi
	# The passno-2 dcfs line (/data) is not checked by systemd: its generator
	# makes systemd-fsck@ units for device paths only, and SOURCE here is a
	# directory, so no fsck unit for it ran at boot.
	fsck_unit=$(systemd-escape -p --template=systemd-fsck@.service /srv/raw/data)
	fsck_done=$(systemctl show -p ExecMainExitTimestampMonotonic --value "$fsck_unit")
	if [ -n "$fsck_done" ] && [ "$fsck_done" -eq 0 ] && ! journal_has "fsck.dcfs" -u "$fsck_unit"; then
		pass reboot-passno-2-dcfs-line-is-not-fscked-by-systemd
	else
		fail reboot-passno-2-dcfs-line-is-not-fscked-by-systemd "$fsck_unit finished at $fsck_done"
	fi
	# The positive control: the passno-2 ext4 line over the device does get
	# its systemd-fsck@ unit, so the check above is not true merely because
	# systemd runs none.
	dev_unit=$(systemd-escape -p --template=systemd-fsck@.service "/dev/disk/by-uuid/$(blkid -s UUID -o value "$DEV")")
	dev_done=$(systemctl show -p ExecMainExitTimestampMonotonic --value "$dev_unit")
	if [ "$dev_done" -gt 0 ]; then
		pass reboot-passno-2-device-line-is-fscked-by-systemd
	else
		fail reboot-passno-2-device-line-is-fscked-by-systemd "$dev_unit finished at $dev_done"
	fi
	# The reboot stopped every daemon of the previous boot cleanly: each
	# logged "shutdown: clean" and this boot's starts all found it clean. The
	# unit stops through umount.fuse.dcfs, which returns when the daemon has
	# exited, so systemd's last SIGTERM finds nothing left to kill (step 15.6b).
	if rebooted_why=$(reboot_clean_check); then
		pass reboot-every-daemon-shuts-down-cleanly
	else
		fail reboot-every-daemon-shuts-down-cleanly "$rebooted_why"
	fi
	# The cache survived: a warm tree is answered without a read of the
	# backing disk.
	# No drop_caches: a rebooted guest has nothing cached, so the lookups that
	# follow reach dcfs, and what dcfs answers from its database it answers
	# without the disk.
	before=$(sectors_read "${DEV#/dev/}")
	find /data -exec stat -c %n {} + >/dev/null 2>&1
	after=$(sectors_read "${DEV#/dev/}")
	if [ "$after" -eq "$before" ]; then
		pass reboot-cache-survives
	else
		fail reboot-cache-survives "the backing disk was read: $((after - before)) sectors"
	fi
	# nofail on a missing backing did not block the boot: this script, which
	# starts after multi-user.target, began while the mount's start job was
	# still waiting for the device (its timeout is ten minutes, so a slow host
	# does not end the wait first).
	up=$START_UP
	state=$START_MISSING
	job=$(echo "$START_JOBS" | grep 'mnt-missing.mount')
	if [ -n "$job" ] && [ "$state" != active ] && [ "$(mount_count /mnt/missing)" -eq 0 ]; then
		pass nofail-missing-backing-does-not-block-boot
	else
		fail nofail-missing-backing-does-not-block-boot "up $up s, mnt-missing.mount is $state, jobs: $START_JOBS"
	fi
	echo "nofail: up $up s, mnt-missing.mount $state, job: $job"
}

if [ "$BOOT" -eq 1 ]; then
	boot1
else
	boot2
fi
[ "$FAILED" -ne 0 ] && dump_state
exit "$FAILED"
