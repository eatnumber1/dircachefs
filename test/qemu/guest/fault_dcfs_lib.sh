# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
# dcfs over fault-injectable disks (step 11.1), for the failure tests
# guest/fault_*.sh. Sourced after lib.sh and fault_lib.sh.
#
# Two disks, each behind its own dm device (fault_lib.sh): the backing
# filesystem (/dev/vdb, mounted at $SRC) and the cache database's (/dev/vdc,
# mounted at /cache). The scripts set DCFS, SRC, MNT, DB (and use TESTUTIL).
#
#   fd_setup              wrap both disks, mount both filesystems
#   fd_start LOG [flags]  start dcfs, as lib.sh's start_daemon
#   fd_crash              SIGKILL the daemon, lazy-unmount $MNT: no sync
#                         point, no clean-shutdown mark
#   fd_restore            umount both filesystems (their writes still dropped
#                         or failing), switch both disks healthy, mount them
#                         again (the journals replay): what came back is what
#                         had reached the disks
#   fd_freeze/fd_thaw NAME   FIFREEZE/FITHAW of the filesystem on a disk, to
#                         hold the daemon in a phase (a mutation blocks in its
#                         first write to a frozen filesystem)
#   fd_blocked PID DIR CLIENT  waits until PID (its main thread) sleeps
#                         uninterruptibly on DIR's filesystem: a freeze holds it
#   fd_recovered LOG      the number the recovery WARNING of the daemon's log
#                         names ("recovered N dirty"), 0 if there is none; "?",
#                         which no numeric check accepts, if LOG is unreadable

FD_BACK=fbacking
FD_CACHE=fcache
FD_BACK_DEV=/dev/vdb
FD_CACHE_DEV=/dev/vdc
CACHE_DIR=/cache

# fd_fstype DEV: "ext4", "xfs" or "btrfs", from the superblock's magic bytes
# (the disks were formatted by run-qemu.sh, and the guest has no blkid).
fd_fstype() {
  if [ "$(dd if="$1" bs=4 count=1 2>/dev/null)" = XFSB ]; then
    echo xfs
  elif [ "$(dd if="$1" bs=1 skip=65600 count=8 2>/dev/null)" = _BHRfS_M ]; then
    echo btrfs
  elif [ "$(dd if="$1" bs=1 skip=1080 count=2 2>/dev/null | md5sum)" = "$(printf '\123\357' | md5sum)" ]; then
    echo ext4
  else
    echo unknown
  fi
}

# FD_LONG_COMMIT=1: mount the backing filesystem with a journal commit interval
# that never fires (testutil mount-long-commit: ext4 and btrfs; xfs has no
# such option), so that what a test does stays in the running transaction,
# uncommitted, until the cut or a sync. FD_LONG_COMMIT_CACHE=1 does the same
# for the cache filesystem, which a crash-state test leaves to its own timer.
# `fd_setup long` sets both.
FD_LONG_COMMIT=0
FD_LONG_COMMIT_CACHE=0

# fd_mount NAME DIR LONG: the dm device NAME at DIR; if LONG is 1, by
# testutil mount-long-commit: a commit interval that never fires and, on ext4,
# no background reads of block bitmaps, both set at the mount.
fd_mount() {
  fm_cmd=mount; [ "$3" != 1 ] || fm_cmd="$TESTUTIL mount-long-commit"
  # shellcheck disable=SC2086 # fm_cmd is a command and its subcommand
  $fm_cmd "$(fault_dev "$1")" "$2"
}
fd_mount_backing() { fd_mount "$FD_BACK" "$SRC" "$FD_LONG_COMMIT"; }
fd_mount_cache() { fd_mount "$FD_CACHE" "$CACHE_DIR" "$FD_LONG_COMMIT_CACHE"; }

# fd_setup [long]: also pins the quiet kernel's writeback (testutil
# quiet-writeback), in a noisy guest too: dcfs's sync points follow it, and
# the fault tests' verdicts rest on there being none but the ones they make.
fd_setup() {
  [ "$1" = long ] && FD_LONG_COMMIT=1 && FD_LONG_COMMIT_CACHE=1
  "${TESTUTIL:-/bin/testutil}" quiet-writeback || return 1
  fault_wrap "$FD_BACK" "$FD_BACK_DEV" || return 1
  fault_wrap "$FD_CACHE" "$FD_CACHE_DEV" || return 1
  mkdir -p "$SRC" "$CACHE_DIR" "$MNT"
  fd_mount_backing || return 1
  fd_mount_cache || return 1
}

fd_start() {
  fd_log=$1
  shift
  # WALFRAMES: the WAL the daemon is about to recover, frame by frame (a
  # frame is 24 bytes of frame header plus a 4096-byte page, 4120 in all,
  # after the WAL's 32-byte header; SQLite WAL format,
  # sqlite.org/walformat.html), for the mixed runs.
  # Gated on the kernel command-line word dcfs_walframes=1 (run-qemu.sh
  # turns DCFS_WALFRAMES=1 into it), off by default: the stat(2) below
  # warms the WAL's metadata pages in the page cache, and the cgroup's
  # io.stat then no longer counts the daemon's recovery-open metadata reads,
  # so an un-gated print would lower dcfs_read_bytes by 65536.
  case " $(cat /proc/cmdline) " in *" dcfs_walframes=1 "*)
    [ -n "${MIXED_SEQ:-}" ] && [ -f "$CACHE_DIR/dcfs.db-wal" ] \
      && wf_s=$(stat -c %s "$CACHE_DIR/dcfs.db-wal") \
      && echo "WALFRAMES frames=$(((wf_s-32)/4120)) size=$wf_s seq=$MIXED_SEQ"
    ;; esac
  start_daemon "$fd_log" "$@"
}

fd_crash() {
  kill -KILL "$DAEMON_PID" 2>/dev/null || true
  wait "$DAEMON_PID" 2>/dev/null || true
  DAEMON_PID=""
  umount -l "$MNT" 2>/dev/null || true
  MOUNTED=0
}

# fd_umount_disks: both filesystems, however they are doing; the daemon must
# be gone (it holds the backing filesystem's descriptors).
fd_umount_disks() {
  umount "$SRC" 2>/dev/null || umount -l "$SRC" 2>/dev/null || true
  umount "$CACHE_DIR" 2>/dev/null || umount -l "$CACHE_DIR" 2>/dev/null || true
}

fd_restore() {
  fd_umount_disks
  fault_mode "$FD_BACK" healthy && fault_mode "$FD_CACHE" healthy || return 1
  fd_mount_backing && fd_mount_cache || return 1
}

fd_disk_dir() {
	case "$1" in back) echo "$SRC" ;; cache) echo "$CACHE_DIR" ;; esac
}
fd_freeze() { "$TESTUTIL" fsfreeze "$(fd_disk_dir "$1")" freeze; }
fd_thaw() { "$TESTUTIL" fsfreeze "$(fd_disk_dir "$1")" thaw; }

# fd_blocked PID DIR CLIENT: waits until a freeze holds the daemon PID on DIR's
# filesystem, in a request of the process CLIENT or a sync point it runs, and
# says where; fails when that will not come any more (testutil waitheld).
fd_blocked() {
	fb_where=$("$TESTUTIL" waitheld "$1" "$2" "$3") || {
		fail daemon-held "$fb_where"
		return 1
	}
	echo "held: $fb_where"
}

# fd_fd PID: the descriptor PID's current syscall names (its first argument,
# which /proc/PID/syscall prints in hex or decimal).
fd_fd() { echo $(($(cut -d' ' -f2 "/proc/$1/syscall" 2>/dev/null))); }

# fd_where PID: what PID is blocked in, "<syscall number> -> <path of the
# descriptor it names>" (informational: which write a freeze is holding).
fd_where() {
  echo "syscall $(cut -d' ' -f1 "/proc/$1/syscall" 2>/dev/null)," \
    "fd -> $(readlink "/proc/$1/fd/$(fd_fd "$1")" 2>/dev/null)"
}

fd_recovered() {
  [ -r "$1" ] || { echo "?"; return 1; }
  # A readable log without the line is a daemon that recovered nothing.
  { echo 0; sed -n 's/.*recovered \([0-9]*\) dirty.*/\1/p' "$1"; } | tail -1
}
