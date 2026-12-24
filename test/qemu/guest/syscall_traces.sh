#!/bin/sh
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
# dcfs step 26.3: golden backing-syscall traces per operation, observed with
# strace on the running daemon (russ: observe reality, not our accounting).
# Each check runs one operation through /mnt under strace_op (strace_lib.sh)
# and diffs the daemon's syscalls on the backing filesystem against a golden
# written below. Every golden is explained by docs/design.md ("Population
# policy", "The write-through protocol", "Writable opens and file
# contents"); the explanation is the comment above it. A golden changes only
# together with a sentence of design.md (test/qemu/README.md, "Syscall
# traces").
#
# Run as /tests/syscall_traces.sh by guest/init when booted with
# dcfs_test=syscall_traces.sh.
FAILED=0
. "$(dirname "$0")/lib.sh"
. "$(dirname "$0")/strace_lib.sh"

STRACE_BUDGETS="$(dirname "$0")/syscall_budgets.txt"
DCFS=/bin/dcfs
TESTUTIL=/bin/testutil

MNT=/mnt
LOG1=/tmp/dcfs-1.log
LOG2=/tmp/dcfs-2.log
# The daemon is the testonly checking build (qemu_test.bzl's initramfs_for):
# its cost counter writes the SQLite step and transaction counts the budgets
# read (strace_lib.sh, counter_value) to $DCFS_COUNTERS_FILE, in the cache's
# directory so that strace_reduce files its writes under "cache".
export DCFS_COUNTERS_FILE=/cache/counters-cold
STRACE_COUNTERS=$DCFS_COUNTERS_FILE

DAEMON_PID=""
MOUNTED=0

cleanup() {
	rc=$?
	if [ "$rc" -ne 0 ] || [ "$FAILED" -ne 0 ]; then
		echo "--- dcfs stderr (cold run) ---"
		tail -n 100 "$LOG1" 2>/dev/null
		echo "--- dcfs stderr (warm run) ---"
		tail -n 100 "$LOG2" 2>/dev/null
	fi
	if [ "$MOUNTED" -eq 1 ]; then
		umount "$MNT" 2>/dev/null || true
	fi
	if [ -n "$DAEMON_PID" ] && kill -0 "$DAEMON_PID" 2>/dev/null; then
		kill "$DAEMON_PID" 2>/dev/null || true
		wait "$DAEMON_PID" 2>/dev/null || true
	fi
}
trap cleanup EXIT

echo "syscall_traces.sh: kernel $(uname -r)"

# stop_daemon: unmounts and stops the daemon.
stop_daemon() {
	kill -TERM "$DAEMON_PID" 2>/dev/null || true
	wait "$DAEMON_PID" 2>/dev/null || true
	DAEMON_PID=""
	if is_mounted "$MNT"; then
		umount "$MNT" 2>/dev/null || true
	fi
	MOUNTED=0
}

# --- the backing trees ----------------------------------------------------
#
# Two source directories on vdb. /src/cold holds one file: ext4 lists a
# directory in hash order (the seed is per filesystem), so a populate of
# more than one child would not have a stable order. /src/t holds what the
# mutations act on; its single populate is not traced.

mount /dev/vdb /src
mkdir /src/cold /src/t
echo x >/src/cold/known
for f in known chm victim rensrc wr; do echo x >"/src/t/$f"; done

if ! command -v strace >/dev/null 2>&1 || ! strace -V >/dev/null 2>&1; then
	fail strace-runs "strace does not start in this guest"
	exit 1
fi
pass strace-runs

# --- cold: the first lookup in a directory populates it -------------------
#
# design.md "Population policy": one spin-up per directory, getdents64, then
# per child openat(O_PATH|O_NOFOLLOW), statx, the generation,
# name_to_handle_at, the symlink target and every xattr.

SRC=/src/cold
DB=/cache/cold.db
# No periodic syncfs in a trace, in a noisy guest too: the quiet kernel's
# writeback, which dcfs's sync points follow (testutil quiet-writeback).
if ! "$TESTUTIL" quiet-writeback || ! start_daemon "$LOG1"; then
	fail cold-mount "daemon did not start"
	exit 1
fi
# (start_daemon set MOUNTED.) The start's own requests have ended, their work
# after the reply included (testutil barrier): else it lands in the cold
# lookup's window whenever the daemon gets to it, as the 6 statements and a
# transaction over the budget did.
wait_ok barrier "$STRACE_COUNTERS" "$MNT" -- "$DAEMON_PID"
# Observed, in design.md's order: the directory is opened and its mount id
# read, getdents64 until the empty read, then for the one child openat
# O_PATH, statx, name_to_handle_at, the generation (FS_IOC_GETVERSION wants
# a real descriptor, so the O_PATH one is reopened through /proc/self/fd,
# design.md "File descriptors and handles, never paths" item 5), the xattr
# names (listxattr of the magic link: empty) and the closes. (design.md
# lists the generation before name_to_handle_at; the code does it after.)
strace_op cold-lookup stat "$MNT/known"
strace_golden cold-lookup cold-lookup <<'EOT'
openat(backing)
statx(backing)
getdents64(backing)
getdents64(backing)
openat(backing)
statx(backing)
name_to_handle_at(backing)
openat(procfd)
ioctl(backing)
close(backing)
listxattr(procfd)
close(backing)
close(backing)
EOT
strace_budget budget-cold-lookup cold-lookup
stop_daemon
DCFS_COUNTERS_FILE=/cache/counters-warm
STRACE_COUNTERS=$DCFS_COUNTERS_FILE

# --- warm: the same operations are answered from the cache ----------------

SRC=/src/t
DB=/cache/warm.db
if ! start_daemon "$LOG2"; then
	fail warm-mount "daemon did not start"
	exit 1
fi
MOUNTED=1
ls "$MNT" >/dev/null
drop_caches_quiesced 0

# Warm: design.md "Population policy", "every lookup and listing in the
# directory is answered from the cache": no backing syscall, with the
# kernel's own caches dropped so the request reaches the daemon.
strace_op warm-lookup stat "$MNT/known"
strace_golden warm-lookup warm-lookup <<'EOT'
EOT
strace_budget budget-warm-lookup warm-lookup

# The kernel's own caches answer: nothing reaches the daemon at all.
# Replies carry an attribute and entry timeout of one hour, so a second stat
# never reaches the daemon (no warm GETATTR check: the kernel answers it).
strace_op cached-stat stat "$MNT/known"
strace_golden cached-stat cached-stat <<'EOT'
EOT
strace_budget budget-cached-stat cached-stat

drop_caches_quiesced 0
# A complete directory is listed from the cache (design.md "Readdir").
strace_op warm-readdir ls "$MNT"
strace_golden warm-readdir warm-readdir <<'EOT'
EOT
strace_budget budget-warm-readdir warm-readdir

# CREATE. Phase 1 makes no backing call. Phase 2: the parent is opened
# ("." of the source root), openat O_CREAT, closed. Phase 3 fills the new
# child like a populate (openat O_PATH ... listxattr) and refreshes the
# parent's attributes (statx). Then, because the create is a writable open
# ("Open and Create reopen the object by handle and register the
# descriptor", "Writable opens"): open_by_handle_at O_RDWR, the identity
# check (statx, generation), BeginWriting's and the open's attribute reads,
# and, at the release that follows within the quiesce, the final attribute
# read and the O_PATH descriptor held for the FORGET hook ("mmap after
# close", held-fd workaround). Before that, the release reads the file's
# whole xattr set (listxattr; none here) and records it, a present
# security.capability excepted, which a mapping's punch may remove (row
# F3014, "mmap after close"). The close of the O_RDWR descriptor is the
# last line. The golden is a data file (guest/syscall_traces_create.golden),
# as guest/sync_point.golden is, not shell.
strace_op create sh -c ": >$MNT/new"
strace_golden create create </tests/syscall_traces_create.golden
strace_budget budget-create create

# The last FORGET of a file written during the run: design.md "mmap after
# close": the reconciliation's statx goes through the O_PATH descriptor held
# since the last close, and the FORGET gives the descriptor's place back
# (close). Not "nothing" as plan step 26.3 guessed: the held fd is how the
# statx costs no disk read, not a reason for no syscall.
STRACE_NODES=0 strace_op forget-written drop_caches
strace_golden forget-written forget-written <<'EOT'
statx(backing)
close(backing)
EOT
strace_budget budget-forget-written forget-written

# UNLINK. Resolving the child to verify it (open_by_handle_at O_PATH,
# statx, generation: "after verifying the resolved child"), then phase 2:
# parent opened, unlinkat, closed. Phase 3: the parent's attributes are
# refreshed (openat O_PATH, statx, close) and SettleUnlinkedFile reads the
# child's attributes through the descriptor it holds (statx: nlink 0, so
# the row goes) and closes it ("Row lifetime").
STRACE_NODES=0 strace_op unlink rm "$MNT/victim"
strace_golden unlink unlink <<'EOT'
open_by_handle_at(backing)
statx(backing)
openat(procfd)
ioctl(backing)
close(backing)
openat(backing)
unlinkat(backing)
close(backing)
openat(backing)
statx(backing)
close(backing)
statx(backing)
close(backing)
EOT
strace_budget budget-unlink unlink

# MKDIR: like create without the writable open: phase 2 mkdirat, phase 3
# the populate-style fill of the new directory, then the parent's statx.
strace_op mkdir mkdir "$MNT/newdir"
strace_golden mkdir mkdir <<'EOT'
openat(backing)
mkdirat(backing)
openat(backing)
statx(backing)
name_to_handle_at(backing)
openat(procfd)
ioctl(backing)
close(backing)
listxattr(procfd)
close(backing)
statx(backing)
close(backing)
EOT
strace_budget budget-mkdir mkdir

# RENAME: both parents opened (the same directory twice), renameat, closed;
# phase 3 refreshes the parent (O_PATH, statx) and the renamed object
# (open_by_handle_at O_PATH, statx, generation, statx), as guarded fills.
strace_op rename mv "$MNT/rensrc" "$MNT/rendst"
strace_golden rename rename <<'EOT'
openat(backing)
openat(backing)
renameat(backing)
close(backing)
close(backing)
openat(backing)
statx(backing)
close(backing)
open_by_handle_at(backing)
statx(backing)
openat(procfd)
ioctl(backing)
close(backing)
statx(backing)
close(backing)
EOT
strace_budget budget-rename rename

# WRITE-THROUGH: dd opens for write, writes, closes. With passthrough the
# writes bypass dcfs (no read/write line at all): the trace is the open
# (the handle reopen O_RDWR, BeginWriting's reads), the write's
# security.capability read (the kernel's GETXATTR: see FSYNC below) and the
# last writable release (attributes read for the row lifetime, the held
# O_PATH descriptor taken; the flush records nothing; no xattr read, as that
# GETXATTR completed the recorded set: row F3014),
# "Attributes while a file is open for writing".
strace_op write dd if=/dev/zero of="$MNT/wr" bs=4096 count=4 conv=notrunc
strace_golden write write <<'EOT'
open_by_handle_at(backing)
statx(backing)
openat(procfd)
ioctl(backing)
close(backing)
getxattr(procfd) !ENODATA
statx(backing)
openat(procfd)
close(backing)
EOT
strace_budget budget-write write

# FSYNC of a written file: first two GETATTRs, each a statx of the held
# O_PATH descriptor (wr was written above and not forgotten: a zero timeout,
# DirCacheFS::MayStoreUnseen); the backing fsync between the open's reads
# and the release's statx (step 25.28b: no syncfs); then the cache's durable
# point. As in the write above, the write reads security.capability: the open
# drops the kernel's cached attributes (DirCacheFS::DropKernelAttrs,
# formal/kcache.tla's drop_at_open), and the install of the fresh ones
# clears the inode's S_NOSEC (fs/fuse/inode.c:fuse_change_attributes_common,
# Linux v7.3-rc7), so the write's file_remove_privs asks for it
# (FUSE_CAP_HANDLE_KILLPRIV_V2).
strace_op fsync dd if=/dev/zero of="$MNT/wr" bs=4096 count=1 conv=notrunc,fsync
strace_golden fsync fsync <<'EOT'
statx(backing)
statx(backing)
open_by_handle_at(backing)
statx(backing)
openat(procfd)
ioctl(backing)
close(backing)
getxattr(procfd) !ENODATA
fsync(backing)
statx(backing)
close(backing)
EOT
strace_budget budget-fsync fsync

# FSYNC of a read-only open: the backing fsync, and the WAL fsync of what
# its cold open committed (the hold: unknown on read, row F1630). The
# untraced one before it makes durable what the dd's release committed after
# its FSYNC.
"$TESTUTIL" fsync "$MNT/wr" || fail fsync-clean-setup "fsync of $MNT/wr failed"
strace_op fsync-clean "$TESTUTIL" fsync "$MNT/wr"
strace_budget budget-fsync-clean fsync-clean

# SETATTR chmod: resolve the inode (handle open O_PATH, statx, generation),
# statx of the mode, phase 2 fchmod through /proc/self/fd (O_PATH rejects
# fchmod: item 5), then the phase-3 refreshes as guarded fills: the
# attributes, then the side-effect xattr that a mode change can alter
# (system.posix_acl_access, "Attributes while ... side-effect xattrs").
strace_op chmod chmod 600 "$MNT/chm"
strace_golden chmod chmod <<'EOT'
open_by_handle_at(backing)
statx(backing)
openat(procfd)
ioctl(backing)
close(backing)
statx(backing)
openat(procfd)
fchmod(backing)
close(backing)
close(backing)
open_by_handle_at(backing)
statx(backing)
openat(procfd)
ioctl(backing)
close(backing)
statx(backing)
close(backing)
open_by_handle_at(backing)
statx(backing)
openat(procfd)
ioctl(backing)
close(backing)
getxattr(procfd) !ENODATA
close(backing)
EOT
strace_budget budget-chmod chmod

# READ (step 23.8): cat opens, reads and closes. The open reopens the file by
# handle (open_by_handle_at O_RDWR, the identity check: statx, generation)
# and holds it, its attributes unknown (a cache write, no backing call); the
# read goes through passthrough (no line); the FLUSH records nothing; the
# last RELEASE reads the attributes through the held descriptor (statx), the
# access time the read gave included ("Access times"), and closes the
# descriptor.
strace_op read cat "$MNT/known"
strace_golden read read <<'EOT'
open_by_handle_at(backing)
statx(backing)
openat(procfd)
ioctl(backing)
close(backing)
statx(backing)
close(backing)
EOT
strace_budget budget-read read

# A stat while the file is open, after a read through it (which drops the
# kernel's cached access time): answered by a statx of the held descriptor,
# then the last RELEASE's. (testutil, not a shell: each close of a dup of
# the descriptor is a FLUSH, which records nothing.) A cold open too, of
# another file than read's.
strace_op held-stat "$TESTUTIL" heldstat "$MNT/chm"
strace_golden held-stat held-stat <<'EOT'
open_by_handle_at(backing)
statx(backing)
openat(procfd)
ioctl(backing)
close(backing)
statx(backing)
statx(backing)
close(backing)
EOT
strace_budget budget-held-stat held-stat

# The periodic sync point, after the reply of the first request once the
# interval has passed (the clock moved past it; no sleep: the daemon reads the
# real-time clock), with the dirty set non-empty (the chmod's row): the
# STATFS's own fstatfs; its reply; syncfs, the read-only guard's fstatfs and,
# for an ext4 source before Linux 6.13 only, the fsync of the source's root
# (guest/sync_point.golden says which, by dcfs/backing_filesystem.h); the dirty
# set's clearing; and the cache's durable point (an fsync of its WAL), one per
# interval. A second STATFS, with its fstatfs, is answered once all that is
# done, so the trace holds it.
date -s "@$(($(date +%s) + 1000001))" >/dev/null
strace_op sync-point stat -f "$MNT" "$MNT"
strace_golden sync-point sync-point <<EOT
$(/bin/golden_expand /tests/sync_point.golden)
EOT
# The budget of the sync point that the golden says it is: with the fsync of
# the source's root (ext4 before Linux 6.13) or without it.
strace_budget budget-sync-point sync-point "$(/bin/golden_expand -b sync-point /tests/sync_point.golden)"

require_no_reclaim no-reclaim

exit "$FAILED"
