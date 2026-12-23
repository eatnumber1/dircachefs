#!/bin/sh
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
# dcfs's own QEMU boot smoke test (not adapted from fuse-generation-qemu;
# that repo's guest/run-tests.sh is the LKML patch's test suite and tests
# a different daemon).
#
# Checks that dcfs and fhtest are present and runnable and that the vdb
# scratch disk (mkfs'd ext4 by run-qemu.sh) mounts. Run as /tests/boot.sh
# by guest/init when booted with dcfs_test=boot.sh; prints one "TEST ...
# PASS/FAIL" line per check and exits nonzero if any check failed. init
# turns that into the final ALL-TESTS-PASSED / TEST-FAILED verdict.
FAILED=0
. "$(dirname "$0")/lib.sh"
. "$(dirname "$0")/cost_lib.sh"

KVER=$(uname -r)
echo "boot.sh: kernel $KVER"

# The kernel is one of //test/env's, our own build of one kernel.org release
# (third_party/linux/README.md, "QEMU guest kernels"), so `uname -r` is that
# release exactly, "6.18.68" on the default: qemu_test passes the release of
# the kernel the target boots as dcfs_kernel_release= on the command line
# (kernel_release, test/env/kernel.bzl's KERNEL_RELEASES). A kernel of another
# release, or another distribution's, fails here, saying so.
want=$(tr ' ' '\n' </proc/cmdline | sed -n 's/^dcfs_kernel_release=//p')
if [ -n "$want" ] && [ "$KVER" = "$want" ]; then
	pass kernel-release-is-pinned
else
	fail kernel-release-is-pinned "uname -r is '$KVER', want the pinned '$want'"
fi

# Every driver is built in (CONFIG_MODULES is off, the plan's "Built in"): the
# kernel has no module list, and fuse, every test's filesystem, is a
# filesystem of the running kernel.
if [ ! -e /proc/modules ]; then
	pass kernel-has-no-modules
else
	fail kernel-has-no-modules "/proc/modules exists: a kernel with module support"
fi
if grep -qw fuse /proc/filesystems; then
	pass fuse-built-in
else
	fail fuse-built-in "fuse is not in /proc/filesystems"
fi

# CONFIG_NAMESPACES + CONFIG_NET_NS/CONFIG_USER_NS: procfs only exposes a
# namespace's /proc/self/ns/<type> entry when that namespace type is
# actually compiled in.
if [ -e /proc/self/ns/net ] && [ -e /proc/self/ns/user ]; then
	pass stock-kernel-namespaces
else
	fail stock-kernel-namespaces "missing /proc/self/ns/{net,user}"
fi

# CONFIG_CGROUPS: mounting cgroup2 fails outright without it.
mkdir -p /cgroup_test
if mount -t cgroup2 cgroup2 /cgroup_test; then
	pass stock-kernel-cgroups
	umount /cgroup_test
else
	fail stock-kernel-cgroups "mount -t cgroup2 failed"
fi

# busybox is Debian trixie's busybox-static (third_party/debian): the pin is
# 1.37.0, and the banner of Debian's build names its package. `busybox` with
# no arguments prints its own version banner as its first line; a
# host-installed busybox would not be in this guest at all, but a banner of
# another series or another build means the wrong binary.
BBVER=$(busybox | head -n 1)
case "$BBVER" in
"BusyBox v1.37.0 (Debian "*) pass busybox-version ;;
*) fail busybox-version "expected BusyBox v1.37.0 (Debian ...) (trixie's busybox-static; update the series here when the pin changes), got: $BBVER" ;;
esac


if [ -x /bin/dcfs ]; then
	pass dcfs-present
else
	fail dcfs-present "not found or not executable"
fi

# dcfs uses Abseil flags: --help can exit nonzero after printing usage
# (Abseil treats an unrecognized/help flag as a parse error for --help;
# --helpfull is the well-known one), so accept either a zero exit or
# usage-looking output.
OUT=$(/bin/dcfs --help 2>&1)
RC=$?
if [ "$RC" -eq 0 ] || printf '%s' "$OUT" | grep -q -e 'mount.dcfs' -e '[Uu]sage'; then
	pass dcfs-help
else
	fail dcfs-help "rc=$RC: $OUT"
fi

if [ -x /bin/fhtest ]; then
	pass fhtest-present
else
	fail fhtest-present "not found or not executable"
fi

if [ -b /dev/vdb ]; then
	pass vdb-present
else
	fail vdb-present "/dev/vdb missing"
fi

if mount -t ext4 /dev/vdb /src; then
	pass vdb-mount
	# R3: test filesystems resemble a real disk: the checked-in mke2fs.conf
	# gives even a 64 MiB image 4 KiB blocks (mke2fs's own "small" profile
	# would pick 1 KiB). stat -f %s is the filesystem's block size.
	BS=$(stat -f -c %s /src)
	if [ "$BS" = 4096 ]; then
		pass vdb-block-size
	else
		fail vdb-block-size "expected 4096-byte blocks, got $BS"
	fi
	# The cost accounting (guest/cost_lib.sh) sees a write to a virtio disk.
	if out=$(cost_selfcheck /src "$(cat "$(block_sysfs vdb)/dev")"); then
		pass cost-accounting-virtio-disk
	else
		fail cost-accounting-virtio-disk "$out"
	fi
	umount /src
else
	fail vdb-mount "mount failed"
fi

# The same for a SCSI disk behind the virtio-scsi controller (step 5.18): the
# cost accounting would otherwise count the I/O of the systemd test's backing
# disks as nothing.
if [ -b /dev/dcfs-scsi/sda ]; then
	pass sda-present
else
	fail sda-present "/dev/dcfs-scsi/sda missing"
fi
mkdir -p /scsi_src
if mount -t ext4 /dev/dcfs-scsi/sda /scsi_src; then
	if out=$(cost_selfcheck /scsi_src "$(cat "$(block_sysfs /dev/dcfs-scsi/sda)/dev")"); then
		pass cost-accounting-scsi-disk
	else
		fail cost-accounting-scsi-disk "$out"
	fi
	umount /scsi_src
else
	fail sda-mount "mount failed"
fi

# testutil's event waits (lib.sh's start_daemon and the holders' lines): no
# timeout and no polling interval, so each check is run in whichever order
# the waiter and the event happen to come; a hang is the failure.
TESTUTIL=/bin/testutil
mkdir -p /wait_mnt
"$TESTUTIL" waitmount /wait_mnt present &
WAITER=$!
mount -t tmpfs tmpfs /wait_mnt
if wait "$WAITER"; then
	pass waitmount-present
else
	fail waitmount-present "waitmount did not return 0 for a mount made while it waited"
fi
"$TESTUTIL" waitmount /wait_mnt absent &
WAITER=$!
umount /wait_mnt
if wait "$WAITER"; then
	pass waitmount-absent
else
	fail waitmount-absent "waitmount did not return 0 for a mount removed while it waited"
fi
sleep 1000 &
SLEEPER=$!
"$TESTUTIL" waitmount /wait_mnt present "$SLEEPER" &
WAITER=$!
kill "$SLEEPER"
wait "$SLEEPER" 2>/dev/null
wait "$WAITER"
RC=$?
if [ "$RC" -eq 1 ]; then
	pass waitmount-process-exits
else
	fail waitmount-process-exits "rc=$RC, want 1 (the process exited and there was no mount)"
fi
"$TESTUTIL" waitline /tmp/wait-line.out READY &
WAITER=$!
echo READY >/tmp/wait-line.out
if wait "$WAITER"; then
	pass waitline-text
else
	fail waitline-text "waitline did not return 0 for text written while it waited"
fi
sleep 1000 &
SLEEPER=$!
"$TESTUTIL" waitline /tmp/wait-line-never.out STORED "$SLEEPER" &
WAITER=$!
kill "$SLEEPER"
wait "$SLEEPER" 2>/dev/null
wait "$WAITER"
RC=$?
if [ "$RC" -eq 1 ]; then
	pass waitline-process-exits
else
	fail waitline-process-exits "rc=$RC, want 1 (the process exited without the text)"
fi

# waitpath: returns when the path exists (any kind of file), at once if it does,
# and with 1 if the process it watches exits first.
rm -f /tmp/wait-path.out
"$TESTUTIL" waitpath /tmp/wait-path.out &
WAITER=$!
: >/tmp/wait-path.out
if wait "$WAITER"; then
	pass waitpath-created
else
	fail waitpath-created "waitpath did not return 0 for a path created while it waited"
fi
if "$TESTUTIL" waitpath /tmp/wait-path.out; then
	pass waitpath-existing
else
	fail waitpath-existing "waitpath did not return 0 for a path that exists"
fi
mkfifo /tmp/wait-path.fifo
sh -c 'read -r _ </tmp/wait-path.fifo' &
HOLDER=$!
"$TESTUTIL" waitpath /tmp/wait-path-never.out "$HOLDER" &
WAITER=$!
echo go >/tmp/wait-path.fifo
wait "$HOLDER"
wait "$WAITER"
RC=$?
if [ "$RC" -eq 1 ]; then
	pass waitpath-process-exits
else
	fail waitpath-process-exits "rc=$RC, want 1 (the process exited without the path)"
fi

# waitexit (guest/lib.sh wait_exit): returns when the process has exited, and
# not before. The watched process is a non-child that reads a fifo, so it exits
# when the test writes to it.
mkfifo /tmp/wait-exit.fifo
( sh -c 'read -r _ </tmp/wait-exit.fifo' & echo $! >/tmp/wait-exit.pid )
EXITER=$(cat /tmp/wait-exit.pid)
rm -f /tmp/wait-exit.pid
"$TESTUTIL" waitexit "$EXITER" &
WAITER=$!
if kill -0 "$WAITER" 2>/dev/null &&
	! grep -q '^State:[[:space:]]*Z' "/proc/$WAITER/status" 2>/dev/null; then
	pass waitexit-blocks-while-the-process-runs
else
	fail waitexit-blocks-while-the-process-runs "waitexit returned while the process was still waiting to be released"
fi
echo go >/tmp/wait-exit.fifo
if wait "$WAITER"; then
	pass waitexit-returns-when-the-process-exits
else
	fail waitexit-returns-when-the-process-exits "waitexit did not return 0 once the process had exited"
fi
wait_exit "$EXITER"
# A process that is gone already counts, and so does each of several; a word
# that is not a pid is the caller's mistake.
if "$TESTUTIL" waitexit "$EXITER" "$EXITER"; then
	pass waitexit-gone-process
else
	fail waitexit-gone-process "waitexit did not return 0 for a process that had exited"
fi
"$TESTUTIL" waitexit not-a-pid 2>/dev/null
RC=$?
if [ "$RC" -eq 2 ]; then
	pass waitexit-not-a-pid
else
	fail waitexit-not-a-pid "rc=$RC, want 2"
fi

# uptime_ms_of reads /proc/uptime's "SECONDS.CC" as decimal: "0.93" must come
# out as 930, not "0930" (an invalid octal: destroy.sh died with "arithmetic
# syntax error" when the guest was under a second old at its first reading).
for pair in 0.00:0 0.05:50 0.08:80 0.93:930 0.50:500 1.05:1050 9.99:9990 19.95:19950; do
	want=${pair#*:}
	got=$(uptime_ms_of "${pair%:*}")
	if [ "$got" = "$want" ]; then
		pass "uptime-ms-${pair%:*}"
	else
		fail "uptime-ms-${pair%:*}" "got '$got', want $want"
	fi
done

exit "$FAILED"
