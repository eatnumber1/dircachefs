#!/bin/sh
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
# Adapted from fuse-generation-qemu; that repo stays the LKML patch's test
# suite.
#
# Assemble a dcfs QEMU guest initramfs. Invoked as a Bazel genrule tool (see
# test/qemu/BUILD.bazel and test/qemu/qemu_cc_test.bzl), so all paths in and
# out are genrule locations, not repo-relative paths. Two modes:
#
#   mkinitramfs.sh <out.cpio.gz> <busybox> <dcfs-binary> <fhtest-binary> \
#       <testutil-binary> <init> [src...]
#       e2e initramfs (test/qemu/BUILD.bazel's :initramfs): busybox, dcfs,
#       fhtest, testutil, guest/init, and every guest/*.sh test script
#       (installed as /tests/<basename>); step 4.5 additionally recognizes
#       any [src] path shaped like the pjdfstest cc_binary or a file from
#       its ":tests" filegroup (see the case statement below) and installs
#       those under /pjdfstest/; every other [src] is ignored -- the
#       genrule passes $(SRCS), which includes the named files above
#       again. Step 26.3: strace, and (step 11.1) dmsetup, of the Debian guest
#       tree (//test/env:strace_root, a path ending in trixie_guest_tree)
#       land at their Debian paths with their glibc closure
#       (install_debian). xfstests' fsstress,
#       fsx and replay-log, //test/qemu:crash_states and
#       //test/qemu:flight_recorder (guest/init runs its start and stop),
#       //test/qemu:kernel_oops (guest/init and lib.sh print its report) go
#       to /bin, as is //test/qemu:sibylfs_report.
#       Step 12.18b: SibylFS's fs_test_posix and fs_test_check (with their
#       glibc) go to /sibylfs/bin and its test suite tarball to
#       /sibylfs/test-suite.tar.gz.
#
#   mkinitramfs.sh --unit <out.cpio.gz> <busybox> <init> <cost-lib> \
#       <test-binary> <disk0-device:fstype-or-'-'> <args> [name:path...]
#       Per-test initramfs for qemu_cc_test: busybox, guest/init, guest/
#       cost_lib.sh (at /tests/, where init sources it), the test
#       binary at /test/run, /test/disk0 ("<device>:<fstype>", e.g.
#       "vdb:ext4", iff a disks= entry was given), /test/args (<args>
#       verbatim, guest/init word-splits it), and each `name:path` data file
#       copied to /test/data/<name>.
#
# In both modes, any dynamically linked binary (dcfs/fhtest/testutil/the
# test binary; normal builds are fully static -- see qemu_cc_test.bzl -- but
# ASan/UBSan builds cannot be) gets its ELF interpreter and the shared
# libraries it needs (its DT_NEEDED entries, and theirs) copied into the
# initramfs at their paths in the glibc sysroot of the pinned toolchain, so
# the guest runs the glibc the binary was built against and the host's
# libraries are never used (step 7.1b). The sysroot and the readelf to read
# the ELF files with are named by the environment:
#
#   DCFS_SYSROOT   the sysroot directory (@dcfs_llvm//sysroot)
#   DCFS_READELF   llvm-readelf of the pinned toolchain
#
# Both are required; a static binary needs neither, but the check is cheap
# and a build that forgot them must not pass silently.
set -eu

: "${DCFS_SYSROOT:?mkinitramfs.sh: DCFS_SYSROOT is not set}"
: "${DCFS_READELF:?mkinitramfs.sh: DCFS_READELF is not set}"
case "$DCFS_SYSROOT" in
/*) ;;
*) DCFS_SYSROOT="$(pwd)/$DCFS_SYSROOT" ;;
esac
case "$DCFS_READELF" in
/*) ;;
*) DCFS_READELF="$(pwd)/$DCFS_READELF" ;;
esac

# True for an ELF file (a script or data file has no libraries to copy).
is_elf() {
  [ "$(dd if="$1" bs=4 count=1 2>/dev/null | cat -v)" = "^?ELF" ]
}

# Prints the DT_NEEDED sonames of the ELF file $1 (nothing for a static
# binary) and, after them, its interpreter prefixed with "interp:". A readelf
# that fails is an error, not a binary without libraries.
elf_needs() {
  is_elf "$1" || return 0
  dynamic=$("$DCFS_READELF" --elf-output-style=GNU --dynamic "$1") ||
    {
      echo "mkinitramfs.sh: readelf failed on $1" >&2
      exit 1
    }
  headers=$("$DCFS_READELF" --elf-output-style=GNU --program-headers "$1") ||
    {
      echo "mkinitramfs.sh: readelf failed on $1" >&2
      exit 1
    }
  echo "$dynamic" | sed -n 's/.*Shared library: \[\(.*\)\].*/\1/p'
  echo "$headers" |
    sed -n 's/.*Requesting program interpreter: \(.*\)\]/interp:\1/p'
}

# Copies the file $1 of the source root $src (symlinks followed) into $ROOT
# at the same path.
install_from_sysroot() {
  dest="$ROOT$1"
  [ -f "$dest" ] && return 0
  mkdir -p "$(dirname "$dest")"
  cp -L "$src$1" "$dest"
}

# Copies the interpreter and the shared libraries of $1 (a binary already
# installed in $ROOT), and of those libraries in turn, from the source root $2
# (default: the sysroot; a debian_tree has no /lib or /lib64 links, so the
# interpreter is found by its name among the libraries, which is where both
# put it, and make_lib_links gives it the /lib64 name). A library the source
# lacks is an error: a new dependency is decided on, never dropped unseen.
# A binary of a debian_tree that is not in $ROOT yet is installed first, at
# its Debian path (usr/bin/strace), so that this is all a tree's program needs.
copy_deps() {
  src=${2:-$DCFS_SYSROOT}
  [ -e "$1" ] || install -D "$src/${1#"$ROOT"/}" "$1"
  pending=$(elf_needs "$1") || exit 1
  seen=""
  while [ -n "$pending" ]; do
    item=$(echo "$pending" | sed -n 1p)
    pending=$(echo "$pending" | sed 1d)
    [ -n "$item" ] || continue
    item=${item##*/}
    case " $seen " in
    *" $item "*) continue ;;
    esac
    seen="$seen $item"
    for dir in /lib/x86_64-linux-gnu /usr/lib/x86_64-linux-gnu; do
      if [ -f "$src$dir/$item" ]; then
        install_from_sysroot "$dir/$item"
        deps=$(elf_needs "$src$dir/$item") || exit 1
        pending="$pending
$(echo "$deps" | sed '/^interp:/d')"
        continue 2
      fi
    done
    echo "mkinitramfs.sh: $1 needs $item, not in ${2:-the sysroot}" >&2
    exit 1
  done
}

OUT_ARG=$1
if [ "$OUT_ARG" = "--unit" ]; then
  shift
  MODE=unit
  OUT=$1
  BUSYBOX=$2
  INIT=$3
  COSTLIB=$4
  TESTBIN=$5
  DISK0=$6
  ARGS=$7
  shift 7
else
  MODE=e2e
  OUT=$1
  BUSYBOX=$2
  DCFS=$3
  FHTEST=$4
  TESTUTIL=$5
  INIT=$6
  shift 6
fi

case "$OUT" in
/*) OUT_ABS="$OUT" ;;
*) OUT_ABS="$(pwd)/$OUT" ;;
esac
# Bazel passes the busybox as a relative path; cpio runs from inside $ROOT.
case "$BUSYBOX" in
/*) BUSYBOX_ABS="$BUSYBOX" ;;
*) BUSYBOX_ABS="$(pwd)/$BUSYBOX" ;;
esac

WORK=$(mktemp -d)
trap 'rm -rf "$WORK"' EXIT
ROOT="$WORK/root"

# The links the glibc programs of the guest find their loader and libraries
# through (/lib64/ld-linux-x86-64.so.2 of PT_INTERP, /lib/x86_64-linux-gnu):
# the toolchain's glibc (copy_deps from the sysroot) and the Debian tree's
# both put theirs in usr/lib, which are the same files (the sysroot is
# trixie's libc6, MODULE.bazel). A debian_tree has no merged-usr links
# (third_party/debian/debian.bzl; F1338 S0, M7), so these are made here.
make_lib_links() {
  for l in lib lib64; do ln -s usr/$l "$ROOT/$l"; done
  ln -s ../lib/x86_64-linux-gnu/ld-linux-x86-64.so.2 "$ROOT/usr/lib64/"
}

if [ "$MODE" = "unit" ]; then
  mkdir -p "$ROOT/bin" "$ROOT/test/data" "$ROOT/proc" "$ROOT/sys" \
    "$ROOT/dev" "$ROOT/tmp" "$ROOT/tests" "$ROOT/usr/lib64" "$ROOT/usr/lib"
  make_lib_links

  cp "$BUSYBOX" "$ROOT/bin/busybox"
  ln -sf busybox "$ROOT/bin/sh"
  cp "$INIT" "$ROOT/init"
  cp "$COSTLIB" "$ROOT/tests/cost_lib.sh"

  cp "$TESTBIN" "$ROOT/test/run"
  copy_deps "$ROOT/test/run"
  chmod +x "$ROOT/test/run"

  printf '%s' "$ARGS" >"$ROOT/test/args"

  : >"$ROOT/test/disk0"
  if [ "$DISK0" != "-" ]; then
    printf '%s' "$DISK0" >"$ROOT/test/disk0"
  fi

  for pair in "$@"; do
    case $pair in
    # TREE:debian-tool:PROGRAM (qemu_cc_test's strace and dmsetup).
    *:debian-tool:*) copy_deps "$ROOT/${pair##*:}" "${pair%%:*}"; continue ;;
    esac
    src=${pair#*:}
    dest="$ROOT/test/data/${pair%%:*}"
    mkdir -p "$(dirname "$dest")"
    cp "$src" "$dest"
    # A data file that is a program (the dcfs of qemu_cc_test's dcfs=)
    # runs here: cp kept its mode, and its libraries come with it.
    copy_deps "$dest"
  done

  chmod +x "$ROOT/init" "$ROOT/bin/"*
else
  mkdir -p "$ROOT/bin" "$ROOT/tests" "$ROOT/proc" "$ROOT/sys" "$ROOT/dev" \
    "$ROOT/tmp" "$ROOT/src" "$ROOT/cache" "$ROOT/mnt" \
    "$ROOT/pjdfstest/tests" "$ROOT/usr/lib64" "$ROOT/usr/lib"
  make_lib_links

  cp "$BUSYBOX" "$ROOT/bin/busybox"
  cp "$DCFS" "$ROOT/bin/dcfs"
  # Step 15.2: dcfs is mounted as mount.dcfs (argv[0] dispatch).
  mkdir -p "$ROOT/sbin"
  ln -sf ../bin/dcfs "$ROOT/sbin/mount.dcfs"
  # libmount runs mount.<type> with the type of the mountinfo line
  # (fuse.dcfs) for a remount.
  ln -sf ../bin/dcfs "$ROOT/sbin/mount.fuse.dcfs"
  # Step 15.6b: umount(8) runs umount.fuse.dcfs for a dcfs mount (and
  # umount.fuse, for every FUSE mount, where the administrator installs it:
  # both here, for the test of each).
  ln -sf ../bin/dcfs "$ROOT/sbin/umount.fuse.dcfs"
  ln -sf ../bin/dcfs "$ROOT/sbin/umount.fuse"
  # Step 15.5: fsck.dcfs, which fsck(8) runs for a line with a passno.
  ln -sf ../bin/dcfs "$ROOT/sbin/fsck.dcfs"
  cp "$FHTEST" "$ROOT/bin/fhtest"
  cp "$TESTUTIL" "$ROOT/bin/testutil"
  ln -sf busybox "$ROOT/bin/sh"
  cp "$INIT" "$ROOT/init"
  copy_deps "$ROOT/bin/dcfs"
  copy_deps "$ROOT/bin/fhtest"
  copy_deps "$ROOT/bin/testutil"

  # step 4.5: pjdfstest, matched by path shape rather than a dedicated
  # argument so this stays additive -- $(SRCS) in the :initramfs genrule
  # just needs "@pjdfstest//:pjdfstest" and "@pjdfstest//:tests" added to
  # srcs (see test/qemu/BUILD.bazel) and every existing caller/argument
  # is untouched. The pjdfstest binary's source path ends in
  # ".../pjdfstest" (its own basename); every file from the ":tests"
  # filegroup has "/tests/" somewhere in its path (pjdfstest's own
  # tests/ directory) -- neither pattern collides with any other src
  # this genrule passes (busybox/dcfs/fhtest/testutil/init/guest/*.sh
  # all live under this repo's singular "test/qemu" directory).
  # */tests/* (pjdfstest's own tests/ tree, which includes misc.sh) is
  # checked before the generic *.sh guest-test-script pattern below, since
  # tests/misc.sh would otherwise match *.sh first and land in the wrong
  # place (/tests/misc.sh instead of /pjdfstest/tests/misc.sh).
  # pjdfstest.<fstype>.expected_failures / pjdfstest.<fstype>.backing_failures
  # (step 5.2; the checked-in per-filesystem failure baselines
  # guest/pjdfstest.sh reads -- one enforced dcfs-specific baseline and one
  # purely documentary backing-filesystem-failure record per fstype) are
  # also matched by path shape here, ahead of the generic *.sh pattern for
  # the same reason: both names end in "_failures", so one glob catches
  # every current and future fstype's pair without listing each by name.
  for f in "$@"; do
    case "$f" in
    *debian/trixie_guest_tree)
      # strace and dmsetup with their glibc closure, at their Debian paths
      # (/usr/bin/strace, /usr/sbin/dmsetup, /usr/lib/x86_64-linux-gnu/*).
      copy_deps "$ROOT/usr/bin/strace" "$f"
      copy_deps "$ROOT/usr/sbin/dmsetup" "$f"
      ;;
    # util-linux's flock, which busybox has no applet for.
    *debian/trixie_flock_tree) copy_deps "$ROOT/usr/bin/flock" "$f" ;;
    *tools/kernel_bugs/*)
      # step 26.15: the standalone reproducers of kernel bugs
      # (//tools/kernel_bugs:guest_files), installed beside their helper
      # binaries under /kernel_bugs/<dir>/ (guest/kernel_bug_repro.sh);
      # checked before the generic *.sh pattern below, which would put
      # reproduce.sh in /tests.
      dest="$ROOT/kernel_bugs/${f#*tools/kernel_bugs/}"
      mkdir -p "$(dirname "$dest")"
      cp "$f" "$dest"
      copy_deps "$dest"
      chmod +x "$dest"
      ;;
    *sibylfs_checker/bin/*)
      # step 12.18b: SibylFS's prebuilt fs_test_posix and fs_test_check
      # (//third_party/sibylfs), dynamic: copy_deps installs the
      # toolchain's glibc for them.
      mkdir -p "$ROOT/sibylfs/bin"
      cp "$f" "$ROOT/sibylfs/bin/$(basename "$f")"
      chmod +x "$ROOT/sibylfs/bin/$(basename "$f")"
      copy_deps "$ROOT/sibylfs/bin/$(basename "$f")"
      ;;
    *sibylfs_test_suite/file/*)
      # step 12.18b: the suite's scripts, as the tarball the pin
      # fetches (88 MB unpacked; guest/sibylfs.sh unpacks what it runs).
      mkdir -p "$ROOT/sibylfs"
      cp "$f" "$ROOT/sibylfs/test-suite.tar.gz"
      ;;
    */tests/*)
      dest="$ROOT/pjdfstest/tests/${f#*/tests/}"
      mkdir -p "$(dirname "$dest")"
      cp "$f" "$dest"
      ;;
    */pjdfstest) cp "$f" "$ROOT/pjdfstest/pjdfstest" ;;
    *xfstests*/fsstress | *xfstests*/fsx | *xfstests*/replay-log | \
    */test/qemu/crash_states | */test/qemu/cost_report | */qemu/mem* | \
    */qemu/flight_recorder | */qemu/kernel_oops | */golden_expand | */test/qemu/cost_bpf_*.bin | \
    */cost_attribution/cost_attribution | */qemu/sibylfs_report)
      # step 11.2b: xfstests' fsstress and fsx (//third_party/xfstests);
      # step 12.14: its replay-log and our crash_states; our golden_expand
      # (guest/golden.h); cost_report, cost_bpf_*.bin and cost_attribution.
      cp "$f" "$ROOT/bin/$(basename "$f")"
      copy_deps "$ROOT/bin/$(basename "$f")"
      ;;
    */bench/dcfs_bench)
      # phase 10: the benchmark binary (//bench:dcfs_bench).
      cp "$f" "$ROOT/bin/dcfs_bench"
      copy_deps "$ROOT/bin/dcfs_bench"
      ;;
    */pjdfstest.*_failures | */pjdfstest.checks)
      cp "$f" "$ROOT/pjdfstest/$(basename "$f")"
      ;;
    */sibylfs.*_divergences)
      # step 12.18b: the baselines of guest/sibylfs.sh, one per file system.
      mkdir -p "$ROOT/sibylfs"
      cp "$f" "$ROOT/sibylfs/$(basename "$f")"
      ;;
    *.sh) cp "$f" "$ROOT/tests/$(basename "$f")" ;;
    */syscall_budgets.txt | */request_budgets.txt | */sync_point.golden | */fault_ace_mixed.expected_failures)
      cp "$f" "$ROOT/tests/$(basename "$f")"
      ;;
    esac
  done

  chmod +x "$ROOT/init" "$ROOT/bin/"*
  if [ -n "$(find "$ROOT/tests" -mindepth 1 -print -quit)" ]; then
    chmod +x "$ROOT/tests/"*
  fi
  [ -f "$ROOT/pjdfstest/pjdfstest" ] && chmod +x "$ROOT/pjdfstest/pjdfstest"
fi

# The archive is made by the pinned busybox's own cpio (no host cpio: Phase
# 5.2's act run found a host without one printing "cpio: not found" and
# leaving an empty initramfs behind), through a file rather than a pipe so
# that cpio's exit status is the one that counts (`set -o pipefail` is not in
# every /bin/sh), and the output is removed on any failure so that nothing
# empty or partial can be cached.
CPIO="$WORK/initramfs.cpio"
if ! (cd "$ROOT" && find . | "$BUSYBOX_ABS" cpio -o -H newc >"$CPIO") ||
  ! gzip -1 <"$CPIO" >"$OUT_ABS"; then
  rm -f "$OUT_ABS"
  echo "mkinitramfs.sh: building the initramfs failed" >&2
  exit 1
fi
