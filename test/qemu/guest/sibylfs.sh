#!/bin/sh
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
# dcfs step 12.18b: SibylFS (third_party/sibylfs) as a differential second
# oracle. SibylFS is a 2015 executable specification of POSIX file systems:
# the guest runs scripts of its pinned test suite on a file system with
# fs_test_posix, which prints the trace of the system calls and what they
# returned, and checks the trace with fs_test_check (guest/sibylfs_lib.sh).
#
# Every selected script is run twice, once in a new directory of the dcfs mount
# (the thing under test) and once in a new directory of the backing file system
# directly, and both traces are checked. Where the model rejects the backing
# file system's trace as well, the 2015 model disagrees with today's kernel
# (the suite's own "wontfix" cases among them) and dcfs is not blamed. A script
# whose trace the model accepts on the backing file system and rejects through
# dcfs is a difference between dcfs and the file system under it, and fails
# the test, unless guest/sibylfs.<fstype>.expected_divergences lists it (with
# the reason, in a comment above it).
#
# The scripts are chosen by dcfs_sibylfs=<spec> on the kernel command line, a
# comma-separated list of "adhoc" (the 51 hand-written scripts that
# fs_test_posix can run) and "K/N" (shard K of N of the 21,018 generated ones;
# sibylfs_scripts and sibylfs_spec_valid in guest/sibylfs_lib.sh); a spec that
# selects nothing, or that the checks do not understand, fails the test. Only
# the selected scripts are unpacked from the suite's tarball, which is in the
# initramfs's /sibylfs with the checker (mkinitramfs.sh).
#
# Run as /tests/sibylfs.sh by guest/init when booted with dcfs_test=sibylfs.sh.
FAILED=0
. "$(dirname "$0")/lib.sh"
. "$(dirname "$0")/sibylfs_lib.sh"
require_commands awk find grep id mkdir rm \
  sed sort sibylfs_report tar uname uniq wc

SRC=/src
MNT=/mnt
DB=/cache/dcfs.db
LOG=/tmp/dcfs.log
OUT=/tmp/sibylfs-out
SUITE=/tmp/sibylfs-suite
SIBYLFS_TMP=/tmp/sibylfs-tmp
SIBYLFS_LOG=$OUT/posix.log

DAEMON_PID=""
MOUNTED=0
trap 'daemon_cleanup "$LOG"' EXIT

# run_one N SCRIPT: runs SCRIPT (a member name of the suite's tarball) through
# dcfs and on the backing file system and prints "<script> <dcfs verdict>
# <backing verdict>", the script named below test-suite/. What a script where
# the two differ left, the traces and the checker's words, stays in $OUT for
# the report below; a script both reject adds the model's first complaint on
# the backing file system to $OUT/reasons.txt; the rest is removed, with the
# directories the runs made.
run_one() {
  ro_n=$1
  ro_rel=${2#*/test-suite/}
  sibylfs_run "$SUITE/$2" "$WORK/w$ro_n" "$OUT/w$ro_n.trace"
  sibylfs_forget_accounts
  sibylfs_check "$OUT/w$ro_n.trace" "$OUT/w$ro_n.check"
  ro_d=$?
  rm -rf "$WORK/w$ro_n"
  # The backing's verdict: this run's own on the backing, else the listed one.
  ro_b=$ro_d
  [ "$NATIVE" = 1 ] || ro_b=$(grep -cxF "$ro_rel" "$OUT/listed")
  if [ "$ro_d" -ne 0 ] && [ "$ro_b" -ne 0 ]; then
    grep -m1 -A1 'unexpected results' "$OUT/w$ro_n.check" | tr '\n' ' ' \
      >>"$OUT/reasons.txt"
    echo >>"$OUT/reasons.txt"
  fi
  if [ "$ro_d" -eq "$ro_b" ] || [ "$ro_b" -ne 0 ]; then
    rm -f "$OUT/w$ro_n.trace" "$OUT/w$ro_n.check"
  fi
  echo "$ro_rel $ro_d $ro_b"
}

main() {
  echo "sibylfs.sh: kernel $(uname -r)"

  SPEC=$(sed -n 's/.*\bdcfs_sibylfs=\([^ ]*\).*/\1/p' /proc/cmdline)
  if ! sibylfs_spec_valid "$SPEC"; then
    fail sibylfs-spec "'$SPEC' (dcfs_sibylfs= on the kernel command line) is \
not a comma-separated list of 'adhoc' and K/N with K below N"
    return
  fi
  echo "sibylfs.sh: scripts: $SPEC"

  sibylfs_install_account_commands

  mkdir -p /cache "$MNT" "$SRC" "$OUT" "$SIBYLFS_TMP" "$SUITE"
  /bin/nfs_backing mount /dev/vdb "$SRC"
  FSTYPE=$(backing_fstype "$SRC")
  echo "sibylfs.sh: $SRC is $FSTYPE"

  # What the model says of the backing with no dcfs is listed, per file
  # system: sibylfs.<fstype>.backing_divergences, the scripts it rejects
  # there. A guest booted with dcfs_sibylfs_native=1 (the sibylfs_*_native
  # targets, whose image holds no dcfs) runs the scripts on the backing alone
  # and passes if the model rejects exactly the listed ones; it runs again
  # only when the kernel or the suite changes. Every other guest runs them
  # through dcfs alone and reads the list.
  NATIVE=$(sed -n 's/.*\bdcfs_sibylfs_native=\([^ ]*\).*/\1/p' /proc/cmdline)
  sibylfs_report listed "/sibylfs/sibylfs.$FSTYPE.backing_divergences" \
    >"$OUT/listed"
  WORK="$SRC/$FSTYPE-work"
  if [ "$NATIVE" != 1 ]; then
    WORK=/mnt/dcfs-work
    start_daemon "$LOG" || { fail mount "daemon did not mount"; return; }
    pass mount
  fi

  tar -tzf /sibylfs/test-suite.tar.gz | sibylfs_scripts "$SPEC" \
    >"$OUT/scripts.txt"
  total=$(wc -l <"$OUT/scripts.txt")
  echo "sibylfs.sh: $total scripts"
  if [ "$total" -eq 0 ]; then
    fail sibylfs-spec "'$SPEC' selects no script of the suite"
    return
  fi
  # The whole suite: busybox's tar here has no -T, and the scripts run are
  # the ones scripts.txt lists.
  tar -xzf /sibylfs/test-suite.tar.gz -C "$SUITE"

  mkdir -p "$WORK"
  : >"$OUT/reasons.txt"

  n=0
  while IFS= read -r script; do
    run_one "$n" "$script"
    n=$((n + 1))
  done <"$OUT/scripts.txt" >"$OUT/verdicts.txt"
  MODE=dcfs
  [ "$NATIVE" != 1 ] || MODE=native
  # What the model objects to on the backing file system, the 2015 model
  # against today's kernel (and the suite's own known failures): the first
  # complaint of each script both reject, counted. Its numbers and names are
  # what differ between scripts, so a line is reduced to its words.
  sed '/^ *$/d; s/[0-9][0-9]*/N/g' "$OUT/reasons.txt" | sort | uniq -c |
    sort -rn | head -n 12 | sed 's/^/sibylfs.sh: rejected on both: /'

  # The checks over the verdicts, and the lists, are sibylfs_report's
  # (guest/sibylfs_report.h): exit status 2 is a run that proves nothing.
  sibylfs_report report "$MODE" "$FSTYPE" "$OUT/verdicts.txt" "$OUT/listed" \
    "/sibylfs/sibylfs.$FSTYPE.expected_divergences"
  report_status=$?
  [ "$report_status" -eq 0 ] || FAILED=1
  [ "$NATIVE" != 1 ] || return
  [ "$report_status" -ne 2 ] || head -n 20 "$SIBYLFS_LOG"

  # Only the dcfs runs go through the mount, in a directory of their own, and
  # the backing runs are in a name dcfs has no row for: dcfs has seen no change
  # it did not make itself.
  no_out_of_band sibylfs-no-out-of-band "$LOG"
}

main "$@"
exit "$FAILED"
