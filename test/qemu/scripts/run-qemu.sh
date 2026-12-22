#!/bin/sh
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
# Adapted from fuse-generation-qemu; that repo stays the LKML patch's test
# suite.
#
# Boot the dcfs QEMU guest and report the verdict. --qemu and --qboot are
# mandatory in both modes (step 4.4): the Bazel-built
# //test/env:qemu_system and //test/env:qboot targets, passed as
# $(location ...) by qemu_test.bzl/qemu_cc_test.bzl --
# never a host PATH lookup or a default path. So are the mkfs tools for the
# scratch disks (R3): --mke2fs, --mke2fs-conf (MKE2FS_CONFIG), --mkfs-xfs and
# --mkfs-btrfs, in front of the other flags. The kernel is our own build, with
# every driver built in: --modules <cpio.gz> (step 24.2), an empty archive
# that carries the test's declared kernel needs, is appended to the shared
# initramfs. So is --scripts <cpio.gz>
# (row F1479), the guest scripts of the one test (qemu_test.bzl, scripts_cpio):
# the shared initramfs holds none, and a test's inputs hold its own scripts.
# Two modes:
#
#   run-qemu.sh --unit --qemu <qemu-system-x86_64> --qboot <qboot.rom> \
#       <bzImage> <initramfs.cpio.gz> [disk-spec...]
#       For qemu_cc_test (test/qemu/qemu_cc_test.bzl): boots the guest,
#       which runs /test/run (guest/init's unit-test branch) and prints
#       DCFS-TEST-EXIT=<rc>. Exit 0 iff the last such line says rc=0.
#
#   run-qemu.sh --qemu <qemu-system-x86_64> --qboot <qboot.rom> \
#       <bzImage> <initramfs.cpio.gz> <dcfs_test-basename> [disk-spec...]
#       For qemu_test (test/qemu/qemu_test.bzl): boots the guest, which
#       runs /tests/<dcfs_test-basename> (guest/init's e2e branch) and
#       prints ALL-TESTS-PASSED or TEST-FAILED. Exit 0 iff the former.
#       --cpus <n> (step 26.14): the vCPU count; qemu_test passes it, 1
#       unless the test is a stress or cancellation test.
#       --expect-kernel-failure <dcfs_test-basename> (step 23.7; e2e only,
#       and the name must be the test's own): the one guest whose job is to
#       reproduce a kernel bug (casefold_tune_oops_test). See "A kernel
#       failure" below.
#
#   --ram-disks <fstools.cpio.gz> (step 26.17; e2e only): the disk-specs name
#       disks in the guest's RAM, not image files on the host: no drive is
#       attached (and no filler: a coverage disk becomes /dev/vda), and the
#       specs go to the guest as dcfs_ramdisks=<device>:<fstype>:<bytes>,... on
#       the kernel command line (the sizes read here, once). guest/init makes
#       each disk: a sparse file in a tmpfs, formatted with the mkfs tools in
#       the archive (scripts/mkfstools.py, appended to the initramfs) as the
#       host formats an image, then a loop device over it, named /dev/<device>.
#       For the tests whose subject is the failure semantics of device-mapper
#       and the filesystem, not the host disk's latency; not with --power-cut,
#       --boots (the disks must outlive the guest), --rootfs or --systemd-image,
#       and the disk-specs carry no mkfs options. DCFS_RAM_DISKS=0 in the
#       environment (bazel test --test_env=DCFS_RAM_DISKS=0; 1 is the default,
#       anything else an error) ignores the option: the same test on image
#       files.
#
#   The cost report (step 26.17): the guest prints one COST line
#       (guest/init's cost_report): the CPU time of the processes that run
#       dcfs's code, exact (cpu_us), the I/O of its disks (reads, writes,
#       sectors, flushes) and what dcfs itself caused
#       (dcfs_reads, ...), and COST-DAEMON lines (what the daemon did: its
#       counters and the syscalls it issued to each file). Every count is a
#       report line, never a verdict (docs/rules/style/load-agnostic-tests.md
#       and docs/rules/style/deciding-measures.md; russ, 2026-12-14, on the
#       recommendation that per-request costs stay the gate and the guests'
#       totals be reports: "Your recommendation"): the disk's counts move with
#       what the kernel had cached and written back, the daemon's with the
#       kernel's asynchronous requests. The load-starved mark is diagnostic
#       only.
#
#   Load (step 26.17, F317): the host's CPU pressure (the time some task of the
#       host waited for a CPU, /proc/pressure/cpu, or $DCFS_PRESSURE_FILE: a
#       container's cgroup has its own cpu.pressure) and IO pressure
#       (/proc/pressure/io, or $DCFS_IO_PRESSURE_FILE) between the start of
#       QEMU and its end are asked of $DCFS_PRESSURE_PROBE
#       (test/qemu/pressure_probe.cc). The CPU pressure is printed beside the
#       wall time, and a run that lost 20% or more of its wall time to it is
#       marked "load-starved" in that line and its verdict (a diagnostic, never
#       a failure of its own): a timeout or a slow run there is the host's.
#       A FAIL verdict carries both pressures. A boot 1 of --power-cut that
#       the time limit killed before its marker says "timed out after N s
#       (watchdog), boot 1 of 2" in its verdict and, in the driver's line for
#       the scenario, as the reason.
#       A guest its time limit killed before it printed a test's failure
#       has the verdict HANG-SUSPECTED, not FAIL (and still exit status 1).
#
#   Affinity (step 26.17): DCFS_PIN_NON_SMT=1 pins QEMU to non-SMT cores (one
#       logical CPU per physical core from sysfs thread_siblings_list) to
#       eliminate SMT sibling contention and noise during budget-measuring
#       runs. Off by default (unpinned); DCFS_PIN_NON_SMT=0 or unset leaves QEMU
#       unpinned. Nothing in the repository sets it (no CI job does): a person
#       sets it by hand for a measurement run.
#
#   --power-cut SCENARIO[,SCENARIO...] (step 11.2; e2e only): a real power cut
#       per scenario. Each is two boots over the same disk images: the first
#       (dcfs_cut=kill dcfs_scenario=<s> dcfs_boot=1 on the kernel command
#       line) runs until the guest prints DCFS-POWER-CUT-NOW, and QEMU is
#       killed (SIGKILL) as soon as that line is read; the second (dcfs_boot=2)
#       boots the same images, without formatting them, and gives the verdict.
#       Internally the child runs use --kill-on MARKER, --keep-disks DIR,
#       --log-name NAME and --cmdline WORDS.
#
#   --systemd-image <debian.qcow2> --qemu-img <qemu-img> (step 15.6; e2e only):
#       boots a released Debian cloud image with systemd as PID 1 (guest/init's
#       dcfs_systemd= branch). The image is never written: an overlay qcow2 on
#       top of it, made by qemu-img in the test's directory, is the guest's disk
#       (the next /dev/vd<letter> after the disk-specs), and dcfs_systemd=
#       <that disk>1, its root partition, goes on the kernel command line.
#
#   --boots N (step 15.6; e2e only): N boots of the same guest over the same
#       disk images, one after the other, each a complete run with a verdict of
#       its own (dcfs_boot=<k> dcfs_boots=N on the kernel command line). The
#       systemd guest reboots itself between them (`systemctl reboot`: the
#       microvm's reset ends QEMU under -no-reboot), so the second boot sees
#       what a real reboot leaves: the fstab mounts coming back, the cache on
#       the root disk. Internally the child runs use --keep-disks, --log-name
#       and --cmdline like --power-cut's, and the two options exclude each other.
#
#   --expected-skips=A,B (e2e and unit): the checks the guest may skip ("TEST
#       NAME SKIP (reason)"; qemu_test's expected_skips); none if absent. A run
#       that would pass fails when the names it skipped, over all boots of
#       --boots and --power-cut (the parent compares, a child has --log-name),
#       are not exactly these, or a gtest "[  SKIPPED ]" line is there. Bazel
#       always passes it. The comparison is pressure_probe's --skips, given
#       the arguments of this script.
#
#   --flight-check BIN (unit tests; the flight recorder's channel, S1.1): the
#       guest gets a virtio-serial device whose one virtconsole port (hvc0)
#       writes the file flight.raw in the test's outputs as the bytes arrive,
#       and BIN is called twice: `BIN --qemu-args DIR` prints the QEMU
#       arguments of the device, and `BIN --check DIR`, after QEMU exits,
#       fails the run when the file is not what the guest sent. The device
#       takes one of the microvm's four virtio-mmio slots (see "SCSI disks").
#
# $DCFS_BLOCK_SIZE (the macros' block_size): the virtio-blk disks of the specs
#       (not the fillers between them, nor the root file system) get logical
#       and physical block size of that many bytes, which a guest reads as the
#       disk's direct I/O alignment. QEMU's default is 512, where btrfs
#       (4096-byte sectors) turns direct I/O into buffered I/O.
#
# Each disk-spec is <device>:<fstype>:<size>[:<mkfs options>], e.g.
# vdb:ext4:256M, where <device> is a /dev/vd<letter> name. The optional
# fourth field (ext4 only; step 23.7) is words handed to mke2fs after
# `-t ext4`, e.g. "vdb:ext4:256M:-O casefold -E encoding=utf8" for a
# casefold-capable filesystem (no colons in the options). Disks are attached to QEMU in
# <letter> order (vda, vdb, ...); any skipped letter gets a small
# unformatted filler drive, so the guest kernel enumerates the requested
# disk at exactly /dev/vd<letter>.
#
# A disk-spec whose <device> is sd<letter> (step 5.18) is a SCSI disk: all of
# them sit behind one virtio-scsi controller, which takes one virtio-mmio slot
# however many disks there are. The letter is the LUN ('a' is 0), and the
# guest finds the disk as /dev/dcfs-scsi/sd<letter> (guest/init), not as
# /dev/sd<letter>: the kernel's names follow the order of its asynchronous
# probes. The virtio-blk disks that follow the specs (the Debian root, the
# systemd image, the coverage disk) are lettered after the vd<letter> specs
# alone. The guest needs the virtio_scsi and sd_mod modules
# (test/qemu/modules.bzl adds them for such a spec).
#
# Fast boot (step 5.1b): QEMU's microvm machine, direct kernel boot, no
# PC/ISA legacy devices we don't need (PIT/PIC/option ROMs), virtio-mmio
# disks (microvm has no PCI). Firmware is qboot (QBOOT below): qboot uses
# the kernel's PVH entry point directly when the kernel supports it (see
# the test kernel's CONFIG_PVH=y, which ours has) for an effectively
# firmware-less boot,
# and falls back to the normal Linux/x86 real-mode boot protocol otherwise
# -- so this one firmware choice covers both cases with no detection logic
# needed here. (bios-microvm.bin, this host's other microvm firmware
# option, was tried and does NOT work with -x-option-roms=off: it relies
# on an option ROM for the -kernel/-initrd hand-off, so with option ROMs
# disabled it falls through to its BIOS boot-device probing and reports
# "No bootable device". qboot has no such dependency.)
#
# rtc=on, NOT rtc=off: measured while building this, rtc=off adds
# something like 5 SECONDS to boot, not saves time. Without a CMOS RTC
# device, arch/x86/kernel/rtc.c's boot-time wall-clock read
# (mc146818_get_cmos_time, called from read_persistent_clock64()
# regardless of any Kconfig -- it is not gated by CONFIG_RTC_CLASS or
# CONFIG_RTC_DRV_CMOS) spins reading port 0x70/0x71 and finds nothing
# there, burning several seconds in retry loops (observed twice per boot:
# once from the early wall-clock read, once from the rtc_cmos platform
# driver's own later, separate probe). rtc=on costs nothing (there's no
# guest driver polling it) and skips both stalls entirely.
#
# acpi=off, deliberately, even though it costs nothing to leave QEMU's
# default (acpi=auto, which resolves to on): microvm advertises
# virtio-mmio devices to the guest one of two ways -- an ACPI DSDT
# device (when ACPI is on) or a `virtio_mmio.device=` kernel command-line
# parameter added automatically to the -append string (when ACPI is off;
# this is what CONFIG_VIRTIO_MMIO_CMDLINE_DEVICES parses; the option list in
# third_party/linux/required_options.txt, which the QEMU guest kernels'
# configuration checks hold built in, has it). The first test kernel
# here had no ACPI at all and so never found its disks with acpi=on/auto,
# confirmed experimentally (verified with `info qtree` over the QEMU monitor:
# the virtio-blk-device is correctly attached to a virtio-mmio transport
# either way, but without acpi=off the guest has no way to learn the
# transport's MMIO address and /dev/vd* never appears). Our kernel does
# have ACPI; acpi=off stays because it is what the boot was measured with and
# leaves nothing to enumerate.
set -eu

# Step 4.4: the QEMU binary and qboot ROM are Bazel-built targets
# (//test/env:qemu_system, //test/env:qboot) passed
# in explicitly as --qemu/--qboot by qemu_test.bzl/qemu_cc_test.bzl -- no
# host PATH lookup, no DCFS_QBOOT-style override, no default. See
# test/qemu/README.md.
QEMU_BIN=""
QBOOT=""
# F317: //test/qemu:pressure_probe, which reads the PSI files (usage above),
# named in $DCFS_PRESSURE_PROBE.
PRESSURE_PROBE=${DCFS_PRESSURE_PROBE:?must be set}
# Row F1523: every command this script runs by name is a link to the declared
# busybox, in the directory of the file $DCFS_HOST_TOOLS names (//test/qemu:
# host_tools, its APPLETS file); PATH is that directory alone.
: "${DCFS_HOST_TOOLS:?is required}"
PATH=$(cd "${DCFS_HOST_TOOLS%/*}" && pwd)

# R3 (L5): the scratch disks are formatted by the pinned, Bazel-built mkfs
# tools (//third_party/{e2fsprogs,xfsprogs,btrfs-progs}) passed in explicitly,
# like QEMU: no host mkfs.*, no host /etc/mke2fs.conf (MKE2FS_CONFIG is the
# checked-in //third_party/e2fsprogs:mke2fs.conf).
MKE2FS_BIN="" MKE2FS_CONF="" MKFS_XFS_BIN="" MKFS_BTRFS_BIN=""

UNIT=0
ROOTFS=""
# --systemd-image / --qemu-img (step 15.6): see the usage comment above.
SYSTEMD_IMAGE=""
QEMU_IMG=""
BOOTS=1
# --mem <MiB>: guest RAM, overriding the default below. qemu_test and
# qemu_cc_test always pass it (the per-test allowance, larger for the
# sanitizer builds; see test/qemu/qemu_test.bzl). $DCFS_MEM (e.g. `bazel test
# --test_env=DCFS_MEM=2048`) overrides both, to measure a test's real peak
# with room to spare or to see how a too-small guest fails.
MEM_OVERRIDE=""
# --cpus <n>: the guest's vCPU count (-smp), overriding the default below (1
# for --unit, 2 for an e2e test). qemu_test and tla_trace_test always pass it:
# one vCPU unless the test is a stress or cancellation test (step 26.14:
# test/qemu/qemu_test.bzl `cpus`, README.md "A quiet kernel"). $DCFS_NOISY=1
# raises it to two (README.md, "A noisy run").
CPUS_OVERRIDE=""
# --modules <cpio.gz>: the kernel modules this test declared (step 24.2),
# appended to the initramfs given below (the kernel unpacks concatenated
# archives into one). --scripts <cpio.gz> (row F1479): the guest scripts this
# test runs, appended the same way, in the order the flags came: the
# initramfs holds none, so that a script's change is a change to the inputs of
# the tests that use it. MODULES holds the paths, each after a space.
MODULES=""
# --ram-disks <cpio.gz> (step 26.17): the disk-specs name disks in the guest's
# RAM instead of image files on the host: no drive is attached, the guest makes
# each disk (guest/init) and formats it with the tools in the archive, which is
# appended to the initramfs like the modules'. See the usage above.
RAM_DISKS=""
# --expect-kernel-failure <script>: see the kernel-failure check below.
EXPECT_KERNEL_FAILURE=""
# Step 7.2, coverage (only under `bazel coverage`, which sets COVERAGE_DIR;
# test/qemu/coverage.bzl passes these only then): the LLVM tools and the
# instrumented binaries (--cov-object, repeatable). The guest then writes the
# .profraw files its processes wrote to an extra disk (guest/init,
# dump_profraw), and after the run they become COVERAGE_DIR/<name>.dat
# (cov-lcov.sh), which Bazel's lcov merger picks up. A guest that dies
# (power-cut tests, SIGKILLed daemons) writes no profile: that is not a
# failure, just no coverage from that process.
COV_SCRIPT="" COV_PROFDATA="" COV_LLVM_COV="" COV_OBJECTS="" COV_COLLECT=""
# --power-cut: this script again, twice per scenario (see the usage above),
# over a fresh set of disk images each. The option is removed from the
# arguments the children get; "$@" keeps their order and quoting.
CUT_SCENARIOS=""
export TEST_TMPDIR="${TEST_TMPDIR:-$(mktemp -d)}"
ARGS="$*"
cut_n=$#
cut_i=0
cut_prev=""
while [ "$cut_i" -lt "$cut_n" ]; do
	cut_a=$1
	shift
	cut_i=$((cut_i + 1))
	if [ "$cut_prev" = --power-cut ]; then
		CUT_SCENARIOS=$cut_a
		cut_prev=""
		continue
	fi
	if [ "$cut_prev" = --boots ]; then
		BOOTS=$cut_a
		cut_prev=""
		continue
	fi
	case $cut_a in --expected-skips=*) continue ;; esac
	if [ "$cut_a" = --power-cut ] || [ "$cut_a" = --boots ]; then
		cut_prev=$cut_a
		continue
	fi
	set -- "$@" "$cut_a"
	cut_prev=""
done
case "$BOOTS" in
'' | *[!0-9]* | 0)
	echo "run-qemu.sh: --boots takes a number of boots, 1 or more (got '$BOOTS')" >&2
	exit 1
	;;
esac
case " $* " in
*" --ram-disks "*)
	if [ "$BOOTS" -gt 1 ] || [ -n "$CUT_SCENARIOS" ]; then
		echo "run-qemu.sh: --ram-disks excludes --boots and --power-cut" \
			"(the disks must outlive the guest)" >&2
		exit 1
	fi
	;;
esac
# The guest's time limit: Bazel's TEST_TIMEOUT from the target's `timeout`
# class (test/qemu/guest_limits.bzl; russ, 2026-12-19: "Limit class, sizes
# kept") less a margin, by the one rule of pressure_probe --guest-limit
# (sysrq_dump.h; uml_runner uses it too): 45, 240, 840 and 3540 s. The sysrq
# dump comes 10 s before the guest's end, the kill, then Bazel's. A manual run
# has 3540 s. A boot of several has what is left of that limit
# (run_deadline). An explicit TIMEOUT beats all (the harness's own tests).
TIMEOUT_SECS=$("$PRESSURE_PROBE" --guest-limit "${TEST_TIMEOUT:-}")
# The boots of one test have one limit between them, not a share each (row
# F1500: a share failed a slow boot while the test had time left): the parent
# says when the guests' time ends (Bazel's limit less the teardown's, as for
# one boot below), and each boot takes what is left of it.
run_deadline() {
	case "${TEST_TIMEOUT:-}" in
	'' | *[!0-9]*) unset DCFS_RUN_DEADLINE && return ;;
	esac
	DCFS_RUN_DEADLINE=$(($("$PRESSURE_PROBE" --epoch) + TIMEOUT_SECS))
	export DCFS_RUN_DEADLINE
}
# Whether none of it is left: no boot is started then. An earlier boot used
# the time, so the test is a suspected hang and says so while it still can.
run_out_of_time() {
	[ -n "${DCFS_RUN_DEADLINE:-}" ] &&
		[ $((DCFS_RUN_DEADLINE - $("$PRESSURE_PROBE" --epoch))) -le 0 ]
}
if [ "$BOOTS" -gt 1 ] && [ -n "$CUT_SCENARIOS" ]; then
	echo "run-qemu.sh: --boots and --power-cut exclude each other" >&2
	exit 1
fi
if [ "$BOOTS" -gt 1 ]; then
	# N boots over one set of disk images (see the usage above). Each child
	# is a complete run, so each has the verdict, memory and kernel checks
	# of any boot; the N boots have Bazel's time limit between them.
	boots_dir="${TEST_TMPDIR:-$(mktemp -d)}/boots-disks"
	rm -rf "$boots_dir"
	mkdir -p "$boots_dir"
	run_deadline
	boots_k=1
	while [ "$boots_k" -le "$BOOTS" ]; do
		if run_out_of_time; then
			echo "== RESULT: HANG-SUSPECTED (no time for boot $boots_k of $BOOTS) =="
			exit 1
		fi
		echo "run-qemu.sh: boot $boots_k of $BOOTS"
		if ! "$0" --keep-disks "$boots_dir" --log-name "boot$boots_k.log" \
			--cmdline "dcfs_boot=$boots_k dcfs_boots=$BOOTS" "$@"; then
			boots_verdict=FAIL
			[ ! -e "$boots_dir/hang-suspected" ] || boots_verdict=HANG-SUSPECTED
			echo "run-qemu.sh: boot $boots_k of $BOOTS: $boots_verdict"
			echo "== RESULT: $boots_verdict (boot $boots_k of $BOOTS) =="
			exit 1
		fi
		boots_k=$((boots_k + 1))
	done
	"$PRESSURE_PROBE" --skips "$ARGS" "${TEST_UNDECLARED_OUTPUTS_DIR:-$TEST_TMPDIR}" || {
		echo "== RESULT: FAIL (skipped checks differ from expected_skips) =="
		exit 1
	}
	echo "== RESULT: PASS =="
	exit 0
fi
if [ -n "$CUT_SCENARIOS" ]; then
	cut_dir="${TEST_TMPDIR:-$(mktemp -d)}/cut-disks"
	cut_rc=0
	cut_verdict=HANG-SUSPECTED
	run_deadline
	for cut_s in $(echo "$CUT_SCENARIOS" | tr , ' '); do
		rm -rf "$cut_dir"
		mkdir -p "$cut_dir"
		echo "run-qemu.sh: power cut '$cut_s': boot 1, killed at the cut"
		if run_out_of_time; then
			echo "run-qemu.sh: power cut '$cut_s': HANG-SUSPECTED (no time left)"
			cut_rc=1
		elif "$0" --keep-disks "$cut_dir" --log-name "boot1-$cut_s.log" \
			--kill-on DCFS-POWER-CUT-NOW \
			--cmdline "dcfs_cut=kill dcfs_scenario=$cut_s dcfs_boot=1" "$@"; then
			echo "run-qemu.sh: power cut '$cut_s': boot 2, the checks"
			if run_out_of_time; then
				echo "run-qemu.sh: power cut '$cut_s': HANG-SUSPECTED (no time left)"
				cut_rc=1
			elif "$0" --keep-disks "$cut_dir" --log-name "boot2-$cut_s.log" \
				--cmdline "dcfs_cut=kill dcfs_scenario=$cut_s dcfs_boot=2" "$@"; then
				echo "run-qemu.sh: power cut '$cut_s': PASS"
			elif [ -e "$cut_dir/hang-suspected" ]; then
				echo "run-qemu.sh: power cut '$cut_s': HANG-SUSPECTED (the checks after the cut)"
				cut_rc=1
			else
				echo "run-qemu.sh: power cut '$cut_s': FAIL (the checks after the cut)"
				cut_rc=1
				cut_verdict=FAIL
			fi
		else
			if [ -f "$cut_dir/watchdog" ]; then
				echo "run-qemu.sh: power cut '$cut_s': HANG-SUSPECTED ($(cat "$cut_dir/watchdog"))"
			else
				echo "run-qemu.sh: power cut '$cut_s': FAIL (boot 1 never reached the cut)"
				cut_verdict=FAIL
			fi
			cut_rc=1
		fi
	done
	# FAIL if any scenario failed; HANG-SUSPECTED if limits were all that
	# stopped the ones that did not pass.
	[ "$cut_rc" -ne 0 ] || "$PRESSURE_PROBE" --skips "$ARGS" \
		"${TEST_UNDECLARED_OUTPUTS_DIR:-$TEST_TMPDIR}" ||
		{ cut_rc=1; cut_verdict="FAIL (skipped checks differ from expected_skips)"; }
	if [ "$cut_rc" -eq 0 ]; then
		echo "== RESULT: PASS =="
	else
		echo "== RESULT: $cut_verdict =="
	fi
	exit "$cut_rc"
fi

KILL_ON=""
KEEP_DISKS=""
LOG_NAME=""
EXTRA_APPEND=""
FLIGHT_CHECK=""
while :; do
	case "${1:-}" in
	--unit)
		UNIT=1
		shift
		;;
	--rootfs)
		ROOTFS=$2
		shift 2
		;;
	--systemd-image)
		SYSTEMD_IMAGE=$2
		shift 2
		;;
	--qemu-img)
		QEMU_IMG=$2
		shift 2
		;;
	--mem)
		MEM_OVERRIDE=$2
		shift 2
		;;
	--cpus)
		CPUS_OVERRIDE=$2
		shift 2
		;;
	--modules | --scripts)
		MODULES="$MODULES $2"
		shift 2
		;;
	--ram-disks)
		RAM_DISKS=$2
		shift 2
		;;
	--expect-kernel-failure)
		EXPECT_KERNEL_FAILURE=$2
		shift 2
		;;
	--kill-on)
		KILL_ON=$2
		shift 2
		;;
	--keep-disks)
		KEEP_DISKS=$2
		shift 2
		;;
	--log-name)
		LOG_NAME=$2
		shift 2
		;;
	--flight-check)
		FLIGHT_CHECK=$2
		shift 2
		;;
	--cmdline)
		# Repeatable: words accumulate (a test's own and the power cut's).
		EXTRA_APPEND="${EXTRA_APPEND:+$EXTRA_APPEND }$2"
		shift 2
		;;
	--cov-script)
		COV_SCRIPT=$2
		shift 2
		;;
	--cov-llvm-profdata)
		COV_PROFDATA=$2
		shift 2
		;;
	--cov-llvm-cov)
		COV_LLVM_COV=$2
		shift 2
		;;
	--cov-collect)
		COV_COLLECT=$2
		shift 2
		;;
	--cov-object)
		COV_OBJECTS="$COV_OBJECTS $2"
		shift 2
		;;
	--qemu)
		QEMU_BIN=$2
		shift 2
		;;
	--qboot)
		QBOOT=$2
		shift 2
		;;
	--mke2fs)
		MKE2FS_BIN=$2
		shift 2
		;;
	--mke2fs-conf)
		MKE2FS_CONF=$2 && export MKE2FS_CONFIG=$2
		shift 2
		;;
	--mkfs-xfs)
		MKFS_XFS_BIN=$2
		shift 2
		;;
	--mkfs-btrfs)
		MKFS_BTRFS_BIN=$2
		shift 2
		;;
	*)
		break
		;;
	esac
done

if [ -z "$QEMU_BIN" ] || [ -z "$QBOOT" ]; then
	echo "run-qemu.sh: --qemu <qemu-system-x86_64> and --qboot <qboot.rom> are required" >&2
	echo "(they must be the //test/env targets, not a host lookup)" >&2
	exit 1
fi

if [ -z "$MKE2FS_BIN" ] || [ -z "$MKE2FS_CONF" ] || [ -z "$MKFS_XFS_BIN" ] ||
	[ -z "$MKFS_BTRFS_BIN" ]; then
	echo "run-qemu.sh: --mke2fs, --mke2fs-conf, --mkfs-xfs and --mkfs-btrfs are required" >&2
	echo "(the //test/env wrapper targets, not a host lookup)" >&2
	exit 1
fi

# refuse_host_path SUBJECT PATH HINT: exits if PATH is under /usr, /bin or
# /sbin, the host's tools, where HINT (what SUBJECT should be) names the
# Bazel-built target to pass.
refuse_host_path() {
	case "$2" in
	/usr/* | /bin/* | /sbin/*)
		echo "run-qemu.sh: ERROR: $1 looks like a host path," \
			"not $3" >&2
		exit 1
		;;
	esac
}

for tool in "$MKE2FS_BIN" "$MKE2FS_CONF" "$MKFS_XFS_BIN" "$MKFS_BTRFS_BIN"; do
	refuse_host_path "'$tool'" "$tool" "a Bazel-built //third_party target"
done

KERNEL=$1
INITRD=$2
shift 2
if [ "$UNIT" -eq 0 ]; then
	DCFS_TEST=$1
	shift
fi

# The opt-in is deliberate: it names the guest script, which must be this
# test's own, and it exists only for an e2e test.
if [ -n "$EXPECT_KERNEL_FAILURE" ] &&
	{ [ "$UNIT" -eq 1 ] || [ "$EXPECT_KERNEL_FAILURE" != "$DCFS_TEST" ]; }; then
	echo "run-qemu.sh: --expect-kernel-failure must name this test's guest script" \
		"(an e2e test; got '$EXPECT_KERNEL_FAILURE', test '${DCFS_TEST:-<unit>}')" >&2
	exit 1
fi

export WORKDIR="${TEST_TMPDIR:-$(mktemp -d)}"
export LOG="${TEST_UNDECLARED_OUTPUTS_DIR:-$WORKDIR}/${LOG_NAME:-serial.log}"

# DCFS_RAM_DISKS=0 (bazel test --test_env=DCFS_RAM_DISKS=0; step 26.17): the
# same test on host disks, to compare the two or to see whether a RAM disk hides
# something. Like DCFS_MEM and DCFS_NOISY it is in the test action's key, so a
# result of one kind is never served for the other. Any other value is an
# error, as DCFS_SEED's is.
case "${DCFS_RAM_DISKS:-1}" in
0)
	if [ -n "$RAM_DISKS" ]; then
		echo "run-qemu.sh: DCFS_RAM_DISKS=0: the disks are image files on the host" >&2
		RAM_DISKS=""
	fi
	;;
1) ;;
*)
	echo "run-qemu.sh: DCFS_RAM_DISKS='$DCFS_RAM_DISKS' is not 0 or 1" >&2
	exit 1
	;;
esac

# The disks of --ram-disks are made by guest/init for an e2e guest that runs
# its script itself: not a unit test (/test/disk0 names a virtio disk), and not
# a Debian root or a systemd image (their disks are attached by letter). (Not
# with --boots or --power-cut either, which the check before the options are
# read refuses: their later boots read the disks of the first.)
if [ -n "$RAM_DISKS" ] &&
	{ [ "$UNIT" -eq 1 ] || [ -n "$ROOTFS" ] || [ -n "$SYSTEMD_IMAGE" ]; }; then
	echo "run-qemu.sh: --ram-disks is for an e2e test with neither --rootfs nor --systemd-image" >&2
	exit 1
fi

BASE_INITRD=$INITRD
if [ -n "$MODULES" ] || [ -n "$RAM_DISKS" ]; then
	# shellcheck disable=SC2086 # the archives are paths without spaces
	cat "$INITRD" $MODULES ${RAM_DISKS:+"$RAM_DISKS"} >"$WORKDIR/initramfs-with-modules.cpio.gz"
	INITRD="$WORKDIR/initramfs-with-modules.cpio.gz"
fi

# Record the mkfs tools, and the digest of every file the guest boots from (the
# initramfs as QEMU is handed it: the base, then the archives appended to it),
# for anyone auditing a serial log: two runs of one source commit with other
# bytes here are not the same experiment (nfs_backing_test passed and failed at
# one commit, and the log could not say whether the guests were the same). A
# file that cannot be read is "unavailable", never a digest.
printf 'run-qemu.sh: %s: %s\n' mke2fs "$MKE2FS_BIN" mke2fs.conf "$MKE2FS_CONF" \
	mkfs.xfs "$MKFS_XFS_BIN" mkfs.btrfs "$MKFS_BTRFS_BIN" >>"$LOG"
# shellcheck disable=SC2046,SC2086 # one word for each archive
for artifact in kernel:"$KERNEL" initramfs-base:"$BASE_INITRD" \
	$(printf 'modules:%s ' $MODULES) ram-disks:"$RAM_DISKS" initramfs:"$INITRD"; do
	[ -n "${artifact#*:}" ] || continue
	sum=$(sha256sum <"${artifact#*:}" 2>/dev/null) || sum=unavailable
	echo "run-qemu.sh: sha256 ${artifact%%:*} ${sum%% *} ${artifact#*:}"
done >>"$LOG"

# --- lay out the disks in letter order, one -drive/-device pair per index -
# Every disk is cache=unsafe: QEMU acknowledges the guest's flushes without
# an fdatasync on the host. A raw image's contents are the same either way
# (QEMU keeps no write cache of its own for raw, so a killed QEMU leaves
# every write in the image); only a crash of the host itself would differ,
# and no test crashes the host. Flush counts are the guest's own
# (/proc/diskstats). The host fdatasyncs made a disk-heavy test wait on the
# executor's disk: //dcfs:dir_cache_fs_fault_sites_test was 491 s of guest
# wall for 104 s of host CPU on 2026-12-16, and 36 s for 35 with this.
DISK_OPTS=format=raw,if=none,cache=unsafe
specs_file="$WORKDIR/disk-specs"
scsi_specs_file="$WORKDIR/scsi-disk-specs"
: >"$specs_file"
: >"$scsi_specs_file"
for spec in "$@"; do
	dev=${spec%%:*}
	rest=${spec#*:}
	fstype=${rest%%:*}
	size=${rest#*:}
	opts=
	case "$size" in
	*:*)
		opts=${size#*:}
		size=${size%%:*}
		;;
	esac
	if [ -n "$opts" ] && [ "$fstype" != ext4 ]; then
		echo "run-qemu.sh: mkfs options are only supported for ext4 ('$spec')" >&2
		exit 1
	fi
	# vd<letter> is a virtio-blk disk; sd<letter> is a SCSI disk behind the
	# one virtio-scsi controller (kept apart: they are numbered separately).
	case "$dev" in
	vd[a-z]) kind=$specs_file ;;
	sd[a-z]) kind=$scsi_specs_file ;;
	*)
		echo "run-qemu.sh: '$dev' is not a disk name (vd<letter> or sd<letter>)" >&2
		exit 1
		;;
	esac
	letter=${dev#??}
	index=$(($(printf '%d' "'$letter") - $(printf '%d' "'a")))
	echo "$index:$dev:$fstype:$size:$opts" >>"$kind"
done

# --ram-disks: the specs become one kernel command-line word for guest/init
# (comma-separated <device>:<fstype>:<size>), and no drive is attached for any
# of them, so no filler either and a coverage disk is the first virtio disk.
RAMDISKS_APPEND=""
if [ -n "$RAM_DISKS" ]; then
	if [ -s "$scsi_specs_file" ]; then
		echo "run-qemu.sh: SCSI disks cannot be RAM disks (--ram-disks)" >&2
		exit 1
	fi
	if [ -s "$specs_file" ]; then
		if awk -F: '$5 != "" { bad = 1 } END { exit !bad }' "$specs_file"; then
			echo "run-qemu.sh: mkfs options are not supported for --ram-disks disks" >&2
			exit 1
		fi
		# The sizes go in bytes: this is the one place a size ("320M") is read
		# for them (the guest parses nothing and hands truncate what it gets).
		ram_specs=$(awk -F: '
			{
				n = $4; unit = 1
				if (n ~ /[KMG]$/) {
					u = substr(n, length(n)); n = substr(n, 1, length(n) - 1)
					unit = (u == "K") ? 1024 : (u == "M") ? 1048576 : 1073741824
				}
				if (n !~ /^[0-9]+$/ || n == 0) {
					print "run-qemu.sh: --ram-disks: \"" $4 "\" is not a size (a number with an optional K, M or G)" > "/dev/stderr"
					exit 1
				}
				printf "%s%s:%s:%.0f", sep, $2, $3, n * unit; sep = ","
			}' "$specs_file") || exit 1
		RAMDISKS_APPEND=" dcfs_ramdisks=$ram_specs"
		echo "run-qemu.sh: RAM disks: $ram_specs (bytes; no image on the host)" >>"$LOG"
	fi
	: >"$specs_file"
fi

max_index=-1
if [ -s "$specs_file" ]; then
	max_index=$(cut -d: -f1 "$specs_file" | sort -n | tail -1)
fi

IMGDIR="${KEEP_DISKS:-$WORKDIR}"
mkdir -p "$IMGDIR"

# make_image IMAGE FSTYPE SIZE MKFS-OPTIONS: a sparse file of SIZE, formatted,
# unless --keep-disks keeps an earlier boot's.
make_image() {
	img=$1; fstype=$2; size=$3; opts=$4
	# --keep-disks: the images of an earlier boot are used as they are.
	if [ -n "$KEEP_DISKS" ] && [ -f "$img" ]; then
		echo "run-qemu.sh: keeping $img"
		return
	fi
	truncate -s "$size" "$img"
	case "$fstype" in
	# shellcheck disable=SC2086 # opts is a deliberate list of words
	# Row F4017: each UUID, and ext4's directory hash seed, is derived, not
	# random (pressure_probe --mkfs: seed dcf5 and the device name), so
	# listings and inode numbers repeat from run to run. Only ext4's seed
	# orders a listing (Linux 6.18.68 fs/ext4/hash.c: ext4fs_dirhash); xfs
	# hashes names with no seed (fs/xfs/libxfs/xfs_da_btree.c:
	# xfs_da_hashname) and btrfs lists in creation order (fs/btrfs/inode.c:
	# btrfs_real_readdir, BTRFS_DIR_INDEX_KEY): their UUIDs are pinned too.
	ext4) "$MKE2FS_BIN" $("$PRESSURE_PROBE" --mkfs ext4 "$img" $opts) "$img" ;;
	# shellcheck disable=SC2046 # the probe's words are a list
	btrfs) "$MKFS_BTRFS_BIN" $("$PRESSURE_PROBE" --mkfs btrfs "$img") "$img" ;;
	# The options of the dcfs_xfs_mkfs= word of --cmdline (a comma list,
	# xfs_mkfs_options.bzl): the features xfsprogs 7.0 made by default and
	# 6.13 (trixie) does not.
	xfs) opts=$(echo "$EXTRA_APPEND" | sed -n 's/.*dcfs_xfs_mkfs=\([^ ]*\).*/\1/p')
		: "${opts:?run-qemu.sh: an xfs disk needs --cmdline dcfs_xfs_mkfs=...}"
		# shellcheck disable=SC2046 # the probe's words are a list
		"$MKFS_XFS_BIN" $("$PRESSURE_PROBE" --mkfs xfs "$img" "$opts") "$img" ;;
	*)
		echo "run-qemu.sh: unknown fstype '$fstype'" >&2
		exit 1
		;;
	esac
}

# event_idx stays on (QEMU's default) for every virtio device. Row F1499 had
# it off: a disk of a one-CPU TCG guest sometimes stopped completing I/O,
# because TCG emitted the guest's LOCK ADD (its memory fence) as a plain add
# without CF_PARALLEL. The -smp line below gives every TCG guest a possible
# second CPU (row F1578), which turns CF_PARALLEL on; 800 runs of each of
# fault_power_kill_test_ext4 and cache_fs_regime_test under TCG then had no
# hang. guest/virtio_event_idx_test.cc reads what the guest negotiated;
# run_qemu_disks_test, that no word turns it off.
VBLK=virtio-blk-device drive_args=""
idx=0
while [ "$idx" -le "$max_index" ]; do
	line=$(grep "^$idx:" "$specs_file" || true)
	if [ -n "$line" ]; then
		dev=$(echo "$line" | cut -d: -f2)
		fstype=$(echo "$line" | cut -d: -f3)
		size=$(echo "$line" | cut -d: -f4)
		opts=$(echo "$line" | cut -d: -f5-)
		img="$IMGDIR/$dev.img"
		make_image "$img" "$fstype" "$size" "$opts"
	else
		dev="filler$idx"
		img="$IMGDIR/filler-$idx.img"
		[ -n "$KEEP_DISKS" ] && [ -f "$img" ] || truncate -s 1M "$img"
	fi
	drive_args="$drive_args -drive id=$dev,file=$img,$DISK_OPTS -device $VBLK,drive=$dev${line:+${DCFS_BLOCK_SIZE:+,logical_block_size=$DCFS_BLOCK_SIZE,physical_block_size=$DCFS_BLOCK_SIZE}}"
	idx=$((idx + 1))
done

# --- SCSI disks: one virtio-scsi controller (one virtio-mmio device, whatever
# the number of disks) with a LUN per disk, the letter's ('a' is 0). Only the
# controller takes a virtio-mmio slot: the microvm has four usable, the fifth
# device's interrupt is the RTC's (test/qemu/README.md, "SCSI disks"). ------
if [ -s "$scsi_specs_file" ]; then
	drive_args="$drive_args -device virtio-scsi-device,id=scsi0"
	for lun in $(cut -d: -f1 "$scsi_specs_file" | sort -n); do
		line=$(grep "^$lun:" "$scsi_specs_file")
		dev=$(echo "$line" | cut -d: -f2)
		img="$IMGDIR/$dev.img"
		make_image "$img" "$(echo "$line" | cut -d: -f3)" \
			"$(echo "$line" | cut -d: -f4)" "$(echo "$line" | cut -d: -f5-)"
		drive_args="$drive_args -drive id=$dev,file=$img,$DISK_OPTS -device scsi-hd,drive=$dev,bus=scsi0.0,scsi-id=0,lun=$lun"
	done
fi

# --- optional Debian rootfs disk, always the next letter after the last
# requested disk-spec (so e.g. disks vdb,vdc + a rootfs gives vdd) --------
rootfs_append=""
if [ -n "$ROOTFS" ]; then
	rootfs_index=$((max_index + 1))
	rootfs_letter=$(awk -v i="$rootfs_index" 'BEGIN{printf "%c", 97+i}')
	rootfs_dev="vd$rootfs_letter"
	rootfs_img="$WORKDIR/rootfs.img"
	# Copy rather than attach the source image directly: the guest chroots
	# into and writes through this filesystem, and the source (now a Bazel
	# output, //third_party/debian:rootfs -- see test/qemu/BUILD.bazel's
	# nfs_test) must stay pristine for the next test run. A ~1 GiB copy is
	# cheap next to the rest of this test. Bazel marks its own outputs
	# read-only (0555) on purpose; `cp` preserves that onto $rootfs_img, so
	# it needs an explicit +w or QEMU's -drive (no readonly=on) fails with
	# "Permission denied" opening it.
	cp "$ROOTFS" "$rootfs_img"
	chmod u+w "$rootfs_img"
	drive_args="$drive_args -drive id=$rootfs_dev,file=$rootfs_img,$DISK_OPTS -device $VBLK,drive=$rootfs_dev"
	rootfs_append=" dcfs_rootfs=/dev/$rootfs_dev"
fi

# --- optional systemd image (step 15.6): a released Debian cloud image the
# guest boots with systemd as PID 1. It is never written: the disk is a qcow2
# overlay on top of it, in the image directory (so that --boots keeps it
# across the boots, a reboot's disk), and the image's root partition (the
# first) is named on the kernel command line for guest/init. The letter is the
# next after the last disk-spec and the rootfs, which a test does not have
# both of. ---------------------------------------------------------------------
sysd_append=""
if [ -n "$SYSTEMD_IMAGE" ]; then
	if [ -z "$QEMU_IMG" ] || [ -n "$ROOTFS" ]; then
		echo "run-qemu.sh: --systemd-image needs --qemu-img, and excludes --rootfs" >&2
		exit 1
	fi
	refuse_host_path "'$QEMU_IMG'" "$QEMU_IMG" \
		"the Bazel-built //test/env:qemu_img target"
	sysd_index=$((max_index + 1))
	sysd_letter=$(awk -v i="$sysd_index" 'BEGIN{printf "%c", 97+i}')
	sysd_overlay="$IMGDIR/systemd.qcow2"
	if [ -n "$KEEP_DISKS" ] && [ -f "$sysd_overlay" ]; then
		echo "run-qemu.sh: keeping $sysd_overlay"
	else
		# The backing file is named by an absolute path: the overlay is read
		# from wherever QEMU runs.
		sysd_image_abs=$(cd "$(dirname "$SYSTEMD_IMAGE")" && pwd)/$(basename "$SYSTEMD_IMAGE")
		"$QEMU_IMG" create -q -f qcow2 -b "$sysd_image_abs" -F qcow2 "$sysd_overlay" ||
			{
				echo "run-qemu.sh: qemu-img could not make an overlay on $SYSTEMD_IMAGE" >&2
				exit 1
			}
	fi
	drive_args="$drive_args -drive id=sysd,file=$sysd_overlay,format=qcow2,if=none -device $VBLK,drive=sysd"
	sysd_append=" dcfs_systemd=/dev/vd${sysd_letter}1"
	echo "run-qemu.sh: systemd image: $SYSTEMD_IMAGE (overlay $sysd_overlay)" >>"$LOG"
fi

# --- optional coverage disk (step 7.2): the next letter after the last disk
# and the rootfs; a raw file the guest writes a tar of its profiles to
# (guest/init, dump_profraw: the serial console moves about 8 KB/s, too slow
# for profiles of a few MB) -------------------------------------------------
COVDISK_IMG=""
cov_append=""
if [ -n "${COVERAGE_DIR:-}" ] && [ -n "$COV_OBJECTS" ] &&
	[ -n "$COV_PROFDATA" ] && [ -n "$COV_LLVM_COV" ] && [ -n "$COV_SCRIPT" ] &&
	[ -n "$COV_COLLECT" ]; then
	cov_index=$((max_index + 1))
	if [ -n "$ROOTFS" ] || [ -n "$SYSTEMD_IMAGE" ]; then
		cov_index=$((cov_index + 1))
	fi
	cov_letter=$(awk -v i="$cov_index" 'BEGIN{printf "%c", 97+i}')
	COVDISK_IMG="$WORKDIR/coverage.img"
	truncate -s 256M "$COVDISK_IMG"
	drive_args="$drive_args -drive id=covdisk,file=$COVDISK_IMG,$DISK_OPTS -device $VBLK,drive=covdisk"
	cov_append=" dcfs_cov=/dev/vd$cov_letter"
fi

# --- boot ------------------------------------------------------------
# KVM only when /dev/kvm is usable by this user; otherwise plain TCG
# (2-12x slower, see the timeouts below).
# DCFS_FORCE_TCG=1 (e.g. bazel test --test_env=DCFS_FORCE_TCG=1) forces TCG
# even where /dev/kvm is usable, to test the fallback.
# DCFS_KVM_DEVICE names the device instead of /dev/kvm, so run-qemu.sh's own
# test, in a guest with no KVM, runs both accelerators' timeouts.
if [ -w "${DCFS_KVM_DEVICE:-/dev/kvm}" ] && [ -z "${DCFS_FORCE_TCG:-}" ]; then
	ACCEL=kvm
	CPU=host
	# KVM guests get the TSC and LAPIC timer frequencies from kvmclock/CPUID
	# and need no legacy timer hardware.
	LEGACY_TIMERS=off
else
	echo "run-qemu.sh: using tcg (no usable /dev/kvm, or DCFS_FORCE_TCG set)" | tee -a "$LOG"
	ACCEL=tcg
	CPU=max
	# Step 5.1: under TCG the guest has no kvmclock/CPUID frequency
	# information, so with pit=off,pic=off (the KVM setting) it can find no
	# reference to calibrate the TSC against ("tsc: Unable to calibrate
	# against PIT / No reference (HPET/PMTIMER) available"), then waits
	# forever for a timer tick that never comes while it calibrates the
	# LAPIC timer: the console goes silent right after "Marking TSC
	# unstable" and the VM spins at 100% CPU until the timeout (measured:
	# boot_test never finishes in 900 s). pit=on AND pic=on gives it the
	# 8254 and 8259 it expects; pit=on alone is not enough (the PIT's IRQ0
	# is wired through the PIC), nor is pic=on alone (kernel panic, "IO-APIC
	# + timer doesn't work"). Boot then takes about 5 s instead of never.
	LEGACY_TIMERS=on
fi

[ -z "${DCFS_RUN_DEADLINE:-}" ] ||
	TIMEOUT_SECS=$((DCFS_RUN_DEADLINE - $("$PRESSURE_PROBE" --epoch)))
[ "$TIMEOUT_SECS" -gt 0 ] || TIMEOUT_SECS=1 # timeout(1) takes 0 for no limit
TIMEOUT_SECS="${TIMEOUT:-$TIMEOUT_SECS}"
echo "run-qemu.sh: guest timeout $TIMEOUT_SECS s (TEST_TIMEOUT ${TEST_TIMEOUT:-unset}, TIMEOUT ${TIMEOUT:-unset})"

# Defaults, the smallest class's allowance (step 6.2: measured peak
# MemTotal-MemAvailable of 35 MiB for the unit tests and 102 MiB for the
# lightest e2e tests, plain build; see test/qemu/README.md "Guest memory").
if [ "$UNIT" -eq 1 ]; then
	MEM="${DCFS_MEM:-${MEM_OVERRIDE:-192}}"
	SMP=1
else
	MEM="${DCFS_MEM:-${MEM_OVERRIDE:-256}}"
	SMP=2
fi
# DCFS_FORCE_CPUS=<n> (bazel coverage --test_env): experiments, step 26.14c.
SMP="${DCFS_FORCE_CPUS:-${CPUS_OVERRIDE:-$SMP}}"
# DCFS_NOISY=1 (bazel test --test_env=DCFS_NOISY=1; step 26.14e): the noisy run,
# the one knob that puts back what the quiet kernel (26.14) took away. It is
# the kernel command-line word dcfs_noisy=1, which guest/init reads to leave
# the quiet-kernel sysctls at the kernel's defaults, and at least two vCPUs for
# every guest (a guest that already has more keeps them; DCFS_FORCE_CPUS still
# wins). Bazel puts --test_env in the test action's key, so a result of one
# mode is never served for the other. Unset or 0: the quiet default.

# NOISY_APPEND starts with the words of a Bazel test shard (qemu_cc_test
# shard_count) and --test_filter (refused for a script guest): the probe prints
# GTEST_* variables, which the kernel hands to init and so to the guest's gtest.
NOISY_APPEND=$("$PRESSURE_PROBE" --shard "unit=$UNIT")
# DCFS_SEED=<n> (bazel test --test_env=DCFS_SEED=n): the seed of a seeded guest
# test (the mixed sample of guest/fault_ace.sh), as dcfs_seed=<n> on the kernel
# command line; unset, the test uses the seed its target names. The scheduled
# noisy job passes the run number, so each week draws a new sample.
case "${DCFS_SEED:-}" in
'') ;;
*[!0-9]*)
	echo "run-qemu.sh: DCFS_SEED='$DCFS_SEED' is not a number" >&2
	exit 1 ;;
*) NOISY_APPEND="$NOISY_APPEND dcfs_seed=$DCFS_SEED" ;;
esac
if [ "${DCFS_NOISY:-0}" = 1 ]; then
	NOISY_APPEND="$NOISY_APPEND dcfs_noisy=1"
	if [ -z "${DCFS_FORCE_CPUS:-}" ] && [ "$SMP" -lt 2 ]; then
		SMP=2
	fi
fi
# DCFS_WALFRAMES=1 (bazel test --test_env=DCFS_WALFRAMES=1): the kernel
# command-line word dcfs_walframes=1, which fd_start of
# guest/fault_dcfs_lib.sh reads
# to print the WAL's frame count and size. Off by default;
# why the gate is there, in that fd_start comment
# (test/qemu/guest/fault_dcfs_lib.sh:fd_start).
[ "${DCFS_WALFRAMES:-0}" = 1 ] && NOISY_APPEND="$NOISY_APPEND dcfs_walframes=1"

# The flight recorder's channel (docs/plan/notes/kernel-tracing-2026-10-31.md,
# S1.1): with --flight-check the check binary prints the QEMU arguments of a
# virtio-serial device whose virtconsole port (hvc0) writes to a file in the
# test's outputs as the bytes arrive, so the file survives QEMU's end however
# it comes, and checks that file after QEMU is gone. All of its logic is C++
# (test/qemu/flight_channel_check.cc); the device takes one virtio-mmio slot.
[ -z "$FLIGHT_CHECK" ] || drive_args="$drive_args $("$FLIGHT_CHECK" --qemu-args "$LOG")"
# The flight recorder's host-side check, run after QEMU is gone (a clean end or
# our kill): the file the channel's chardev wrote must be what the guest sent.
flight_check() {
	[ -z "$FLIGHT_CHECK" ] || "$FLIGHT_CHECK" --check "$LOG" >>"$LOG" 2>&1
}

append="console=ttyS0 reboot=t panic=-1 loglevel=3 printk.time=1 rdinit=/init dcfs_accel=$ACCEL"
if [ "$UNIT" -eq 0 ]; then
	append="$append dcfs_test=$DCFS_TEST"
fi
append=$("$PRESSURE_PROBE" --boot-line "$append$rootfs_append$sysd_append$RAMDISKS_APPEND${EXTRA_APPEND:+ $EXTRA_APPEND}$NOISY_APPEND$cov_append")
COVERAGE=0
if [ -n "$COVDISK_IMG" ]; then
	COVERAGE=1
fi

# Record exactly which binaries this run used, for anyone auditing a
# serial log (and for the harness check below): a Bazel-fetched path is
# a debian_tool wrapper under a Bazel output directory,
# never "/usr/...".
echo "run-qemu.sh: qemu binary: $QEMU_BIN ($("$QEMU_BIN" --version 2>&1 | head -1))" >>"$LOG"
echo "run-qemu.sh: qboot rom: $QBOOT" >>"$LOG"
refuse_host_path "qemu binary '$QEMU_BIN'" "$QEMU_BIN" "a Bazel-built target"
refuse_host_path "qboot rom '$QBOOT'" "$QBOOT" \
	"the Bazel-built //test/env:qboot target"

# What a kernel failure looks like on the console (see the verdict below, which
# also reads the kernel log's lines from the end of the serial log), and the
# other lines that fail a boot whatever else it did; the boot of a power cut
# that is killed at its marker (below) is held to the same ones.
export KERNEL_FAIL_RE='^KERNEL-OOPS:|(^|[] ])(BUG:|Oops[: ]|kernel[[:space:]]BUG[[:space:]]at|WARNING:[[:space:]](CPU:|([^[:space:]]+:[0-9]+[[:space:]])?at[[:space:]][^,]+,[[:space:]]CPU#[0-9]+:[[:space:]])|Call[[:space:]]Trace:|Kernel[[:space:]]panic)'
OOM_RE='^MEM-OOM:|System is deadlocked on memory|Out of memory and no killable'
# The shell's children's CPU time before QEMU starts (host mkfs and the like)
# and after it ends: the time line below reports the difference (`times` is run
# in this shell and not in a command substitution, whose subshell has no
# children yet).
# Step 26.17: the host's load: the time a task of the host waited for a CPU
# (the guest's steal time, which a guest killed by the time limit has no line
# for). A host without pressure stall information has no file, and no flag.
# result TEXT: the verdict line, with the host's pressure (--verdict says how).
result() {
	echo "== RESULT: $("$PRESSURE_PROBE" --verdict "$WORKDIR/pressure" "$1") =="
}
# failed: the verdict of a run that did not pass, and the exit. A guest its
# time limit killed before it printed a test's failure (a line of a check of
# guest/lib.sh or of gtest, or the exit line) is HANG-SUSPECTED and not FAIL:
# the limit guards against a hang and tests no correctness. The driver of
# several boots reads the file in the kept disks' directory.
# gtest's line begins with a colour sequence (ESC [ ... m) on a console.
TEST_FAILURE_RE="^(DCFS-TEST-EXIT=|TEST-FAILED|TEST .* FAIL|($(printf '\033')\[[0-9;]*m)?\[  FAILED  \])"
# passed TEXT: the verdict of a run that passed, unless its skips differ.
passed() {
	"$PRESSURE_PROBE" --skips "$ARGS" "$LOG" || {
		result "FAIL (skipped checks differ from expected_skips; see $LOG)"
		exit 1
	}
	result "$1"
	exit 0
}
failed() {
	if [ -e "$WORKDIR/timed-out" ] &&
		! grep -q -a -E "$TEST_FAILURE_RE" "$LOG"; then
		echo "run-qemu.sh: the guest passed its time limit, $TIMEOUT_SECS s" >&2
		[ -z "$KEEP_DISKS" ] || : >"$KEEP_DISKS/hang-suspected"
		result "HANG-SUSPECTED (guest limit $TIMEOUT_SECS s; see $LOG)"
	else
		result "FAIL (see $LOG)"
	fi
	exit "$("$PRESSURE_PROBE" --failed-status "$WORKDIR/pressure" <"$LOG")"
}
# load_report: sets LOAD_NOTE (for the time line) and LOAD_TAG (for the verdict).
load_report() {
	eval "$("$PRESSURE_PROBE" --end "$WORKDIR/pressure" "$start" "$end" "$LOG")"
}
"$PRESSURE_PROBE" --begin "$WORKDIR/pressure"
# Step 26.17: pin QEMU to non-SMT cores (one logical CPU per physical core from
# /sys/devices/system/cpu/cpu*/topology/thread_siblings_list, e.g. 0,2,4,6) to
# eliminate SMT sibling contention / noise. Off by default; a person sets
# DCFS_PIN_NON_SMT=1 by hand for a budget-measuring run (no CI job does).
QEMU_TASKSET=$("$PRESSURE_PROBE" --taskset "${DCFS_CPU_SYSFS:-/sys/devices/system/cpu}" "$LOG")
times >"$WORKDIR/times-start"
start=$("$PRESSURE_PROBE" --now)
echo "run-qemu.sh: qemu start $start" >>"$LOG"
# QEMU_WRAP, in kill mode, is a script that records its own pid and execs
# QEMU, so that the pid is QEMU's; QEMU_TIMEOUT is `timeout N` in the normal
# boot and nothing in kill mode, where a watchdog of our own kills QEMU at the
# time limit and says so (`timeout` would hide who killed QEMU in its own exit
# status).
# -chardev socket,fd=3 -mon: the HMP monitor pressure_probe --sysrq-at gives
# QEMU as its descriptor 3, for QEMU's view of a hang (qemu_monitor.h); quiet
# until asked.

# -smp under TCG names one possible CPU more than the guest has (row F1578).
# QEMU 10.0.13 bug: with CF_PARALLEL off, a LOCK-prefixed x86 read-modify-write
# (Linux's smp_mb, virtio_ring.c's fence) is emitted by do_nonatomic_op
# (tcg/tcg-op-ldst.c) without the full barrier it implies, though explicit
# barriers are kept (c914d46d0a "Do not elide memory barriers for !CF_PARALLEL
# in system mode"). A vCPU gets CF_PARALLEL only if max_cpus > 1
# (accel/tcg/tcg-accel-ops-mttcg.c): maxcpus above 1 guards against the bug, it
# does not fix it. The guest keeps its CPUs.
qemu_cmd() {
	# shellcheck disable=SC2086 # drive_args is a deliberately unquoted list of flags, the others a word or nothing
	$QEMU_TIMEOUT $QEMU_WRAP $QEMU_TASKSET "$QEMU_BIN" \
		-M microvm,x-option-roms=off,pit=$LEGACY_TIMERS,pic=$LEGACY_TIMERS,rtc=on,isa-serial=on,acpi=off \
		-bios "$QBOOT" -nodefaults -no-user-config -nographic -name guest,debug-threads=on \
		-chardev stdio,id=con,mux=on,signal=off -serial chardev:con \
		-chardev socket,id=mon,fd=3 -mon chardev=mon -no-reboot \
		-accel "$ACCEL" -cpu "$CPU" -m "$MEM" \
		-smp "$SMP$([ $ACCEL = tcg ] && echo ,maxcpus=$((SMP+1)))" \
		-kernel "$KERNEL" -initrd "$INITRD" \
		-append "$append" \
		$drive_args
}
# A normal boot with more than 20 s runs under `pressure_probe --sysrq-at`: 10 s
# before the kill it records the time limit as passed (the file
# $WORKDIR/timed-out, which cuts the log there: sysrq_dump.h) and has the guest
# kernel dump its tasks. A boot with 20 s or less has none of it. WORKDIR and
# LOG are exported for it: it takes no path, so none can be split by a space.
# A boot with the dump is killed by --sysrq-at after the dump, not by a
# `timeout` (a timer would cut the dump on a slow host): the wrapper says which.
QEMU_TIMEOUT=$("$PRESSURE_PROBE" --limit-wrapper "$TIMEOUT_SECS")
QEMU_WRAP="$PRESSURE_PROBE --sysrq-at $TIMEOUT_SECS"
if [ -n "$KILL_ON" ]; then
	# A real power cut (--power-cut): the guest prints the marker when it
	# has put the disks in the state to cut at, and QEMU is killed (SIGKILL:
	# no flush, no shutdown) as soon as the line is read. What the guest had
	# completed to the disks stays in the images; its page cache is gone.
	QEMU_WRAP="$WORKDIR/exec-qemu.sh"
	PIDFILE="$WORKDIR/qemu.pid"
	export PIDFILE
	printf '#!%s/sh\necho $$ >"$PIDFILE"\n' "$PATH" >"$QEMU_WRAP"
	printf 'exec %s --sysrq-at 0 "$@"\n' "$PRESSURE_PROBE" >>"$QEMU_WRAP"
	chmod +x "$QEMU_WRAP"
	QEMU_TIMEOUT=""
	fifo="$WORKDIR/serial-$$.fifo"
	rm -f "$fifo" "$WORKDIR/timed-out" "$PIDFILE"
	mkfifo "$fifo"
	qemu_cmd >"$fifo" 2>&1 &
	qemu_job=$!
	(
		sleep "$TIMEOUT_SECS" &
		wd_sleep=$!
		# Killed when the boot is over: take the sleep with it.
		trap 'kill "$wd_sleep" 2>/dev/null; exit 0' TERM
		wait "$wd_sleep"
		: >"$WORKDIR/timed-out"
		kill -KILL "$(cat "$PIDFILE")" 2>/dev/null || true
	) &
	watchdog=$!
	killed=0
	cut_ok=0
	cr=$(printf '\r')
	while IFS= read -r line; do
		printf '%s\n' "$line"
		printf '%s\n' "$line" >>"$LOG"
		# The marker is a line of its own, as the guest prints it (the console
		# adds a carriage return), not the same words inside another line.
		# Once it has been read the loop goes on to the end of the output (the
		# fifo must stay open for the job: the shell tells of a killed child on
		# its stderr, and a closed fifo would kill the job with SIGPIPE, 141,
		# instead of letting it end with the status of our SIGKILL).
		if [ "$killed" -eq 0 ] && [ "${line%"$cr"}" = "$KILL_ON" ]; then
			killed=1
			# At once: a QEMU that has gone by itself is not there to kill,
			# and the cut is only ours if the kill finds it.
			if kill -KILL "$(cat "$PIDFILE")" 2>/dev/null; then
				cut_ok=1
			fi
		fi
	done <"$fifo"
	qemu_status=0
	wait "$qemu_job" 2>/dev/null || qemu_status=$?
	kill "$watchdog" 2>/dev/null || true
	wait "$watchdog" 2>/dev/null || true
	rm -f "$fifo"
	end=$("$PRESSURE_PROBE" --now)
	echo "run-qemu.sh: qemu end $end" >>"$LOG"
	load_report
	if [ "$killed" -eq 1 ]; then
		# Boot 1 has no verdict of its own: held to the failures of any boot
		# (a check that failed before the cut, the kernel's, dcfs's checking
		# build's, memory), and QEMU must have been running at the cut and
		# died of our SIGKILL, not of the time limit or by itself.
		if grep -a -q "^TEST .* FAIL" "$LOG"; then
			echo "run-qemu.sh: a check failed before the cut; the first:" >&2
			grep -a -m 1 "^TEST .* FAIL" "$LOG" >&2
			result "FAIL (a check failed before the cut; see $LOG)"
			exit 1
		fi
		if grep -a -q -E "$KERNEL_FAIL_RE" "$LOG"; then
			echo "run-qemu.sh: the guest kernel logged a failure before the cut; the first:" >&2
			grep -a -m 1 -E "$KERNEL_FAIL_RE" "$LOG" >&2
			result "FAIL (kernel failure before the cut; see $LOG)"
			exit 1
		fi
		if grep -q -a "^DCFS-INVARIANT-VIOLATION " "$LOG"; then
			echo "run-qemu.sh: dcfs found an invariant violated before the cut; the first:" >&2
			grep -a -m 1 "^DCFS-INVARIANT-VIOLATION " "$LOG" >&2
			result "FAIL (dcfs invariant violated before the cut; see $LOG)"
			exit 1
		fi
		if grep -q -a -E "$OOM_RE" "$LOG"; then
			echo "run-qemu.sh: the guest ran out of memory before the cut" >&2
			result "FAIL (guest out of memory before the cut; see $LOG)"
			exit 1
		fi
		if [ -e "$WORKDIR/timed-out" ]; then
			echo "run-qemu.sh: the time limit ($TIMEOUT_SECS s) fired before the cut was read" >&2
			WATCHDOG_NOTE="guest limit $TIMEOUT_SECS s, before the cut was read"
			[ -z "$KEEP_DISKS" ] || echo "$WATCHDOG_NOTE" >"$KEEP_DISKS/watchdog"
			result "HANG-SUSPECTED ($WATCHDOG_NOTE; see $LOG)"
			exit 1
		fi
		if [ "$cut_ok" -ne 1 ]; then
			echo "run-qemu.sh: QEMU had ended on its own when its marker was read, so it was not cut" >&2
			result "FAIL (QEMU was not killed at the cut; see $LOG)"
			exit 1
		fi
		if [ "$qemu_status" -ne 137 ]; then
			echo "run-qemu.sh: QEMU's status was $qemu_status, not 137 (our SIGKILL)" >&2
			result "FAIL (QEMU did not die of our kill; see $LOG)"
			exit 1
		fi
		flight_check || { result "FAIL (flight check; see $LOG)"; exit 1; }
		echo "run-qemu.sh: QEMU killed at '$KILL_ON'"
		passed "PASS (killed at the cut)"
	fi
	if [ -e "$WORKDIR/timed-out" ] && ! grep -q -a -E "$TEST_FAILURE_RE" "$LOG"; then
		# F317: the watchdog killed the boot before the marker; the verdict
		# says so, with the boot (of the power cut's two) it was.
		WATCHDOG_NOTE="timed out after $TIMEOUT_SECS s (watchdog), boot 1 of 2"
		echo "run-qemu.sh: the guest was killed by the time limit" \
			"before printing '$KILL_ON'" >&2
		[ -z "$KEEP_DISKS" ] || echo "$WATCHDOG_NOTE" >"$KEEP_DISKS/watchdog"
		result "HANG-SUSPECTED ($WATCHDOG_NOTE; see $LOG)"
		exit 1
	fi
	echo "run-qemu.sh: the guest never printed '$KILL_ON'" >&2
	result "FAIL (see $LOG)"
	exit 1
fi
# A NUL byte of the guest's output becomes a ? in the log: busybox's grep ends
# a line at a NUL, so a ^ would match after it, where GNU grep -a keeps the
# NUL in its line (row F1523).
rm -f "$WORKDIR/timed-out"
{
	# 124 is GNU `timeout`'s own status for a command it killed at the
	# limit; 143 (SIGTERM) is what a `timeout` that execs the command
	# leaves (busybox's), and what a --config=remote run of this showed.
	qemu_cmd 2>&1 || case $? in 124 | 143) : >>"$WORKDIR/timed-out" ;; esac
} | tr '\0' '?' | tee -a "$LOG" || true
end=$("$PRESSURE_PROBE" --now)
times >"$WORKDIR/times-end"
echo "run-qemu.sh: qemu end $end" >>"$LOG"
load_report

# Step 7.2: the profiles the guest wrote to the coverage disk (a tar, see
# guest/init's dump_profraw) become this test's lcov file in COVERAGE_DIR.
if [ "$COVERAGE" -eq 1 ]; then
	# A profile the guest could not write (its root tmpfs full) fails the run.
	lost=$(grep -am1 "LLVM Profile Error" "$LOG") && { echo "run-qemu.sh: ERROR:" \
		"${TEST_TARGET:-this run} lost a coverage profile: $lost" >&2; exit 1; }
	# DCFS_KEEP_PROFRAW=1 (bazel coverage --test_env=DCFS_KEEP_PROFRAW=1):
	# the raw profiles and the merged one are kept as undeclared outputs, for
	# looking at counters with llvm-profdata/llvm-cov (step 26.14c). The
	# test's own lcov is kept beside the serial log for inspection.
	# shellcheck disable=SC2086 # COV_OBJECTS is a list of paths
	"$COV_COLLECT" --disk "$COVDISK_IMG" --script "$COV_SCRIPT" \
		--llvm-profdata "$COV_PROFDATA" --llvm-cov "$COV_LLVM_COV" \
		--coverage-dir "$COVERAGE_DIR" \
		--name "qemu-${TEST_TARGET:-test}${LOG_NAME:+-${LOG_NAME%.log}}" \
		--lcov-copy "${TEST_UNDECLARED_OUTPUTS_DIR:-$WORKDIR}" $COV_OBJECTS || {
		echo "run-qemu.sh: ERROR: the profiles could not be turned into lcov; the test fails rather than report less coverage" >&2
		exit 1
	}
fi

echo
# Step 26.17: the run's wall time (QEMU's start to its end) beside the CPU the
# host spent on it (the shell's children between those two moments: QEMU, and
# the vCPU threads in it; not the mkfs before it or the profile tools after), so
# that a slow run can be told from a starved one by the gap, and a test's time
# can be compared across harness changes by what it cost. `times` prints the
# shell's own user and system time, then its children's, as XmY.ZZZs.
echo "run-qemu.sh: time: guest wall $(awk "BEGIN{printf \"%.1f\", $end-$start}") s, host CPU $(awk '
	function secs(t) { split(t, p, "m"); return p[1] * 60 + p[2] }
	FNR == 2 { u = secs($1); s = secs($2); if (FILENAME == ARGV[1]) { u0 = u; s0 = s } else { u -= u0; s -= s0; printf "%.1f s (user %.1f, system %.1f)", u + s, u, s } }' "$WORKDIR/times-start" "$WORKDIR/times-end"), $LOAD_NOTE"
# The guest's COST line: CPU time is context, I/O budgets remain held.
# docs/rules/style/load-agnostic-tests.md and
# docs/rules/style/deciding-measures.md forbid a
# CPU-time verdict, regardless of the pressure diagnostic.
COST_LINE=$(grep -a '^COST ' "$LOG" | tail -n 1 | tr -d '\r')
# The daemon's own counts (guest/cost_lib.sh, cost_report): lines of
# "COST-DAEMON key=value...", one for the checked daemon's counters and one for
# the VFS meter's per-file rows; of each kind the last, as the COST line is (a
# second cost_report run prints them again).
COST_DAEMON_LINES=$(grep -a '^COST-DAEMON\( \|$\)' "$LOG" | tr -d '\r' | awk '
	{ kind = "other" }
	/ daemon_vfs_/ { kind = "vfs" }
	/ daemon_steps=/ { kind = "counters" }
	{ last[kind] = $0 }
	END { for (kind in last) print last[kind] }')
COST_FAIL=""
COST_VERDICT=""
{
	printf '%s\n' "$COST_LINE"
	printf '%s\n' "$COST_DAEMON_LINES"
} | awk '{ for (i = 2; i <= NF; i++) { split($i, kv, "="); print kv[1], kv[2] } }' >"$WORKDIR/cost-counts"
cost_count() { awk -v k="$1" '$1 == k { found = 1; print $2 } END { if (!found) print "?" }' "$WORKDIR/cost-counts"; }
cost_secs() { awk "BEGIN{printf \"%.3f\", $1/1000000}"; }

if [ -n "$COST_LINE" ] && [ "$(cost_count cpu_us)" != "?" ]; then
	echo "run-qemu.sh: cost: dcfs CPU $(cost_secs "$(cost_count cpu_us)") s (reported, not held)"
fi
# The reports of what the test cost, read by no verdict: the disks' counts
# and the daemon's own.
if [ "$(cost_count reads)" != "?" ]; then
	echo "run-qemu.sh: cost: disk I/O (reported, not held) $(cost_count reads) reads, $(cost_count writes) writes, $(cost_count sectors_read) sectors read, $(cost_count sectors_written) sectors written, $(cost_count flushes) flushes; dcfs caused $(cost_count dcfs_reads) reads ($(cost_count dcfs_read_bytes) bytes), $(cost_count dcfs_writes) writes ($(cost_count dcfs_write_bytes) bytes)"
fi
if [ "$(cost_count daemon_steps)" != "?" ]; then
	echo "run-qemu.sh: cost: daemon (reported, not held) $(cost_count daemon_steps) SQLite steps, $(cost_count daemon_transactions) transactions ($(cost_count daemon_durable_transactions) durable), $(cost_count daemon_backing_calls) backing calls"
fi
# A report that measured nothing is a failure of the measurement, not a count
# (the budgets' "no I/O counted" check, without a budget): the disks' counts
# printed ? for a disk the test names. (The daemon's counters are checked by
# guest_test, which fails a daemon that counted no request.)
if printf '%s\n' "$COST_LINE" | grep -q ' reads=?'; then
	COST_VERDICT="disk counts not measured"
	COST_FAIL="${COST_FAIL:+$COST_FAIL
}the COST line has no disk counts (reads=?) for a test that names a disk: the counters found none (test/qemu/cost_report.cc)"
fi
# Step 6.2: a guest that ran out of memory says so, whatever else failed: the
# OOM killer's lines (guest/init's mem_report prints them as MEM-OOM:) or a
# panic from having nothing left to kill. The fix is a bigger `mem=` on the
# qemu_test (test/qemu/qemu_test.bzl), not a debugging session on whichever
# check happened to lose its process. BootCheck (pressure_probe.cc) also finds
# the guest that died before its MEM line, or printed none.
"$PRESSURE_PROBE" --boot-check "$MEM" "$LOG" && mem_rc=0 || mem_rc=$?
[ "$mem_rc" -ne 10 ] || { result "FAIL (guest out of memory; see $LOG)"; exit 1; }
[ "$mem_rc" -eq 0 ] || failed
# The guest's headroom, from that line: a lot of tests would pass or fail the
# same with 10% more or less memory, but one that gets within 10% of MemTotal
# has no room for a slow host's bigger page cache or a few more processes, and
# when it fails anyway the lack of memory is the first suspect (ENOMEM and
# ENOSPC on tmpfs leave no OOM-killer line to find). tmpfs, /tmp here, is
# capped at half of MemTotal, so 40% of MemTotal in Shmem (the initramfs
# counts too) is as close to that cap as 10% is to running out. A RAM disk's
# tmpfs (step 26.17) has a cap of its own, the disks' size, and is no part of
# it: the guest's sampler subtracts it (peak_shmem_other, which is peak_shmem
# in a guest without RAM disks, and in a line from an older sampler).
HEADROOM_LOW=0
eval "$(grep -a "^MEM total=" "$LOG" | tail -n 1 | awk '{
	for (i = 2; i <= NF; i++) { split($i, kv, "="); v[kv[1]] = kv[2] }
	shmem = ("peak_shmem_other" in v) ? v["peak_shmem_other"] : v["peak_shmem"]
	printf "MEM_TOTAL_MIB=%d MEM_MIN_AVAIL_MIB=%d MEM_PEAK_USED_MIB=%d HEADROOM_LOW=%d\n",
		v["total"] / 1024, v["min_avail"] / 1024, v["peak_used"] / 1024,
		(v["min_avail"] * 10 < v["total"] || shmem * 5 > v["total"] * 2)
	printf "RECLAIM_SCANS=%d\n", v["reclaim_scans"]
}')"
echo "run-qemu.sh: guest memory: -m $MEM, MemTotal $MEM_TOTAL_MIB MiB, peak in use $MEM_PEAK_USED_MIB MiB, lowest MemAvailable $MEM_MIN_AVAIL_MIB MiB"
if [ "$HEADROOM_LOW" -eq 1 ]; then
	echo "run-qemu.sh: WARNING: the guest came within 10% of running out of memory (or" \
		"40% of MemTotal in tmpfs, which is capped at 50%); if this run failed, that is" \
		"the first suspect: raise this test's mem= (test/qemu/README.md, \"Guest memory\")" >&2
fi
# Step 23.7: reclaim. MemAvailable counts the reclaimable caches (cached
# inodes, dentries, pages) as available, so a guest can be evicting them
# while the headroom above looks fine; a test that depends on something
# staying cached (destroy_test: 100,000 pinned inodes) is invalid then.
# guest/init counts the pages kswapd and direct reclaim scanned.
if [ "${RECLAIM_SCANS:-0}" -gt 0 ]; then
	echo "run-qemu.sh: WARNING: the guest reclaimed memory ($RECLAIM_SCANS pages scanned):" \
		"tests that depend on cached inodes or pages may be invalid; raise this test's" \
		"mem= (test/qemu/README.md, \"Guest memory\")" >&2
fi
# Step 23.7: a kernel that oopsed, hit a BUG or a WARNING, or panicked is a
# failure whatever the test's own checks said (an ext4 casefold oops went
# unnoticed for a release because the test still passed). The console's
# loglevel=3 shows only the worst of these; guest/init copies the kernel
# log's matching lines to the end of the serial log as KERNEL-OOPS: lines
# (mem_report), so the warnings and call traces are here too. The patterns
# start a kernel message (after the console's timestamp, if any), so the
# same words in a test's output do not match (absl's own userspace "WARNING:
# All log messages before absl::InitializeLog()..." does not: a kernel warning
# says "WARNING: CPU:" (Linux to 6.18) or "WARNING: FILE:LINE at FUNC,
# CPU#N:" (from 6.19, kernel/panic.c __warn), and the other real kernel
# warnings (guest/init lists them; hardware-vulnerability advisories are not
# among them) arrive as a KERNEL-OOPS: line).
KERNEL_FAIL=$KERNEL_FAIL_RE
# A kernel failure under --expect-kernel-failure (step 23.7): the guest
# script is a reproducer of a kernel bug (guest/casefold_tune_oops.sh, a
# DISABLED_ check) and the oops is what it demonstrates. Tolerated only if
# the guest reported it itself ("would FAIL (kernel: ..."), and only an oops
# or the one WARNING of btrfs's failed inode read (step 11.3,
# guest/fault_recover.sh with dcfs_pin=0: btrfs_destroy_inode at fs/btrfs/inode.c,
# with its "cut here" line), not another WARNING, a BUG at, or a panic; the
# verdict then follows the other checks. A fixed kernel logs nothing and
# passes too.
KERNEL_OOPS_ONLY='BUG: (kernel NULL pointer dereference|unable to handle)|Oops[: ]|Call Trace:|general protection fault|WARNING: (CPU: [0-9]+ PID: [0-9]+ at fs/btrfs/inode.c:[0-9]+ |fs/btrfs/inode.c:[0-9]+ at )btrfs_destroy_inode|------------\[ cut here \]------------'
if [ -n "$EXPECT_KERNEL_FAILURE" ] && grep -q -a -E "$KERNEL_FAIL" "$LOG"; then
	unexpected=$(grep -a -E "$KERNEL_FAIL" "$LOG" | grep -a -v -E "$KERNEL_OOPS_ONLY" | head -n 1 || true)
	if [ -z "$unexpected" ] && grep -q -a "would FAIL (kernel: " "$LOG"; then
		echo "run-qemu.sh: the guest's kernel oops is expected (--expect-kernel-failure $EXPECT_KERNEL_FAILURE)"
		KERNEL_FAIL=
	fi
fi
if [ -n "$KERNEL_FAIL" ] && grep -q -a -E "$KERNEL_FAIL" "$LOG"; then
	echo "run-qemu.sh: ERROR: the guest kernel logged a failure (an oops, BUG, WARNING or panic); the first such line:" >&2
	grep -a -m 1 -E "$KERNEL_FAIL" "$LOG" >&2
	echo "run-qemu.sh: the lines around it are in $LOG (KERNEL-OOPS: lines are the kernel log's)" >&2
	result "FAIL (kernel failure in the guest; see $LOG)"
	exit 1
fi
# Step 26.2: the testonly checking build of dcfs (the fast and presubmit
# tiers' guests run it) writes a violated invariant to the console as a
# DCFS-INVARIANT-VIOLATION line before it aborts
# (dcfs/testonly/invariant_checker.h). That fails the run whatever the
# test's own checks said: a guest script may never read the daemon's own
# log, nor notice a daemon that died at its unmount.
if grep -q -a "^DCFS-INVARIANT-VIOLATION " "$LOG"; then
	echo "run-qemu.sh: ERROR: dcfs found an invariant violated; the first such line:" >&2
	grep -a -m 1 "^DCFS-INVARIANT-VIOLATION " "$LOG" >&2
	result "FAIL (dcfs invariant violated; see $LOG)"
	exit 1
fi
# A run past its I/O budget (or one that has a budget and was not
# measured) fails whatever the test's own checks said.
if [ -n "$COST_FAIL" ]; then
	echo "run-qemu.sh: ERROR: $COST_VERDICT:" >&2
	echo "$COST_FAIL" >&2
	result "FAIL ($COST_VERDICT; see $LOG)"
	exit 1
fi
flight_check || { result "FAIL (flight check; see $LOG)"; exit 1; }
if [ "$UNIT" -eq 1 ]; then
	if grep -a "^DCFS-TEST-EXIT=" "$LOG" | tail -n 1 | grep -aq "^DCFS-TEST-EXIT=0"; then
		passed "PASS ($(awk "BEGIN{printf \"%.3f\", $end-$start}")s)"
	else
		failed
	fi
else
	if grep -aq ^ALL-TESTS-PASSED "$LOG" && ! grep -aq "^TEST-FAILED" "$LOG"; then
		passed PASS
	else
		failed
	fi
fi
