# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
# dcfs over fault-injectable disks (step 11.1), for the failure tests
# guest/fault_*.sh. Sourced after lib.sh and fault_lib.sh.
#
# Two disks, each behind its own dm device (fault_lib.sh): the backing
# filesystem (/dev/vdb, mounted at $SRC) and the cache database's (/dev/vdc,
# mounted at /cache). The scripts set DCFS, SRC, MNT, DB (and use TESTUTIL).
#
#   fd_setup              wrap both disks, mount both filesystems
#   fd_start LOG [flags]  start dcfs (no periodic sync point unless given
#                         --sync_interval_sec), as lib.sh's start_daemon
#   fd_crash              SIGKILL the daemon, lazy-unmount $MNT: no sync
#                         point, no clean-shutdown mark
#   fd_cut                a power cut: both disks drop every write from now on
#   fd_restore            umount both filesystems (their writes still dropped
#                         or failing), switch both disks healthy, mount them
#                         again (the journals replay): what came back is what
#                         had reached the disks
#   fd_freeze/fd_thaw NAME   FIFREEZE/FITHAW of the filesystem on a disk, to
#                         hold the daemon in a phase (a mutation blocks in its
#                         first write to a frozen filesystem)
#   fd_blocked PID        waits until PID (or any of its threads) sleeps
#                         uninterruptibly: it is held by a freeze
#   fd_recovered LOG      the number the recovery WARNING of the daemon's log
#                         names ("recovered N dirty"), 0 if there is none
#
# Why a cut is "drop writes from now on" on both disks at once: a power cut
# is one instant; what reached each disk before it stays and nothing after
# does, and the page caches and the daemon are gone. Dropping writes keeps
# the daemon and the guest's page caches alive, which is why fd_restore
# unmounts first (the unmount's own writes are dropped too) and the next
# mount reads only what the disks hold.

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

# fd_pass_sync_interval: moves the real-time clock past the 3600 s
# --sync_interval_sec that a test gave dcfs, so that the next request runs
# the periodic sync point (MaybeSyncNow reads the clock at the start of each
# request); nothing waits, and the count of what the disks did does not
# depend on how long the test took.
fd_pass_sync_interval() {
  date -s "@$(($(date +%s) + 3601))" >/dev/null
}

fd_setup() {
  [ "$1" = long ] && FD_LONG_COMMIT=1 && FD_LONG_COMMIT_CACHE=1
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
  # warms the WAL's metadata pages in the page cache, and the bio meter
  # (test/qemu/cost_bpf.c:on_bio_queue) then no longer sees the daemon's
  # recovery-open metadata reads, so an un-gated print would lower
  # dcfs_read_bytes by 65536.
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

fd_cut() {
  fault_mode "$FD_BACK" drop-writes || return 1
  fault_mode "$FD_CACHE" drop-writes || return 1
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

fd_freeze() {
  case "$1" in back) fd_dir=$SRC ;; cache) fd_dir=$CACHE_DIR ;; esac
  "$TESTUTIL" fsfreeze "$fd_dir" freeze
}

fd_thaw() {
  case "$1" in back) fd_dir=$SRC ;; cache) fd_dir=$CACHE_DIR ;; esac
  "$TESTUTIL" fsfreeze "$fd_dir" thaw
}

# fd_blocked PID [DIR]: the process PID (/proc/PID/status and syscall are
# the main thread's: a request held in another thread is not seen) is held by a
# freeze: in uninterruptible sleep (state D) in a syscall whose descriptor is
# on DIR's filesystem (if given; fd_on), on three looks 0.2 s apart (a single
# look is not enough: a syncfs or an fsync waiting for its I/O is in state D
# for a few milliseconds too). The 10 s it gives up after is a guard against
# a hang, not a wait the test relies on: a held daemon is found within the
# first looks.
fd_blocked() {
  fb_n=0
  fb_seen=0
  while [ "$fb_n" -lt 50 ]; do
    if grep -q '^State:.*D (disk sleep)' "/proc/$1/status" 2>/dev/null &&
      { [ -z "$2" ] || fd_on "$1" "$2"; }; then
      fb_seen=$((fb_seen + 1))
      [ "$fb_seen" -ge 3 ] && return 0
    else
      fb_seen=0
    fi
    sleep 0.2
    fb_n=$((fb_n + 1))
  done
  return 1
}

# fd_fd PID: the descriptor PID's current syscall names (its first argument,
# which /proc/PID/syscall prints in hex or decimal).
fd_fd() { echo $(($(cut -d' ' -f2 "/proc/$1/syscall" 2>/dev/null))); }

# fd_on PID DIR: whether that descriptor is on DIR's filesystem, by device:
# dcfs reaches the backing tree through a clone of SOURCE's mount, whose
# descriptors /proc shows from the clone's root, not by a path under SOURCE
# (backing::CloneSource).
fd_on() {
  [ "$(stat -L -c %d "/proc/$1/fd/$(fd_fd "$1")" 2>/dev/null)" = \
    "$(stat -c %d "$2")" ]
}

# fd_where PID: what PID is blocked in, "<syscall number> -> <path of the
# descriptor it names>" (informational: which write a freeze is holding).
fd_where() {
  echo "syscall $(cut -d' ' -f1 "/proc/$1/syscall" 2>/dev/null)," \
    "fd -> $(readlink "/proc/$1/fd/$(fd_fd "$1")" 2>/dev/null)"
}

fd_recovered() {
  fr_n=$(sed -n 's/.*recovered \([0-9][0-9]*\) dirty.*/\1/p' "$1" | tail -1)
  echo "${fr_n:-0}"
}

# fd_snapshot DIR: one line per entry under DIR, "<path> <type> <size>
# <mode>", sorted (steps 11.4, 11.5; fault_power.sh has its own copy).
fd_snapshot() {
  (cd "$1" && find . -path ./lost+found -prune -o -print | sort |
    while read -r fs_p; do stat -c '%n %F %s %a' "$fs_p"; done)
}

# fd_same_as_backing: success if what the daemon serves at $MNT is what the
# backing filesystem holds at $SRC, entry by entry (the diff, served "<" and
# backing ">", in /tmp/snap.diff if not).
fd_same_as_backing() {
  drop_caches
  fd_snapshot "$SRC" >/tmp/backing.snap
  fd_snapshot "$MNT" >/tmp/served.snap 2>&1
  command diff /tmp/served.snap /tmp/backing.snap >/tmp/snap.diff 2>&1
}

# fd_fill DIR: takes every free block of the filesystem DIR is on, with
# files in DIR (an existing directory): fallocate, then blocks appended
# until ENOSPC; as root, so ext4's reserved blocks go too (step 11.4).
fd_fill() {
  # Made first: a new file could fail for want of an inode later (xfs).
  touch "$1/tail"
  fl_n=0
  fl_bs=$(stat -f -c %S "$1")
  fl_len=$(($(stat -f -c %f "$1") * fl_bs))
  while [ "$fl_len" -ge "$fl_bs" ] && [ "$fl_n" -lt 64 ]; do
    touch "$1/f$fl_n" 2>/dev/null || break
    if "$TESTUTIL" fallocate "$1/f$fl_n" 0 0 "$fl_len" >/dev/null; then
      fl_n=$((fl_n + 1))
    else
      fl_len=$((fl_len / 2))
    fi
  done
  # What fallocate could not take, a block at a time.
  fl_n=0
  while [ "$fl_n" -lt 4096 ] &&
    dd if=/dev/zero of="$1/tail" bs="$fl_bs" count=1 seek="$fl_n" \
      conv=notrunc 2>/dev/null; do
    fl_n=$((fl_n + 1))
  done
  sync
  echo "fd_fill: filled: $(stat -f -c '%f free blocks of %b, %d free inodes' "$1")"
}
