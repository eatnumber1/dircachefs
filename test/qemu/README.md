# dcfs QEMU tests

PROJECT DECISION: dcfs requires root (real `open_by_handle_at`,
`FS_IOC_GETFSUUID`, and so on). There is no host-side test execution of
dcfs's code: **every** test of it -- plain unit tests included -- boots the
project's own minimal Linux kernel as root, under QEMU (KVM when /dev/kvm is
usable, otherwise TCG) or, for the `_uml` targets, under User-Mode Linux ("A
UML guest with time travel"), and runs there. `qemu_cc_test` (below) is what
every `dcfs/BUILD.bazel` test target uses instead of `cc_test`. What needs
neither root nor a kernel (the TLC runs, the style and tool checks and their
self-checks) runs on the host.

This is not slow. A unit-test VM boots in well under a second (see
"Boot time" below): `bazel test //...` is dominated by compilation, not
booting.

## Prerequisites

QEMU, qboot, busybox and the mkfs tools are Debian trixie's packages, pinned
to a snapshot and fetched by Bazel (`third_party/debian/`), and the kernel is
our own build (`third_party/linux/`): none is a host tool. The Debian
programs run on the host through the tree's own glibc loader by small
wrappers (`//test/env:qemu_system`, `//test/env:mke2fs`, ...). What's left:

- `truncate` (for tests with a `disks =` attribute) creates the small
  scratch-disk images `run-qemu.sh` makes on the host before boot. They are
  formatted by Debian's `//test/env:mke2fs` (with the checked-in
  `third_party/e2fsprogs/mke2fs.conf`, which gives even small images 4 KiB
  blocks), `:mkfs_xfs` and `:mkfs_btrfs` (R3), so the filesystems under test
  come from the same snapshot everywhere; no host `mkfs.*` or
  `/etc/mke2fs.conf`.
- `/dev/kvm`, writable by you (optional: without it tests run
  under TCG). Put yourself in the `kvm` group
  (`sudo usermod -aG kvm "$USER"`, then re-login; a Bazel server started
  before that needs `bazel shutdown`). Without a writable
  `/dev/kvm` (or with `DCFS_FORCE_TCG=1`), QEMU falls back to TCG
  (software emulation), which works but is slower (Phase 5.1 measured
  2-9x, with an 8.6 s boot) -- see `TIMEOUT` below.
- For `nfs_test` only: network access (to `snapshot.debian.org`) is
  needed once per pin, to fetch the pinned packages that assemble
  `//third_party/debian:rootfs` -- see "NFS test and the Debian rootfs"
  below and `third_party/debian/README.md`. The test itself is fully offline
  (loopback only).
- For `mount_dcfs_systemd_test` only: network access (to
  `cloud.debian.org`) is needed once per pin, to fetch the 388 MiB Debian cloud
  image -- see "The systemd guest" below and `third_party/debian_cloud/README.md`.
  The test itself is fully offline.

## The test kernel

`//test/env:kernel` -- our own build of kernel.org's 6.18 release
(`//third_party/linux:qemu_6_18`), pinned by its tarball's sha256 in
`MODULE.bazel`; `guest/boot.sh` checks the release exactly. See
`third_party/linux/README.md` for the module mechanism and the option list
(`required_options.txt`, checked against the built `.config` by each
kernel's `_config_test`).

It is the kernel every test boots (`qemu_test`, `qemu_test_matrix` and
`qemu_cc_test` alike) unless the test names another with `kernel =`: the
list is `KERNELS` in `test/env/kernel.bzl`, the 6.18 default, `6_12` (the
minimum supported series), `latest` (the newest stable release), `no_nfs`
(6.18 without the NFS client) and `failslab` (6.18 with fault injection). Only
the kernel facts tests (`kernel_facts.bzl`) run on the series other than the
default, and the tests that need what `no_nfs` or `failslab` provide.

### Kernel modules

A driver that is a module costs boot time to load, so a test loads only what
it needs. The macros take
`modules = [...]`; the default is `fuse` and, when the test has `disks` (or a
`rootfs`), `virtio_blk` and the filesystem modules of those disks (a matrix
test's `xfs` and `btrfs` variants get `xfs` and `btrfs`, which also need
their checksum algorithm modules). Since the switch to our own kernel
(F1338 S7) every driver is built in, the archive of the modules is empty and
the list is only the kernel needs the test declares. A test whose guest
script needs more says so, e.g.
`modules = ["dm_delay"]` for the benchmarks' delay device or the NFS
modules for `nfs_test`. A module the guest cannot load shows as
`init: insmod <path> failed` in the serial log; a name the kernel does not
have fails the build. The modules are decompressed when the archive is
built, and `run-qemu.sh --modules <archive>` appends it to the shared
initramfs (the kernel unpacks concatenated archives into one).

### What the guest looks like

Our kernel is `tinyconfig` plus the options of the needs the tests declare
(`third_party/linux/README.md`), with every driver built in. Two properties
of the guest hold:

- **No ACPI power-off.** The guest cannot power off via ACPI (the
  microvm machine has `acpi=off`, see "Fast boot"). `guest/init` instead
  runs `reboot -f` with `reboot=t` on the kernel command line: the kernel
  forces a reboot via triple fault, and QEMU's `-no-reboot` makes that
  *quit* the VM instead of actually rebooting it. If you ever see a QEMU
  guest that boots but never returns, check that `-no-reboot` and
  `reboot=t` are both still there.
- **No PCI devices.** Disks are virtio-mmio (`-device virtio-blk-device`),
  not virtio-pci; the `microvm` machine type has no PCI bus at all.

## Fast boot

The runner (`scripts/run-qemu.sh`) boots the pinned, Bazel-built
`//test/env:qemu_system` with the `microvm` machine type,
direct kernel boot, and no legacy PC devices this guest doesn't need:

```
-M microvm,x-option-roms=off,pit=off,pic=off,rtc=on,isa-serial=on,acpi=off
-bios <//test/env:qboot>
-nodefaults -no-user-config -nographic -serial stdio
-accel kvm -cpu host        # falls back to -accel tcg -cpu max, with a
                             # warning line in the log, if /dev/kvm isn't
                             # writable
-m <mem> -smp 1              # one vCPU unless the test declares more ("A quiet
                             # kernel" below); <mem> is the test's allowance,
                             # see "Guest memory" below
```

**`rtc=on`, deliberately not `rtc=off`.** This is the one deviation from
the "disable every legacy device" instinct that actually *costs* boot
time instead of saving it: without a CMOS RTC device present, the
kernel's boot-time wall-clock read (`mc146818_get_cmos_time`, called from
`arch/x86/kernel/rtc.c` regardless of `CONFIG_RTC_CLASS`/`CONFIG_RTC_DRV_CMOS`
-- it's unconditional x86 arch code, not a driver) finds nothing at ports
0x70/0x71 and burns several seconds in retry loops -- twice per boot,
measured at roughly 2.4s and 2.6s on this host, taking a kernel that
otherwise boots in under a second up to 6+ seconds. `rtc=on` costs
nothing (nothing in the guest polls it) and skips both stalls.

**`acpi=off`, deliberately** (also verified experimentally): microvm tells
the guest about its virtio-mmio disks one of two ways -- an ACPI DSDT
device (ACPI on) or a `virtio_mmio.device=...` parameter QEMU appends to
the kernel command line automatically (ACPI off; this is what
`CONFIG_VIRTIO_MMIO_CMDLINE_DEVICES` parses). The first test kernel (a
`tinyconfig` build) had no ACPI at all, so with ACPI on/auto (QEMU's
default) the guest never learned where its disks were -- `info qtree` over
the QEMU monitor confirmed the `virtio-blk-device` is correctly attached to
a virtio-mmio transport either way, but `/dev/vd*` only appeared with
`acpi=off`, which stays: the boot times were measured with it.

**Firmware: qboot, not `bios-microvm.bin`.** `microvm`'s other stock
firmware option, `bios-microvm.bin` (a cut-down SeaBIOS build), turns out
**not** to work with `x-option-roms=off`: its `-kernel`/`-initrd` hand-off
is implemented as an option ROM, so with option ROMs disabled it falls
through to normal BIOS boot-device probing and fails with "No bootable
device" (verified experimentally while building this). qboot has no such
dependency, and has a second advantage: it detects the kernel's PVH entry
point (`CONFIG_PVH=y`, which our kernel has) and uses
it directly when present -- an even faster, effectively firmware-less boot
-- falling back to the normal Linux/x86 real-mode boot protocol for a
kernel that lacks it. So there's no PVH-vs-not branch in `run-qemu.sh`:
one firmware choice (qboot) covers both, automatically.

Step 4.4: `run-qemu.sh` takes the QEMU binary and the qboot ROM as
mandatory `--qemu`/`--qboot` arguments -- `qemu_test`/`qemu_cc_test`
(`qemu_test.bzl`/`qemu_cc_test.bzl`) pass
`$(location //test/env:qemu_system)` and
`$(location //test/env:qboot)`. There is no host lookup, no
`PATH` search and no default path any more: `run-qemu.sh` refuses to run
(and refuses a path that merely *looks* like a host one, e.g. under
`/usr` or `/bin`) if either is missing, and logs the resolved binary path
and its `--version` output to the serial log for anyone auditing a test
run.

Disks are virtio-mmio, attached as a `-drive ... -device
virtio-blk-device,drive=...` pair per disk (see "Giving a test a real
disk" below); the `/dev/vd<letter>` naming/filler-disk logic is unchanged
from before this machine-type switch.

### Boot time

`run-qemu.sh` prints its own clock (`pressure_probe --now`) around the
`qemu-system-x86_64` invocation to the serial log (`grep 'run-qemu.sh: qemu' <serial.log>`);
the kernel's own `Run /init as init process` timestamp
(pr_info, so it only shows at `loglevel=7+`, not the `loglevel=3` these
tests actually run at) is the boot-to-userspace figure. The serial log for
any test target is at
`bazel-testlogs/<package>/<test>/test.outputs/serial.log`.

Measured on this host (nominally 4 cores / 11 GB, KVM, but shared with
several other agents' concurrent `bazel test`/kernel-build jobs while this
step was built -- load average around 100+, ~7.5 GB swapped -- so these
numbers are worse than a quiet machine would show):

- kernel timestamp of `Run /init as init process` at `loglevel=3` (no
  console spam skewing it; captured by having a diagnostic init dump
  `dmesg` after boot instead): **~0.97-1.25s** across three runs.
- end-to-end wall time of a real `bazel test //dcfs:fd_test` unit-test VM
  (`date +%s.%N` around the whole `qemu-system-x86_64` invocation,
  including QEMU/KVM process startup and teardown, which the kernel
  timestamp above does not cover): **~2.1s**.
- for comparison, the same boot with `rtc=off` (this step's first attempt,
  before the finding documented above) or the pre-5.1b kernel/machine
  type: **6+ seconds** -- most of it two CMOS RTC probe timeouts that
  `rtc=on` eliminates entirely.

The end-to-end figure is short of the "well under one second" target
because of host contention during measurement, not the boot path itself:
the kernel-internal figure (which is what direct PVH boot + a minimal
kernel actually control) is already at or under one second, and the gap
between it and the end-to-end figure is QEMU/KVM process-level overhead
(fork/exec, VM creation ioctls, initramfs decompression before the first
kernel timestamp) that scales with host CPU scheduling latency, which was
poor while multiple sibling agents' builds were running. Re-measure on a
quiet host if you need a clean number.

### Non-SMT core pinning (step 26.17)

To eliminate variance and noise from SMT (hyperthreading) sibling contention,
`run-qemu.sh` detects physical cores (one logical CPU per physical core from
`/sys/devices/system/cpu/cpu*/topology/thread_siblings_list`, e.g. `0,2,4,6`) and
pins QEMU with `taskset -c <cpulist>` when `taskset` and sysfs are present.
`run-qemu.sh`'s `PATH` is the directory of the declared busybox's applets
(`//test/qemu:host_tools`) alone, which has no `taskset`: name it by hand with
`DCFS_TASKSET=$(command -v taskset)`, or the run is unpinned.
Pinning is off by default. `DCFS_PIN_NON_SMT=1` turns it on, and nothing in the
repository sets it: no CI job or script does, so a person sets it by hand for a
budget-measuring run (the default path never pins; `DCFS_PIN_NON_SMT=0` or unset
leaves QEMU unpinned). The serial log records whether the VM was pinned or
unpinned (`run-qemu.sh: CPU affinity: pinned to non-SMT cores (...)` or
`unpinned`).

## Test tiers

A test's Bazel `size` is its tier; every `qemu_test`, `qemu_test_matrix`
and `qemu_cc_test` requires an explicit `size` (the macros `fail()` without
it, so a new test cannot silently default) and refuses a `timeout`: the
test's timeout class is its entry in `guest_limits.bzl` ("Guest timeout").

| Tier | Command | Contents | Wall time (KVM) |
|---|---|---|---|
| small | `bazel test --config=fast //...` | unit tests, ext4 variant of each e2e matrix test, boot, cache_permissions, lifecycle | about 1 minute, plus about 2.5 for the 15 tests F304 moved here |
| medium | `bazel test --config=presubmit //...` (small + medium) | xfs and btrfs variants, readdir_boundary, release_leak, mount_dcfs_systemd_test, pjdfstest on three filesystems (four shards each, 122 to 213 s on QEMU; the chown shards run on UML), destroy_test, sibylfs_sample_test, the rename and power trace tests | a few minutes, plus about 20 for the tests F304 moved here (small and medium together) |
| large / enormous | `bazel test //...` (everything except `manual`; CI) | bench_full_test (large; idle_long_test is large too but runs on UML with time travel, about a minute), xfstests' generic tests on three filesystems (enormous: 23 shards each, `xfstests_<n>_test_<fstype>`; tag `xfstests`, run by their own CI job, not by `full`, `asan` or `ubsan`, and weekly under each sanitizer: see "xfstests (Phase 17)") | the minutes of bench_full_test (509 s); xfstests adds about 20 minutes per backing file system |

F304 (2026-10-31) set each test's size from its measured time, four tests at a
time (`docs/plan/notes/f304-sizing-2026-10-31.md`): small under 60 s, medium
under 300 s, large under 900 s.

The rows above are the tiers, not an agent's inner loop: an edit-compile-debug
loop runs only the changed targets, and the tiers once before reporting
(`docs/plan/process.md`, "Keep build and test output out of the context
window", rule-quiet-output).

`size` also sets Bazel's resource estimate (small assumes about 20 MB), so
each QEMU test declares its real needs with tags: `cpu:<vCPUs>` (`-smp`: 1,
or 2 for the tests that keep two, "A quiet kernel") and `resources:memory:<guest allowance + 100>`
(see "Guest memory"). Bazel then schedules only as many guests as fit in the
machine. Every guest test has its own timeout class, from measurement ("Guest
timeout").

New tests: pick the tier from the measured duration (read it from
`bazel-testlogs/**/test.xml`).

### Which dcfs a guest runs: the invariant checks

Step 26.2 (docs/design.md, "Runtime invariant checks"). Every `small` and
`medium` `qemu_test` boots `:initramfs_checked`, whose dcfs is the testonly
checking build (`//dcfs:main_static_checked`); `large` and `enormous` boot
`:initramfs`, the plain build that ships (`qemu_test.bzl`,
`daemon_build`). So `--config=fast` and `--config=presubmit` run every
guest against the checks, and so does CI for those tiers, while CI's large
tier runs what ships. `plain_dcfs = True` boots the plain build whatever
the tier, for a test that measures what ships: `memory_test` (its RSS
ratios would count the checker's full
check at startup filling SQLite's page cache, and its per-request sets) and
`readdir_boundary_test` (its warm listing's time limit would count the
checks' per-request cost). The
forged-request harness (`//dcfs:dir_cache_fs_test`) installs the checker
itself, in every tier.

To run one e2e test against the checking build, run it as usual if it is
small or medium; for a large one, temporarily give it `size = "medium"`.
The checking daemon says `invariant checks: on (...)` at startup.

Reading a violation: the daemon writes one line to the console (the
serial log, `bazel-testlogs/<package>/<test>/test.outputs/serial.log`) and
aborts,

```text
DCFS-INVARIANT-VIOLATION FAILED_PRECONDITION: writable-open: inode 7 is open for writing but has no dirty row (in request GETATTR nodeid 1)
```

and `run-qemu.sh` fails the run with `FAIL (dcfs invariant violated ...)`,
quoting the first such line, whatever the guest script's own checks said.
The name after the marker is the invariant (the list is at the top of
`dcfs/testonly/invariant_checker.h`); "in request" names the FUSE request
being served (innermost first, then ", inside ..." for one it ran within),
or "outside any request" for startup and the periodic sync point at a
request's start. The daemon's own log has the same text after
`invariant violated:`. A violation is a bug to fix (or a rule of the design
to correct, with its reason), never a check to loosen.

## A quiet kernel

Step 26.14. Under KVM the guest clock is wall time, so what the kernel does on
its own (writeback on a timer, reclaim of cached dentries and inodes, work on
another CPU) happens at a different moment in every run: a test's behavior and
its coverage should depend on nothing but the test. `guest/init` sets these
before any test runs (the comments there say the event each removes):

| Setting | Removes | Explicit trigger instead |
|---|---|---|
| `vm.dirty_writeback_centisecs=0` | the flusher threads' wakeup every 5 s | `sync`, `fsync`, `testutil syncfs`, dcfs's sync points, `fsfreeze`, unmount |
| `vm.dirty_expire_centisecs=8640000` (a day) | writeback of dirty data once it is 30 s old | the same |
| `vm.laptop_mode=0` (already the default) | writeback after reads that spin a disk up | the same |
| `vm.vfs_cache_pressure=100` (the default, set explicitly; **not lowered**) | nothing: reclaim of cached dentries and inodes happens only under memory pressure, which `require_no_reclaim` fails on | `drop_caches` (`guest/lib.sh` `drop_caches_quiesced`) |
| one vCPU (`qemu_test` `cpus`, default 1; `run-qemu.sh --cpus`) | the daemon, the client and the kernel's threads running at once | the test's own concurrency (`&` in a script) is preempted on one CPU instead |

`vfs_cache_pressure` is not lowered because `drop_caches` reaches dentries and
inodes through the same slab shrinkers, whose counts it scales: at 1 a
`drop_caches` dropped 2 of 1091 unused dentries and `request_counts_test`,
`syscall_traces_test` and `write_test` failed (no LOOKUP or FORGET followed the
drop); at 0 the shrinkers' counts are zero. `quiet_kernel_test` checks that
`drop_caches` still drops dentries.

What stays: writeback driven by the amount of dirty memory (the test's own
write volume against the guest's RAM), the filesystems' own timers (ext4's
5 s journal commit, xfs's log worker, btrfs's 30 s transaction commit), and
`kernel.randomize_va_space`, left at 2. dcfs is PIE and nothing it does
depends on an address, except that Abseil seeds its hash tables with an
address, so ASLR changes the iteration order of dcfs's `absl::flat_hash_*`
members (`DirCacheFS::Destroy` reconciles the written files in that order);
no test asserts that order.

No kernel timer judges a test either (F4064): the kernel command line
`run-qemu.sh` builds carries `tsc=reliable` (no clocksource watchdog),
`rcupdate.rcu_cpu_stall_suppress=1` and `rcupdate.rcu_task_stall_timeout=0`
(no RCU stall report, which `kernel_oops` would read as a failure on a slow
emulated CPU). The real-time throttle stays: it limits real-time tasks and
judges nothing, and a guest differs from a user's kernel only where a
verdict needs it. The lockup, hung-task and workqueue watchdogs are not in
the configs, and UML's kernel has none of these detectors.
`kernel_facts_guest_clocks_test` reads them back on each kernel. A real hang
still shows as a test that never ends.

A test has one vCPU unless it needs two (`needs = ["smp"]`, below) or, as
xfstests shard 15 does, its guest behaves differently on one: generic/650
hot-plugs CPU 1 and is notrun on one vCPU, so shard 15 keeps two
(`test_needs.txt`, `cpus_faster`). Every other test that once kept two for
speed runs at one; its duration at one CPU is in the commit that cut it
(2026-12-11, "one CPU for the tests that kept two for speed"). A new test
gets one unless its script needs a second CPU to mean anything.

`//test/qemu:quiet_kernel_test` reads the settings back, checks that the
guest has one vCPU, and that a dirty page stays dirty for 10 s without a
`sync` (`nr_dirty` in `/proc/vmstat`) and is written by one. The determinism of
the coverage this buys is measured by `tools/coverage_diff.py` over two
`bazel coverage` runs of one commit: `docs/plan/notes/coverage-determinism-2026-10-08.md`.

## A noisy run

Step 26.14e. The quiet kernel removes the nondeterminism that shakes out
races: a flusher thread writing a page mid-operation, the daemon's threads
and the kernel running at the same time. The `noisy` job of
`.github/workflows/ci.yml` (weekly, and `workflow_dispatch` with `noisy`)
puts it back on purpose, with **one knob**:

    bazel test --test_env=DCFS_NOISY=1 ...

`run-qemu.sh` turns `DCFS_NOISY=1` into `dcfs_noisy=1` on the guest's kernel
command line, which `guest/init` reads to leave the quiet-kernel sysctls
alone (writeback every 5 s of pages 30 s old, the kernel's defaults), and
into at least two vCPUs for every guest (`DCFS_FORCE_CPUS` still wins; a guest
with more keeps them). There is no per-test flag: the same targets run in
both modes. Bazel puts `--test_env` in the test action's key, so a quiet
result is never served for a noisy run or the other way round.
`DCFS_SEED=<n>` is the neighbouring knob for the seeded tests (the mixed-fault
sample below): `dcfs_seed=<n>` on the command line; the noisy job passes the
run number.

What the noisy run does not bring to every test: dcfs's sync points follow
the kernel's writeback settings (row F1062), so a test whose verdict rests on
no sync point of dcfs's own pins the quiet kernel's two settings for its run
(`testutil quiet-writeback`, which `fd_setup` and `power.sh`'s
`start_daemon` call, and the `QuietWriteback` of `guest/guest.h`). That
quiets the kernel's flusher too, where the old `--sync_interval_sec` silenced
dcfs alone, so the noisy run's periodic writeback does not reach those tests:
the fault tests (`fault_*`, `enospc_*`), `power.sh`, `release_leak.sh`,
`write.sh`, `sqlite_durability.sh`, `syscall_traces.sh`, `poison_cache_test`,
`fault_lookup_test` and the two deployment tests that pin.

Self-check, in both directions (the gate style of the table below):

- `noisy_kernel_test` (manual: the push gate runs the quiet default and must
  not see it) passes only when the guest is noisy and fails without the
  knob; its inverse `quiet_kernel_test` (tag `quiet-only`, which the noisy job
  leaves out with `--test_tag_filters=-quiet-only`) passes only when it is
  quiet and fails under the knob. The noisy job runs `noisy_kernel_test`
  first on every runner and fails if it does not pass: a noisy run whose
  guests were quiet would mean nothing.
- `kernel_mode_test` runs the shared check (`guest/kernel_mode_lib.sh`) over
  canned `/proc` trees: each mode accepts a guest in it and rejects one in the
  other, and each departure (a sysctl, the vCPU count, the command-line word)
  alone is caught. `run_qemu_verdict_test` checks the command-line word and
  `-smp` for `DCFS_NOISY` set, unset and `0`, `DCFS_FORCE_CPUS` winning, and a
  non-numeric `DCFS_SEED` being refused.
- Both ways by hand: `bazel test //test/qemu:quiet_kernel_test
  //test/qemu:noisy_kernel_test` (quiet passes, noisy fails), then the same
  with `--test_env=DCFS_NOISY=1` (noisy passes, quiet fails).

What the job runs (`.github/ci/noisy.sh`; two guests at a time):
the plain suite's third of the small and medium tiers with
`--runs_per_test=3`, its large and enormous tests once, and the long tail of
the mixed-fault sequences (below); the ASan share of the small and medium
tiers, three runs each; six runners, about two hours (the estimates and how
they were made are in the job's comment in `ci.yml`). A failed test is a
finding, not a red push: nothing needs the job, `noisy.sh` exits 0 when
tests failed, and `tools/noisy_report.py` puts a table of the failed and
flaky tests in the job summary and their logs in the
`noisy-report-<suite>-<shard>` artifact. Each finding becomes a
deterministic test first (pin the interleaving with the harness's holds or a
fault point), then the fix.

One thing does fail the job (russ, 2026-12-14: "The tests should be made
deterministic, so the cache key is always accurate. If the test is timer
reliant or relies on the interleaving of two timers, all possible
interleavings of those timers should get added as separate tests with their
own cache keys."): the three runs of one test have the same inputs, so they
must print the same verdicts. After the report, `noisy.sh` runs
`//tools:noisy_verdicts` (`tools/noisy_verdicts.h`) over Bazel's testlogs. It
reads `run_N_of_3/test.log` of each target (for a sharded test,
`shard_K_of_S_run_N_of_3/test.log`, run against run within each shard) and
keeps the verdict lines: the `TEST`, xfstests, gtest and TAP lines, the
summary of `trace_validate`,
`run-qemu.sh`'s `== RESULT:` and kill lines, `ALL-TESTS-PASSED` and the
expected-oops line, without colour, durations, I/O counts, `(see ...)`,
pressure figures and `[load-starved]`. Sorted, they must be the same in every
run. If not, the check prints the target and, per run, the lines the others
lacked, and exits 1, which fails the job. A flaky test, whose runs differ
because some failed, fails the job this way too; a test that merely failed
in all three runs is still only a finding. The fix for a difference is one
test per interleaving, each with its own cache key. A noisy run's logs are
compared only with each other, never with the normal gate's.

### Mixed-fault sequences

`guest/fault_ace.sh`'s `mixed` kind runs one operation (of `dcfs_ace_ops`) and
three events from {`crash`, `crash3`, `cutahead`, `cutbehind`, `fail3`,
`lookup`, `listing`, `sync`, `handle`, `dropahead`}, then a power cut unless
the last event was one (the kind's comment in the script says what each does):
`crash3` kills the daemon with a create held in phase 3, `fail3` fails a
create's phase 3 by filling the cache filesystem (and asserts the EEXIST
reply), `dropahead` makes the backing filesystem drop writes from there on (so
the cache-ahead state is the same on all three filesystems and no sync can
close it), `cutahead` creates in a directory of its own (its phase 1 makes the
cache durable ahead of the backing filesystem) and cuts, `cutbehind` syncs the
backing filesystem and cuts.

Two oracles judge the state, the identity oracle first. The handle of every
object is taken (`identity_take`, with the lookups it makes) before every
crash and cut, not only on a `handle` event, together with the backing
filesystem's own handle of the same name. After every restart and at the end
`identity_check` opens them all again before anything walks a tree: a handle
must open to the same object (the same inode number and type in dcfs, and the
backing handle still opening to the same backing object, which carries the
generation, so a recycled inode number is not the object) or fail `ESTALE`
(noted when the backing filesystem still has the object). Then the path
oracle: after a restart in the middle of a sequence by metadata only (names,
types, sizes, modes: a read through dcfs marks the row atime-dirty and would
hide the state a handle is there to find), at the end with contents. The
`handle-save` and `handle-stat` subcommands of `testutil` are the primitives
(23.11's names for its `born` scenario).

`fault_ace_mixed_test` (medium) runs the oracles' fixtures first
(`mixedfixtures`: a sequence that passes untouched and is rejected when its
handle record is tampered with, and a file removed behind the running daemon,
the ghost, rejected by the backing handle) and then an explicit list of 22
sequences, the first two being 23.11's (`create dropahead crash3 lookup`,
`create dropahead fail3 lookup`). An explicit list, because busybox awk's
`rand()` is not stable across pins; the list was drawn once from seed 2610.
`fault_ace_mixed_long_test_<fs>` (manual; 120 sequences seeded by `DCFS_SEED`)
is the noisy job's tail. A failing sequence is printed with its handle count;
replay it with `dcfs_ace_sequences=op:e1:e2:e3` in the target's `cmdline`.

`guest/fault_ace_mixed.expected_failures` lists the sequences that fail on code
without 23.11's fix, strictly: a listed sequence that holds fails the test
(remove it), so landing the fix empties the file. `identity_oracle_test` checks
the oracle over a fake `testutil` (a different object, a ghost, a recycled
backing inode, a wrong type, ENOENT, EIO, garbage). 11.7's own helper, when it
lands, replaces `identity_*` here.

### Reading a first noisy run

A finding of the first weeks is one of three things: a real race (the test
passes quiet because nothing moved; reproduce it with the harness's holds or a
fault point, then fix, test first); a test that assumed the quiet kernel
(writeback of a page it expected to stay dirty, one CPU's ordering): fix the
test to wait for its event, never weaken it, or tag it `quiet-only` with the
reason beside the tag; or noise of the runner (a timeout under load: compare
the quiet run's time, and the profile in the job). A test that fails all three
runs is probably not a noisy finding at all: check that it passes in the push
gate first.

## Guest timeout

Limit class, sizes kept (russ, 2026-12-19, shown seven days of
measurements, which replaced his 2026-12-11 "One generous limit"): a test
keeps its `size`, its tier, and Bazel's separate `timeout` class is set per
test from the measurement. A time limit guards against a hang and tests no
correctness; it decides how long a hang costs. The class of a test is its
entry in `guest_limits.bzl` (`GUEST_LIMITS`), beside the measurement the
class comes from: the uncached runs of seven days of the gate's logs, the
median and the longest of their durations, and the date. The class is the
smallest whose guest limit is at least twice the longest run, so a healthy
test passes whatever its worst day, short of a load spike of more than
twice that. The macros set `timeout` from the table and refuse a call that
sets its own; a test that is in neither table is refused at load, with what
to add. Bazel's `timeout` cannot be a `select`, so one class serves every
build, so a class holds for the slowest build any of us runs: each row's
longest run is the longest over the plain gate logs and one run each of the
asan, ubsan and coverage builds (coverage, `--config=presubmit`, runs only
small and medium tests; the others are sized from the rest), and the row
names the build that gave it.

`run-qemu.sh` stops the guest (`timeout`) after `TEST_TIMEOUT` less the
smaller of 60 s and a quarter of it, for the teardown and the log
collection (`pressure_probe --guest-limit`, `GuestLimitSeconds`, the one
rule, which `uml_runner` calls too): short (60 s) gives 45 s, moderate
(300 s) 240 s, long (900 s) 840 s and eternal (3600 s) 3540 s, which a
manual run, with no Bazel limit, has too. So the order is the sysrq dump
(10 s before the guest's end, for a boot of more than 20 s), the guest's
kill, Bazel's. A guest that ends by itself after its dump is judged by its own
result (F4068): of the dump only its own traces are left out
(`state_dump.h`), and a kernel failure before, inside or after it fails the
run. A boot of a test of several (`--boots`, `--power-cut`) has
what is left of that one limit. `TIMEOUT=<seconds>` in the environment
overrides it (the harness's
own tests). `uml_runner` has the same limit (`--limit` overrides it): a
guest still running at it is looked at (F4021), not killed. The runner samples
the host's virtual time and message count (the file of the host's
`--progress` flag; none without a host) and the CPU of the kernel's host
processes, waits a slice (5 s, doubling to 30 s: how often to look, never the
verdict) and samples again. Any change is progress and the guest runs on; a
look where only the CPU moved says "only CPU moved" with the values. Nothing
changed, or a `tt-bound:` line the target did not declare (which fails the
run anyway), makes it HANG-SUSPECTED, as a QEMU guest is, with the samples in
the log; a guest whose virtual time advances for ever ends only at Bazel's
limit. Each boot of `--boots` is looked at on its own against the one shared
limit; `--expect-hang` guests are ended at the limit as before. Only
then does the runner ask the guest kernel, through its management console
(`uml_mconsole.h`), for every task's state and stack, read the console to
the dump's end line and kill the guest. Nothing is asked before the limit, so
a guest that ends in time never has sysrq output in its dmesg, and is judged
as it would be with no limit. `sysrq_hang_test_uml`, `sysrq_spin_test_uml`
and `sysrq_hang_ext_test_uml` (the last in `time-travel=ext`, the mode of the
cancel tests) hang on purpose and pass on a whole dump.

Known gap: a guest blocked in `time_travel_ext_req` or
`time_travel_ext_wait` while the controller is silent cannot answer the
console. The kernel polls the controller with SIGIO deferred
(`arch/um/kernel/time.c`, `time_travel_handle_message`), so the request
waits and no dump comes; the run ends as before, without stacks, when the
console ends or Bazel kills it. The design, to build when an F3000 hang shows
it: at the limit the runner signals `uml_time_travel_host` to grant the guest
a RUN, and sends the request after. It cannot help if the host is itself the
one blocked.

A test with no usable measurement has the class `eternal` and is in
`UNMEASURED`, which `guest_limits_unmeasured.txt` mirrors and only shrinks:
no observation, fewer than five uncached runs, an xfstests shard (the
cases of a shard change with the xfstests list), or no twofold headroom
even at an hour. A test leaves the list by getting a row of `GUEST_LIMITS`
with its measurement; a healthy test that a class stops is raised there,
with the new observation, never retried. `//tools:repo_shape_test` keeps
the two lists equal and a class at least twice its row's longest run.

A guest that the limit killed before it printed a test's failure has the
verdict `== RESULT: HANG-SUSPECTED (guest limit N s; ...) ==` and not
`FAIL`. The exit status is still 1.

## Deadlock detector

A guest that every task of the test has stopped in a wait with no timeout,
with nothing in flight, can never go on: that state is stable, so the guest
says so and the run fails at once, not after the hour of the limit (row
F1646; russ, 2026-12-19: "I still prefer a deadlock detector"). The memory
sampler of the guest (`guest/mem_sampler_main.cc`, started by `guest/init`)
looks every five seconds of the guest's uptime, and `guest/deadlock.h` has the
decision and, in its header comment, every condition: each task of the test
asleep in a named wait with no timeout (poll, ppoll, select, epoll_wait,
wait4, waitid, pause, rt_sigsuspend, futex wait; by system call number and
arguments, from `/proc/PID/syscall`), no signal that could wake one, no block
request, FUSE request or TCP queue in flight, no timer armed in
`/proc/timer_list` but housekeeping, and the same state at two looks with no
task having run.
What it cannot read, parse or classify is doubt, and doubt says nothing: the
limit and its dump stay behind it. fusectl, where the FUSE requests are
counted, is mounted by the sampler once, at its start, before any test runs
and whatever the looks find (row F4019), and kept for its life: every guest
begins with the same state, as a system with fusectl mounted at boot. The
mount is as dcfs's (row F1630): detached, in no mount table, so that no test
sees a second fusectl (`mount_dcfs.sh` relies on its own being the only one).
A mount in a namespace of the sampler's own kept the test's filesystems busy
for as long as the sampler lived (EBUSY at `fault_ace_fs_test_btrfs`'s
remount). `/sys/fs/fuse/connections` is an empty sysfs directory until
something mounts fusectl on it, which is not read as "no request waiting":
only a mount of fusectl's type is. The sampler cannot read dcfs's detached
mount and makes its own. A guest whose test needs no other holder of fusectl's
one superblock declares `no_sampler_fusectl` (`kernel_facts_fusectl_test`):
its sampler never mounts one (the kernel word `dcfs_no_sampler_fusectl=1`),
and what only a read of the connections could settle stays doubt. The
interval of five seconds between looks decides only efficiency provided
every waker is visible inside the guest: a waker outside it, the host that
kills QEMU or cuts its power, is not, so a guest test that waits for the
host waits with a timeout (`flight_channel_kill_test`,
`flight_recorder_kill_test`, `fault_power.sh`'s `exec sleep 600`).

An armed timer that is not on the short list of housekeeping timers of
`guest/deadlock.cc` (the tick, the deadline server, a sleeper's wake-up) is
doubt, as are dirty or writeback pages and a task in another network
namespace than pid 1's (the TCP queues read are one namespace's).

The timer wheel (jiffies) is not in `/proc/timer_list` and is not read:
nothing readable shows it. What a task of the test waits on there is a system
call that the list refuses (a timeout of poll, select, a socket, a sleep),
and the wheel timers of kernel code (TCP, delayed work, dm-delay) wake a task
of the test only through a request, a socket or dirty pages, which the
snapshot counts. That last step is argued, not proven for every user of the
wheel (kernel/time/timer.c runs it in 6.12 and 6.18; the kernel sources are
not in this tree, so the users were not enumerated): an unproven gap, not
doubt. Known limit:
a request queued in the elevator or on a plug list above the driver is not in
the block devices' count; the dirty-page condition covers the writes that
come from the page cache, not a direct write held there.

Who is "the test": every task that is not a kernel thread, but pid 1 (which
must be waiting for a child), the sampler and the flight recorder's daemon,
by tgid (the sampler's own, the daemon's from `/run/flight_recorder.pid`),
never by name: a task named `mem_sampler` that is not the sampler is the
test's. A task named `flight_recorder` that is not the daemon is a helper
(`stop`, `drain`, `flush`, `waitexit`) polling for the daemon, which drains
the console port for the host, so it is doubt; so is a task in wait4 whose
children are all the harness's. An orphan init adopted, such as a
daemonised mount.dcfs, is the test's. **A time-travel guest is not looked at,
temporary until the time-travel rows are re-measured (row F1646)** (UML
`time-travel=ext`, the sampler's `--slow`): the exact I/O its tests assert
(`cancel_test`, `cancel_inventory_test`) moved by a few requests under asan
with the looks alone, and the looks wait for one re-measurement of those rows
after the UML clock and the daemon's binary-dependent value change.
**The systemd guest is not armed**: its pid 1 is systemd, which waits with
timers and never waits for a child with no timeout, so the first condition is
never met there; no test that runs `systemd_image` is judged by it.

When it holds the guest prints `DCFS-DEADLOCK: ...`, a `DCFS-DEADLOCK-TASK`
line for each task, `TEST-FAILED`, then the kernel's dump of the tasks
(sysrq-t; each task's `/proc/PID/stack` where there is no sysrq), and ends as
`guest/init` does. `run-qemu.sh` and `uml_runner` fail the run with the reason
`deadlock: ...` (every task of the test waits with no timeout and nothing is
in flight), naming the tasks (`deadlock_verdict.h` has the words), and cut
the dump from the log as a hung guest's is cut at its limit. A test that has
to wait for ever on purpose ends by an event of its own, not by being left
waiting. `expect_deadlock = True` (`qemu_cc_test`; `deadlock_hang_test`) passes
a test that deadlocks on purpose, in QEMU and in UML.

What it does not catch stays with the limit: a loop with a timer (the
`sysrq_hang_test` guest waits in one), a request in flight that never
completes, a task in D state, a guest kernel that is wedged, and any wait the
list does not name (a read of a socket or a pipe).

## Guest memory

Every guest prints one line just before its verdict, from a sampler that
`guest/init` runs for the whole test (every 0.1 s, one `awk` process):

```
MEM total=1018448 min_avail=964728 peak_used=54452 peak_cached=... peak_anon=... peak_shmem=... peak_slab=... dcfs_hwm=... top=<name>:<pid>:<VmHWM> samples=N up=<s> reclaim_scans=N slabs_scanned=N
```

(all KiB except `samples` and `up`, seconds of guest uptime at the last sample). `peak_used` is the highest `MemTotal - MemAvailable`: what could
not be reclaimed. `peak_shmem` is tmpfs (`/tmp`, and the initramfs itself:
about 46 MiB plain, 105 MiB under UBSan and 140 to 149 MiB under ASan, whose
runtime libraries are copied in; 2026-10-17); `peak_ramdisks` is what the RAM disks' own tmpfs holds (0 without them)
and `peak_shmem_other` is tmpfs without it, which is what the cap and the
warning below are about. `dcfs_hwm` is the kernel's own `VmHWM` of dcfs's daemon: the process that holds `/dev/fuse` open and was started as `dcfs`, `dcfs.real`, `mount.dcfs` or `mount.fuse.dcfs` (under a sanitizer, through the loader), whatever its name; a test that serves FUSE itself is not counted, and a daemon is counted to its end, after it closes its descriptor. The same
`run-qemu.sh` that reads the line prints a summary of it, warns when a guest
came within 10% of running out (or 40% of `MemTotal` in tmpfs, which is
capped at half of it), and refuses to pass a run that lacks the line.
Search a test's `bazel-testlogs/test/qemu/<test>/test.log` for the line `^MEM `
with the Grep tool (an agent may not use Bash there), or run the test with
`--test_output=all` and read the log it writes.

**`peak_used` alone is not enough: a sizing run must show `reclaim_scans=0`.**
`MemAvailable` counts the reclaimable caches (cached inodes, dentries, page
cache) as available, so a guest can be short of memory, with kswapd evicting
inodes and the kernel sending FORGETs for them, while `peak_used` looks
small: `destroy_test` at 832 MiB showed `peak_used` 349 MiB of 781 and lost
a third of its held descriptors. `reclaim_scans` is the pages kswapd and
direct reclaim scanned since the sampler started (`slabs_scanned`, the slab
shrinkers' objects, also counts `drop_caches`, so only the first is judged).
`run-qemu.sh` warns when it is nonzero; a test whose meaning depends on
nothing being evicted (`destroy.sh`, `idle.sh`, `release_leak.sh`) calls
`require_no_reclaim` (`guest/lib.sh`) and fails, saying "fix: raise the
target's mem; see test/qemu/README.md, "Guest memory"".
`cancel_test` and `cancel_inventory_test` call it too: their request counts
move with reclaim ("Disk request counts"). For a test that holds many
inodes, size by `MemTotal - MemFree` at the end of the run instead.
`memory_test` is sized that way (step 7.4b; `memory.sh` calls
`require_no_reclaim`): its `peak_used` grows with the allowance (the page
cache and slab fill what they are given), so the table's numbers are the
`peak_used` at the allowance shown, and the allowance is the least that
showed no reclaim (plain 576 on xfs, ASan 768) plus one 64 MiB step.

**The allowance rule**: peak plus 50% or 128 MiB, whichever is more, the
peak including the kernel's own reservation (-m less `MemTotal`: about 17
MiB at 256, 30 MiB at 1024), rounded up to 64 MiB. A guest's RAM is only
resident on the host when the guest touches it (the page cache fills what
it is given, though), so the allowance mostly bounds the scheduler's
reservation and what a runaway can take, but it also keeps a test honest: a
guest at 1024 MiB hid that ASan `bench_smoke_test` was having dcfs killed by
the guest's OOM killer while the test passed.

**The initramfs has a floor of its own (step 26.37).** The kernel unpacks the
archives into the rootfs, a tmpfs that holds at most half of the RAM free when
it is mounted: `MemTotal` less the compressed archives, which are still in
RAM then (the kernel's reservation was 42 MiB at 384 and 44 MiB at 512). So
`2 x U + G + the reservation` must fit in `-m` before the guest has run a
command, where `U` is the unpacked size of the e2e initramfs and of the test's
modules archive (and its mkfs and RAM disk archives) and `G` their compressed
size. A guest short of it says `Initramfs unpacking failed: write error`, then
`No space left on device` for every file the init script writes, and its
`peak_shmem` stops just under the cap. At the original 512 MiB floor change,
the ASan e2e initramfs was 134 MiB unpacked and 55 MiB compressed (the checking
build's 136 and 56); modules added 0.6 to 16.3 MiB unpacked. At 512 the cap
was 209,400 kB against 155,700 for the largest set (step 26.37). Current
images and the runtime budget are below.
Raise `E2E_ASAN_MEM` (`qemu_test.bzl`), not one test's `asan_mem`, when the
shared initramfs grows again: all of them share it.

### Guest image margin (row F1519)

The kernel unpacks the image and the archives appended to it into the root
tmpfs, whose size limit is half of the memory the kernel has at that moment,
and a guest that exceeds it dies at boot with "Initramfs unpacking failed:
write error". `guest_margin_test` computes, for every e2e guest, the pages
the unpacking takes of the root (a page for each page of each file's data,
the way the kernel counts them: `tmpfs_pages.h`) against what the root may
hold, before any guest boots, prints the table nearest first, and fails for a
guest with less than 8 MB of room, naming it. The limit, as the kernel
computes it (Linux v6.18: `init/do_mounts.c` `init_rootfs`, `mm/shmem.c`
`shmem_default_max_blocks`, `init/initramfs.c` `do_copy`,
`arch/x86/kernel/setup.c` `reserve_initrd`; the formula and what is read and
what measured follow):

    file pages <= (mem pages - overhead(mem, cpus) - packed archive pages) / 2

Read from the source: the divisor of two, that the packed initrd stays
reserved until unpacking is done, and a page for each page of a file's data.
Measured: the overhead, the kernel's own reservations, which is no formula:
the memmap is allocated a 128 MiB section (512 pages) at a time, even a
partly present one (`mm/sparse.c:sparse_buffer_init`, Linux v6.18), the
hash tables are sized from
the memory, and each CPU takes 57 pages. `kOverheads` (`guest_margin.h`) has
it for each memory and CPU count that a guest of the tree has, read from the
`Memory:` line of a guest booted with `ignore_loglevel`, less the pages of
the initrd it frees: 11506 pages at 256 MiB with one CPU, 12018 at 288 and
320, 12114 at 384, 12627 at 448, up to 14923 at 1024 MiB with two CPUs. A
guest with a memory or CPU count not in it fails the test, to be measured; so
does another kernel series than the 6.18 they were measured on (6.18.67 and
6.18.68 agree to within a page: 448 MiB one page less, 1024 MiB with one CPU
one page more on 6.18.68; 12626 at 448 now). Checked with guests that only
boot, padded by a file of zeros to 100 pages (0.4 MB)
under and over the limit that overhead gives: the guest under booted and the
guest over died with "write error", at 256, 384 and 448 MiB with one CPU (the
remote executors, TCG, Linux 6.18.67). KVM was not measured: the limit is
arithmetic on page counts the guest kernel does. The eight points of row
F1519 (208 to 256 MiB) agree for the guests at 256, given the image's
compression ratio (0.38), their packed sizes not having been recorded.

The table is read from the guests' own `args` (guest_margin.bzl), so a new
`qemu_test` in `test/qemu` is in it, and an e2e rule of a kind the macro does
not read stops the package from loading. The `tla_trace_test` guests are in it
(their image is `:initramfs_traced`). Left out: the unit guests of
`qemu_cc_test`, which boot an initramfs of their own (the test binary and the
tools, a different image for each test, so reading its size means building
every unit test), the UML targets, and the sanitizer and coverage builds,
whose images and `--mem` are other branches of the `select()` and cannot be
built by a host test of the plain build. A guest whose `args` lack the
`--mem` of the default build, its image or modules archive or `--cpus`, or
whose archive is not a label of this package, stops it too. The call reads
only the guests
declared above it; `//tools:test_needs_test` fails for an e2e guest of
`test/qemu` that is not in the table, wherever it is declared.

### Sanitizer memory budget

The sanitizer defaults include the allocator's delayed frees, not just a
short test's observed RSS. The pinned clang runtime's
`ASAN_OPTIONS=help=1:verbosity=1` output (2026-10-28, x86-64, KVM) resolves
`quarantine_size_mb=256`, `thread_local_quarantine_size_kb=1024`,
`malloc_context_size=30`, and `SHADOW_GRANULARITY=8`. The help warns that a
smaller quarantine increases false negatives. Keep those defaults: one
process can retain 256 MiB of freed allocations, with another 32 MiB of
resident shadow for that payload. A thread also has its local quarantine;
the same runtime reports an 11.03 MiB initial fake-stack mapping. Neither
all fake-stack pages nor the 16+ TiB virtual shadow are necessarily resident.
The [Clang documentation](https://clang.llvm.org/docs/AddressSanitizer.html#limitations)
also distinguishes virtual mappings from real memory and notes that stack
and small-allocation overhead depend on the workload.

Current ASan archives, measured without extraction on 2026-10-28, are larger
than the older table below: `backing_test` is 136.4 MiB unpacked / 51.5 MiB
compressed, `guest_test` 141.9 / 54.3, and the shared non-checking e2e image
168.5 / 68.2 (checking image 170.5 / 68.9). The ext4 modules add 3.4 / 0.9
MiB; xfs adds 8.7 / 2.0.
Thus `guest_test` needs about 390 MiB at boot by `2*U+G+44`, before any
sanitizer options can affect it. The shared e2e xfs image needs about
469 MiB. Runtime RAM must exceed these independent boot floors.

Use the existing plain working-set allowances, replace their approximately
40 MiB unit / 46 MiB e2e images with the current archives plus modules, and
budget a full 288 MiB quarantine-plus-shadow per long-lived instrumented
process. Rounded up to the existing 64 MiB granularity:

| Class | Budget (MiB) | Sanitizer RAM |
|---|---|---|
| unit | 192 + (160 - 40) + 288 = 600 | 640 |
| unit with dcfs | 640 + 288 = 928 | 960 |
| shared e2e | 256 + (176 - 46) + 288 = 674 | 704 |
| write | 320 + (176 - 46) + 288 = 738 | 768 |

The unit image envelope of 160 MiB covers the measured unit archives and
filesystem modules; the e2e envelope of 176 MiB covers both current shared
images with ext4 modules, rounded up. The larger xfs set fits the rounding
remainder. These are working-set budgets, not allocator hard limits: plain
allowances already cover the kernel, live objects and their existing margin;
rounding also leaves room for local quarantines, stack instrumentation,
redzones and allocator metadata. The unchanged-code backing OOM reported
99.8 MiB anonymous RSS, not terabytes of physical shadow.

`qemu_cc_test(dcfs=True)` has both the GoogleTest process and the daemon
(`guest/guest.cc`, `DcfsMount::Spawn` forks and execs it). Ordinary unit
guests have only the former. dcfs serves requests on `SessionLoop::Run`'s
calling thread (`dcfs/session_loop.cc`), not a libfuse worker pool: do not
multiply its thread-local quarantine by a hypothetical worker count. Small
forked helpers and the allocator's live data still use the working-set
allowance, not a guaranteed full quarantine for every short-lived process.
Tests retaining more daemons or live objects need explicit allowances.

The allowances of 2026-12-22: the initramfs, which every guest unpacks into
RAM with every helper in it, had grown from 182-187 MB of `peak_shmem` to 230
MiB, and guests sized before that ran out of memory: `stress_long` at 1024 MiB,
`readdir_boundary` at 832 (it had passed with 4 MiB available on another
host). By the allowance rule above, `ASAN_STRESS_LONG_MEM` is 1728,
`ASAN_BIG_DCFS_MEM` 1280 and `stress_short` 1344; the numbers are beside each
in `BUILD.bazel`. An image with only the helpers a test uses is row F2007.

The image's programs have no `.debug_*` sections (row F2007): the BUILD rules
that stage them (`stripped.bzl`: dcfs, fhtest, testutil, pjdfstest, the
`kernel_bugs` helpers and every `guest_bin/` program but the BPF objects) run
the toolchain's `llvm-strip --strip-debug` over them, and `mkinitramfs.sh`
installs what it is given. That takes 117 MB off the 233 MB ASan image
(compressing the sections would have taken 76); the guest has no symbolizer,
so nothing there reads them. `.symtab` stays, so the kernel's and gdb's view
of a name does not change, and so do the build ID and the coverage sections
(`__llvm_covmap`, `__llvm_prf_*`). The libraries `mkinitramfs.sh` copies from
the sysroot and the Debian trees carry no `.debug_*` section (measured on the
ASan image). The binaries of the unit tests' images (`qemu_cc_test`) are not
staged this way. A sanitizer report names module and offset; the host
symbolizes it against the binary the build made, which keeps its debug info
(`docs/testing.md`, "Sanitizers"). `guest_image_symbols_test` holds it, and
`guest_image_symbols_sanitized_test` for the sanitized daemon, whose debug
info exists in a plain build too: the image's `/bin/dcfs` and the build's
have one build ID, the image's has no `.debug_` section, and an address in
dcfs symbolizes to the same function in both and, from the build's, to a file
and line.

The helpers that few guests run (`RARE_GUEST_HELPERS` in `guest_helpers.bzl`:
`dcfs_bench`, `crash_states`, `fsstress`, `fsx`, `replay-log`,
`sibylfs_report`, `memory_verdicts`) are not in the image but in the archive of
the guests that name them, which is appended after the image as the guest's
scripts are (the scripts archive: `/bin/<name>` beside `/tests/`), so that a
guest that needs none leaves 30 MB of the stripped ASan image (20 of the plain
one) unpacked, and a change to one rebuilds the guests that run it and no
others. `GUEST_HELPERS_OF_SCRIPT` says which script's guest holds which;
`make_scripts_archive` reads the scripts of the guest's closure when it builds
the archive and fails, with the fix, if they name a rare helper the entry
lacks (`the guest's scripts name X, which its image does not hold`), if the
entry has one no script names, or if a line builds a name under `/bin/` from
a variable (end the line with `# helper-name-ok: why` when it is not one of
the helpers). What it cannot see: a rare helper that C++ runs by path, and a
name assembled from parts. The image's `init` still names `dcfs_bench` in the
coverage `pidof` and `killall` lists: both pass over a program that is not
there. Not yet moved: `pjdfstest`, SibylFS's `fs_test_*` and its suite tarball
and the two `kernel_bugs` helpers (19 MB of the ASan image).

What follows is how `ASAN_STRESS_LONG_MEM` was sized at 1024 MiB before that,
when the other large-dcfs tests had 832. CI run 40782487068 killed
`stress_long_test_{btrfs,ext4,xfs}` with the OOM killer at 832 MiB:
`MemTotal` 799,300 to 800,312 kB, `peak_anon` 523,528 (xfs), 527,356 (btrfs)
and 530,432 (ext4) kB, `mount.dcfs` `VmHWM` 421 to 440 MiB of it, `peak_shmem`
182,040 to 187,396 kB (the initramfs), `min_avail` 0. The same guests passed
locally at 832 MiB, but with `min_avail` of only 7 to 13 MiB and a
`peak_anon` 31 to 49 MiB below CI's, so CI's peak tips them over.
`guest/stress.sh` deliberately outgrows the page cache, so the guest lives at
the reclaim limit; from 960 to 1024 MiB `min_avail` rose 56 to 72 MiB per
64 MiB step. One local run per filesystem at each allowance, 2026-10-28; the
`min_avail` columns are in MiB, the last column is the local `min_avail` minus
CI's `peak_anon` excess over that run's:

| Allowance (MiB) | local `min_avail` | after CI's `peak_anon` |
|---|---|---|
| 832 | 7 to 13 | -25 (ext4), -35 (xfs, btrfs) |
| 960 | 60 to 82 | 29 (btrfs), 48 (ext4), 60 (xfs) |
| 1024 | 127 to 151 | 94 (btrfs), 112 (xfs), 113 (ext4) |

The rule is a margin of 64 MiB of `MemAvailable` at CI's anonymous peak on every
filesystem; 1024 MiB is the smallest 64 MiB step that keeps it. The workload,
the sanitizer options (quarantine, redzones), plain RAM, coverage extras and
scheduling tags are unchanged: the allowance grows, ASan's detection does not.
UBSan continues to share the sanitizer allowances.

`memory_selection_test` checks resolved launcher arguments in plain,
sanitizer and coverage configurations without building guest images. Its
same-package unit fixture exercises `qemu_cc_test` without exposing private
unit targets in other packages. The other cases inspect actual daemon-unit,
default e2e, explicit write and large-stress declarations.

**Coverage has a floor of its own (step 25.34, CI run 39147500488).** Under
`bazel coverage` the instrumented dcfs and test binary are larger in the
initramfs, and every instrumented process leaves a `/cov` profile (4.4 MiB for
dcfs) in the same tmpfs, which holds at most half of the RAM. `removed_test_xfs`
and `_btrfs` at the unit guests' 192 MiB stopped at `peak_shmem` 65,620 kB
(`MemTotal` 156,576 kB), so `open(/mnt/listed/x)` and the cache database
failed with `No space left on device`; ext4 (65,808) and `guest_test` (64,700)
passed with no room to spare (the cap depends on the size of the modules
archive). Without coverage the same guests peak at 36-41 MiB of
shmem. With 64 MiB more (`plain_cov_extra` in `mem_args_for`, `qemu_test.bzl`)
the three removed tests peak at 66-71 MiB of shmem and 100-116 MiB used of 256.
By CI run 48782633172 the images had grown to 92-94 MiB of shmem at the unit
guests' 256 MiB (cap 108) and 117 MiB at 320 MiB (`MemTotal` 278, cap 139), and
29 tests lost profiles or hit `No space left on device`; `plain_cov_extra` is
now 128, which keeps every one of them under 40% of `MemTotal` in tmpfs (the
share run-qemu.sh warns at). In the sweep of 2026-12-22 the images had grown
again: readdir_boundary_test at 384 MiB had 154 MiB of shmem (cap 177) and
lost a profile to `No space left on device`; `plain_cov_extra` is now 256, as
the sanitizer coverage builds have (`cov_extra`), and the test peaks at the same
154 MiB with 270 MiB available. A coverage run that loses a profile fails
(`run-qemu.sh`, "lost a coverage profile").
Raise `plain_cov_extra`, not one test's `mem`, when the instrumented images
grow: every guest shares them.

Measured peaks (`peak_used`, MiB; KVM, 2026-10-07; ranges are across the
ext4/xfs/btrfs variants) and the allowances (`mem=` plain, `asan_mem=` for
`--config=asan`/`ubsan`, in `test/qemu/qemu_test.bzl`, `qemu_cc_test.bzl` and
`BUILD.bazel`):

| Test | peak plain | peak ASan | `mem` | `asan_mem` |
|---|---|---|---|---|
| unit tests (`qemu_cc_test`) | 22-35 | 52-612 (`dir_cache_fs_test` 612 under ASan, 383 without ReaddirWorkTest, `metadata_cache_test` 224, `backing_test` 187, the rest under 125) | 192 | 640 default; 960 with dcfs; `dir_cache_fs_test` explicitly 1088 |
| boot, cache_permissions, lifecycle, atime, copy, boundary, credentials, create, crash, handles, power, readonly, rename, setattr, release_leak, nfs, passthrough (60-102 plain) | 52-102 | 179-224 (145-190 before the SibylFS files of step 12.18b, 2026-10-17; nfs 221) | 256 | 704 default; explicit allowances override it |
| names, names_random, readdir_boundary, idle_short, pjdfstest (3 shards; idle_long runs on UML, sampled once a second) | 57-75 | 433-570 | 256 | 1280 (idle_short 1024) |
| xfstests (6 shards per file system; step 17.1, 122-123 tests each; `holetest` and `fsx` in shards 3 and 5 hold 460-520 MiB of anonymous memory) | 716-739 at 1024 (min available 231 MiB, no OOM kill; the guest's MemTotal is 971 MiB; at 512 the OOM killer took `holetest`, at 768 min available fell to 33 MiB); `reclaim_scans` is nonzero in shards 3, 5 and 6 (xfstests drops the caches itself and the tests write more than the guest holds), which does not matter here: no check counts held inodes or FORGETs | ASan: 386 (ext4 shard 1), 821 (btrfs shard 11; lowest MemAvailable 161 MiB); UBSan: 228 and 713 (2026-12-16). At 1024 under ASan, xfs shards 4 and 21 were OOM-killed in generic/530 (it opens 45,891 files; the process was 540 MB). Measured at 2048 (2026-12-20, remote executors, `reclaim_scans=0`): 1232 (xfs shard 4, which runs generic/530), 897 (xfs shard 21), 853 (ext4 shard 21); generic/530 alone 1211 (xfs) and 1114 (ext4), its largest process 600-650 MB (`dcfs_hwm` reads 0 in these guests). 1232 plus the 59 MiB kernel reservation, plus 50%, rounded up to 64: 1984, at which shards 4 and 21 ran again (peaks 1223 and 885) | 1024 | 1984 |
| enospc_backing (step 11.4c; ASan measured at 1536, 2026-10-08) | 72-90 | 286-314 ext4/xfs, 486 btrfs (`reclaim_scans=0`; 384 ran out on btrfs in CI) | 256 | 832 |
| enospc_cache (step 11.4c, the same way) | 69-88 | 284-312 | 256 | 704 (the default; 576 was too little for the image, 2026-12-22) |
| fault_* and ACE tests on RAM disks (step 26.17; plain measured at 1024, ASan at 2048; see "RAM disks") | 176-333 (ext4 176-243, btrfs 193-226, xfs 243-333) | 306-519 | 384-576 | 512-832 |
| write | 136-153 | 224-248 | 320 | 768 |
| sibylfs (step 12.18b; 51 scripts, or 526 for the sample, 2026-10-17; `reclaim_scans=0`; 512 under ASan ran out of memory) | 98-139 | 629-690 at 1024 | 320 | 1152 |
| memory (sized by `reclaim_scans=0`, see above) | 104-270 at 576 | 354-478 at 768 | 704 | 832 |
| mount_dcfs_systemd (a Debian cloud image booted by systemd, 5 daemons, step 15.6) | 61-81 | 368-457 | 256 | 768 |
| bench_smoke | 79-87 | 1169-1178 | 256 | 1856 |
| destroy (20000 files, step 6.4b) | 105 | 833 | 384 | 1344 |
| cancel, cancel_inventory (cold 20000-entry listing, steps 22.1-22.2) | 89-93 (`reclaim_scans=0` at 384 for cancel; 256 scans 18073 pages) | 713-745 at 1216 (`reclaim_scans=0`) | 384 (cancel_inventory 256) | 1216 |
| bench_readdir | 157 | 1432-1509 | 320 | 2304 |
| bench_full | 569 | 2697 at 4096 (`reclaim_scans=0`; 3072 was killed by the OOM killer in CI; `dcfs_hwm` 625, five daemons at 410-625 each, see `BUILD.bazel`) | 896 | 4352 |

What fills the memory, in the plain guests: the initramfs (46 MiB of
tmpfs, always), the kernel (about 30 MiB at 1024), the page cache of the
scratch disks (a 320 MiB disk written once adds 25-90 MiB; `write_test`'s
`dd`s 150 MiB), and dcfs itself, which is small (8-11 MiB of `VmHWM`, 16 for
`bench_readdir`, 22 for `bench_full`; `memory_test` and the benchmarks show
slab growing to 140-430 MiB for 100,000 entries, mostly the kernel's dentry
and inode caches for the FUSE and backing trees, reclaimable). sqlite,
pjdfstest and the Debian chroot for `nfs_test` add nothing visible (the
chroot's rootfs is a disk, `nfs_test` peaks at 67 MiB). Under ASan, what
grows is the initramfs (+88 MiB for the runtime and its shared-library
closure, and the sanitizer-built helpers) and dcfs (and the benchmark binary, and each test binary), by a
factor of 40 or more in resident set: 400-620 MiB per daemon once it holds
tens of thousands of objects.

Bazel's resource tag cannot depend on the build configuration, so
`resources:memory:` is the plain allowance + 100 MiB for QEMU's own
overhead (`QEMU_OVERHEAD_MB`) in every build: an ASan run schedules as if
it were a plain one. Run ASan with fewer jobs (`--local_test_jobs=1` or 2).

A test that outgrows its allowance fails visibly instead of hanging:

- the OOM killer's lines are printed by `guest/init` as `MEM-OOM: ...` and
  `run-qemu.sh` fails the run with `ERROR: the guest ran out of memory`
  and those lines (the console's loglevel hides them otherwise);
- a kernel oops, `BUG`, `WARNING` or panic fails the run whatever the test's
  checks said (`run-qemu.sh`, step 23.7): the console shows only the worst of
  them at loglevel 3, so `guest/init` copies the matching lines of the
  kernel log to the end of the serial log as `KERNEL-OOPS: ...` lines
  (real warnings only: the hardware-vulnerability advisories some CPUs
  print at boot, such as AMD's SRSO, contain "WARNING:" and are not
  failures), then the kernel log around the first of them (20 lines before,
  40 after) as `KERNEL-LOG: ...` lines, for the reader (`guest/kernel_oops.h`);
  the one exception is `casefold_tune_oops_test` (`kernel_failure =
  "expected"`, `run-qemu.sh --expect-kernel-failure <its script>`, refused
  for any other script): it reproduces a Linux bug on purpose (below), and
  its oops is tolerated only when the guest itself reports it as `would
  FAIL (kernel: ...)`; a warning or panic still fails it;
- a guest too small for its own initramfs says `Initramfs unpacking failed`
  or panics before init, which `run-qemu.sh` reports as `the guest died
  while booting`;
- anything in between (tmpfs full, ENOMEM) fails the test's own checks with
  a `WARNING` from `run-qemu.sh` if the guest was within 10% of running out.

`bazel test --test_env=DCFS_MEM=<MiB> ...` overrides every guest's allowance
(to measure a test with room to spare, or to see how one fails). To
re-measure after a change: run the tier with `--test_output=all` into a log
(`> .review/NAME.log 2>&1`; or read `bazel-testlogs/**/test.log` with Read
or Grep) and compare the `MEM` lines with the table.

## Under `--config=remote` (BuildBuddy)

`bazel test --config=remote` (`.bazelrc`, `common:remote`; the API key is in
`~/.bazelrc`, never in the tree, and CI never uses BuildBuddy) runs guest tests
on BuildBuddy's executors, which have no `/dev/kvm`: `run-qemu.sh` finds it
unwritable and picks TCG by itself (it prints `using tcg`). The config sets
`--jobs=64` and `--local_test_jobs=2` (the limit for the tests that stay on this
machine, below), and every remote test runs under `//tools:stage`
(`build:remote --run_under=//tools:stage`), which builds the tree CI's sandbox
gives a test and runs it as uid 1001 when it starts as root (`tools/README.md`,
"stage"), so a test that is green on an executor is not red in CI for its files,
paths or user. Every guest test without the tag below now runs under emulation
there: a test that passes under TCG while checking less than under KVM must
carry the tag. `DCFS_FORCE_TCG` is set only by `tcg_boot_test` and
`//dcfs:syscalls_tcg_test`, which test the TCG path itself.

A test that stays on this machine, with KVM (at most `--local_test_jobs` at
a time, and in a plain `bazel test` too), carries Bazel's `no-remote-exec`
tag and a comment naming why:

- its guest reached its own time limit under TCG (timeouts are the
  targets' own and are never raised for a remote run);
- its script or source takes another branch under TCG, skipping a check,
  loosening a bound or shrinking the workload (`cancel_test`,
  `memory_test`; `//tools:no_remote_exec_accel_test` fails
  when an untagged test's own script or source reads the accelerator:
  `DCFS_FORCE_TCG`, `DCFS_ACCEL`, `dcfs_accel`, `/dev/kvm`, the CPUID
  hypervisor signature);
- it needs two vCPUs running at the same time, which is a claim about the
  accelerator: `needs = ["smp"]` (`qemu_test`, `qemu_test_matrix` and
  `qemu_cc_test`; `needs_refusal` in `refusals.bzl` refuses any other need,
  and `smp` with fewer than two `cpus`) makes the macro add
  `no-remote-exec` and a marker, `needs-smp`;
  `//tools:no_remote_exec_budgets_test` fails when a `needs-smp` test lacks
  the tag. russ's rule was "race tests require KVM: the interleavings they
  look for are the hardware's", and he lifted it on 2026-12-13 (row F1510)
  for the six `stress_short` and `stress_long` tests ("1. Yes.") and, the
  same day, for `stress_random_test_xfs` and `_btrfs`, `bench_full_test`,
  `bench_readdir_test` and `bench_write_test` ("Yes"; `stress_random_test_ext4`
  took 3468 s of its 3600 s emulated and keeps the tag): an executor gives a
  test three CPUs, and QEMU's TCG runs each vCPU on a host thread of its
  own. Nobody has measured whether emulation finds the races KVM does.
  No test declares the need today.

A test with two vCPUs and no `smp` need runs remotely like any other: two
vCPUs are for speed, not for parallelism the verdict depends on.

`//tools:cache_trust_test` holds every tag of this kind, and the tags
`external`, `no-sandbox`, `requires-network`, `local`, `no-cache`,
`no-remote-cache`, `no-remote` and `exclusive`, to a line in
`tools/cache_trust_allow.txt`: a reason (a reason that is a time bound or a
measured duration starts `timing:`) and a follow-up row. The list only
shrinks. The guest tests run in the sandbox: none carries `no-sandbox`.

`test_needs.txt` lists what each guest test needs of its machine (smp, kvm,
held budgets, kprobes, kernel modules, real time, ...); `//tools:test_needs_test`
derives what the sources show and fails on a missing, stale or unsorted row.

`formal/trace.bzl`'s trace tests and the tools' tests keep their own
`no-remote-exec` tags. Without `--config=remote` the tag changes nothing.

### Reading the log of a remote test

A remote test that hangs to its limit leaves its guest's log only in
BuildBuddy (its undeclared output). Print it from the invocation id that
`--config=remote` printed (`Invocation ID: ...`):

    bazel run //tools:buildbuddy_log -- INVOCATION_ID //test/qemu:NAME
    bazel run //tools:buildbuddy_log -- INVOCATION_ID //test/qemu:NAME \
        test.outputs/serial.log

The second argument is the target, the optional third the file (`test.log` by
default). The tool calls BuildBuddy's `GetAction` and `GetFile` once each and
reads the API key from `~/.bazelrc` (`tools/buildbuddy_log.h`); it exits 1
when a call fails, naming it and its HTTP status, and 2 on a usage error or a
bazelrc with no key. A file that is not in the invocation is an error that
lists the files it does have.

## CI

`.github/workflows/ci.yml` runs on pushes to main, on pull requests and,
weekly, on a schedule; its header comment and each job's comment are the
reference. The test jobs run the same scripts as a development machine, each
through `bazel run //tools:ci_test_driver` (`tools/ci_test_driver.cc`), which
lists the tests of a size or tag and runs them with `--shard=I/N`:

- `fast` (small tier), `presubmit` (small and medium, three shards), `full`
  (large and enormous, three shards), `asan` and `ubsan` (every tier under the
  sanitizer, three shards each) and `xfstests` (one runner,
  `--tag=xfstests`). The other jobs: `history` (the history
  gate over the pushed range), `coverage` (the coverage gate and the diff
  coverage check), `reproducible`, `mutation-changed`, `osv`, and the weekly
  `noisy`, `sanitizers-weekly`, `xfstests-sanitizers-weekly` and `lock-drift`.
  `docs/testing.md`, "Test tiers and where they run", has the table.
- `.github/ci/prepare.sh` makes `/dev/kvm` usable when the runner has it and
  installs the host tools (README.md, "Host requirements"). Tests that run
  under TCG are visible in the log: `run-qemu.sh` prints `using tcg` and
  `.github/ci/accelerator.sh` counts them.
- Without KVM `ci_test_driver` leaves out the xfs and btrfs shards of the
  QEMU pjdfstest (`rename`, `rename2`, `rest`: under TCG a file system's
  pjdfstest took as long as the one guest limit) and, for the `xfstests` job,
  every xfstests shard. A shard has the class `eternal` ("Guest timeout").
- A failed `bazel test` uploads each test's `test.log`, `test.xml` and
  `test.outputs/` (the guest's `serial.log`).
- The kernels (`DCFS_KERNEL_TARGETS` in `ci.yml`, `.github/ci/`) are built
  once per kernel key (`//tools:ci_kernel_key`) and restored from a cache of
  their own, so a job's test step finds them built.

`bazel run //third_party/act -- -j full` runs a job locally in a container
that has only what a fresh runner has (`third_party/act/README.md`): the way
to find out that a test quietly uses a tool of your machine.

## Coverage

`bazel coverage` (`.bazelrc`, `coverage` section) builds our code with clang's
source-based coverage and collects it from the guests:

- `guest/init`: with `dcfs_cov=<disk>` on the kernel command line it sets
  `LLVM_PROFILE_FILE=/cov/%m.profraw` (one merged file per binary; chrooted
  e2e tests bind-mount `/cov`) and `dump_profraw` tars `/cov` onto that disk
  before the verdict. The serial console moves about 8 KB/s, too slow for
  profiles of a few MB, hence the disk (every guest therefore loads
  `virtio_blk`).
- `run-qemu.sh`: with `COVERAGE_DIR` set and `--cov-*` flags (passed only
  under `bazel coverage`, by `coverage.bzl`) it adds that disk (a raw 256 MiB
  sparse file, the next letter after the other disks), and after the run
  unpacks the tar and calls `scripts/cov-lcov.sh` (`llvm-profdata merge`,
  `llvm-cov export -format=lcov`, external code, tests and `testonly/`
  dropped, `/proc/self/cwd/` paths made relative) to write
  `COVERAGE_DIR/qemu-<target>.dat`, which Bazel's lcov merger folds into
  the test's `coverage.dat` and the combined report. The test's lcov is also
  kept beside the serial log as an undeclared output. The unpacking and the
  script's call are `cov_collect` (`cov_collect.h`), a C++ program both
  runners call. It runs the script as the declared host tools' `sh`
  (`DCFS_HOST_TOOLS`, row F1523) with that directory as PATH, and is built
  without coverage so that its own run leaves no profile in `COVERAGE_DIR`.
- `uml_runner` (rows F1598, F1540): the same flags and the same `guest/init`.
  A UML guest of a time-travel target (which has no QEMU target, so the only
  way of its behaviour; the other `_uml` targets are left out of
  `bazel coverage`, their QEMU target covers them) gets the coverage disk
  after its disks and rootfs as a `ubd` file, or, under `time-travel=ext`, as
  one more vhost-user disk the host program serves (`kUmlExtMaxDisks` counts
  the test's disks only). That disk is outside the schedule and the request
  log (`--unscheduled_disks`): `cut at N` and the TT-REQ lines count the
  test's disks alone, with or without coverage. The tar is on the same kind
  of disk as under
  QEMU, so the guest side is identical; after the boot the runner calls
  `cov_collect`, which writes `COVERAGE_DIR/uml-<target>.dat` (`-bootN` when
  the runner boots more than once). A profile the guest could not write
  fails the boot (`UmlVerdict::LostProfile`). `uml_runner_coverage_test`
  pins this with a fake kernel; the coverage builds give the guest the same
  extra memory as QEMU's (`mem_args_for`).
- Profiles are written in continuous mode (`LLVM_PROFILE_FILE=/cov/%m%c.profraw`,
  with `-mllvm -runtime-counter-relocation` in `.bazelrc`): the counters live
  in the profile file's mapping, so a process killed mid-exit or by SIGKILL still
  leaves a complete profile. This was found the hard way: a test's cleanup
  SIGTERMs the daemon, which may already be writing its exit-time profile, and
  libfuse restores SIGTERM's default action once the session loop ends, so one
  atime_test run in three left a truncated profile (`cov-lcov.sh` now refuses
  such a file, and the test fails). Only a guest that is cut off as a whole loses
  its processes' profiles.

- Counter increments are atomic (`-fprofile-update=atomic` in `.bazelrc`): all
  the daemons of one test share one profile file per binary, so a plain
  increment loses updates and llvm-cov then prints a branch count of 4294967295
  (`docs/coverage.md`, "Known coverage artifacts"; `tools/coverage_gate.cc`
  fails on such a count). `bazel coverage --test_env=DCFS_KEEP_PROFRAW=1`
  keeps each test's profiles under `test.outputs/profraw/`;
  `--test_env=DCFS_FORCE_CPUS=<n>` overrides the vCPU count.

- A fork must not return in both processes (`dcfs/fork_split.h`): the two
  processes share the counters, a function entered once and left twice breaks
  the flow conservation llvm-cov derives counts from, and a branch gets a
  negative count (4294967295 and its sums, `docs/coverage.md`, step 26.14f).
  `scripts/cov-lcov.sh` fails a test whose lcov has a count of 2^31 or more,
  naming the lines.

Self-checks: `//test/qemu:coverage_pipeline_test` runs an instrumented
fixture through the same `cov-lcov.sh` and requires the function that ran to
have hits and the one that did not to appear with 0 hits (`check-lcov.sh
--zero`); `.github/ci/coverage.sh` runs `check-lcov.sh` over the combined
report so an empty report fails CI.

## Gates and their self-checks

Step 26.1: every enforcement target (a gate: a test or check that rejects
something) ships a committed self-check test that verifies the gate actually
rejects known-bad input, so gates cannot rot into vacuous passes. Examples:
pjdfstest passed while busybox's `tail -1` didn't exist; ASan `bench_smoke`
passed while dcfs was OOM-killed; `quiesce_daemon` never waited because `usleep`
was missing. Each gate below has a self-check target that must fail when its
gate is disabled.

| Gate | Self-Check Target |
|------|-------------------|
| run-qemu.sh MEM-OOM detection | `//test/qemu:run_qemu_verdict_test` |
| run-qemu.sh MEM line presence | `//test/qemu:run_qemu_verdict_test` |
| run-qemu.sh boot failure detection | `//test/qemu:run_qemu_verdict_test` |
| run-qemu.sh kernel failure detection | `//test/qemu:run_qemu_verdict_test` |
| run-qemu.sh mkfs tool path validation | `//test/qemu:run_qemu_mkfs_test` |
| run-qemu.sh `--boots` (every boot a full run, the first failure stops) and `--systemd-image` (overlay, root partition, Bazel-built qemu-img) | `//test/qemu:run_qemu_verdict_test` |
| run-qemu.sh disk-spec fourth field (ext4 only) | `//test/qemu:run_qemu_mkfs_test` |
| run-qemu.sh `--ram-disks` (26.17: no image, no mkfs, no drive, sizes in bytes on the command line; refused with `--power-cut`, `--boots`, `--rootfs`, `--systemd-image`, `--unit`, mkfs options and a size it cannot read; `DCFS_RAM_DISKS` is 0 or 1), and the time line counting QEMU's CPU, not the mkfs's | `//test/qemu:run_qemu_ram_disks_test` (fake qemu and mkfs) |
| the memory warning leaves out the RAM disks' tmpfs (26.17) | `//test/qemu:run_qemu_verdict_test` (canned MEM lines with and without `peak_ramdisks`) |
| a test's disks are RAM disks (26.17: loop device over the capped tmpfs, size, filesystem, rotational, ext4 inode tables marked zeroed and the checked-in profile used, `sectors_read` and `device_sectors` by device) | `//test/qemu:ram_disks_test` in the guest; `//test/qemu:ram_disks_lib_test` runs the real verdicts (`guest/ram_disks_lib.sh`) over canned values, each check failing alone for the value it judges |
| require_commands (missing applets in guest) | `//test/qemu:require_commands_test` (sources the real `guest/lib.sh`) |
| xfstests-expected-failures (an unlisted failure, a listed test that passes, does not run or times out, an unlisted timeout, a "not run" test that is not on the notrun list or whose reason changed, a listed "not run" test that runs, a test with no result, a run in which fewer than an eighth of the tests ran) and xfstests-lists (reasons, duplicates, unknown tests, a test in two lists or in a list but not run by the set) | `//test/qemu:xfstests_gate_test` (sources the real `guest/xfstests_lib.sh`, which `xfstests.sh` calls, under the pinned busybox ash and gawk) |
| the xfstests tag (a target of the shards that lacks it would run in the full and sanitizer jobs too) and the test selection that leaves it out | `//test/qemu:xfstests_tags_test`, `//tools:ci_test_driver_test` |
| the xfstests runtime has every library its programs need and every program `common/config` makes fatal | `//test/qemu:xfstests_runtime_test` (it also checks a bash without its readline and a missing program) |
| pjdfstest tooling health (the tail -1 lesson) | `//test/qemu:pjdfstest_<shard>_native_test_<fstype>`: a run on the backing must give exactly the listed failures and the check counts of `guest/pjdfstest.checks` |
| sibylfs-suite-sane (the checker allows at least half of the backing file system's traces and gave every trace a verdict) and the regressions of the differential test (12.18b), with the exit statuses of `sibylfs_report` that `guest/sibylfs.sh` reads | `//test/qemu:sibylfs_report_test` (made-up verdicts and files on the host; exactly half passes, one less fails, a trace without a verdict fails on either side, and a failed check, an insane run and a malformed input map to 1, 2 and 3) |
| the script selection (a misspelled, empty or out-of-range one is refused; the shards cover the suite) and `no_out_of_band` (the shared out-of-band check of `guest/lib.sh`) | `//test/qemu:sibylfs_lib_test` (the real `guest/sibylfs_lib.sh` and `guest/lib.sh` under the guest's busybox over canned input) |
| the SibylFS wrapper's verdicts (accepted, rejected, no verdict), the tools end to end (a real run accepted, the same trace doctored rejected) and the account commands `fs_test_posix` runs (12.18b) | `//test/qemu:sibylfs_selftest_test` (a guest: the real tools need root) |
| required kernel options | `//third_party/linux:qemu_6_18_config_test` |
| dcfs_8_test (man page sections/flags) | `//man:dcfs_8_test_self_check` (runs the real `dcfs_8_test.py`) |
| flags_consistency_test (README/main.cc match) | `//man:flags_consistency_test_self_check` (runs the real `flags_consistency_test.py`) |
| sbom_test (pins have SBOM entries) | `//tools/sbom:sbom_test` (test_every_pin_has_an_entry, test_pins_json_entry_removed_fails) |
| ownership_test (Debian image root ownership) | `//third_party/debian:mkrootfs_test` (its `--skip-ownership` control image must be user-owned, the real one root-owned) |
| rootfs_invariant_test (Debian rootfs matches tar) | `//third_party/debian:rootfs_invariant_self_check` (imports the real `header_problems`) |
| the C++ toolchain is the pinned clang (7.1) | `//tools:toolchain_test` (its own cases: a gcc and a wrong-version clang info file must be rejected) |
| the coverage report has coverage in it (7.2) | `//test/qemu:coverage_pipeline_test` (an instrumented fixture: the function that ran has hits, the one that did not shows 0 hits; an empty lcov, a missing source and a covered function claimed uncovered are rejected by `check-lcov.sh`) |
| the toolchain takes nothing from the host but glibc's runtime (7.1b: include list, C library files, configuration file, loaded libraries) | `//tools:toolchain_hermetic_self_check_test` (the real checker over a good probe and one probe per leak: a host include directory, a host `libc.a`, a host `libxml2` loaded, a second configuration file) |
| the LLVM unpacking keeps what `toolchains_llvm` needs (7.1b skip list) | `//third_party/llvm:extract_test` (the real `extract.py` over a release-shaped archive: nothing the template or its tool list names is skipped, what is skipped is not written, no written link dangles, a wrong prefix fails; with `clangd` back in the skip list it fails naming it) |
| a dynamic guest binary's libraries come from the sysroot (7.1b) | `//test/qemu:mkinitramfs_test` (libc and the interpreter equal the sysroot's; a failing readelf and a library missing from the sysroot fail the script) |
| the shipped outputs are reproducible (26.12) | `//tools:repro_compare_self_check_test` (the comparison over a binary that embeds the build date: identical files pass, two builds at different times fail and the report names the date string); the gate is `bazel run //tools:reproducible_build` (CI job `reproducible`) |
| `dcfs/*.cc` coverage does not fall below the committed baseline (8.1; a rise passes with a note naming the new baseline) | `//tools:coverage_gate_test` (the real gate over canned lcovs: below fails with the numbers, equal and within 0.1 pass, 0.1 above passes with the note) |
| every line and branch a change adds or touches has a hit in the coverage report or is listed in `docs/coverage.md` (25.39a) | `//tools/diff_coverage:diff_coverage_test` (the real check over an lcov file and diffs: an uncovered new branch, line, dead block and unknown new file refused naming file and line; a covered change, a listed line, a deletion and an untouched uncovered line accepted) |
| banned symbols in `//dcfs:main_static` (26.8; the crash symbols since 25.9b) | `//tools:banned_symbols_self_check_test` (the real checker and deny list over a program that calls `realpath`; an allow line's `via` silences only the functions it names, and never a reference from data) |
| the ASan build reports and dies (C++ runtime linked, 7.1) | `//dcfs:asan_runtime_test` (only under `--config=asan`: alloc-dealloc-mismatch must kill the process) |
| the UBSan build reports and dies (7.4) | `//dcfs:ubsan_runtime_test` (only under `--config=ubsan`: a signed overflow, a misaligned load and a vptr misuse must each kill the process; the vptr one failed to die until `-fsanitize=vptr` was named) |
| a sanitizer build's guest says so on its command line, which leaves the run out of the budgets (26.37) | `//dcfs:sanitizer_cmdline_test` (only under `--config=asan` and `--config=ubsan`: `/proc/cmdline` has the `dcfs_sanitizer=` word of the sanitizer the binary was built with) |
| the fault-injection harness injects (11.1) | `//test/qemu:fault_selftest_test` (each mode of `guest/fault_lib.sh` on a filesystem over the wrapped disk; with `fault_table` answering `healthy` for every mode, 6 of its checks and the checks of all three failure tests below fail) |
| a power cut's first boot has a verdict (11.2) | `//test/qemu:run_qemu_verdict_test` (fake QEMUs: no marker, the marker only inside another line, a failed check, an oops on the console, a `KERNEL-OOPS:` or `MEM-OOM:` line (the guest prints the kernel log's failures and OOM-killer lines itself before the marker, from `guest/lib.sh`, whose OOM pattern the test checks is `guest/init`'s; the kernel-failure pattern is `kernel_oops`'s, checked by `//test/qemu:kernel_oops_test`), an invariant violation, a QEMU that ended on its own: each fails; QEMU must die of our SIGKILL, status 137) |
| the kill-mode cut keeps what was synced and loses the rest (11.2) | `//test/qemu:fault_power_kill_test_ext4` and its xfs and btrfs variants (the `before` scenario: a file synced before the cut must survive it and a file written after must not) |
| the cache database's crash oracle can fail (12.14) | `sqlite_durability_test`'s in-run self-checks: `oracle-refuses-a-commit-kept-after-a-lost-one` (a forged WAL that opens), `oracle-refuses-a-lost-synced-commit`, `log-apply-agrees-with-replay-log` (every epoch), `some-state-kept-a-later-frame` (the reordering reached SQLite); `sqlite_durability_lib_test` (every write of an epoch, the first included, reaches its crash states) |
| the ACE checker can fail (11.2) | `fault_ace_a_test`'s `fixtures` kind (a persistence point that was not made, and a name added behind dcfs's back, must each be reported) and `fault_power_test`'s `comparison-detects-*` checks (a name, a mode, a link count) and `snapshot-sees-contents` |
| the fsstress/fsx test's checks (11.2b: tree digests, fsx's A-OK line and disabled set, fsstress's successes and EIO, the random seed) | `//test/qemu:stress_checks_test` (the real `guest/stress_lib.sh` under the guest's busybox over trees differing in one byte, a mode, a name, a symlink target, an mtime, an xattr or a file type, empty trees, and fsx and fsstress logs that are bad, short, empty, all-failed or EIO; with the success count made to count failures, it fails on the all-failed log) |
| the noisy run's knob takes effect (26.14e: sysctls, vCPUs, command-line word) | `//test/qemu:kernel_mode_test` (the real `guest/kernel_mode_lib.sh` over canned `/proc` trees: each mode rejects a guest of the other and every single departure), `//test/qemu:run_qemu_verdict_test` (`DCFS_NOISY` to `-smp` and `dcfs_noisy=1`), and the pair `quiet_kernel_test` / `noisy_kernel_test`, each failing under the other mode (the noisy job runs the second first) |
| the identity oracle (26.14e: same object or ESTALE, never something gone) | `//test/qemu:identity_oracle_test` (the real `identity_check` over a fake `testutil`: a different object, another type, a ghost, a recycled backing inode, ENOENT, EIO, garbage and an empty answer are each rejected; ESTALE passes) and `fault_ace_mixed_test`'s `mixedfixtures` kind (a tampered handle record, and a file removed behind the running daemon, must be rejected by the real oracle) |
| the noisy job's summary lists failed and flaky tests (26.14e) | `//tools:noisy_report_test` (canned build events: failures, flakes and timeouts listed, a clean run said clean, a damaged file an error, only findings' logs copied) |
| coverage is the same in two runs of one commit (26.14: line and branch status per file, per test) | `//tools:coverage_diff_test` (the real `coverage_diff.py` over canned lcovs: identical pass; a line or branch covered in one run only, or missing, fails naming file and line; counts differ only under `--exact`; per test it names the test that differs) |
| shipped dependency golden (26.9) | `//tools:shipped_deps_self_check_test` (the real comparison over a golden with a line removed) |
| repository shape: third_party READMEs, guest scripts used, DISABLED_ checks listed (26.13), no bare `sleep` in a guest script beyond the shrinking list (15.6b) | `//tools:repo_shape_self_check_test` (fixture trees with a missing README, an unreferenced script, an unlisted check) |
| commit subjects on the CI push range (26.13) | `//tools:commit_subjects_test` (canned subject lists through the real `//tools:commit_subjects`) |
| syscall-trace goldens and budgets (26.3, 26.4: the reducer, the golden comparison, the budget comparison) | `//test/qemu:strace_lib_test` (the real `guest/strace_lib.sh` over canned strace output, including a golden that differs and an interruption point's `poll` of `/dev/fuse`) |
| runtime invariant checks (26.2: each invariant the checker enforces) | `//dcfs:dir_cache_fs_test`'s `DirCacheFSDeathTest.*` (each breaks one invariant on purpose and expects the abort naming it) and `InvariantChecksReportAsAStatus` |
| run-qemu.sh invariant-violation verdict (26.2) | `//test/qemu:run_qemu_verdict_test` (a canned `DCFS-INVARIANT-VIOLATION` line fails the run; the words mid-line do not) |
| fast and presubmit tiers boot the checking build (26.2) | `//test/qemu:invariant_checks_on_test` (a small test whose daemon must say `invariant checks: on`) |
| interruption points (Phase 22: an interrupted request replies `EINTR` at its next interruption point) | `//dcfs:dir_cache_fs_test`'s cancellation tests (a fake interruption source, and a forged `FUSE_INTERRUPT` read by the real `SessionLoop`) and `//test/qemu:cancel_test`; without the interruption points the harness tests fail, and `cancel_test`'s interrupted listing took 12.1 s after the signal (the population's 13.6-19.5 s in `cancel_inventory_test`) |
| fault sweep: every backing call site a short workload reaches, failed once (26.6) | `//dcfs:dir_cache_fs_fault_sites_test`'s `FaultSitesTest.SweepReportsABrokenInvariant` (an iteration that breaks an invariant is reported, naming the site it failed) |
| slopes: every operation class's steps, transactions, WAL fsyncs and backing syscalls at N = 100 and 1000 bounded by a * N + b (26.4b) | `//dcfs:dir_cache_fs_slope_test`'s `SlopeTest.AnExtraCostPerOperationIsCaught` (two more statement steps per create exceed the bound) |
| FUSE requests per user-level operation (26.4b: `guest/request_budgets.txt`) | `//test/qemu:request_lib_test` (the real `guest/request_lib.sh` delta over canned counter snapshots, and a request count above its budget failing) |
| the guest's cost accounting (26.17: the CPU of the cgroup the daemon is started in, read in microseconds, and `cost_exec.sh`, which joins it before the exec) | `//test/qemu:cost_report_test` (the real functions of `guest/init` over canned cgroup files: a missing cgroup is an error, not 0; the command runs with its arguments intact and its own pid in `cgroup.procs`; not at all if the cgroup cannot be joined; `lib.sh`'s reader is `init`'s) |
| the load-starvation flag (26.17: the host's CPU pressure over the run's wall time, 20%) | `//test/qemu:run_qemu_cost_test` (a fake clock and a pressure file moved by the fake qemu: 30% and 20% flag a run in the time line and the verdict, 19% does not, a failing run and one without a MEM line carry it, a host without the file has none and says so) and `//test/qemu:run_qemu_verdict_test` (the first boot of a power cut carries it) |
| the xfstests cost lines (26.17: the daemon's CPU and the disks' I/O per test; the comparison with the native run; the notrun list read from them) | `//test/qemu:xfstests_costs_test` (canned dcfs and native logs: the numbers of a line, the order, extra time and how much of it is CPU, a test native did not run, a log from before the lines refused; the command line) and `//test/qemu:xfstests_notrun_test` (a log of the new form gives the list, the old form gives nothing); the guest script itself is run by the `xfstests` job, and by `xfstests_dev_test_<fstype>` (`manual`) |
| the disks' I/O is counted (26.17: `cost_disk_counts` and `cost_cgroup_io`, which no budget could notice failing, since a count below its budget passes) | `//test/qemu:boot_test` and `//test/qemu:ram_disks_test` (`cost_selfcheck`: a direct write of 1 MiB must show in the counters of a virtio disk, a SCSI disk (`boot_test`'s) and a RAM disk and in the cgroup's `io.stat`; with the disks' glob pointing at nothing both fail, saying `disks reads=0 writes=0 ...`), `//test/qemu:cost_report_test` (the sums, the difference of two readings and the cgroup's counts over canned files, other devices left out) and `//test/qemu:run_qemu_cost_test` (a COST line whose disk counts are `reads=?` fails) |
| CPU time and the disks' and the daemon's counts are reports, never a verdict | `//test/qemu:run_qemu_cost_test` (fake qemu and canned serial logs through the real `run-qemu.sh`: a large CPU count passes without a load-starved mark; the CPU line `dcfs CPU ... (reported, not held)` is printed on noisy, TCG, ASan, UBSan, coverage and load-starved runs; the disks' and the daemon's counts are printed as reports and fail nothing) and `//test/qemu:strace_lib_test` (the hang-guard tolerance arithmetic) |
| the TLA+ model passes its mechanical checks (12.27a: every constant a configuration needs assigned, every action's frame complete, no orphaned property, no undefined name; what the checks cannot read is a finding) | `//formal/spec_check:spec_check_self_check_test` (the real checks over committed known-bad modules, one per failure, with the exact file, line and name each must report, the 22.5 case (a constant of an extended module) included, and known-good ones; a module SANY rejects, a configuration TLC rejects and a recursive action fail closed) |
| `check_cold` / `quiesce_daemon` (guest helper, not a gate of its own) | a helper whose gate, `quiesce_daemon`'s wait, is exercised by `//test/qemu:release_leak_test` and the `written-forgotten` check of idle (`guest/idle.sh`): both fail if the daemon is not quiesced |

A gate without a self-check is a review finding: the review checklist asks
whether every gate in the tree has a self-check, and if not, why not.

## Fault injection (Phase 11)

`guest/fault_lib.sh` wraps a disk in a device-mapper device and switches its
table live (`dmsetup suspend --nolockfs`, `load`, `resume`): `healthy` (a
linear table), `error-writes`, `drop-writes`, `error-reads` and `error-io`
(dm-flakey with its `error_writes`, `drop_writes` and `error_reads`
features and an up interval of 0, so every I/O is in a down interval) and
`dead` (dm-error). `fault_wrap NAME /dev/vdb` makes `/dev/mapper/NAME`
(mount that, not the disk); `fault_mode NAME MODE` switches it;
`fault_unwrap NAME` removes it. A test declares `modules = ["dm_flakey"]`
(dm-error is in dm-mod). `dmsetup` is Debian's `dmsetup` package
(`//test/env:dmsetup_root`: `usr/sbin/dmsetup` and `libdevmapper`, installed
by `mkinitramfs.sh` at their Debian paths), in every e2e initramfs but the
traced one.

An error shows up later than the table switch, because a filesystem's writes
go to its page cache and journal: an fsync, a `sync` or the journal's own
commit meets it, and ext4 then aborts its journal and remounts read-only
(`touch` fails with EROFS). `drop-writes` is the power cut: writes complete
and are lost, so after the filesystem is unmounted (its own writes dropped)
and mounted again on a healthy table it holds exactly what had reached the
disk. `guest/fault_dcfs_lib.sh` builds dcfs on two such disks (backing at
`$SRC`, cache database at `/cache`): `fd_cut` drops writes on both at one
instant (a power cut is one instant), `fd_restore` brings both back, and
`fd_freeze`/`fd_thaw` (FIFREEZE) hold the daemon inside a phase, since a
mutation blocks in its first write to a frozen filesystem: a frozen backing
filesystem holds a create in phase 2 with phase 1 durable in the cache, a
frozen cache filesystem holds it in phase 3 or in the sync point's clearing
of the dirty set. `fd_blocked` waits until the daemon is held (state D, in a
syscall on a descriptor under the path given, three looks in a row: a
`syncfs` waiting for its I/O is in state D for a moment too), and fails when
the request's client has ended without that.

| Test | What it injects | What must hold |
|---|---|---|
| `fault_selftest_test` | each mode on a plain filesystem | the mode does what it says |
| `fault_backing_test` | backing write errors until the journal aborts, then a create | the error goes back; the name is not served; the daemon lives; after a restart the dirty rows are recovered and the served tree matches the backing filesystem |
| `fault_lookup_test` (C++, `guest/fault_lookup_test.cc`) | backing read errors during a cold lookup | the backing filesystem's own lookup fails (the lookup is cold); dcfs's replies EIO; nothing is recorded as present or absent (the lookup after healing answers the truth); the daemon lives |
| `fault_cache_test` | cache-disk write errors during a create's phase 1; the cache filesystem aborted, then a periodic sync point | the mutation never reaches the backing filesystem; the dirty set survives the failed clearing; after a restart everything served matches the backing filesystem and mutations work |
| `fault_recover_test` | each failure mode (backing reads, writes, both, no device) over every operation class (11.3) | the error goes back, the database never says the operation succeeded, after the recovery the same operations work and the served tree is the backing filesystem's |
| `fault_power_test`, `fault_power_kill_test` | a power cut (drop-writes, or a real kill of QEMU) before a create, between phases 1 and 2, between 2 and 3 (backing durable), after the cache has what the backing filesystem lost ("cache ahead"), and inside a sync point | after a restart every entry served matches the backing filesystem (type, size, mode, listings), and the recovery names the dirty rows that survived; a comparison that never differs would pass everything, so the last check adds a name behind dcfs's back and requires the comparison to fail |

Step 11.6 (`fault_freeze_test`, `guest/fault_freeze.sh`, medium on every
filesystem; `testutil fsfreeze` and, new, `testutil sql` for a read-only
query of the cache database while the daemon is held) measured a frozen
backing filesystem. The `freeze-table:` lines of its log are:

| Request, backing filesystem frozen | Nothing held | A mutation held |
|---|---|---|
| stat of a cached name, readdir of a filled directory, lookup of an absent name, open for read or write, read through passthrough | answered | blocked behind it |
| write through passthrough | blocks the client (the daemon is not involved); the daemon serves the rest | (n/a) |
| create, mkdir, unlink, rename, chmod, setxattr, truncate | blocked in the backing syscall (the daemon in state D); record unknown and dirty meanwhile; complete after the thaw | (the held one) |
| a sync point (`syncfs` of the frozen filesystem) | runs, returns at once, clears the dirty set | cannot run |
| `SIGTERM` | the daemon exits within 100 ms, recorded clean | waits for the thaw; the clean flag is then left unset (the held create's file is still open) and the next start recovers its dirty entry |

Each blocked check is "still running when the thaw happens, then completes".
The cut while a rename or an unlink is held is `fault_power_kill_test`'s
`frozen_rename` and `frozen_unlink` (and `fault_power_test`'s).

Step 11.3 (`fault_recover_test`, `guest/fault_recover.sh`; medium on every
filesystem, about 45 s each) closes the gap table below. Per failure
mode it makes a tree of its own on the backing filesystem, primes dcfs's cache,
drops the kernel's caches, injects the failure, runs every operation through
dcfs, reads the cache database with `testutil sql` while the daemon is idle,
lets the device recover and runs the same operations again:

| Failure mode | What is injected | The device recovers by |
|---|---|---|
| `error-reads` | dm-flakey `error_reads` | the table back to healthy; a remount if the filesystem stayed failed |
| `fsynced-then-error-reads` (ext4 only) | one block written and fsynced with no `sync`, then dm-flakey `error_reads` | the table switched to healthy; the run fails if ext4 needed a remount (`fsynced-then-error-reads-recovered-without-remount`) |
| `error-writes` | `error_writes`, a change, `sync` (then a `touch` fails) | healthy table, remount, restart |
| `error-io` | `error_writes` as above, then both | the same |
| `dead` | `error_writes` as above, then dm-error | the same |

A cell has one of three outcomes, printed as the `TEST` line:

- **asserted** (PASS): the operation returned an error that is not ENOENT or
  ESTALE; or it created, removed or renamed something and the database never
  says it succeeded (a created name present, a removed or renamed name absent,
  a failed listing complete, the new mode valid, a link count of 2, an xattr
  present; no name that exists is recorded absent: a missing row in a
  directory not marked complete is the unknown record). The record checks
  read the database whatever the reply was.
- **truth-only** (PASS or SKIP): a fill (lookup, getattr, readdir) answered the
  truth from a cache the filesystem still has. With a read that reached the
  device (`sectors_read` of the dm device changed) it is a PASS; with none it
  is a SKIP, because no failure was met. At least one fill per read-failing
  mode must return an error (`<mode>-some-fill-fails`).
- **skip**: a chmod, a setxattr, a fsync that worked and a writable open that
  worked needed no device I/O (SKIP "no failure was met"; the record checks
  still run). Every reply of ENOENT or ESTALE for a name that exists is a
  FAIL (step 11.3b; before it, xfs had 18 to 23 such cells, then SKIPs).

After the recovery the same operations succeed, their effects are on the
backing filesystem, the daemon lives (the checking build aborts on a broken
invariant) and the tree dcfs serves equals the backing filesystem's. A writer
holds a file open with a dirty page across the injection, so that `testutil
fsync` meets the failure; the record of an inode open for writing is unknown
meanwhile.

Gap table (12 operation classes by 5 failure modes = 60 cells, on ext4 only: the
other filesystems run four modes; a write failure's "window" is its
`error-writes` cell: a shut-down filesystem does not recover by itself). Before
11.3 two cells had a check, one (readdir by error-reads) a partial one, and 57
were gaps; all 60 now have checks (names `<mode>-<name>`), of which the first
named is the cell's failure-met check:

| Operation | Covered before 11.3 | Checks of `fault_recover.sh` | Cell outcome |
|---|---|---|---|
| lookup fill | `fault_backing:lookup-read-error-replied`, `lookup-after-heal-present` (error-reads only; now `fault_lookup_test`) | `lookup-fails`, `lookup-not-recorded-absent`, `lookup-after-recovery` | truth-only: pass on an error; SKIP if answered without a device read |
| getattr fill | gap | `getattr-fails` (a stat of the link's target after the failed link and a cache drop, a process holding `ln` so only the target is looked up: the target's inode has an inode-table block of its own, so its refresh failed and the row says attributes unknown (`attrs_valid` 0); where reads fail the stat must reach the device and say `I/O error`, never ENOENT or ESTALE, and with the row valid the cell fails; where reads work or btrfs pins the inode it answers, a pass), `getattr-record` (a stat of the chmod's target: the truth, from the row), `setattr-name-not-recorded-absent`, `getattr-after-recovery` | asserted (the first), truth-only (the second: it follows a chmod that may have worked) |
| readdir fill | `fault_backing:listing-after-heal` (error-reads only, after the heal; now `fault_lookup_test`) | `readdir-fails`, `readdir-not-marked-complete`, `listed-names-not-recorded-absent`, `readdir-after-recovery` | truth-only; the first readdir after a failing read replies EIO (ESTALE before 11.3b) |
| create | `fault_backing:create-error-replied`, `-name-not-present`, `-listing`, `restart-recovers-dirty` (error-writes only) | `create-fails`, `create-not-recorded-present`, `create-after-recovery` | asserted |
| mkdir | gap | `mkdir-fails`, `mkdir-not-recorded-present`, `mkdir-after-recovery` | asserted |
| unlink | gap | `unlink-fails`, `unlink-not-recorded-absent`, `unlink-after-recovery` | asserted |
| rename | gap | `rename-fails`, `rename-source-not-recorded-absent`, `rename-target-not-recorded-present`, `rename-after-recovery` | asserted |
| setattr | gap | `setattr`, `setattr-record-is-the-new-mode` or `setattr-new-mode-not-valid`, `setattr-after-recovery` | skip where it worked (ext4 before the abort); asserted records; EIO on xfs/btrfs (11.3b) |
| setxattr | gap | `setxattr`, `setxattr-not-recorded-present` or `-succeeded-not-recorded-absent`, `setxattr-after-recovery` | as setattr |
| link | gap | `link-fails`, `link-not-recorded-present`, `link-count-not-valid-as-2`, `link-after-recovery` | asserted |
| symlink | gap | `symlink-fails`, `symlink-not-recorded-present`, `symlink-after-recovery` | asserted |
| write-through data | gap | `data-attributes-not-valid-while-open`, `data-fsync-fails`, `data-open`, `data-after-recovery`, `failed-write-inode-still-dirty` (after a failed fsync and an in-place recovery); `effects-on-backing` and `served-equals-backing` close every mode | `data-fsync-fails` asserted but in `fsynced-then-error-reads`, where the fsync works (a SKIP); `data-open` writes a byte in a cold page and is asserted |

What the filesystems answer (the `fault_recover:` lines of the logs): ext4 fails
a read with EIO and, once its journal has aborted, answers every change with
EROFS (an fsync through dcfs: EROFS; a chmod that only needs the journal may
still work before the abort); after a read error on a block bitmap it refuses to
allocate in that group with EUCLEAN until it is mounted again
(`data-after-remount`). xfs and btrfs answer EIO to every change and stay failed
once the device is back: every mode needs the remount, and only ext4's
`error-reads` and `fsynced-then-error-reads` recover in place. A cold inode that
xfs or btrfs cannot read makes `open_by_handle_at` fail with ESTALE. dcfs used
to forget the row and reply ESTALE (the first readdir) or ENOENT (a chmod, a
stat or a setxattr of a name that exists); since step 11.3b it looks the name up
through the parent's descriptor and replies EIO, keeping the row (attributes
unknown), unless the name is gone or names another handle.

A btrfs inode read that fails warns in the kernel (`btrfs_destroy_inode`,
`fs/btrfs/inode.c`, Linux v6.18): a directory whose inode item was updated
only in memory (a relatime atime update from a listing) takes
`btrfs_fill_inode`'s fast path with `index_cnt = -1`, and when the on-disk
read then fails `iget_failed`'s `make_bad_inode` makes it `S_IFREG` and
`btrfs_destroy_inode` reads `index_cnt` as `csum_bytes` (shared storage
since v6.11): a spurious warning, not a data bug
(`docs/plan/notes/kernel-bugs-2026-10-09.md`). The
harness fails a boot on a WARNING. `fault_recover_test_btrfs` therefore pins
every inode of its tree (`O_PATH` descriptors on the files, working directories
on the directories), and its failures meet metadata, never an inode read, so
the ESTALE path is not exercised there. `fault_recover_btrfs_unpinned_test` is
the same script without the pinning (`dcfs_pin=0` on the kernel command line),
with `kernel_failure = "expected"` (`run-qemu.sh` tolerates exactly that
warning, and only if the guest reports it as `would FAIL (kernel: ...`, which
the `DISABLED_BTRFS_FAILED_INODE_READ_WARNS` check does): its log has the
ESTALE and ENOENT replies and the warning on record, and
`run_qemu_verdict_test` checks the tolerance. A fixed kernel logs no warning
and the test passes.

`fault_selftest_test`, `fault_freeze_test` and `fault_recover_test` (the
three file systems each; not `fault_recover_btrfs_unpinned_test`, whose
expected kernel failure UML does not carry) run on UML with
`time_travel = "ext"` only, as `_uml` targets, since 2026-12-19: no QEMU
run, so the QEMU kernel's own block layer under dm-flakey and `fsfreeze` is
not exercised. The probes' waits (`PROBE_WAIT`) are the guest's virtual
time, which jumps when the guest is idle: the three tests took 10, 20 to 31
and 44 to 46 s of guest time on QEMU
(about 10, 19 to 21 and 27 s of it idle, measured 2026-12-19) and take 1.4,
6 to 7 and 10 to 32 s a boot now (btrfs 32 s: its mkfs and checks are CPU,
not waits). They were `ram_disks` on QEMU; a time-travel guest serves its
disks from the host's images (vda is a raw 16M spare, which
`qemu_test_matrix` adds), as `DCFS_RAM_DISKS=0` did, which the script's
verdicts never depended on. Two things followed from a clock that does not
run while the guest works: on ext4 `fault_recover.sh` writes back (`sync`)
what its priming dirtied before it injects the failure (the journal keeps a
directory block dirty, and a dropped cache does not drop it, so a failure
never met it), and `fault_freeze.sh`'s blocked probes are blocked while the
guest is idle, which is when the clock moves. `fault_freeze_test` cannot
produce a coverage report on either guest (the counter-underflow refusal of
`cov-lcov.sh`, on QEMU too).

Not covered: a failure that starts during a mutation (the freeze tests and
the fault sweep of `//dcfs:dir_cache_fs_fault_sites_test` cover phases);
`error-writes` as a window. After a failed write-back, the size dcfs
recorded from the filesystem's cached inode can differ from the size of the
inode re-read from disk once it is evicted: the in-place comparison compares
that file on its own, prints the difference, and asserts that the inode is
still in the dirty set and that the writer's fsync failed
(`failed-write-inode-still-dirty`); a restart's recovery makes it equal. The
limit is in the user-facing README's Limitations.

How these checks were shown to fail: with `inject` a no-op, 98 checks of the
ext4 run failed (every mutation succeeded, and the database said `present`,
`absent` and a link count of 2); inverting two record assertions failed them
with the database's real answers (`''`, no row in a directory not marked
complete, and `norow-incomplete`). The shipped script has neither change.

Step 11.2 added three things:

- **The tests over three backing filesystems.** `fault_backing_test`,
  `fault_cache_test` and `fault_power_test` are `qemu_test_matrix` (ext4
  small, xfs and btrfs medium); the cache disk stays ext4. A failed xfs
  answers every access with EIO and a failed btrfs lists nothing, so
  `fault_backing` requires that dcfs's listing equal the backing
  filesystem's own and never show the failed create.
- **Real power cuts** (`fault_power_kill_test`, `run-qemu.sh --power-cut`). The
  same `guest/fault_power.sh` and checks as `fault_power_test`, with the cut a
  real one: per scenario two boots over the same disk images, the first until
  the guest prints `DCFS-POWER-CUT-NOW`, at which the host kills QEMU (SIGKILL:
  no flush, no shutdown); the second, without formatting, runs the checks. A
  killed QEMU keeps every write the guest completed to a disk and loses the
  guest's page cache, which is the state `drop-writes` models, so the two tests
  passing the same checks, on all three filesystems, shows that the model and a
  real kill agree at these five points. Neither loses a write the disk
  acknowledged without a flush, so what a missing FLUSH or FUA could reorder is
  not tested. Boot 1 is held to the verdict rules of any boot (a failed check, a
  kernel failure, an invariant violation, a guest out of memory before the
  marker fail it, and QEMU must have been running at the marker and been killed
  by us, not by the time limit), and the `before` scenario is the witness that
  the kill keeps what the guest synced and loses what it did not: a file fsynced
  on the backing filesystem must be there in boot 2, one written afterwards must
  not. The 2n boots of a test have its one time limit between them: each takes
  what is left of it, and none is started with only the teardown's minute left.
  Coverage of each boot 2 is written under its own name. The `ahead` scenario
  needs no drop on the backing disk here: the journal's commit interval is made
  long (`-o commit=600` where the filesystem takes it) so the creates are still
  in its running transaction.
- **ACE-style sequences** (`fault_ace_a_test`, `fault_ace_b_test`,
  `fault_ace_fs_test`, `guest/fault_ace.sh`): sequences of one or two
  operations from `create mkdir unlink rename replace link xrename chmod
  append` on a small tree, a power cut (both disks drop writes) after them, a
  remount, a restart, and then `served`: the tree dcfs serves equals the
  backing filesystem's (type, size, mode, links, the md5 of every file); and,
  for sequences with a persistence point, `durable`: the backing filesystem is
  exactly what it was at that point. Two persistence points, because they leave
  different states: a periodic sync point through dcfs (the clock moved past
  the interval, then a `testutil fsync` of the directory, whose start runs
  it; the backing filesystem durable and the dirty set cleared, the cache
  possibly ahead by what phase 1's fsync made durable) and a syncfs of the
  backing filesystem itself behind dcfs (the backing filesystem durable, the
  cache's phase 3 not: recovery has the dirty entries to forget). An fsync
  of the directory alone persists no file data, which the first run showed
  on `append`, so an `FSYNCDIR` through dcfs, which dcfs passes through with
  no `syncfs` since step 25.28b, is no persistence point either. No sequence cuts inside a
  mutation (`fault_power_test` does). `dcfs_ace_kinds=` and `dcfs_ace_ops=` on
  the kernel command line pick the kinds (`one pair persist split direct dsplit
  fixtures`) and the operations: target a runs 182 sequences (about 67 s,
  medium, `long`), b 90, and the xfs and btrfs variants 62 over four
  operations; all boot the checking build whatever their tier, since
  recovery is what they exercise. The `fixtures` kind is the checker's negative
  fixture: a persistence point that was not made, and a name added behind
  dcfs's back, must each be reported.

The small and medium ones run with the checking build of dcfs
(`initramfs_checked`): an error path that leaves an invariant broken aborts the
daemon and the test fails (the large ones run the plain build, except the ACE
targets). Each uses the default guest memory (every MEM line shows
`reclaim_scans=0`: peak 69 to 126 MiB plain, xfs the highest, and 158 MiB under
ASan, of 256 and 384). The cache disk's I/O errors (`SQLITE_IOERR`, and
`SQLITE_READONLY` from a cache filesystem that aborted its journal) reach the
caller as EIO: `sqlite.cc` attaches the errno payload and keeps the status code
`UNAVAILABLE`; `fault_cache_test` requires it (it first said EAGAIN, "Resource
temporarily unavailable"). So does a read the cache filesystem refuses, which
SQLite reports as `SQLITE_CORRUPT` (its unix VFS turns a `pread`'s EIO into a
malformed database; it was ELIBBAD). A failed commit of a sync point poisons the
cache (`docs/rules/design/sync-points.md`): `fault_cache_test`'s sync point case
requires that the daemon serves nothing after the request that ran the sync
point, that the listing's next request fails with `ECONNABORTED` or `ENOTCONN`,
that the daemon exits 32, and that after the remount and a restart the dirty set
survived and everything served matches the backing filesystem. The checking
build logs a check that could not run because the cache's storage failed at
WARNING, not as a violation: it decides nothing, and the daemon's requests get
the EIO too.

`fault_shutdown_test` (step 11.5, `qemu_test_matrix`: ext4 small, xfs and
btrfs medium) crashes the backing filesystem itself, under a running dcfs:
`testutil shutdown <path> <default|logflush|nologflush>` is
`FS_IOC_SHUTDOWN`, xfstests' `godown` (the filesystem fails every operation
until it is unmounted and mounted again; `default` freezes first,
`logflush` commits the journal, `nologflush` nothing). btrfs has the ioctl
only from Linux 6.19, behind `CONFIG_BTRFS_EXPERIMENTAL`; there the test
turns the disk into dm-error and makes btrfs abort its transaction (a
direct create and a `syncfs`). ext4 is mounted `commit=60` so that "not yet
durable" holds for the whole run. A shut-down xfs refuses `FITHAW` (EIO)
and stays frozen, so its variant skips the create held in phase 2 by a
freeze.

| Test | What it injects | What must hold |
|---|---|---|
| `fault_shutdown_test` | per flavour: unsynced completed mutations (create and data, mkdir, rename, setxattr) and a create held in phase 1 when the backing filesystem crashes; a create held in phase 2; a crash while idle, then a start without a remount; a daemon crash and a restart (which re-reads the directory) before the crash; a crash with dirty rows, then a start without a remount; the backing disk's writes failing until the filesystem goes read-only by itself (btrfs's transaction abort, ext4's `emergency_ro`, which ext4 on 6.12 to 6.14 does not mark: it stops as after a shutdown; xfs shuts down), with sync points every second | the held create, new mutations and reads of contents fail; nothing is served that was not served before; the clean shutdown keeps the dirty set (each restart recovers rows); a start without a remount (refused on xfs, whose open of `--source` fails, and over a filesystem that went read-only by itself) serves nothing new, and a create through it fails; no sync point over a filesystem that went read-only clears the dirty set (the bug step 11.5's review found: btrfs's second sync point did, and the lost directory was served after the remount), nor any over a shut-down or stopped ext4 (step 24.4: on 6.12, whose ext4 answers `syncfs` with success once stopped, the sync points cleared it, and files and names the backing filesystem had lost were served after the remount); after the remount everything served matches the backing filesystem, `nologflush` lost the unsynced create and `default`/`logflush` kept it, and the change the restart after a daemon crash re-read is not served once the crash lost it (12.6's dirty rows kept until a sync point; the pre-12.6 code failed this) |

`fault_shutdown_test` boots the checking build in all three variants (ext4
small, xfs and btrfs medium) on RAM disks (below), 448 MiB.

Out of space (step 11.4): `fd_fill DIR` (`guest/fault_dcfs_lib.sh`) takes
every free block of the filesystem DIR is on (fallocate, then blocks
appended until `ENOSPC`, as root, so ext4's reserved blocks go too).

| Test | What it injects | What must hold |
|---|---|---|
| `enospc_backing_test` (`qemu_test_matrix`: ext4 small, xfs and btrfs medium) | the backing filesystem full before dcfs starts; then through dcfs: creates until one fails, a 64 KiB write past a file's end, a mkdir, a 2000-byte xattr, a rename into the full directory | each that fails fails with `ENOSPC` and is not served as done (served tree and xattr equal the backing filesystem's); on ext4 and xfs every one fails, on btrfs (metadata reserved apart) only the write must; after the fill is removed through dcfs the same operations work, also after a restart |
| `enospc_cache_test` (ext4, small) | the cache database's filesystem full: before a create (phase 1), after a file was created and before it is closed (its release cannot record the attributes, so the listing of the directory meets `ENOSPC`), while a create and then a rename are held in phase 2 (phase 3), before a periodic sync point | the create fails with `ENOSPC` and never reaches the backing filesystem; the held create is replied as done or `EEXIST` and the kernel never answers "no such file" for it (the bug this step fixed), the held rename is replied as done; reads fail with `ENOSPC` (a listing is read with `testutil readdir-ino`: busybox `ls` ends a listing at a readdir error without saying so) or answer right; the failed sync point keeps the dirty set; after space is freed and a restart, everything served matches the backing filesystem |

Both boot the checking build in every variant (ext4 small, xfs and btrfs
medium) with the default guest memory, on image files: they fill their disks
on purpose, and a full 320 MiB disk would be 320 MiB of RAM.

### RAM disks (step 26.17)

The tests above get their failure semantics from device-mapper and
`fsfreeze`, not from the host's disk, which only adds its latency (and its
load: another process's fsyncs). `qemu_test(..., ram_disks = True)` backs the
test's `disks` with the guest's RAM instead of image files:
`run-qemu.sh --ram-disks <fstools.cpio.gz>` makes no image, attaches no
drive and passes `dcfs_ramdisks=vdb:ext4:335544320,vdc:ext4:67108864` on the
kernel command line (sizes in bytes: `run-qemu.sh` is the one place a "320M"
is read); the archive (`scripts/mkfstools.py`: mke2fs, mkfs.xfs,
mkfs.btrfs, their loader and libraries, the checked-in `mke2fs.conf`;
2 MB) is appended to the initramfs. `guest/init` then makes each disk
(`guest/ramdisk_lib.sh`) before the script starts: a sparse file in a tmpfs
that can hold no more than the disks together, the filesystem made on that
file (not on the device: as the host makes an image, by the same tools and
options, so mke2fs sees a file whose discard reads as zeros, marks every
inode table zeroed, and the kernel starts no `ext4lazyinit` writer at each
mount), a loop device over it (our kernel has no `brd`) that says
it is rotational as a virtio disk does (btrfs and ext4 choose by it), and
`/dev/vdb` as a second node for the loop device, so a script names its disks
as before. Scripts read a disk's size with `device_sectors` and its counters
with `sectors_read` (`guest/lib.sh`), which go by the node's major and minor
number, not `/sys/class/block/vdb`, which is `loopN`; `sectors_read` stops the
script if the device has no counters. The loop device exists when `losetup`
returns, so nothing waits. `sqlite_durability`'s log, replay and
copy-on-write devices are made by the same helpers (`ram_disk_tmpfs`,
`ram_disk_file`, `ram_disk_attach`; the replay disk is a copy of the cache
disk, so it is not a `ram_disks_make` disk); its data disks (vdb, vdc) stay
on the host.

Cost: the guest holds its disks. Peak in use at 1024 MiB (an upper bound: it
falls with the allowance, since the page cache fills what it is given) was
176-243 MiB on ext4, 193-226 on btrfs and 243-333 on xfs (whose log and AG
headers are written in full) where the same tests used 75-131 MiB on host
disks, so the guests have 384-576 MiB (ASan 512-832; `mem=` and `asan_mem=`
in `BUILD.bazel` carry the measurements; the macro refuses `ram_disks`
without an explicit `mem`). `--test_env=DCFS_RAM_DISKS=0` puts a test back on
host disks, to compare or to see whether a RAM disk hides something (1 is the
default; anything else is an error). The option is refused with `power_cut`
and `boots` (the disks must outlive the guest: `fault_power_kill_test` keeps
image files, and that is the point of it), `rootfs`, `systemd_image`, mke2fs
options, a disk named `vda` (the coverage disk's name) and a SCSI disk
(`sd<letter>`). Every run prints
`run-qemu.sh: time: guest wall S s, host CPU C s`: the CPU is what QEMU used
between its start and its end (not the mkfs before it), the pair a
latency-noisy run shows in.

### The cache database's durability (step 12.14)

`sqlite_durability_test` (`_ext4` medium, `_xfs` small, `_btrfs` medium; the
matrix is over the cache filesystem, the backing one is ext4;
`guest/sqlite_durability.sh`) checks the model's abstraction of the cache
database (`formal/README.md`, "Abstractions": a normal commit may be lost, an
acknowledged synced one may not, the surviving commits are a prefix) against
what SQLite leaves on a disk that reorders writes, which `drop-writes` and a
killed QEMU cannot show (neither loses a write the disk completed).
`sqlite_durability_short_test` (medium) is the same on ext4 with an
eight-operation script and a budget of 500 states. All boot the checking build:
its cost counter (`$DCFS_COUNTERS_FILE`) is the record of dcfs's intent.

- **The disks.** The cache filesystem sits on dm-log-writes
  (`dm_log_writes`). The log, the replay disk and the copy-on-write store of
  `dm_snapshot` are loop devices over sparse tmpfs files: a guest has four
  usable virtio disks (the fifth's interrupt, 8, is the RTC's, and its probe
  fails with a kernel warning), and the coverage run adds one.
- **The regime tested.** dcfs first creates files until SQLite checkpoints
  and restarts its WAL, so that every later frame overwrites an older one in
  place. Then a script of mutations runs in that one WAL generation, with
  no checkpoint, restart or growth of the WAL (the test checks it). The
  growing WAL of a run after a clean shutdown (`FinishRun` truncates it),
  crashes inside a checkpoint or a restart, and crashes before the first
  FLUSH after the start mark are not tested.
- **The record.** After each operation a STATFS through dcfs (which it
  serves after every request queued before it), the WAL's commit count, the
  cost counter's synced transactions and durable points (step 25.28b: an
  `FSYNC`'s, and a periodic sync point's after the clock was moved past the
  interval) and a log mark; strace of the daemon (`strace -D`) gives each
  fsync of the WAL and the commit it follows. The synced transactions and
  durable points of the operations, in order, must be the WAL's fsyncs, each
  within its operation's commits, and each operation's durable points what
  dcfs's rules say.
- **The crash states** (CrashMonkey's method on the log): every entry
  before each FLUSH after the start mark; in each epoch between two
  FLUSHes, every prefix of its FUA writes, all of them with a subset of its
  ordinary writes (every subset when they are few, else each write lost,
  each kept and seeded random ones: `dcfs_sd_seed=`, `dcfs_sd_budget=`),
  and its writes of several 4 KiB blocks torn (the WAL's writeback among
  them); and the whole log. Each is replayed onto a snapshot of the replay
  disk (kept at the epoch's FLUSH by xfstests' `replay-log`), mounted, and
  its database opened by SQLite and fingerprinted
  (`//test/qemu:crash_states`). Mixtures of an epoch's ordinary writes with
  only some of its FUA writes are not taken (the log does not order the
  two). On btrfs every state of an epoch recovers the same database (its
  log tree commits the WAL with the epoch's FLUSH), so its states amount to
  the FLUSH prefixes.
- **The oracle.** The fingerprint must be the reference state after some
  commit k (the database and its WAL copied at the end, the WAL cut after
  commit k), k at least the last synced commit of every operation marked
  before the epoch's FLUSH, and at most what the operations before the
  next FLUSH can have written. Some state of the script's epochs must hold
  a WAL frame of the generation past one that did not land, or the
  reordering never reached SQLite. The whole log must recover the final
  state, and dcfs started on it serves what the backing filesystem holds.
- **Self-checks.** In the run: a WAL with a commit lost and the next kept
  (`crash_states wal-skip`, one that opens) matches no state; the state
  before a synced commit is refused against it as the bound; in every epoch, our
  `log-apply` of the whole epoch leaves the disk `replay-log` does
  (`crash_states log-cross-check`: a hash of every 64 KiB block of the whole
  disk, and the sectors the epoch's entries write one by one). When it does
  not, the failure lists the differing blocks and sectors, the entries
  covering them (whose data each side holds), every entry of the epoch and
  the pairs of entries that overlap; a violating state's failure line is
  followed by the epoch's entries and their overlapping pairs. A freeze and
  thaw of the cache filesystem in the script (`cache-writeback`, and
  `cache-writeback-2` with commits still in the page cache) makes the epoch
  of the filesystem's own metadata writeback (xfs's AGF and AGI) on
  purpose. On the
  host, `crash_states_test` checks the comparison and `judge_summary_test`
  the report, and `sqlite_durability_lib_test` runs
  `guest/sqlite_durability_lib.sh`'s `epoch_states` over a synthetic log.

## Syscall traces

`//test/qemu:syscall_traces_test` (step 26.3) pins the backing-filesystem
syscalls of each operation, observed with Debian's `strace` on the running
daemon rather than from dcfs's own accounting. `strace` and its closure
are in `//test/env:strace_root` (the `trixie_guest` set), installed by
`mkinitramfs.sh` at their Debian paths (`/usr/bin/strace` and the glibc
loader and libraries it needs).

To trace one operation in a guest script (`guest/strace_lib.sh`, sourced
after `lib.sh`; `DAEMON_PID`, `SRC` and `DB` set):

    strace_op NAME command...      # quiesce, attach, run, quiesce, detach
    strace_golden CHECK NAME <<'EOT'
    openat(backing)
    EOT

`strace_op` writes `/tmp/strace/NAME.{raw,all,trace,counts}`: `.all` is one
`name(kind)` line per traced syscall (` !ERRNO` appended on failure), kind
being `backing`, `cache`, `procfd` (`/proc/self/fd/N`, how dcfs reaches a
backing object through a descriptor), `proc`, `fuse` or `other`; `.trace`
keeps `backing`, `procfd` and `other` (a golden never has `other`), and
`.counts` the number of calls of each kind for step 26.4's ratchets.

Under `--config=ubsan` there is one more kind, `sanitizer`: UBSan's vptr check
(`-fsanitize=vptr`) probes whether a vtable prefix is readable the first time
it sees a (static type, dynamic type) pair, in the daemon's own process, with
`pipe2`, `fcntl` (`F_GETFL`, `F_SETFL O_NONBLOCK`), a 16-byte `write` and two
`close`s (compiler-rt's `IsAccessibleMemoryRange`). No report is printed and
nothing is wrong; the probe lands in whichever trace first reaches a new
pair (`cold-lookup`, the daemon's first request). The reducer files exactly
that sequence under `sanitizer`, and only when the guest's `DCFS_SANITIZER`
(from `qemu_test.bzl`, through the kernel command line) says `ubsan`; `.trace`
leaves it out and `.counts` counts it. Any other use of a pipe, and the probe
in a plain or ASan guest, stays `other` and fails the golden
(`strace_lib_test` checks all three).

To update a golden, run the test, read the diff it prints (the full trace and
raw strace output follow it), and replace the heredoc in
`guest/syscall_traces.sh`. A golden change needs a sentence of
`docs/design.md` that explains the new syscalls: the comment above each golden
names the passage that explains it. Run it on the quiet kernel ("A quiet
kernel"), whose periodic writeback is off: dcfs's periodic sync point
follows it (row F1062), or its `syncfs` lands in whichever trace is running
at the time.

### Budgets

`guest/syscall_budgets.txt` (step 26.4) holds, per operation, the most calls
of each kind it may make: `backing` and `procfd` syscalls and `sync` (fsync,
fdatasync and syncfs of any kind, so the cache database's WAL fsyncs count)
from strace, and `sql_stmts` (statement steps) and `sql_txns` (outermost
`BEGIN`s) from the checking daemon's cost counter (step 26.4b,
`dcfs/testonly/cost_counter.h`: `$DCFS_COUNTERS_FILE`, read by
`testutil count`, which fails when a counter is absent; the checker's own
statements are
left out; until 26.4b they were counted from `--v=2` log lines, with the same
results). `strace_budget` fails an operation whose count rose above its budget,
naming both numbers; a count below passes.
Budgets are judged in the plain build only (russ, 2026-12-20, asked "Drop
every count/bound check (the cancel tests' cost and max rows,
syscall_budgets, request_budgets) from the asan, ubsan and coverage builds,
keeping them in plain only?": "Yes, plain only (Recommended)", and "same
question for coverage builds"): in asan, ubsan and coverage
`strace_budget_compare` (`guest/strace_lib.sh`; the guest knows its build by
`DCFS_SANITIZER` and `DCFS_COVERAGE`, from `guest/init`) returns 0 without
comparing, so the check passes; the test's functional checks all run.
The budgets started at the observed counts. Raising one is a deliberate edit
of the file whose commit says why. The goldens pin the order; the budgets pin
the counts where an order may legitimately change. Only deterministic counts
are budgeted: no time, no sizes, and the cache database's own syscalls
(`cache`) are reported, not gated. The gate's self-check is
`//test/qemu:strace_lib_test`.

### Request budgets

`guest/request_budgets.txt` (step 26.4b) holds, per user-level operation
(`ls -l` of 100 entries, `find` over a tree, `stat` of a path 10 deep, `cat`
of a file), the most FUSE requests of each opcode (LOOKUP, GETATTR,
READDIRPLUS, READDIR, OPENDIR, OPEN) the kernel may send dcfs for it, on a
cold kernel cache and a warm dcfs cache. `//test/qemu:request_counts_test`
counts them with the checking daemon's cost counter (`$DCFS_COUNTERS_FILE`,
`guest/request_lib.sh`) and compares them as the syscall budgets are
compared, in the plain build only (see "Budgets"). The budgets started at
the observed counts.

## Budgets in three parts (step 26.17)

A test's wall time is the host's load as much as the test's: the same test took
20 s alone and up to 59 s with eight busy loops beside it, and an xfstests shard
132 s alone and 577 s. CPU time also moves with load, so it is reported on every
run, never budgeted and never used for a verdict
([load-agnostic tests](/docs/rules/style/load-agnostic-tests.md),
[deciding measures](/docs/rules/style/deciding-measures.md)). The syscall and
request budgets are counts and stay held; the guests' I/O counts are reports;
wall time is left as the hang guard, and a run that lost a large share of its
wall time to other guests says so. `run_qemu_cost_test.sh` exercises these
verdicts through `run-qemu.sh`.

**Re-measuring.** A target's budget lines (CPU and I/O alike) are re-measured
together or not at all, with one run count stated in the header of the section
that holds them (russ, 2026-10-17: "Agreed"): a file whose lines were measured
on different days, or over different numbers of runs, has budgets that are not
comparable with each other. The wall-clock allowance that `run-qemu.sh` derives
from them is a hang guard and stays one until the tests that need it are
replaced by tests that do not depend on load (russ, 2026-10-17: "Keep it until
we replace with non-load-sensitive tests.").

### CPU time of dcfs

`guest/init` makes a cgroup (`/sys/fs/cgroup/dcfs`, cgroup v2) before the test
starts, and `start_daemon` (`guest/lib.sh`) starts the daemon with
`$COST_EXEC` (`/tests/cost_exec.sh`, which `init` writes: it puts its own pid in
`cgroup.procs` and `exec`s the command, so `$!` is still the daemon's pid). A
unit test's binary is started the same way. The kernel adds every thread of every
process in a cgroup to its `cpu.stat`, exited ones too, so the total survives a
daemon that was killed, unmounted and started again, which `/proc/<pid>/stat`
(gone with the process, in 10 ms ticks) could not give. `usage_usec` is exact:
`init` prints it at the end as `COST cpu_us=N` beside the `MEM` line, and
`run-qemu.sh` prints it (`run-qemu.sh: cost: dcfs CPU 0.136 s (reported, not
held)`) without comparing it with a bound. A test whose daemon is not
started by `start_daemon`, or that a guest
under systemd runs, counts 0.

xfstests puts its daemons in the same cgroup (`guest/xfstests.sh` makes
`mount.fuse.dcfs` a program, `guest/xfstests_mount_wrapper.cc`, that joins it,
mounts the backing filesystem again (row F1442) and then is dcfs under the
name it was called by), so each test's results line has the daemon's CPU,
exact, where the ticks of the live daemons that 17.3's first lines had lost a
daemon that exited before the next reading; there is one mechanism for the CPU
of dcfs.

There is no CPU budget file (`guest/cpu_budgets.txt` was deleted, russ,
2026-12-15: "Delete it"; its numbers were 2-3 times loose at -O2 and every
edit to it reran every guest test). The CPU number is printed regardless of
build mode, accelerator, kernel mode or the load-starved diagnostic, and
fails nothing.

**The hang guard retains a 100% CPU allowance (a doubling).** The former
CPU verdict used this tolerance; it no longer decides a verdict. CPU time of the
daemon is exact and nearly constant on an idle host, but it is not the same
under load: with other guests running, the hyperthreads of one core slow each
other, and the same work takes more CPU time. Measured on the 4-core, 8-thread
Xeon D-2123IT this was written on (8 quiet runs; then 11 runs with the six
other tests of this table running beside it, one Bazel invocation with six test
jobs; then 3 to 10 runs with 7 or 8 busy loops and a process writing with
`dsync` beside the guest, the load average at 9 to 16):

| test | quiet CPU ms (min / median / max) | quiet wall s | six guests: CPU factor (range), wall factor | busy loops: CPU factor (range), wall factor |
|---|---|---|---|---|
| `//dcfs:backing_test` (unit) | 475 / 508 / 534 | 2.5 | 1.28 (1.25-1.35), 1.24 | 1.43 (1.10-1.74), 2.38 |
| `//dcfs:metadata_cache_test` (unit) | 465 / 473 / 487 | 2.0 | 1.28 (1.27-1.41), 1.25 | 1.51 (1.05-1.63), 2.20 |
| `//test/qemu:create_test_ext4` | 54 / 57 / 60 | 2.0 | 1.23 (1.07-1.43), 1.10 | 0.56 (0.36-0.70), 2.05 |
| `//test/qemu:request_counts_test` | 129 / 136 / 142 | 4.0 | 1.13 (1.02-1.39), 1.06 | 0.98 (0.53-1.38), 1.67 |
| `//test/qemu:write_test_ext4` | 125 / 136 / 161 | 8.7 | 1.12 (1.08-1.26), 1.06 | 0.58 (0.51-0.77), 1.82 |
| `//test/qemu:fault_backing_test_ext4` | 50 / 53 / 58 | 3.1 | 1.07 (0.96-1.25), 1.06 | 0.85 (0.69-1.22), 1.71 |
| `//test/qemu:fault_cache_test_ext4` | 78 / 81 / 88 | 4.6 | 1.15 (1.13-1.44), 1.02 | 0.76 (0.59-0.80), 1.45 |
| `//test/qemu:readdir_boundary_test` | 13397 / 13624 / 13954 | 18.9 | 1.28 (1.16-1.29), 1.30 | 1.22 (1.19-1.26), 2.13 |
| `//test/qemu:fault_ace_b_test` (ACE) | 3839 / 3906 / 3950 | 20.1 | 1.26 (1.25-1.30), 1.24 | 1.36 (0.97-1.43), 2.15 |
| `//test/qemu:fault_ace_a_test` (ACE) | 7833 / 7909 / 7979 | 35.2 | 1.26 (1.24-1.27), 1.25 | - |
| `//test/qemu:fault_ace_mixed_test_ext4` (ACE) | 4603 / 4674 / 4689 | 38.8 | - | - |

On a quiet host the spread is 2% to 5% (a maximum deviation from the median of
1% to 3%) for tests of seconds, and 9% to 18% for the tests of 50 to 140 ms, so
"deterministic to a few percent" holds for the first and not the second. Under
load it does not hold at all, for CPU time or for wall time: both stretch
together by a quarter to two fifths when other guests are running (the six-guest
column, where no guest was starved: the steal time the guests saw was under
1% of their wall time), and when the host is oversubscribed the wall time of a test doubles (the
last column: 1.45 to 2.4 times) while its CPU time stays within a factor of 0.4
to 1.7 of the quiet value (a CPU-bound unit test is the worst case; the five
tests of under 150 ms use less CPU under load than quiet, which is unexplained
and illustrates why CPU time cannot decide). The largest factor
seen in these measurements was 1.74, which motivated the former 100% tolerance.
Regression verdicts belong to counts (requests, syscalls, statement steps),
not CPU time.

There are no CPU budgets for the operations inside a test. I tried them for the
four of `request_counts_test` (`ls -l` of 100 entries, `find` over a tree, `stat`
of a path 10 deep, `cat`), whose daemon CPU is read from the same cgroup around
each, exact to the microsecond; over 8 quiet runs they took 4.4 to 11.5 ms
(median 4.8), 15 to 23 (17), 1.5 to 2.2 (1.6) and 0.8 to 1.3 (0.9), a spike of
up to 2.4 times the median, and with the host overloaded some read 0 to 5
microseconds (the guest takes the time its vCPU did not run out of the time a
task ran, and a short interval comes out empty). A gate of a doubling failed on
a loaded host on its first try. Operations of milliseconds are measured by
their counts, which `request_budgets.txt` has. CPU time remains context rather
than a gate, as the load-agnostic-test and deciding-measure rules require.

### Instructions instead of CPU time (step 26.36: measured, not switched)

russ, 2026-10-17: "in general for all our tests I'm interested in them being
load-agnostic." CPU time is not (the table above). Instructions retired are a
count: a KVM guest sees a virtual PMU, and the same work read the same number
under load. A throwaway probe measured user instructions per test (raw lines
in `docs/plan/notes/pmu-measurements-2026-10-17.txt`, the patch in
`docs/plan/notes/pmu-experiment-2026-10-17.patch`): steady to under 1% on a
quiet host and under 2.2% in the worst loaded case, where CPU time spread 49
to 326%. Kernel-mode instructions are less steady and cycles are not. Counters
on a cgroup cost CPU time, so they cannot sit beside the CPU number in one
run, and there is no PMU under TCG. The probe, its test and its CI step were
deleted on 2026-12-12 and nothing counts instructions: CPU cost is only the
kernel's CPU time counters, reported and held to nothing (russ, 2026-12-15:
"Delete it", of `cpu_budgets.txt`). Step 26.36 follow-up A would count user
instructions instead; it is not built.

### I/O of the disks

The same `COST` line carries the I/O of the test's disks, summed over the virtio
disks (the coverage disk apart) and the loop devices that are the RAM disks
(`guest/cost_lib.sh`): `reads` and `writes` (the requests issued: completed
plus merged into another request, see "Reads and writes count requests issued"
below), `sectors_read`, `sectors_written` and `flushes` (the flush requests,
FLUSH/FUA: what an `fsync` costs the device) from `/sys/block/<disk>/stat`,
between the start of the test (after the RAM disks
are made) and a `sync` after its end; and what the processes that run dcfs's code
caused on them, `dcfs_reads`, `dcfs_writes`, `dcfs_read_bytes` and
`dcfs_write_bytes`, from the `io.stat` of the same cgroup. That is
`/proc/<pid>/io`'s `read_bytes` and `write_bytes` for a daemon that may have been
killed and started again, which `/proc/<pid>/io` (gone with the process) cannot
say; its `syscr` and `syscw` are not counted, since `strace_op`'s counts of the
daemon's syscalls (`syscall_budgets.txt`) are the budgets for those. The fsync
counts of the traced operations stay there too (`sync`).

The `io.stat` numbers are the bios the cgroup's own tasks submit. The guests
have no `CONFIG_MEMCG`, so no cgroup writeback: what a flusher, `jbd2` or a
`syncfs` writes of the daemon's pages is charged to the root cgroup and counted
nowhere (docs/design.md, "Whose cgroup a write is charged to"). They are a
report, held to nothing. A tool that attributed each bio to a file, left the
SQLite `-shm` writes out of a `dcfs_write_bytes` budget, and metered the read
and write calls, ran on QEMU guests through BPF; it served that budget only,
the budget went with russ's ruling below, and the tool, its VFS meter and
`cost_collection_test` were deleted (rows F1439 and F2008).

The guests' cost lines are reports, and no verdict reads them (russ,
2026-12-13, to "gate on the daemon's own counts; make block-level numbers
report-only": "I agree with your recommendation. Gate on the daemon's own
counts."; then, 2026-12-14, to "per-request costs stay the gate; guest totals
report-only, with the counter and quiescence fixes": "Your recommendation").
`run-qemu.sh` prints them: the disks' counts (`reads`, `writes`,
`sectors_read`, `sectors_written`, `flushes`, and what the cgroup's bios
caused, `dcfs_reads`, `dcfs_writes`, `dcfs_read_bytes`, `dcfs_write_bytes`)
beside the CPU time, and the daemon's own counts: the checked daemon's cost
counters (`dcfs/testonly/cost_counter.h`: `daemon_steps`,
`daemon_transactions`, `daemon_durable_transactions`,
`daemon_cache_durable_points`, `daemon_backing_calls` and
`daemon_requests_<OPCODE>`, summed over the daemons the guest started, one
counters file each in `/tmp/cost-counters`, which `start_daemon` and
`DcfsMount::Spawn` make), on the guest's `COST-DAEMON` lines. FORGET and
BATCH_FORGET are not counted: the kernel chooses how it groups them (6 or 8
in identical runs).

What a request costs the daemon, in SQLite transactions and commits, is gated
exactly, by case, in `dcfs/transaction_counts.txt`
(`dcfs/dir_cache_fs_test.cc:TransactionCountTest`). The guests' totals are not:
they are the sum of those costs over the requests the kernel happens to send,
and that stream varies between identical runs (2026-12-14, 10 runs of
`fault_ace_mixed_test_ext4` and 12 of `fault_cache_test_ext4`,
`fault_lookup_test_ext4` and `fault_backing_test_ext4`): the order in which
concurrent processes' requests arrive decides how many GETATTRs follow a
readdir (each uncached readdir ends with `fuse_invalidate_atime`, so a stat
after it asks again: fs/fuse/readdir.c, fs/fuse/dir.c:fuse_update_get_attr);
RELEASE and RELEASEDIR are queued without being waited for, and FORGET is on a
list of its own that the kernel reads ahead of other requests (fs/fuse/file.c,
fs/fuse/dev.c); and the disks' counts move with what the kernel had cached and
had written back (one metadata block of the backing file system after
`echo 3 > drop_caches`; seven pages at a cut). The counters file is written at
every count, not at a request's end, so a SIGKILL right after a reply does not
lose the request.

The block-level counts moved between identical runs, which is why nothing
holds them (measurements of 2026-10-17 to 2026-12-14: the write side follows
the timing of writeback, and the guests' request streams vary). Two things keep
them as steady as they can be, and are still true:

**No clock-driven disk I/O.** The guest scripts of the tests that report I/O
mount their filesystems with `testutil mount-long-commit DEV DIR`
(`commit=2147483` on ext4 and btrfs, nothing on xfs, which has no such option;
`fd_setup long` for the fault tests, and the ACE tests' backing disk; their
cache disk keeps its own timer, `mount-no-prefetch`), `StoppedExt4Test` and
`fault_lookup_test` the same way (a unit test's own disk, mounted by
`guest/init`, still has the 5 s commit). ext4 is also mounted with
`no_prefetch_block_bitmaps`: its `ext4lazyinit` thread, started by the mount,
reads the block bitmaps in the background until the test ends
(`ext4_run_li_request`, `ext4_mb_prefetch`, fs/ext4/super.c, Linux v6.18), so
the reads a test counted depended on how long the guest ran. It is a mount
option, not a remount: the request's mode is fixed when the mount registers it.
The helper mounts with the type given, ext4, then btrfs, then xfs, each after
the kernel's own EINVAL for a disk of another type, so it reads nothing more
than the mount does. btrfs and xfs have no such reader. dcfs's sync points
follow the kernel's writeback (row F1062), off on the quiet kernel, so none runs
on its own; a test that needs one at a moment makes that request under
`testutil sync-point`, which sets the kernel's periodic writeback off and its
expiry to zero for it (`idle.sh`, the fault tests).

**Reads and writes count requests issued, merged ones included (26.34).** The
block layer merges adjacent requests by how fast the disk takes them, and that
moved the completed count without the test doing anything different, so
`cost_sum_disk_stats` adds the merged reads (field 2) and writes (field 6) of
`/sys/block/<disk>/stat` to the completed ones (fields 1 and 5).

### Wall time: the hang guard

Wall time, like CPU time, is not held to a performance budget. It stays as the
guard against a hang, and the guard is the same for every guest test: the
test's timeout class, of which the guest gets all but the smaller of 60 s
and a quarter ("Guest timeout"). It is sized by twice the test's longest
measured run, not by a budget.

No correctness check of a test compares wall time, with one exception that
cannot fail from load: `mount_dcfs.sh` (the unmount helper took at least a
second with the backing disk's writes delayed by `dm-delay` for two, under
UML's virtual clock: a lower bound on a latency the test injected, which load
only lengthens). The timings that other scripts print (`cancel_inventory.sh`,
`destroy.sh`, `stress.sh`, `pjdfstest.sh`) decide nothing.

### Load starvation

`run-qemu.sh` asks `$DCFS_PRESSURE_PROBE` (`test/qemu/pressure_probe.cc`) for
the host's pressure before QEMU starts and after it ends: the CPU pressure
(`some` in `/proc/pressure/cpu`, the microseconds in which at least one task of
the host was runnable and had no CPU; a container's cgroup has a `cpu.pressure`
of its own, named by `$DCFS_PRESSURE_FILE`) and the IO pressure (`some` in
`/proc/pressure/io`, or the file `$DCFS_IO_PRESSURE_FILE` names). It prints the
CPU pressure beside the wall time:

    run-qemu.sh: time: guest wall 52.7 s, host CPU 35.8 s (user 35.1, system 0.6), host CPU pressure 20.8 s (39% of the wall)
    run-qemu.sh: load-starved: the host had a task waiting for a CPU for 20% or more of this run's wall time (...)
    == RESULT: PASS [load-starved] ==

At 20% or more of the wall time the run is marked `load-starved` in a line of its
own and in its verdict, pass or fail; it never fails a run by itself, so a
timeout that has the flag was the host's and one that has not was probably a
hang. It is there for a guest that was killed by the time limit, which prints
nothing about itself: a host without pressure information (a kernel without
`CONFIG_PSI`) has no flag, and the time line says so. A `FAIL` verdict carries
both pressures in its parentheses, after the reason:
"host CPU pressure 4.0 s (40% of the wall), IO pressure 2.0 s (20% of the
wall)".

A boot 1 of `--power-cut` that the time limit (the watchdog) killed before it
printed its marker says so in its verdict, "timed out after 120 s (watchdog),
boot 1 of 2", and the driver's line for the scenario gives that as the reason
instead of "boot 1 never reached the cut".

**This is not the comparison the plan names** (wall time against CPU plus I/O
by a factor), and the measurements are why. Wall time against the CPU the host
spent on the guest does not separate a loaded host from a test that waits:
`create_test` runs 1.5 times its host CPU in wall time alone, `request_counts`
2.4 and `fault_cache` 2.6, the ACE tests 1.1; with eight busy loops beside them
the same tests read 1.8, 2.2, 2.3 and 1.5. Pressure and the guest's own steal
time (read for the measurement from `/proc/stat` and not kept: it is not there
when the guest is killed) both do, on `fault_ace_b_test`:

| beside the guest | wall s | CPU of the daemon | host pressure, % of the wall | steal time the guest saw, % of its wall |
|---|---|---|---|---|
| nothing | 21.6 | 3.9 s | 2 | 0.5 |
| five other guests | 24.7 | 4.9 s | 2.5 | 0.6 to 0.9 |
| 4 busy loops | 31 | 5.4 s | 11 to 13 | 1.9 |
| 7 busy loops | 42 to 52 | 5.5 s | 31 to 39 | 13 to 14 |
| 8 busy loops and a `dsync` writer | 52 to 59 | 3.8 to 4.0 s | 44 to 47 | 35 to 40 (`backing_test`) |

(Each row beside a `dsync` writer too, except the first two; the host was not
otherwise idle, which is why the same load gives 42 to 52 s. The steal column
was read in separate runs of the same load.) So 20% sits between a host that is busy (the wall time is 1.5 times longer and
no timeout is near) and one that is oversubscribed (2.4 times longer and more).
`run_qemu_cost_test` runs the real script with a fake clock (fake_clock.cc) and a canned
pressure file: 30% flags a run, 19% does not, 20% does; a failing run and one
with no `MEM` line carry the flag; no pressure file means no flag;
`run_qemu_verdict_test` shows the flag on the first boot of a power cut.

A flagged run reports CPU time, just as an unflagged
run does: the mark changes no CPU check. This follows
[load-agnostic tests](/docs/rules/style/load-agnostic-tests.md) and
[deciding measures](/docs/rules/style/deciding-measures.md).
`//dcfs:backing_test`'s CPU ran 0.26 to
1.0 s in 100 runs on a starved host (26.34), which no tolerance holds. The
syscall and request budgets count calls and stay held.

## `qemu_cc_test`: dcfs's replacement for `cc_test`

```
load("//test/qemu:qemu_cc_test.bzl", "qemu_cc_test")

qemu_cc_test(
    name = "foo_test",
    srcs = ["foo_test.cc"],
    deps = [":foo", "@googletest//:gtest_main"],
)
```

Every `dcfs/BUILD.bazel` test target is one of these. It builds:

- `foo_test_bin`: the test binary, normally fully statically linked
  (`fully_static_link`) so it needs no dynamic loader in the initramfs.
  Under `--config=asan`/`--config=ubsan` it's linked dynamically instead
  (glibc can't be fully statically linked with a sanitizer runtime; see
  "Sanitizers" below), and the resulting initramfs carries its shared
  libraries and loader, copied from the pinned toolchain's glibc sysroot
  (`@dcfs_llvm//sysroot`, step 7.1b), not the host's.
- `foo_test.cpio.gz`: a per-test initramfs (`scripts/mkinitramfs.sh
  --unit`) with busybox, `guest/init`, the test binary at `/test/run`, any
  `data =` files under `/test/data/` (`TEST_SRCDIR`), and a `/test/args`
  file holding `args =` (space-joined; `guest/init` word-splits it running
  `/test/run $(cat /test/args)`).
- `foo_test`: a `host_sh_test` (`host_sh.bzl`: the script runs under the
  declared dash, on the declared tools alone) running
  `scripts/run-qemu.sh --unit` (**not**
  `exclusive`: unit-test VMs are cheap enough to run in parallel with each
  other). It passes iff the
  serial log's last `DCFS-TEST-EXIT=` line is `=0`; the log is copied to
  `$TEST_UNDECLARED_OUTPUTS_DIR/serial.log`.

`TEST_TMPDIR` is set in the guest (`/tmp/test_tmpdir`, on tmpfs by
default), so a test that only touches `$TEST_TMPDIR` and doesn't need real
filesystem semantics (xattrs, `FS_IOC_GETVERSION`, `FS_IOC_GETFSUUID`,
`name_to_handle_at` export support -- tmpfs has none of these) needs no
changes at all to run under `qemu_cc_test`.

### A guest test of dcfs itself, in C++

A test that mounts dcfs, runs as a user, crashes the daemon or compares
trees is a `qemu_cc_test` in `test/qemu/guest/` with `dcfs = True` (the
dcfs binary, the checking build for the small and medium tiers, lands at
`/test/data/dcfs`) and a `disks` entry for the backing filesystem. It links
`//test/qemu:guest`, whose `guest.h` has the helpers: `DcfsMount`
(`Start`, `Unmount`, `Crash`, `Log`), `InChild` (a function as a uid, gid and
groups, in a forked child), `Snapshot`, `CompareTrees`,
`ExpectSameAsBacking`; `dcfs/testonly` has `ListDirectory`, `ListTree` and
`RunCommand`. `removed_test` is the first port (from `guest/removed.sh`);
`guest_test` tests the helpers. There is no new guest shell:
`tools/repo_shape.py` refuses it.
One backing filesystem per target: a test that ran on ext4, xfs and btrfs is a
list comprehension over the three (see `removed_test_<fstype>`).

### Giving a test a real disk

A test that needs `TEST_TMPDIR` to be a real filesystem (most of the ones
that talk to `dcfs/backing.{h,cc}` or raw syscalls do) takes an optional
`disks` attribute, same shape as `qemu_test`'s:

```
qemu_cc_test(
    name = "backing_test",
    srcs = ["backing_test.cc"],
    deps = [...],
    disks = [("vdb", "ext4", "32M")],
)
```

`guest/init` mounts the first entry, as its filesystem type (any of
`ext4`, `xfs`, `btrfs`), at `/tmp/test_tmpdir` before running the test.
Currently used by `backing_test`, `syscalls_test`,
`file_handle_test`, and `device_id_test` (see the comment next to each in
`dcfs/BUILD.bazel` for what specifically needs it).

**At most four virtio disks.** A guest sees four of the disks it is given
and no more: with five `-device virtio-blk-device` drives (a `vda` filler, the
test's `vdb`, `vdc`, `vdd` and a fifth) the kernel's command line has five
`virtio_mmio.device=` entries and `/proc/partitions` four disks (measured
2026-10-09, step 15.6; under `bazel coverage` the fifth is the coverage disk,
and the probe fails with `genirq: Flags mismatch irq 8` and a call trace that
the oops check rightly fails on). A disk-spec that starts at `vdb` makes `vda`
a filler that takes a slot; the Debian rootfs, the systemd image and the
coverage disk come after the last `vd` spec. A test with more backing disks
than that leaves room for them by naming the backing disks `sd<letter>` (see
"SCSI disks" below): `mount_dcfs_systemd_test` has ext4 `sda`, xfs `sdb` and
btrfs `sdc` behind one controller, the image `vda`, and under `bazel coverage`
the coverage disk `vdb`: three devices of the four.

### SCSI disks

A microvm has only four usable virtio-mmio devices: the fifth takes
interrupt 8, which the RTC holds (`rtc=on` is deliberate), and its probe
fails with `genirq: Flags mismatch irq 8` (see "At most four virtio disks"
above). A test that needs more disks names its backing disks `sd<letter>`
instead of `vd<letter>` (`("sda", "ext4", "128M")`): `run-qemu.sh` attaches
all of them behind one `virtio-scsi-device`, a LUN each (the letter: `a` is
0), so the controller is the only slot they take. The guest finds a disk as
`/dev/dcfs-scsi/sd<letter>` (`guest/init` links it after the modules are
loaded), **not** as `/dev/sd<letter>`: the kernel names SCSI disks in the
order its asynchronous probes finish, and measured it gave LUN 2 the name
`sdb` in one boot of a guest and `sdc` in the next (the systemd test failed
on its second boot until it used the links). The Debian root, the systemd
image and the coverage disk stay `virtio-blk`, lettered after the `vd<letter>`
specs alone. `qemu_test` and `qemu_cc_test` add the `virtio_scsi` and
`sd_mod` modules to a test that has such a disk (`modules.bzl`).
`scsi_disks_test` shows two disks of the sizes asked for, found by LUN, and
the first as `TEST_TMPDIR`; the command line is checked by
`run_qemu_mkfs_test`. The cost counters (`cost_report`) sum SCSI disks with the
virtio ones, which `boot_test` checks with a write to its SCSI disk (the
systemd test has no budget of its own to show it).

### Sanitizers

```
bazel test --config=asan //dcfs:sqlite_test //dcfs:metadata_cache_test //dcfs:backing_test
```

works the same way: `tools/build_settings:asan_build`/`tools/build_settings:ubsan_build`
(`config_setting`s matched on `--//tools/build_settings:sanitizer=asan`/`ubsan`, set
by `.bazelrc`'s `build:asan`/`build:ubsan`) tell `qemu_cc_test` to skip the
`fully_static_link` feature, and `mkinitramfs.sh` to copy the dynamically
linked test binary's shared-library closure (and ELF interpreter) into the
initramfs instead, from the toolchain's glibc sysroot (`DCFS_SYSROOT` and
`DCFS_READELF`, set by the genrules through `guest_libs.bzl`). ASan needs `ptrace` to symbolize leak reports, which the
guest doesn't have configured; `guest/init` sets
`ASAN_OPTIONS=detect_leaks=0` (only if unset) so that limitation doesn't
fail every ASan build.

`--config=ubsan` is `-fsanitize=undefined -fsanitize=vptr` with
`-fno-sanitize-recover=all` (any report kills the process, so the test fails)
and the C++ runtime linked (`-fsanitize-link-c++-runtime`). Named explicitly
because clang 22's `undefined` omits `vptr`, so `//dcfs:ubsan_runtime_test`
would not catch the misuse. Deliberately left out: `implicit-conversion`
(measured 2026-10-07: the first report of every unit test is SQLite's
`sqlite3.c:190778`, a defined `int` to `unsigned` sign change, and it ends the
run) and `unsigned-integer-overflow` (defined wraparound that Abseil's hashing
and SQLite rely on; `-Weverything` finds our own conversions at compile time),
`float-divide-by-zero` (defined by IEEE 754), `local-bounds` (traps without a
message; `array-bounds` in `undefined` reports), `nullability` (we have no
annotations). `guest/init` sets
`UBSAN_OPTIONS=print_stacktrace=1:halt_on_error=1` (only if unset); the guest
has no llvm-symbolizer, so a stack is addresses and module offsets, while the
report's first line names the source file, line and column from the compiler's
own data. The whole suite passes under it with no report in our code, Abseil or
SQLite, so there is no suppressions file (`UBSAN_OPTIONS=suppressions=` is the
way to add one, with a reason per line). UBSan guests need no more memory than
ASan's `asan_mem=`; `memory_test_xfs` reclaims (`reclaim_scans` > 0) in the
plain build too, at its 448 MiB.

Tests that run on the host and do not depend on how our code is built (TLC,
the man page and flag checks, the repository-shape, SBOM and toolchain checks,
the shell and Python tests of the test tooling) carry
`target_compatible_with = HOST_ONLY_COMPATIBLE` (`test/qemu/host_only.bzl`;
the `tlc_test` and `tla_trace_log_test` macros add it themselves), so
`--config=asan`, `--config=ubsan` and `bazel coverage` skip them instead of
rerunning them under a new configuration hash (`formal:large_test` and
`nolock_test` alone were 19 minutes per sanitizer job). A new host-only test
gets the same line. Tests that read the build's
own flags or binaries (the `flags_test`s, `banned_symbols_test`) are not
host-only and say which builds they are for.

The tools a guest test uses (QEMU, `mke2fs`/`debugfs`, `mkfs.xfs`,
`mkfs.btrfs`, busybox) are downloaded Debian packages, not built here, so
the sanitizer flags cannot touch them and `--config=asan`/`--config=ubsan`
use exactly the plain configuration's files. (Until Phase 24 they were built
from source in the exec configuration, with `exec_file` forwarding rules and
two tests, `tool_identity_test` and `tool_keys_test`, to prove it; all of
that is gone.) `//third_party/debian:host_tools_test` runs each wrapped
tool.

## e2e tests (`qemu_test`)

`boot_test` and `readonly_test` (`test/qemu/BUILD.bazel`) are the bigger,
slower, whole-daemon tests: they boot `//dcfs:main_static` and
`//tools/base:fhtest` in a shared initramfs and drive them through a
`guest/<name>.sh` script picked by the `dcfs_test=` kernel command-line
parameter. They're tagged `e2e` (not `qemu` -- that distinction is gone now
that everything is QEMU) plus the
resource tags in "Test tiers" (no longer `exclusive`), and run as part of
a plain `bazel test //...`; `--config=fast`/`presubmit` select tiers.

```
bazel test //test/qemu:boot_test
bazel test //test/qemu:readonly_test
bazel test //test/qemu:passthrough_test
bazel test //test/qemu:lifecycle_test
bazel test //test/qemu:handles_test
bazel test //test/qemu:setattr_test
bazel test //test/qemu:create_test
bazel test //test/qemu:rename_test
bazel test //test/qemu:write_test
bazel test //test/qemu:nfs_test_uml
```

**Step 11.2b: fsstress and fsx.** `stress_{short,long}_test_<fstype>` run
xfstests' `fsstress` (four or eight processes of random namespace and data
operations, fixed seeds) and `fsx` (random reads, writes, truncates and mmap
operations checked against its own model) against dcfs, then compare the tree
seen through dcfs with the backing file system's own (`stress_digest` in
`guest/stress_lib.sh`) three times: right after the run (mostly the kernel's
FUSE caches, whose entries never expire, answer), after `drop_caches` with
the same daemon running (dcfs's own cache answers), and after a restart
(recovery, then cold lookups). In the small and medium tiers the daemon is
the checking build, which aborts on a broken invariant, so its survival is a
check. `stress_short_test_<fstype>` is medium on all three;
`stress_long_test_<fstype>` is large (112 to 386 s on 2026-10-31);
`stress_random_test_<fstype>`
is `manual` (name it on the command line; CI's sharded `ci_test_driver` skips it
too) and seeds both tools from the kernel's random pool and prints the seeds.
To resize or replay it, give the target `cmdline = "stress_ops=N
stress_fsx_ops=N stress_seed=S stress_fsx_seed=S"` (any subset). What is not
built (AIO, io_uring, btrfs subvolume operations, XFS ioctls) is in
`third_party/xfstests/README.md`.

What the comparison covers: names (sorted), type, mode, link count, owner,
size, symlink target, device numbers, every xattr, mtime and ctime, and the
md5 of every regular file. What it leaves out: atime, directory sizes,
`st_blocks`, inode numbers and generations, and the records of absent names
(they show only through a listing that lacks the name and through the
lookups the run made, which fsstress does not check).

Only the short run checks `require_no_reclaim`. The long and random runs
write more file data than the guest has memory (page cache of 400+ MiB in
512 MiB, about 1.5 M pages scanned), so page-cache reclaim and the FORGETs it
sends are expected, and they assert nothing reclaim can invalidate: every
comparison is against the backing file system, none counts held inodes or
FORGETs.

What the run does not prove. fsstress exits 0 whatever its operations
returned, so the test prints every operation with its errno (`op errno
count`, errno 0 succeeded), requires at least 0.2% of the operations to
succeed as each of creat, mkdir, link, symlink, rename, unlink and write, and
fails on any EIO; the rest may fail. On a FUSE mount these fail every time or
often: clonerange, deduperange and fiemap (ioctls dcfs does not implement,
errno 95 or 25), dread and dwrite (O_DIRECT; the alignment query is an XFS
ioctl), the XFS ioctls (bulkstat, resvsp; frequency 0), the fallocate modes
dcfs does not forward (collapse, insert, unshare, write-zeroes), and
whichever of copyrange, splice and the rename flags the kernel or backing
file system refuses. fsx turns the same kinds of feature off at its first
failure; the test lists what it disabled and requires exactly the expected
set (measured on ext4, xfs and btrfs alike): clone range, dedupe range,
RWF_DONTCACHE, and the fallocate modes collapse, insert, unshare and
write-zeroes (atomic writes need O_DIRECT, which fsx only uses with `-Z`). A
feature that starts working changes the set and fails the test until the
expectation in `guest/stress.sh` moves. What the run does prove is that
whatever the operations did, dcfs and the backing file system agree
afterwards, that nothing returned EIO, and that the daemon survived.

**Step 6.2: pjdfstest shards.** `pjdfstest_test_<fstype>` is a `test_suite`
over four guests, `pjdfstest_{rename,rename2,chown,rest}_test_<fstype>`,
each `guest/pjdfstest.sh` with its shard on the kernel command line
(`pjd_shard=`). The assignment is by a test file's path and fixed
in `shard_of()` there (`rename/` in two by file number, with `chmod/` (moved
from the chown shard in step 6.5, which was the longest by far) in the second;
`chown/`; every other
directory, including any pjdfstest adds later), so it does not depend on
file order. Each shard runs the same two-run comparison on its own
directories and applies only the part of
`pjdfstest.<fstype>.expected_failures` that names them; the guest refuses to
start without a valid shard and fails when more than 5% of the checks fail
directly on the raw filesystem (a broken guest toolchain makes every check
fail on both sides and look "not dcfs's fault": see the busybox
`FEATURE_FANCY_TAIL` note in `docs/plan/log.md`).

**Step 5.2: ext4, xfs and btrfs.** `readonly_test`, `passthrough_test`,
`setattr_test`, `handles_test`, `create_test`, `rename_test`, `write_test`,
`crash_test`, `power_test`, `credentials_test`, `removed_test` and
`pjdfstest_test` are each generated three times -- `<name>_ext4`,
`<name>_xfs`, `<name>_btrfs` -- by `qemu_test_matrix` (`qemu_test.bzl`),
which varies only the first (`vdb`) disk's filesystem across the three
calls to plain `qemu_test` it makes; every command above still works
unchanged (`<name>` is a plain `alias` to `<name>_ext4`), and
`bazel test //...` runs all three variants of each. No guest script is
duplicated: `guest/lib.sh`'s `backing_fstype` detects which filesystem
`vdb` actually is (from the `statfs(2)` magic number -- `stat -f -c %T`
is useless for this, since it prints "ext2/ext3" for ext4's magic
regardless of actual ext2/3/4 version), and the handful of scripts that
have a genuine filesystem-specific branch (`guest/pjdfstest.sh`'s
per-filesystem baseline, `guest/create.sh`'s btrfs-subvolume-boundary
check) use it. See README.md's "tested on" line and docs/conformance.md
for what step 5.2 found: one real dcfs bug (btrfs does not support
`FS_IOC_GETFSUUID` at all; fixed with a `BTRFS_IOC_FS_INFO` fallback) and
otherwise no behavioral differences across the three filesystems --
generation handling, ACL-equivalent-to-mode suppression, and
`security.capability` stripping are all generic VFS behavior, identical on
ext4, xfs and btrfs.

- `boot_test` (`guest/boot.sh`): dcfs and fhtest are present and runnable,
  and the scratch disk mounts.
- `readonly_test` (`guest/readonly.sh`): step 3.2's read-only ops
  (Lookup/Getattr/Readdir(plus)/Readlink/Getxattr/Listxattr/Statfs) served
  from the cache -- inode numbers matching the backing filesystem, and
  (checked via `/sys/block/<dev>/stat`) that a warm cache causes *zero*
  reads from the backing block device, including after killing and
  restarting the daemon against the same cache database. Also, with vdc
  mounted below SOURCE after the start, the directory vdc covers is served
  as itself (`covered-*`): dcfs reads SOURCE through a clone of its mount.
- `deployment_test_<fstype>` (`guest/deployment_test.cc`): russ's layout
  with vdc mounted below SOURCE before or after the start, and vdc's mount
  bound over the same name in the dcfs mount, cold and then warm: dcfs
  starts and serves the covered directory, the bind serves vdc at no FUSE
  request, and the rest stays cached.
- `passthrough_test` (`guest/passthrough.sh`): step 3.3's file contents via
  FUSE passthrough -- a small file and a 64 MiB file read through dcfs
  match the backing files, a content read (unlike metadata) does move the
  backing device's block-read counter, dcfs's own CPU time during a 64 MiB
  read stays low enough that the kernel must be reading the backing file
  directly, a non-read-only open succeeds and its write lands on the
  backing filesystem (step 4.4; `write_test` has the full write-through
  test), 200 open/release cycles leak no fds, and all of this still works
  after killing and restarting the daemon against the same cache database.
- `kernel_facts_test` (`guest/kernel_facts_test.cc`, a `qemu_cc_test` with no
  dcfs in it; the other `kernel_facts_*_test.cc` are in `docs/testing.md`,
  "Differential testing and conformance"): pins of the kernel's setid,
  capability, `/proc` and FUSE request rules, and of what a stopped or aborted
  file system answers, each a kernel behaviour dcfs relies on, cited to the
  kernel source in the test's comments, so that a kernel update that changes
  one fails here. A comment of dcfs can name a case of it.
- `kernel_facts_passthrough_test` (`guest/kernel_facts_passthrough_test.cc`, a
  `qemu_cc_test` that mounts dcfs itself): what the users of a mount meet
  where the kernel does the work. O_DIRECT on a passthrough open behaves
  as on the backing (the same results, the same `EINVAL` for a misaligned
  request on ext4 and xfs, the buffered fallback on btrfs) and the I/O is
  direct (no page of the backing file in its page cache after the write,
  read with `mincore`; a buffered write is the control); clearing O_DIRECT
  with `fcntl(F_SETFL)` leaves the per-open backing file direct (a kernel
  quirk, `docs/plan/notes/kernel-patches.md`); inotify on the mount sees the
  changes made through it, as on the backing; a passthrough write raises
  `IN_MODIFY` on the FUSE inode and on the backing inode; a change made
  directly on the backing raises no event on the mount (the exclusive-access
  limitation). Nothing in it depends on timing: events are queued in the
  syscall and the checks count and order them. The differential half runs in
  `src/native` on the test's disk, a directory dcfs never touches.
- `kernel_facts_btrfs_commit_test` (`guest/kernel_facts_btrfs_commit_test.cc`,
  a `qemu_cc_test` on a btrfs disk, no dcfs, manual and run weekly): pins
  what the btrfs commit ioctls and the `btrfs_transaction_commit` tracepoint
  do (`docs/plan/notes/F1287-events.md`). `BTRFS_IOC_WAIT_SYNC` with the
  running transaction's id (from `BTRFS_IOC_FS_INFO`) waits for the natural
  commit, made by the commit thread; with 0 it does not wait for a running
  transaction; `BTRFS_IOC_START_SYNC` forces the commit; an unprivileged user
  may call them.
- `lifecycle_test` (`guest/lifecycle.sh`): step 3.5's daemon lifecycle and
  CLI -- usage/option validation, a missing or non-directory SOURCE, a
  cache database refused because it belongs to a different filesystem,
  `dcfs.fuse_opt` refused as unknown, a clean SIGTERM
  shutdown (exit 0, unmounted, WAL checkpointed), mounting dcfs back over
  its own SOURCE, and restarting against a previously-used cache
  database. All of it through `mount.dcfs -o dcfs.cache_db=...,
  dcfs.foreground` (step 15.2: the plain SOURCE command line is gone).
- `mount_dcfs_test` (`guest/mount_dcfs.sh`; UML with `time_travel = "ext"`
  only, so the dm-delay waits of its unmount checks are jumps of the clock
  and a run takes seconds, not 87 s; no QEMU run, so the QEMU kernel with
  virtio disks under dm-delay is not exercised; its fsck section serves a
  `strictatime` tmpfs, the access-time rule no other test reaches, measured
  by `bazel coverage` of the UML target: dcfs/backing.cc's strict branch of
  `InitRoot` is hit once with it and not without): the `mount.dcfs` wrapper
  (steps 15.1-15.2) on the ext4 image -- the tree is served (the FUSE
  mount's source is the spec as written, `umount` stops dcfs, SIGKILL
  releases the superblock), the option split (native options such as `ro`
  refused, `dcfs.ro`, `remount` touching only the dcfs mount, an unknown
  `dcfs.` option mounts nothing and says why, `-f`, a file as mount point),
  daemonization (stdio on `/dev/null`, own session, syslog
  through busybox's `syslogd`, a failure after the fork reported by the
  wrapper, `dcfs.foreground`), a directory opened in place (also over the
  same path, busy while mounted), a file mounted
  below the source refused, and a non-root caller. busybox's `mount` runs
  no helpers, so `mount -t dcfs` is a SKIP here (step 15.6 runs it with
  util-linux).
- `handles_test` (`guest/handles.sh`): step 3.4b's NFS export handles
  (`FUSE_CAP_EXPORT_SUPPORT`, exercised with `//tools/base:fhtest`) -- a handle
  for a file on the source device opens and
  reads back the right content; the reported generation is 0 for the root
  and nonzero (and stable across a restart) for everything else; a handle
  survives a daemon restart against the same cache database; a doctored
  generation is rejected with ESTALE; an inode number recycled behind
  dcfs's back invalidates the old row so its handle comes back ESTALE; and
  wiping the cache database -- the one case that does *not* survive --
  also yields ESTALE, from a freshly reseeded generation counter. It
  cannot show a name created behind dcfs's back become visible (the
  exclusive-access model: write-through invalidates only changes made
  through dcfs), and does not try. A check that fails for a reason
  outside dcfs (a kernel gap) is kept and disabled googletest-style:
  `disabled` (`guest/lib.sh`) reports it as `TEST DISABLED_<name>
  DISABLED (<reason>)` and its would-be verdict ("would PASS"/"would
  FAIL") on the next line, never failing the run. The one kernel
  bug kept this way is `casefold_tune_oops_test`'s
  `DISABLED_casefold-tune-online-oops`, the reproducer (Linux 6.18 to
  7.3-rc): `EXT4_IOC_SET_TUNE_SB_PARAM` (`testutil ext4-tune-casefold`)
  switches casefold on under a mounted ext4 without loading `sb->s_encoding`
  (only mount does), `chattr +F` checks only the feature bit, and the next
  readdir of the directory dereferences NULL in `utf8byte`. It would PASS
  when the listing works or the kernel refuses the ioctl or `+F`.
- `setattr_test` (`guest/setattr.sh`): step 4.1's `Setattr` write-through --
  chmod on a regular file, a directory, and a fifo (the three dispatch
  paths in `SetAttr`), plus `EOPNOTSUPP` chmod-ing a symlink
  itself; chown; truncate (shrink, grow, and EISDIR on a directory); and
  utimes (an explicit timestamp, "now", and a nanosecond-precision
  timestamp). Every change is checked against `/src` (it actually landed
  on the backing filesystem) and again via `/mnt` after dropping every
  cache with vdb's sectors-read counter unchanged (served from dcfs's own
  cache, not a fresh read), including a final whole-tree pass and a repeat
  of the whole thing after killing and restarting the daemon against the
  same cache database. Uses `//tools/base:testutil` (a tiny static helper, also
  baked into the initramfs) for the handful of things busybox's applets
  cannot do precisely enough: `truncate(2)` with no intervening `open()`
  (busybox's `truncate -s` instead opens O_WRONLY and calls `ftruncate(2)`
  on the resulting fd) and
  `fchmodat(2)` with `AT_SYMLINK_NOFOLLOW` (busybox's `chmod` has no
  `-h`/`--no-dereference`, so it can never target a symlink itself).
- `create_test` (`guest/create.sh`): step 4.2's create-family write-through
  ops -- mkdir (plain, nested, EEXIST, ENOENT on a missing parent), create
  via a shell redirect (content, size immediately after close, and
  O_EXCL/noclobber -> EEXIST without touching the existing file), mknod (a
  FIFO), symlink (resolving and dangling), link (nlink/inode agreement
  between the two names and both sides) -- each checked against both `/src`
  and `/mnt`; a normalized `find`+`stat` listing of the whole tree agreeing
  between the two sides; and (checked via `/sys/block/<dev>/stat`, as in
  `readonly_test`) that a full metadata pass over everything just created
  causes *zero* reads from the backing block device, including after
  killing and restarting the daemon against the same cache database.
- `rename_test` (`guest/rename.sh`): step 4.3's remove/rename write-through
  ops -- unlink (plain, of one hard link, and of a file still open, whose
  content stays readable and whose row, and so its handle, lives until the
  last close and is then ESTALE), rmdir (empty, ENOTEMPTY, ENOENT), and
  rename (same dir, across dirs, over an existing file whose old row is
  deleted, `RENAME_NOREPLACE` -> EEXIST, `RENAME_EXCHANGE`, a directory with
  children whose whole cached subtree moves with it, a directory over an
  empty directory, via `//tools/base:testutil rename2`
  since busybox `mv` falls back to copy+delete). Every result is checked on
  `/src` and via `/mnt` after dropping every cache with zero sectors read
  (negative entries and directory completeness are recorded, not re-read),
  then as a whole tree, and again after a daemon restart.
- `write_test` (`guest/write.sh`): step 4.4's write-through file I/O and the
  "one backing file per inode" fix -- plain writes (create, append,
  in-place overwrite, `O_TRUNC` on an existing file via the kernel's own
  `SETATTR(size=0)`, a 64 MiB passthrough write low enough in daemon CPU
  time to prove the kernel moved the bytes); two concurrent opens of one file
  (both readers, and a
  reader held open across a writer's open/write/close) all succeeding,
  which used to EBUSY/EIO before this step because every open got its own
  passthrough backing file; a writer's close making its effect on size
  visible immediately even while another open of the same file remains
  outstanding; fsync; fallocate (plain, `KEEP_SIZE`, `PUNCH_HOLE`, checked
  against `/src`'s block count); setxattr/getxattr/listxattr/removexattr on
  a file, a directory, and (`EPERM` for the `user.` namespace) a symlink,
  with getxattr of an unchanged value served from cache with zero sectors
  read; getxattr through the mount answering exactly what the backing
  filesystem does after a setxattr of an ACL equivalent to the mode (ext4
  stores none), a chmod of a file with an ACL (ext4 rewrites it), and a
  chown, truncate or write of a file with `security.capability` (removed)
  -- step 4.11; a second `mkdir` of an already-existing directory (4.2's
  create-family failure paths now re-resolve the name instead of leaving it
  unknown) followed by listing that directory's own `..` with zero sectors
  read; a normalized `find`+`stat` listing of the whole tree agreeing
  between `/src` and `/mnt`; and all of it -- including the xattr still
  being served from cache -- surviving a daemon restart against the same
  cache database.

- `nfs_test` (`guest/nfs.sh`; UML with `time_travel = "ext"` only, as
  `nfs_test_uml` and `nfs_test_btrfs_uml`, no QEMU run since 2026-12-19: the
  grace and lease waits are jumps of the guest's clock, 4 s of wall time
  against 57, and two boots must make the same requests; what is lost is
  the QEMU kernel's nfsd with virtio disks): step 5.3's real NFS export --
  dcfs mounted
  and then re-exported over loopback NFSv4 (`rpc.nfsd`/`rpc.mountd`/
  `exportfs`, from a small Debian chroot; see "NFS test and the Debian
  rootfs" below) checks a normalized listing matching `/src`; a metadata
  pass over NFS causing zero backing-device reads (the NFS client's own
  attribute/dentry cache is defeated by `drop_caches`, same mechanism as
  everywhere else in this repo, so this is a real round trip through nfsd
  and dcfs, not served from the client); a content read matching `/src`
  and moving the backing counter; a file held open over NFS surviving a
  `dcfs` restart with no ESTALE/EIO (`nfsd`'s own export-path cache needs
  an explicit `exportfs -f` after the restart to pick up the new mount --
  ordinary NFS administration, not a dcfs workaround); a write through NFS
  landing on the backing file and reading back correctly (step 4.4); and
  wiping the cache database failing a read on the held pre-wipe file
  after the client's forced state recovery (SETCLIENTID_CONFIRM up by one,
  the client's `error = -116` ESTALE line, no READ sent; ESTALE if the
  read revalidated with a GETATTR, EBADF if not; zero backing I/O)
  followed by a working fresh mount. On btrfs, a subvolume of the
  source is listed as a stub and nothing behind it is readable through the
  export (`nfs-boundary-*`).

- `pynfs_test` (`guest/pynfs.sh`; UML with `time_travel = "ext"` only, the
  shards are `pynfs_<n>_test_uml`, no QEMU run since 2026-12-19: the suite's
  waits for the grace period and the leases, 325 s of the 668 s, are jumps of
  the guest's clock, and each shard takes about 10 s of wall time; two boots
  must make the same requests and print the same `TIME` numbers, which the
  runner also prints as `TT-LOG` lines; the codes still reach the guest as the
  `dcfs_pynfs_codes=` kernel word, the shard's selection of what to judge,
  not a value a verdict is computed from; what is lost is the QEMU kernel's
  nfsd with virtio disks) -- F1131 -- the pinned pynfs
  conformance suite's locking groups run against dcfs exported over
  loopback NFSv4 and against the same backing exported plain, in one
  guest (four of them, each with a share of the test codes:
  `PYNFS_SHARDS`), every outcome compared between the two exports (the
  differential
  `third_party/pynfs/README.md` specifies; the runner is
  `//third_party/pynfs:runner`, the map of what each test asserts is in
  that README). The suite speaks the protocol itself, so there is no
  kernel NFS client in the checked path at all; the one client mount is
  the runner's grace wait. One backing (ext4).

The serial console log lands at
`bazel-testlogs/test/qemu/boot_test/test.outputs/serial.log` (Bazel's
`TEST_UNDECLARED_OUTPUTS_DIR`), or in the test's `TEST_TMPDIR` if that
variable isn't set (e.g. running `scripts/run-qemu.sh` by hand).

### Adding a new e2e test

Add a `guest/<name>.sh` script and wire it up in `test/qemu/BUILD.bazel`.
The test's guest gets that script, and the scripts it names (`. lib.sh`, or
any other mention of a script's file name that is not in a comment), as an
archive of its own appended to the image (`scripts_cpio` in `qemu_test.bzl`).
The action that builds it reads every guest script and works out the closure
itself, so there is no list to keep; Bazel keys the test on the archive, so a
change to a script reruns only the tests that use it (row F1479). The list of
what the archive holds is `scripts_<name>.list` beside it. A script that
needs a file the archive lacks (a name made up at run time) stops at the `.`
with sh's "can't open"; `//test/qemu:missing_source_test` pins that, and
`//tools:guest_script_closure_test` names the scripts a test's list lacks. A
test is either a single-filesystem test:

```
qemu_test(
    name = "<name>_test",
    guest_script = "guest/<name>.sh",
    disks = [("vdb", "ext4", "256M")],
)
```

(plus `mem=`/`asan_mem=` if its `MEM` line, in the serial log, says it needs
more than the default 256/384 MiB; see "Guest memory")

or, if the test exercises backing-filesystem-dependent behavior worth
checking on ext4, xfs and btrfs (step 5.2), as three:

```
qemu_test_matrix(
    name = "<name>_test",
    guest_script = "guest/<name>.sh",
    disks = [("vdb", "ext4", "256M")],  # the fstype here is only a
                                         # placeholder; qemu_test_matrix
                                         # overrides it per generated
                                         # variant. Use >=320M if any disk
                                         # here might become xfs: mkfs.xfs
                                         # refuses anything under 300MB.
)
```

An ext4 disk tuple may carry mke2fs options as a fourth element, e.g.
`("vdb", "ext4", "320M", "-O casefold -E encoding=utf8")` (`copy_test`: a
filesystem on which `chattr +F` works); `qemu_test_matrix` keeps them for the
ext4 variant only. Make such features at mkfs time: switching casefold on
under a mounted ext4 (`EXT4_IOC_SET_TUNE_SB_PARAM`) leaves the kernel without
the encoding, and the next readdir of a casefolded directory oopses.

which generates `<name>_test_ext4`/`_xfs`/`_btrfs` plus a plain
`<name>_test` alias to the ext4 variant -- see `guest/lib.sh`'s
`backing_fstype` for how a script detects which filesystem it is actually
running against, needed only if the test has a genuine filesystem-specific
branch (most don't: see the "Step 5.2" paragraph above).

`guest/init` runs the script named by the `dcfs_test=` kernel command-line
parameter (the macro fills this in from `guest_script`'s basename) via
`sh`, then reports `ALL-TESTS-PASSED` or `TEST-FAILED` based on its exit
status. A systemd test may give `guest_binary = "/abs/path"` in place of
`guest_script`: a program its `systemd_image` holds (a derived image lays it
in); the path is the `dcfs_test=` word, `guest/init` does not look for it in
`/tests`, and `guest/systemd_run.sh` runs it in place of `sh /tests/<name>`.
That test has no guest script, so no script closure.

## The systemd guest (step 15.6)

`mount_dcfs_systemd_test` runs `mount.dcfs` the way a machine runs it: through
util-linux's `mount(8)`, `/etc/fstab` and systemd's mount units, in a
released Debian cloud image booted with systemd as PID 1. The busybox guest
of `mount_dcfs_test` calls the wrapper directly (busybox `mount` runs no
`mount.<type>` helpers), so it cannot show what libmount adds to the helper's
options, how a remount finds `mount.fuse.dcfs`, which source libmount hands
over, what status `mount(8)` returns, or what systemd does with the daemon
(`third_party/debian_cloud/README.md` has the image, its pin and how to move
it).

How it boots, in `qemu_test(systemd_image = ..., boots = 2)`:

1. `run-qemu.sh --systemd-image IMAGE --qemu-img QEMU_IMG` makes a qcow2
   overlay on the pinned image (the image itself is never written) and
   attaches it as the next virtio-blk disk after the test's `vd` disks
   (`vda` for the SCSI disks of `mount_dcfs_systemd_test`, which are not
   virtio-blk). The kernel is the project's test kernel, the initramfs the
   usual one with the modules for `ext4`, `xfs`, `btrfs`, `fuse`, `virtio_blk`,
   `virtio_scsi` and `sd_mod`; `dcfs_systemd=/dev/vda1` (the image's root
   partition) is on the command line.
2. `guest/init` mounts that partition, installs dcfs, `testutil`, `fhtest`
   and `/tests` in it (`install_dcfs_into`, the same function the NFS test's
   chroot uses), runs `guest/systemd_install.sh` (the oneshot unit, the
   masked getty templates and network services, an empty `/etc/fstab`), moves
   `/proc`, `/sys` and `/dev` over and `exec switch_root`s into systemd.
3. `dcfs-test.service` (after `multi-user.target`) runs
   `guest/systemd_run.sh`: it starts the memory sampler again (the one
   `guest/init` started lives in the old root; the program is the file
   `mem_sampler` they share), runs `guest/mount_dcfs_systemd.sh`,
   prints the `MEM` line, the kernel's failures and `ALL-TESTS-PASSED` or
   `TEST-FAILED` on the serial console like every other guest, and runs
   `systemctl reboot`. The reboot stops the mount units and ends QEMU (no
   ACPI, `-no-reboot`).
4. `--boots 2` boots the same disks again for the checks that need a reboot,
   each boot a full run with its own `MEM` line and verdict
   (`boot1.log`, `boot2.log` in the test's outputs); the script reads
   `dcfs_boot=` from the command line.

A guest that goes wrong before the script (a unit that fails, emergency mode)
shows nothing of why: `ShowStatus=no` keeps systemd's own lines off the
console so that they do not split the `TEST` lines. Add `cmdline =
"systemd.log_level=info systemd.log_target=console"` to the test target for
the length of the investigation, and read `boot1.log` in the test's outputs.

Root login is disabled: the nocloud image logs root in on the serial console
without a password, so the getty templates are masked and the test checks
that nothing listens (`console-login-disabled`). No network, no cloud-init.

What it checks (every check of dcfs fails in a guest without the wrapper
installed and in one whose `mount.dcfs` exits 0 and mounts nothing, which the
step's commit message quotes; the guest's own checks, pid 1, util-linux, the
disabled console login and the `nofail` boot, do not depend on the wrapper):

- through `mount(8)`: `mount -t dcfs` reaches the helper; libmount's `rw`,
  `nofail`, `_netdev`, `defaults` are not errors; `mount -o remount,dcfs.ro`
  and `remount,rw` reach the wrapper by the type `fuse.dcfs`
  (`mount.fuse.dcfs`) and toggle only the dcfs mount; a native option in a
  remount is ignored with the wrapper's WARNING on mount's stderr; which
  unmount helper libmount runs (step 15.6b): `umount -c` and systemd's stops
  run `umount.fuse.dcfs`, a plain `umount PATH` looks for `umount.fuse` alone
  (the check reads libmount's debug output), `umount.fuse` is the fallback when
  `umount.fuse.dcfs` is not installed, and `umount -N 1` unmounts; the helper
  unmounts as `umount -i` and waits for the daemon (the boot-1 checks run with
  the opt-in `umount.fuse` linked as well), so `umount X && mount X`,
  `systemctl restart rp.mount rp-c.mount` (both named, so its status is the
  jobs' and the journal since a cursor must show no failure; also `/data`,
  which `local-fs.target` requires) and a reboot work;
- the README's recipes with util-linux: `mount /data` takes its fstab line's
  options, `mount -o remount,dcfs.ro /data` has libmount merge the line's
  options into the helper's (the native `noatime` is ignored with the
  WARNING), `umount -R /data` unmounts a tree, a SIGKILLed daemon leaves a
  dead mount that `umount -l` clears before the instance mounts again,
  `x-systemd.requires-mounts-for=` is accepted and recorded;
- the quiet kernel (`guest/init`, step 26.14) is still in force under
  systemd: nothing in the image changes it (`/usr/lib/sysctl.d` of Debian 13
  has `kernel.sysrq`, `fs.protected_*`, `vm.max_map_count`, `net.ipv4.*`, the
  pid limit and the core pattern, no `vm.dirty_*`, `laptop_mode` or
  `vfs_cache_pressure`), and the test reads the four values back;
- the exit statuses `mount(8)` returns: a usage error 1, a failed start 32
  (cache database locked), a native failure its own (`mount -t bogusfs`, a
  missing device), each with dcfs's one `E...` ERROR line on mount's stderr
  and nothing mounted;
- fstab: an ext4 by `UUID=` (`noatime` passed to its own mount) with a dcfs
  line over it, an xfs and a btrfs by `UUID=` each with a dcfs line (the
  kernel mounts them; the image has no xfsprogs or btrfs-progs, `run-qemu.sh`
  made the filesystems), a dcfs line nested under the first (`dcfs.ro`), a
  dcfs line over a local directory with `_netdev` (an ordering test: network
  backings are not supported yet) and a `nofail` mount of a device that is
  not there with its dcfs line (under `mount -a -t dcfs` that line mounts
  over a plain directory; `nofail` on the missing device is covered at boot
  by the units), mounted by `mount -a -t dcfs` and then by the units
  systemd generates from them
  (`systemctl start`, `status`, `findmnt`), with one daemon and one cache
  database each (not hosted: NFS, the image has no NFS client
  and the guest no network; `nfs_test` covers NFS on the other side); a child
  requires its parent; stopping the child leaves the parent and stopping the
  parent stops the child; a start that fails marks the unit failed with
  dcfs's message in the journal;
- fsck (step 15.5): `fsck /data` runs `fsck.dcfs`, which finds the line
  through `findmnt --fstab`, notes that a directory has no device to check and
  checks the cache; `fsck /data -- -n` reports a corrupt cache (status 4),
  `-- -y` deletes it (status 1), `fsck /mnt/live` says there is no device
  (status 0); `fsck -A -N` lists `fsck.dcfs` for a passno-2 dcfs line and
  `fsck -A` runs it; and after the reboot systemd ran no `systemd-fsck@`
  unit for that passno-2 dcfs line (its generator makes them for devices
  only), while it did run one for the ext4 device's line;
- the journal: the daemon's syslog lines are attributed to its mount unit
  (`journalctl -u data.mount`, `_SYSTEMD_UNIT=`) at the threshold the
  options set (`dcfs.stderrthreshold=0` shows the INFO narrative; the
  default hides it);
- after the reboot: the fstab mounts were made by systemd at boot, the
  parent before the child; the previous boot's daemons each logged a clean
  shutdown and this boot's starts all found it clean (the reboot stops each
  mount unit through `umount.fuse.dcfs`, which returns when the daemon has exited,
  so systemd's last SIGTERM finds nothing left to kill); a warm tree reads
  nothing from
  the backing disk (`sectors_read`); a `nofail` mount of a missing device did
  not hold the boot (the script began while that mount's start job was still
  waiting, with its device timeout set to ten minutes).

`deployment_systemd_test` (`guest/deployment_systemd.cc`, F1548) runs russ's
file server layout under the same image with the NFS userland added
(`//third_party/debian:cloud_nfs`): a btrfs pool with a subvolume and a
submount, dcfs over the pool, the two bound over their names in dcfs's view and
an NFS export of the dcfs mount, all from `/etc/fstab`, over three boots (the
build, a clean reboot, a power cut). It is static against the image's own glibc,
so it does not run under the sanitizers.

`mount_dcfs_test` (busybox, no findmnt) runs `fsck.dcfs -o OPTIONS` on the
cache: a garbage cache is reported by `-n` and deleted by `-y`, a database a
daemon holds is reported (8) and left, usage errors are 16. No backing
checker runs, since a source directory has no device to check.

What the real `mount(8)` path showed that the busybox guest could not:

- libmount resolves a `UUID=`/`LABEL=` source to the device path before it
  calls the helper (`mount.dcfs /dev/vdb /data -o ...`, also from systemd's
  mount unit), so the FUSE mount's source, and `findmnt`'s, is `/dev/vdb`,
  not the spec as written in fstab (plan decision 11 holds for sources
  libmount does not resolve: `/srv/raw`, `nas:/export`). The test pins what
  happens; the wrapper cannot recover the tag.
- the daemon lives in its mount unit's cgroup and its syslog lines carry the
  unit, with no systemd-specific code, as designed. The kernel does not wait
  for the daemon of a plain FUSE mount, systemd called the unit stopped as
  soon as the mount was gone ("Unit process N (mount.dcfs) remains running
  after unit stopped"), and **`systemctl restart` of a dcfs mount raced the old
  daemon**: the new one found `Cache database ... is in use by another dcfs
  process` (exit 32) in most restarts, a mount `local-fs.target` requires sent
  the machine to `emergency.target`, and a reboot left a daemon "unclean" in
  about half the runs. Step 15.6 kept those checks disabled; step 15.6b made
  them real with `umount.fuse.dcfs` (below).
- which helper libmount runs depends on how it finds the mount
  (`LIBMOUNT_DEBUG=all` on util-linux 2.41). `umount -c` (what systemd runs)
  looks the mount up in mountinfo and runs `/sbin/umount.fuse.dcfs`; a plain
  `umount /mnt/m` logs `lookup by statfs` and `mountinfo unnecessary
  [type=fuse]` and tries `/sbin/umount.fuse`, `/sbin/fs.d/umount.fuse`,
  `/sbin/fs/umount.fuse`: with only `umount.fuse.dcfs` installed it runs no
  helper, and the unmount-then-mount-at-once checks fail with `Cache database
  ... is in use` (exit 32), (measured 2026-10-09); the boot-1 checks link `umount.fuse` for that reason. dcfs's binary is installed under both names
  (`install_dcfs_into`, `mkinitramfs.sh`; `umount.fuse` only in
  `/usr/local/bin`, linked into `/sbin` by the test); for a FUSE mount that is
  not dcfs's it runs `umount -i`, and busybox's umount has no `-i`:
  `mount_dcfs.sh` makes `/bin/umount` a script that drops it.
- `crashed_daemon_test` checks the helper's wait itself: it holds the flock of
  the daemon's lock file past the daemon's exit, and the helper returns only
  once it is free, or at once with fusectl not mounted. The busybox guest
  (`mount_dcfs_test`) checks what it looks at: the helper returns after the
  daemon has
  done its last act (removed its lock file; the process is a zombie a moment
  later, so the check is the file), a crashed daemon is not waited for, a
  symbolic link to the mount point works, unmounting one of two bind copies,
  `umount -r` on a busy mount and a copy in another mount namespace return at
  once with the daemon alive, the last copy's unmount waits (and fusectl's
  entry for the connection is there before it and gone after it), `-l` does
  not wait, and a busy mount fails with umount's own status.
- `mount -t nosuchfs` is `-t no` + `suchfs` to util-linux (the `no` prefix
  negates a type list); the test uses `bogusfs`.

Cost (2026-10-09, KVM, a 4-core host shared with other work): a 388 MiB image
download once; the whole test about 60 s, systemd taking 7 to 11 s to reach the
script on each boot; a 320 MiB guest (`peak_used` 61 MiB, `reclaim_scans=0`,
dcfs 7 MiB per daemon, measured at 256); tier medium, the one guest limit
("Guest timeout"), which the two boots share (measured about 31 s, step 5.13).
Run it with `bazel test //test/qemu:mount_dcfs_systemd_test`;
`--test_output=all` prints both boots. Coverage is not collected from this guest
(the daemons are not started from `guest/init`'s environment).

## xfstests (Phase 17)

Step 17.1: xfstests' generic tests against dcfs on ext4, xfs and btrfs. The
runtime (bash, GNU userland, `xfs_io`, perl, the helper programs) is a root
file system image that `guest/init` chroots into, as the NFS test does with
its Debian image; `third_party/xfstests/README.md` ("The runtime") says what is
in it, what was left out and which tests that turns into "not run".

- `guest/xfstests.sh` mounts the devices `/dev/vda` and `/dev/vdb` natively, on
  `/backing/test` and `/backing/scratch` (dcfs serves a directory, not a
  device: step 15.11), and makes the directory `fs` of each xfstests'
  `TEST_DEV` and `SCRATCH_DEV`; xfstests mounts them through
  `mount -t fuse.dcfs` (`FSTYP=fuse`, `FUSE_SUBTYP=.dcfs`; the mount's source is
  the directory, which is what `df` and `umount` of xfstests go by). The
  directory is not the native mount's root because `umount ROOT` would
  unmount the native file system, which dcfs holds. A directory is not a block
  device, so the tests that act on the raw devices are "not run" with
  xfstests' own reason ("require ... to be valid block disk"). The script
  runs the tests of group `auto` less
  `guest/xfstests.excluded`, `guest/xfstests.<fstype>.excluded` and the slow
  tests (below), ten per `check` (fewer when the run's own time is nearly
  spent), and compares the outcome of each with the lists of the file system:
  `xfstests.<fstype>.expected_failures` (each with its reason) and
  `xfstests.<fstype>.notrun` (each with xfstests' reason, digits as N). The
  run fails on a failure that is not listed; on a listed test that passes,
  does not run or times out (a listed failure is deterministic); on a "not
  run" test that is not on the notrun list or whose reason changed (xfstests
  turns a broken probe of O_DIRECT, fallocate, xattrs, ACLs, statx, ... into
  "not run", so a test that used to pass must not slip into it unseen) and on
  a listed "not run" test that ran; on a test with no result; and when fewer
  than an eighth of the tests ran (a fifth do: the rest are "not run" for what
  FUSE cannot do; a broken runtime reports everything "not run").
  `xfstests_lib.sh` has the checks and `xfstests_gate_test` their known-bad
  fixtures. `scripts/xfstests-notrun.sh` writes a notrun list from the serial
  logs of a run; read it before listing it, since a reason that says a probe
  broke (`xfs_io ... failed`) is a finding. The QEMU and UML guests share
  the lists; a test whose reason differs between them (generic/413 and 605:
  QEMU's dax mount fails, UML has no huge page size) lists one for each,
  `generic/413 qemu: R1 || uml: R2`, and each guest's run gives its own.
- The single-case profile targets (`xfstests_slow_generic_*_test_*_uml`) boot
  the checking build of dcfs and pass `dcfs_counters=required`: the guest's
  `COST-DAEMON` line sums the daemons' counters (steps, transactions, backing
  calls, requests by opcode), and `cost_report` fails the guest if no daemon
  wrote a file. The shards boot the plain daemon, whose costs they measure.
- The scratch device gets a new file system (`mkfs`, whose status is checked,
  after its native mount is unmounted, which also needs the daemon gone) before
  each batch, and the guest's `/cache` and `/tmp` are tmpfs. The image's `mount`
  only adds dcfs's options; its `umount` puts the mount point of a dcfs mount
  in the place of its source (`umount SOURCE` is how xfstests unmounts, and
  umount(8) takes a path that is a directory for a mount point only) and runs
  `umount -c`, so that umount finds the type `fuse.dcfs` and runs
  `umount.fuse.dcfs` (step 15.6b; a plain `umount PATH` asks `statfs(2)`,
  which has no subtype, and would run no helper: generic/097 mounted again at
  once and was refused, "in use by another dcfs process"). The
  helper returns when the daemon has exited, so a remount finds the cache
  database free, and xfstests' unmount/mount cycles regression-test it. The
  helper learns that the unmount ended the superblock from fusectl, so the
  guest mounts it (`xfstests-fusectl`): without it umount returned at once,
  and under load generic/464, 524, 610 and 754 found the cache database still
  locked by the old daemon (step 26.22).
  `check`'s output goes through a pipe that the script reads
  a line at a time. No test has a time of its own, and the run has none: the
  harness's limit (the shard's class, `eternal`) is the only guard, and the
  script logs "xfstests: generic/NNN started (hang suspected in generic/NNN if
  the run is killed before its result)" as each test starts, so a run the
  limit kills names the test. A slow test on a slow host (TCG) is no failure.
- `xfstests_<n>_test_<fstype>` are the shards (twenty-three per file
  system, a prime count, see `BUILD.bazel`; `enormous`, `eternal`, 1024 MiB,
  one vCPU; shard 15 has two),
  `xfstests_test_<fstype>` the
  suites over them. BUILD gives each guest
  `xfstests_shard=<n> xfstests_shards=23` (`XFSTESTS_SHARDS`), and the shard
  of a test is a hash of its name modulo 23 (`guest/xfstests.shard.awk`:
  `h = 31 * h + byte` mod 2^32 over the id, Java's `String.hashCode`; an id
  that is not ASCII is refused), so adding, removing or excluding a test
  moves no other test and a shard's budgets and cache stay valid for the
  tests they were measured on (`xfstests_script_test` pins the hash and
  checks that property). Every one carries the tags `xfstests` and
  `xfstests-<fstype>`.
- **Slow tests (17.3)**: 40 tests take most of the 200 s limit or more through
  dcfs (4-37 s natively for ten of them; `guest/xfstests.slow`, and
  `xfstests.<fstype>.slow` for the ones slow on one backing). They are not in
  the normal set. The slow set (`xfstests_slow_<n>_test_<fstype>`, 20 shards
  on each of ext4, xfs and btrfs, two tests per shard,
  `manual`, tag `xfstests-slow`) is
  meant for the weekly run, with the same gate and its own lists
  (`xfstests.slow.<fstype>.expected_failures` and `.notrun`, empty until step
  17.3 writes them from the first runs). BUILD passes set, shard and count on
  the kernel command line directly to `guest/xfstests.sh`. File-order
  positions k and k+K pair expensive tests with cheap ones, K = ceil(count/2);
  two 1500 s limits fit the unchanged 3400 s run budget. The repo-shape check
  rejects shard counts that disagree with the lists.
  Each test's results line carries what
  the test cost (step 26.17, "Budgets in three parts"): the daemon's CPU time
  (`dcfs-cpu=`) and the disks' I/O, so that 17.3 can tell dcfs's cost from the
  host's load and see where the slow tests spend it: `scripts/xfstests_costs.py`
  (`bazel run //test/qemu:xfstests_costs_bin -- DCFS_LOG NATIVE_LOG`) puts the
  lines of a shard and of the same shard run natively (`xfstests_native=1`) side
  by side, the tests dcfs slows most first, with the seconds it added, how many of
  them the daemon spent computing, and the writes and flushes (fsyncs, at the
  device) it added.
- **CI**: the shards are not in the `full`, `asan` and `ubsan` partitions
  (`ci_test_driver` leaves out the tag; `//tools:ci_test_driver_test` and
  `//test/qemu:xfstests_tags_test` check it). The `xfstests` job of
  `.github/workflows/ci.yml` runs `ci_test_driver --tag=xfstests` on
  one runner, and does nothing without KVM.
- **Sanitizers**: the shards build and run under `--config=asan` and
  `--config=ubsan` (the guests are glibc throughout). The sanitizer builds'
  helper programs and dcfs are larger, so the image is not a constant size:
  `mkxfstests_rootfs.py --margin` makes it the staged tree plus the room the
  guest writes into it (`guest/init` copies dcfs and, under a sanitizer, its
  libraries into the image), and the guest's memory is E2E_ASAN_MEM or
  larger.
- For working on the suite, the guest reads words from the kernel command line
  (`cmdline = "..."` of `qemu_test`): `xfstests_run=generic/001,generic/002` runs
  just those tests (no gate; with `xfstests_gate=1` each must pass, or have
  its listed outcome), `xfstests_native=1` runs them on the backing file
  system without dcfs (what the backing answers: the `xfstests_<n>_native_test_<fstype>`
  and `xfstests_dev_test_<fstype>` targets, `manual`), `xfstests_batch=` is
  the tests per `check` (10).
- The serial log has a line per test (`xfstests: generic/NNN pass 12s
  dcfs-cpu=2.500s reads=10 writes=40 sectors_read=80 sectors_written=900
  flushes=30`: the wall time since the previous test's end, the CPU of the
  daemons in that time, exact, and the I/O of `vda` and `vdb`; a "not run" test
  says why), the evidence of each failure
  (the diff against the golden output, the tail of the test's `.full`), a stall
  report for a test killed at the limit (the processes, the daemon's CPU time
  and kernel stack: slow or hung), the last lines dcfs logged when the run
  failed, and a summary with the seconds the shard took.
- Tests that act on the raw scratch device (`_require_block_device
  $SCRATCH_DEV`, about 35): all are "not run" through dcfs, whose `SCRATCH_DEV`
  is a directory (before step 26.30, when it was the device, generic/076 (a
  `cat` of the device while fsstress runs; a read), generic/740 (`mkfs` of every
  kind on the unmounted device) and 411 and 589 (mounts of the same device,
  expected failures) ran: what they passed was the block layer's, not dcfs's).
  With `xfstests_native=1` they run on the device, which is what the native
  shards are for.

## NFS test and the Debian rootfs

`nfs_test` (above) needs `rpc.nfsd`/`rpc.mountd`/`exportfs`/`mount.nfs4`,
none of which fit in the busybox-only initramfs every other test runs
from. It gets them by chrooting into a small Debian tree instead.

### Building the image

Phase 4, part c (`docs/plan/phases/04-pinned-host-tools.md`): the image is
built by Bazel, from packages `rules_distroless` resolves and fetches from
a pinned `snapshot.debian.org` timestamp -- not a live mirror, and no
longer a step run once by hand into `~/.cache/dcfs`. See
`third_party/debian/README.md` for the package list (with each package's
reason), the pin and its update procedure, and exactly how the image is
assembled (`mke2fs -d` against a flattened package tree, using the
Debian's `//test/env:mke2fs`, not
a host tool -- no root, no network, no loop mounts in the Bazel action
itself).

```
bazel build //third_party/debian:rootfs
```

produces `bazel-bin/third_party/debian/rootfs-debian.ext4` (768 MiB
nominal, ~245 MiB actual content -- `nfs_test`'s `rootfs =
"//third_party/debian:rootfs"` attribute depends on this target directly;
`run-qemu.sh` still copies it into each test's own `$TEST_TMPDIR`, same as
before, so the guest can write to it freely without disturbing the cached
original).

### Boot mode: chrooting instead of switching root

The initramfs boot stays the fast path for every other test. `qemu_test`
takes an optional `rootfs = "//third_party/debian:rootfs"` attribute
(`test/qemu/qemu_test.bzl`): when given, `run-qemu.sh` copies the built
image into the test's own tmpdir, attaches it as an extra virtio-blk disk
at the next free `/dev/vd<letter>`, and passes `dcfs_rootfs=/dev/vd<letter>`
on the kernel command line. `guest/init` mounts it on `/newroot`,
bind-mounts `/proc`, `/sys`, and `/dev` into it, copies `dcfs`/`fhtest`/
`testutil` and `/tests` in, brings up loopback (in the initramfs's own
network namespace -- `chroot(2)` doesn't touch that), and `chroot`s into it
to run the guest script with GNU coreutils/findutils and nfs-utils
available, instead of running it straight from the busybox initramfs.

### The cthon04 lock cells: a unit test with the image

The cthon04 lock cells (`guest/cthon04_test.cc`, one target per mount) are
`qemu_cc_test`s with a `rootfs` (the test mounts and chroots into it
itself, as sqlite_guest_test.cc does); their image is
`//third_party/debian:rootfs_cthon04`, the Debian image with the pinned lock
binaries added. Run them with

```sh
bazel test //test/qemu:cthon04_tlock1_ext4_local \
    //test/qemu:cthon04_tlock1_ext4_nfs3 //test/qemu:cthon04_tlock1_ext4_nfs4
```

and see `third_party/cthon04/README.md` for the pin and for what each lock
test asserts.

### Findings from getting `nfs_test` green

None of these are dcfs bugs; all are either genuine environment gaps this
step filled in, or real NFS-server administration this test now does the
way any admin would:

- **Kernel**: `NFSD_LEGACY_CLIENT_TRACKING` needed enabling in
  the kernel build (`third_party/linux`). Without it, nfsd upcalls to a
  userland client-tracking daemon on a client's first `SETCLIENTID`
  (`NFSD: Unable to initialize client recovery tracking! (-110)`); on this guest, whichever daemon
  serviced that upcall (`nfsdcld`, or `rpc.mountd`'s own legacy handler)
  crashed reproducibly. With it, nfsd manages `/var/lib/nfs/v4recovery`
  itself, in-kernel, with no upcall at all.
- **`rpc.mountd` segfault, root cause**: straceing it found the real
  culprit was unrelated to client tracking: `openat("/etc/mtab", ...)`
  returning `ENOENT` (see the rootfs section above) right after it
  resolves the export path, followed immediately by a `SIGSEGV`
  (`SEGV_MAPERR`, address `NULL`) -- a NULL check missing on that open's
  failure, in a codepath every export apparently hits. Fixed by shipping
  `/etc/mtab` in the image, not by working around `rpc.mountd`.
- **GNU find's cycle-detection heuristic** (busybox's `find`, used by every
  other `guest/*.sh` script, has no such check) false-positived walking this
  export back when `guest/nfs.sh` still joined a second backing filesystem under
  the source as a real submount: dcfs exposes backing inode numbers verbatim
  (this doc's "Identity model"), and every ext4 backing filesystem's root
  directory is inode 2 by convention, so the export root and the submount's root
  collided on `(dev, ino)` once NFS presented the whole tree under one device
  number -- GNU find sees a directory sharing `(dev, ino)` with its own ancestor
  and refuses to descend ("File system loop detected"). Moot now: the test no
  longer joins a second backing filesystem under the source, so no such
  collision can arise; `guest/nfs.sh`'s `find_stat_tree` still prunes one
  directory (`d`), but only to exclude the btrfs subvolume stub fixture from the
  general listing comparison, not to work around this.
- **`nfsd`'s export-path cache** needs an explicit `exportfs -f` after
  restarting dcfs, or every request comes back EIO: it can hold a reference
  tied to the *old* vfsmount/dentry, independent of anything dcfs does.
  Restarting `nfsd` itself (`rpc.nfsd 0` then re-enabling it) additionally
  drops its own server-side open-file cache, which otherwise can keep
  serving an already-open file without ever re-resolving its handle
  against a cold daemon.
- **The NFS client's own attribute/dentry cache** can just as easily hide
  what a check is trying to prove -- both the "warm metadata" pass and the
  db-wipe check need an explicit `drop_caches` (same mechanism used
  everywhere else in this repo) immediately before the check, or they can
  pass for the wrong reason (served from the client's cache, never reaching
  the server at all).

### The spin-up ratchet over NFS: how a forget ends

`test/qemu/guest/spinup_ratchet_nfs_test.cc` ends a forget in three steps,
each of which has to hold for the windows after it to count the same calls on
every run.

1. The drop (`DropAllBut`, `guest/spinup_actions.cc`): `drop_caches 1`, then
   every shrinker but nfsd's is told to scan as many objects as it counts,
   through `/sys/kernel/debug/shrinker/NAME-ID/scan` (need `shrinker_debug`,
   `CONFIG_SHRINKER_DEBUG`), until a pass counts the same as the one before on
   each shrinker and node. It frees the FUSE inodes and queues their
   FORGETs. One left behind would have no FORGET, and the wait of step 2
   would last to the guest's limit. The NFS client's inodes of the files
   dcfs wrote are pinned by dcfs's O_PATH descriptors
   (`DirCacheFS::HoldUntilForget`) until the FORGET, so these passes free
   them or not, as dcfs's thread was first or not. Nfsd's shrinkers are
   left out (see the end of this section).
2. dcfs's thread ends the request after which it holds no lookup
   (`AwaitNoLookups`: the end of a forget is an event of the serving thread,
   not a request of the test's, since the kernel serves a batch of forgets
   and then lets a request through, `fs/fuse/dev.c:fuse_dev_do_read`, Linux
   6.18) and has nothing left to do (`AwaitIdle`).
   `DirCacheFS::ReconcileWritten` closes each held descriptor within the
   forget's own request, and `close(2)` runs the file's final release (the
   `fput` task work) before it returns to dcfs's thread: every pin that is
   dcfs's is gone when step 2 ends, and none is made again, since no request
   comes. A descriptor made by an open of the user's (an NFS open state, which
   closes by an asynchronous CLOSE) was released before: the window before
   ended with `AwaitIdle`, which waits for the RELEASE of every open it
   granted. Where that open had no delegation its CLOSE is an asynchronous
   call (`fs/nfs/nfs4state.c:__nfs4_close` sends one only if an open state
   bit is set), which pins the inode until it is answered: a CLOSE shows in
   the window's calls and fails the test by its name.
3. The drop again. A pass can stop with something freeable left: a dentry
   frees before the inode it held, and a directory's after its files'. Each
   pass is made by the shrinkers' own counts, read from the same files that
   the scan goes through (reading `/proc/sys/fs/inode-nr` would make an inode
   of its own on every pass, and no pass would leave the count as it found
   it); a fixed point shows only that nothing moved, so the
   state the forget is for is checked directly, from nfsd and not from the
   loop: after the last drop nfsd lists no delegation
   (`/proc/fs/nfsd/clients/*/states`), and in `reclaim-pinned` it lists exactly
   the files dcfs holds open (the regular files of the NFS mount among the
   process's descriptors, by the server's inode number). If a forget leaves
   one, the test is red and says why: it syncs the client's mount and drops
   once more, and a delegation that is then gone was of a dirty inode (which
   `fs/inode.c:__inode_add_lru` does not put on any LRU, so no drop reaches
   it), one still listed is held. A pass is made of the shrinkers' own scan,
   which visits an object twice at most (`fs/super.c:super_cache_scan`,
   `mm/shrinker.c:do_shrink_slab`: twice the count at priority 0 with the
   default seeks, as `mm/vmscan.c:drop_slab_node` calls it; Linux v6.18.68),
   and spares one referenced since the last pass once
   (`fs/dcache.c:dentry_lru_isolate`, `fs/inode.c:inode_lru_isolate`). A
   case of 24 files looked up twice each, which marks the dentries, was
   freed whole by one pass on 6.12.122 and on 6.18.68 (counts 25, 24 or 23,
   0): the end is a pass that counts what the one before did. The loop fails
   after `kMaxDropPasses` with the counts, so a kernel thread that kept
   allocating ends red.

The plain forget windows cannot show dcfs's hold. In one `drop_caches` the
FUSE inode and the client's inode go together, and the FORGET may come before
or after the client's inode, so the forget finds dcfs's hold or not, with the
same calls either way. The window pair that shows it follows idle.sh's order:
the user holds an O_PATH descriptor on every file through dcfs (so the kernel
keeps the FUSE inodes), the caches are dropped (a client inode that dcfs's own
descriptor holds survives, any other goes: `reclaim-pinned`, and the walk
after it, `walk-after-reclaim`, shows the cost of one that did not), the
user's descriptors are closed and the FORGET comes. That the hold exists at
all is checked after the burst, by the process's descriptors: a guest's soft
`RLIMIT_NOFILE` of 1024 gives a cap of none (`DirCacheFS::DefaultMaxHeldFds`),
and `main.cc` raises it, so the test does the same.

### The server's recall, asked for on purpose

The spin-up ratchet's drop leaves nfsd's shrinkers out, so none of its
windows has a recall. `//test/qemu:nfs_recall_test` has one, and nothing
else: dcfs over NFSv4.2 on a shrinker kernel (`shrinker_debug`), written
files that dcfs holds (written, synced and closed; written and closed with
no sync of ours), one open through dcfs and one opened for reading. Nfsd's
list names them first (by inode number: the test fails otherwise). A read of
nfsd-client's `count` queues the reaper, which passes a client over within 5 s
of the guest's boot or of its last recall (`cl_ra_time`, 0 in a new client),
while its callback channel is not up and while an earlier callback runs
(`fs/nfsd/nfs4state.c:deleg_reaper`, Linux v6.12.122, v6.18.68 and v7.3.9). So
the test asks again, a read of `count` and one of nfsd's list by turns, until
the files no open holds are gone, with no time: the guest's limit is the only
bound. On 6.12 and 6.18 the list went from 6 to 2 (7.3: 7 to 3 with the mount's
own directory, which the test leaves out), the two that an open holds, and those
leave it when dcfs's backing descriptor closes after the user's. The reaper's
request names every delegation of the client, whatever number the server asks it
to keep: 7.3's `fs/nfs/callback_proc.c:nfs4_callback_recallany` reads the type
mask alone (6.12 and 6.18's was not read; the lists above are what was seen),
and 7.3.9's `nfs_mark_return_if_closed_delegation` and
`nfs_end_delegation_return` read as 6.12.122's. The files no open holds (those
written and closed through dcfs, which holds only an O_PATH descriptor on each:
no open state) are returned by the state manager, which does not flush their
data first (`fs/nfs/delegation.c:nfs_end_delegation_return`, v6.12.122; only
`nfs4_inode_return_delegation` calls `nfs_wb_all`), so the data of a file
written and not synced is not asked of the export before the forget. A file an
open holds is marked to be returned at its last close
(`nfs_mark_return_if_closed_delegation`).
Then what dcfs and the client's mount say of each file is the same, a further
write through dcfs reads back, and after the next forget no descriptor of the
NFS mount is held, nfsd lists nothing and the data is on the export. A dcfs
that kept its backing descriptor after the user's close is red: the wait never
ends and the guest's limit says so (scratch break, 6.18). The return is the
kernel client's work, so what a recall alone shows of dcfs is that: what it
holds open.

A conflicting open on the server is the second way to recall, and nfsd then
gives none while that open lasts: the test ends with such a file, opened through
dcfs, written and read back. For 30 to 60 s after the recall nfsd gives none
either. What it keeps of the file is three bits of a hash of its handle, in a
table of 256 (`fs/nfsd/nfs4state.c:block_delegations`), so that after some
recalls it refuses other files too, by chance: a handle has the random
generation of its inode.
On 6.18 each of 600 new files got one, next to none after some 150 recalls, and
each again when the table had expired (2026-12-25). So a test that needs a
delegation runs where nothing was recalled before, as `NfsDelegationFactsTest`
does and checks.

### A write delegation's return carries the file's times

Over NFSv4.2 the client holds a write delegation on a file it opened for
reading and writing, and returns it when its inode goes (a forget, or
`drop_caches`; `fs/nfs/nfs4super.c:nfs4_evict_inode`,
`nfs_inode_evict_delegation`, Linux v6.12.122, v6.18.68 and v7.3.9). When the
server granted the delegation with timestamps the return is SEQUENCE, PUTFH,
SETATTR (the times, `ATTR_DELEG`), GETATTR, DELEGRETURN
(`fs/nfs/nfs4proc.c:_nfs4_proc_delegreturn`, v7.3.9), and knfsd commits that
SETATTR on an export that is `sync` (`fs/nfsd/vfs.c:nfsd_setattr`,
`commit_metadata`): the export's disk takes a journal commit for each return
(returns that arrive together can share one: jbd2 batches them, and the counts
of one window vary with it). Linux 7.3's server grants every write
delegation so (`fs/nfsd/nfs4state.c:nfs4_open_delegation`,
`OPEN_DELEGATE_WRITE_ATTRS_DELEG`, v7.3.9); 6.18's only if built with
`CONFIG_NFSD_V4_DELEG_TIMESTAMPS` (`fs/nfsd/Kconfig`, `default n`, v6.18.68;
the guests' kernel leaves it unset), and 6.12 cannot. The client of each kernel
asks (`fs/nfs/nfs4proc.c:nfs4_map_atomic_open_share`,
`NFS4_SHARE_WANT_DELEG_TIMESTAMPS`), so the server decides, not the client's
kernel; that a 6.18 client of a newer server pays the same is read from the
source, not measured. 6.12's server grants a write delegation only for an open
for both reading and writing (`nfs4_set_delegation`, `find_rw_file`, v6.12.122;
6.18 adds the read access, `nfsd4_add_rdaccess_to_wrdeleg`). What nfsd counts
is its own: `/proc/net/rpc/nfsd`, the line `proc4ops`, a count for each
operation number (`fs/nfsd/stats.c`), where the client's mountstats name a
compound by its main operation and so hide the SETATTR. The kernel facts test
`TheReturnOfAWriteDelegationCarriesTheTimes` pins it: eight files opened on a
new mount and written, then the unmount, which evicts each inode and so
returns its delegation synchronously (`nfs4_evict_inode`,
`nfs_inode_evict_delegation`, issync 1) with no shrinker run: eight
DELEGRETURNs, and eight SETATTRs on 7.3 and none on 6.12 and 6.18. No setting
turns the SETATTR off except for all delegations (`fs.leases-enable` = 0,
`fs/locks.c:generic_setlease`, v7.3.9) or an `async` export, which does not
commit it; the client's mount options have none, and its module parameter
`directory_delegations` (7.3) only covers directory delegations.

Not every return is the task's own. In a guest, client and server share a
kernel, so a `drop_caches` also runs nfsd's shrinker: its count callback queues
a worker (`fs/nfsd/nfs4state.c:nfsd4_state_shrinker_count`, `deleg_reaper`;
Linux v6.12.122, v6.18.68, v7.3.9) that sends CB_RECALL_ANY with all but one
of the client's delegations, unless the client was recalled less than five
seconds before (`cl_ra_time`). The client's state manager thread then returns
them one at a time (`fs/nfs/nfs4state.c:nfs4_run_state_manager`), after the
drop has returned; on 7.3 each return waits for its SETATTR's journal commit,
so they trail by up to seconds and the export's disk can write after a
window's closing quiescence. A real client's `drop_caches` never reaches the
server's shrinker. No exact end for the manager's returns was found (an OPEN
waits for `NFS4CLNT_MANAGER_RUNNING`, `nfs4_wait_clnt_recover`, only once the
manager is scheduled; no call flushes nfsd's workqueues; a blocking read of
the tracepoints needs a count that depends on whether the reaper runs), so
the cause is kept out instead: the drop never touches an nfsd shrinker's
directory (reading `count` is what queues the worker), and the test fails
unless exactly one shrinker is named `nfsd-client-*`. Nfsd's others are left
out too: `nfsd-DRC-slot` (6.18 and later) lowers a session's target slots,
which the client sees in a reply, and frees one slot for each pass (66 passes
in the first drop of a run, 0.9 s; 4 to 12 passes in the others). With none of
them scanned no `nfsd_cb_recall_any` event happened in 20 runs on 6.18, and
the DELEGRETURNs left are the task's own synchronous returns at an eviction:
18 in `forget-after-burst` (the files that `reclaim-pinned` kept), 26 in
`forget-after-write`. On 7.3 the same windows write the export's disk, since
each return carries a SETATTR of the times that ext4 commits. One
DELEGRETURN more is a delegation of a directory, seen in nfsd's list
before and after the forget: before `forget-after-burst` the 18 write
delegations of the files and a read delegation of `d0`, after it only the
export's root; before `forget-after-write` the 8 write delegations of
`d1`'s files, one of `d1` and 18 read delegations of `d0`'s files, after
it the root (18 + 1 and 8 + 1 + 18). A directory's delegation stayed
listed after a drop with a file below it held, so the check of nfsd's
list leaves directories out. The platform `qemu-nfs-7_3` of the table has
the rows, the same in 10 runs and in 10 more with a pause of 6 s before
`forget-after-write` (a measurement, not a part of the test). They record
a wake-up of the export's disk that is not accepted yet (row F4071).
Before 6.17 nfsd gives no delegation for an open that only writes, and dcfs
holds a written file by such a descriptor: `forget-after-burst` returns the 6
of the files it also opened to read, for an xattr, and all else is as on 6.18
(platform `qemu-nfs-6_12`).

## Benchmarks

Phase 10. `//bench:dcfs_bench` (google/benchmark, BCR `google_benchmark`)
is installed in the e2e initramfs as `/bin/dcfs_bench` and run by
`guest/bench.sh`; it starts dcfs itself. Its cases (names are
`Case/target`):

- `Stat`, `OpenClose`, `SmallRead` (a 100-byte read), `Lookup` (an
  eight-component path walk), `Readdir` (10000 entries), each on `backing`
  (the backing filesystem directly) and `dcfs` (the kernel's caches never
  expire, so a repeat is the kernel's own; the drops below make each case
  reach dcfs); and the same two over
  a **slow backing**: a filesystem on `vdc` seen through a device-mapper
  `delay` target (`SLOW_MS`, 5 ms per read and write), as `slow_backing`
  and `slow_dcfs`. dcfs's database is warm for every `dcfs*`
  target (a `find` before the run). `Stat`/`OpenClose`/`SmallRead` cycle
  through the entries so that every operation touches a new inode block
  and drop the kernel's caches (untimed) when they wrap; `Lookup` and
  `Readdir` drop them before every iteration. The direct slow cases pay the
  latency, the dcfs ones must not.
- `Startup`: exec to first `stat` on a warm database (`--entries`).
- `Recovery`: restart after SIGKILL with `--dirty` unsynced creations.
- `Memory`: dcfs's RSS after `find`, after `drop_caches=2`, and bytes per
  object.

`bench_readdir_test` (small tier, the build that ships) runs only the three
`Readdir` cases on a `READDIR_ENTRIES`-entry directory (default 10000), for the
readdir performance work. The default build has `-O2` and its asserts
(`.bazelrc`; `-O1` under the sanitizers). To measure without the asserts,
without rebuilding the kernel and QEMU (`-c opt` does, and the QEMU build then
needs network access), take them from just those sources:

    bazel test //test/qemu:bench_readdir_test --test_output=all \
      '--per_file_copt=^(dcfs|bench)/.*,external/(abseil-cpp|sqlite3|libfuse|google_benchmark)\+/.*@-DNDEBUG'

`bench_write_test` (manual: run it by name) runs only `Write` and
`SetidWrite`, with the daemons' request log on
(`--dcfs_flags=--v=2,--stderrthreshold=0`), then prints the requests the daemons served by operation and which of them
reached the backing filesystem (step 17.2c,
`docs/plan/notes/passthrough-write-cost-17.2c.md`): with passthrough,
neither case should show a `WRITE` request, and since step 17.2e
(`FUSE_CAP_HANDLE_KILLPRIV_V2`) `Write` one `GETXATTR` per daemon, where
`SetidWrite` still has one per write.

The helpers `dcfs_bench mktree ROOT N BIG` (makes the tree; used by the
idle and memory tests) and `dcfs_bench dm-delay NAME DEV MS` (device-mapper
ioctls; the guest has no dmsetup) are subcommands of the same binary.

| Target | Tier | What |
|---|---|---|
| `bench_smoke_test` (matrix) | small (ext4), medium | every benchmark, one iteration, tiny trees |
| `bench_full_test` | large | 100000-entry trees, real iteration counts; prints the numbers for `docs/plan/log.md` |
| `bench_readdir_test` | small | only the three `Readdir` cases, on a `READDIR_ENTRIES`-entry directory; prints the numbers |
| `bench_write_test` | large, manual | only `Write` and `SetidWrite` with the request log on; prints request counts by operation, never fails on them (step 17.2c) |
| `idle_short_test` (matrix) | medium | pass/fail, 60 s: the backing device's `/proc/diskstats` read and write counts do not move while a warm dcfs serves `statfs`, `stat` and `ls` of cached paths (after the kernel's caches were dropped) |
| `idle_long_test` | large | the same for 600 s of virtual time: UML only, with time travel, about a minute of wall time (see "A UML guest with time travel"); its UML target is in the weekly ASan and UBSan runs; no QEMU run |
| `memory_test` (matrix) | medium | pass/fail: RSS after `find` is under 256 bytes per entry, and after a `drop_caches` of half the tree a find over the other half adds nothing; see the comment in `guest/memory.sh` for why "RSS shrinks back" cannot be asserted |
| `cancel_inventory_test` | small | Phase 22.1: the wall time of each request path that waits on the backing filesystem, every backing I/O delayed 10 ms (dm-delay); prints the table below; passes if every step ran, two boots print the same times and they are the build's expected ones (UML with `time_travel = "ext"` only, no QEMU run; 2026-12-18) |
| `cancel_test` | small | pass/fail (Phase 22): on the same delayed backing, an interrupted (`timeout -s INT 1`) or killed (`kill -9`) listing of an unlisted 20,000-entry directory (a different one each) does under a quarter of the reads of the full listing (UML with `time_travel = "ext"` only, no QEMU run: the QEMU kernel with virtio disks under dm-delay is not exercised; two boots print the same counts, which are asserted per build; 2026-12-18), dcfs serves other requests afterwards, and the listing then equals the backing directory's |

`cancel_test` and `cancel_inventory_test` run on UML with the virtual clock
and boot twice (`uml_boots = 2`, `time_travel_request_log = True`): the boots
must agree, and boot 1's numbers must be the expected ones of the build
(see "Expected numbers" below). The verdicts that guard the behaviour stay:
the interrupted `ls` and the killed `find` read under a quarter of the full
listing (disabling the interruption points gives about 1389 reads and fails
them), the daemon keeps serving, and the full listing equals the backing's.
The table below is the QEMU run's of 2026-10-07, kept as the history of what
Phase 22 fixed.

#### Expected numbers

Under the virtual clock a read of the delay device and the second of
`timeout -s INT 1` are fixed spans, so what the two tests count is a function
of the workload and of what the daemon's code does for it, and no value
differed between two runs of one unchanged build (5 uncached runs of each
build, each test). `uml_runner --expect FILE --build NAME` (`uml_expect` of
`qemu_test`; `NAME` is plain, asan, ubsan or coverage, from a `select()` on
the host's own arguments) compares boot 1, once the boots agree, with the
rows of `guest/cancel.expected` and `guest/cancel_inventory.expected`, lines of
`<set> | <step> | <metric> | <value>`, the set one of three. Counts and bounds
are judged in the plain build only (russ, 2026-12-20, asked "Drop every
count/bound check (the cancel tests' cost and max rows, syscall_budgets,
request_budgets) from the asan, ubsan and coverage builds, keeping them in
plain only?", chose "Yes, plain only (Recommended)", and said "same question
for coverage builds"): asan, ubsan and coverage check correctness only, each
test's functional assertions and the sanitizers' own reports, and pass with
any rows. (Before, they held the daemon's `COST-DAEMON` line and the bounds;
their disk rows had caught no regression in 21 commits, and 14 of the 20
re-pastes touched only them, all artifacts: binary layout, F4004, and the
coverage profile's tar, F4009.) A configuration that is none of the four is
still refused.

- `plain`: exact: the rows of the next two bullets, but the daemon's;
- `cost`: exact, checked in the plain build: every count of the daemon's
  `COST-DAEMON` line (`daemon | steps`, `transactions`, `backing_calls`,
  `durable_transactions`, `cache_durable_points` and a `requests_<OP>` for
  each FUSE operation), the line `cost_report` prints once at the end of the
  guest, summed over the test's daemon starts (one in `cancel`, three in
  `cancel_inventory`; no row per start). Measured on 2026-12-20 under UML
  time travel the line, without the `io_` keys, was byte-identical in
  plain, asan, ubsan and coverage in both tests, so no key is left out (the
  "varies between runs" of `cost_line.h` is for QEMU, where the kernel's
  timing reaches the daemon). The `io_` keys exist only in the plain build:
  in the other three they are 0 and nothing judges them. The line carries
  what the daemon asks of its files, exact, as
  `io_<kind>_<metric>` (dcfs/testonly/io_counts.h): `kind` is `cache`
  (what SQLite asks of its VFS: a shim over the default VFS counts xRead,
  xWrite, xSync and xTruncate) or `backing` (the daemon's own pread, pwrite,
  preadv, pwritev, copy_file_range, fsync, fdatasync, syncfs, ftruncate,
  truncate, fallocate and a sync_file_range that writes, counted by link-time
  `--wrap`, SQLite's own muted; a few small reads and syncs of procfs and the
  counters are in it), and the metrics are
  `read_calls`, `read_bytes`, `write_calls`, `write_bytes`, `sync_calls` and
  `resize_calls`, in the checking daemon only (plain build). The daemon
  reads and writes backing file data with pread and pwrite (`ReadFile` and
  `WriteFile`, dcfs/backing.cc); its read, write, readv and writev
  (`BackingRead` and the like, bedrock/backing_syscalls.cc) serve the FUSE
  device and the inotify and signal descriptors, and counting at that door
  would count the device as the backing, so they are not counted: a change
  of backing data from pread to read would move no `io_` row, and not
  `backing_calls` either (its hook is per operation). The counters add
  no system call to any I/O, so no strace golden or budget moves. The
  backing's other operations are `backing_calls`. No counter of the daemon
  sees what the kernel does to a backing file by itself (FUSE passthrough
  reads and writes, SQLite's mmap of -shm): only the disk's rows say that.
  What the tests cannot see, found by deliberate breaks:
  `posix_fadvise(RANDOM)` on the descriptors dcfs opens moves nothing for
  passthrough files, because the kernel reads them through a file of its own
  (fs/fuse/passthrough.c, `fuse_passthrough_open`: `backing_file_open`, Linux
  v6.18.68), nor for directories, because ext4 with `dir_index` (the
  mke2fs.conf of the tests) reads a directory through `ext4_dx_readdir`,
  never the `page_cache_sync_readahead` of `ext4_readdir` (fs/ext4/dir.c,
  `is_dx_dir`). What dcfs can do to make the kernel read less is to decline
  passthrough, and the step `cold-read-32m` (a cold sequential read of the
  32 MiB file written before) shows that in `io_backing_read_calls` and in
  the disks' rows. The directory `big` of 20,000 entries is indexed by the
  kernel's own rules (fs/ext4/namei.c: `ext4_add_entry` calls
  `make_indexed_dir` when the one block of a directory is full and the file
  system has `dir_index`); no guest of the tests can ask (there is no
  lsattr), so that is from the source. A run that never
  prints it
  (a hung one: the daemon never exits) has no such row, so the file's rows
  show as `-` lines and the run fails;
- `max`: upper bounds, checked in the plain build: the measured runs of the
  backing disk may be at most the value, a lower value passes, and a failure
  for any reason also offers the lower value as a `+` line to paste, so that a
  bound may only fall. The backing disk is disk 2 (`vdc`, the delay device's
  disk; `vdb`, disk 1, is the cache's), the bound its `read`, `write` and
  `flush` requests, each the most of the four builds' (the backing disk's
  count varies by one request between builds, so it is a bound, not exact).
  A `max` row names `diskN-read`, `diskN-write` or `diskN-flush` and the
  metric `requests`; any other is refused.
  A disk that made no request of any kind fails its bounds (a lost or
  renumbered disk is not a disk of 0); a kind it made none of is 0. The
  daemon's backing calls are held by the exact `cost` row.

The rows of the plain set are:

- a `TT-LOG` step of the guest script (`cancel`: reads of the delay device
  of the interrupted `ls`, of the killed `find` and of the full listing;
  `cancel_inventory`: the virtual milliseconds of each of seventeen steps, a
  function of the requests, the delay target's 10 ms, the guest's sleeps and
  the scripts' clock, whose resolution is the 10 ms of `uptime`);
- `diskN-KIND` (N the disk's number, 0 for vda; KIND read, write or flush),
  with the metrics `runs` and `bytes`: the totals of the host's `TT-REQ`
  lines over the whole run, which the daemon's I/O moves (the cache disk's
  and the backing disk's). `bytes` is the sum of the lines. `runs` is what
  the disk has to do, not how Linux sliced it: requests of one disk and kind
  submitted at one virtual instant, each starting at the sector where another
  ends, count once (taken in order of sector, so the log's order does not
  matter; a flush, and a request that overlaps another, is a run of its
  own). Where the block layer cuts one write into requests follows where the
  guest's pages lie ("Segment size"): the same 982 pages were 4 requests on
  the executors and 5 on a CI host (`disk1-write` 837 against 838, CI run
  51236694270 and its `fast` job). A run is one thing the guest asked of the
  disk at one instant. A cut can move a request to a later instant only if
  the queue is full (256 entries, one descriptor a request with indirect
  descriptors); the most requests in flight at once, from the `TT-REQ`
  lines, is 6 on the cache disk and 33 on the backing disk in `cancel`, 32
  and 42 in `cancel_inventory` (the 32 MiB written at once), so no cut
  changes an instant. What a `runs` row cannot show: how many requests a run
  was cut into. What dcfs asked for is the `cost` rows below: the daemon's
  own calls on its files, exact.

The disk and millisecond numbers differ by build (the interrupted `ls` reads
136 plain, 136 under UBSan and coverage and 139 under ASan, and eight of the
inventory's sixteen millisecond rows differ), which is why only plain holds
them; the daemon's counts were the same in all four builds when they
were held in all four. A file with no
`cost` rows fails and prints the rows to add, and so does one with no `plain`
rows for the plain build; a configuration that is none of the four (and not a
pair of them) is named `unlisted`, which fails with the rows to add, as
before. A row of any other set is refused. A step the guest prints twice
also fails:
one row cannot hold both values.

To update after a change of the daemon's I/O: run the target in the build
that failed; the failure ends

```text
== RESULT: FAIL (FILE: build plain: 1 row differs ...; fix: paste the + lines) ==
-plain | ls-sigint-reads | count | 137
+plain | ls-sigint-reads | count | 136
```

so paste each `+` line over its `-` line (a `-` line alone is a row to
delete, a `+` line alone a row to add), taking the plain rows from the plain
build (the only build that holds rows), and run it again. A value
that grows (more requests, more milliseconds), a changed
value that is no number and a removed row are findings of the weakens check
(`tools/weakens_lists.cc`, Kind `kExpected`) that need a `Weakens:` trailer
saying why the daemon may now do more; a smaller value and a row added for a
step or a build are free. The numbers are in one file per test, on the host,
not in the guest script: the disks' totals are measured by the host (the
host's block device prints the `TT-REQ` lines, which the guest cannot see)
and the comparison runs once both boots have ended and agreed, which only
the host knows, so both kinds of number are edited in one place.

The cancellation inventory (`cancel_inventory_test`, 10 ms per backing I/O,
fastbuild dcfs, a loaded host, 2026-10-07; each one request unless noted).
Run it again after a change to a request path: a path above about 100 ms
needs interruption points
(docs/rules/style/requests-cancellable.md; docs/design.md, "Cancellation").

| Path | Time |
|---|---|
| population of a 20,000-entry directory (one READDIR) | 13.6-19.5 s (the backing alone, `ls -l` on it: 3.4 s) |
| a cold lookup three directories deep | 210-310 ms |
| a cached READDIRPLUS, then a stat of each of 20,000 entries | 3.3-4.1 s in all, each request a few ms |
| a cold open and read | 340-460 ms |
| create / rename / unlink | 210 / 50-120 / 30-110 ms |
| 32 MiB written, then an fsync (with its sync point) | 330-450 ms |
| DESTROY and FinishRun with 500 written files (no caller) | 370-440 ms |
| start-up: new cache / clean / after a crash with 500 dirty inodes (no caller) | 120-220 / 140-350 / 270-580 ms |

Results are printed, not pass/fail (VM timing is noisy), except in the idle
and memory tests. The guest kernel has POSIX timers
(`CONFIG_POSIX_TIMERS`), so google/benchmark's CPU time column is real CPU
time. The 1M-entry tree the
phase plan mentions does not fit the 1 GiB guest (the kernel's inode cache
for it alone would not), so `--entries` defaults to 100000; the idle test
has no NFS client (that needs the nfs_test Debian rootfs).

## `run-qemu.sh` internals

One script serves both kinds of test (see the usage comment at the top of
`scripts/run-qemu.sh`):
`--qemu <...> --qboot <...> --modules <archive> --unit <vmlinuz> <initramfs> [disk-spec...]`
for `qemu_cc_test`, or
`--qemu <...> --qboot <...> --modules <archive> <vmlinuz> <initramfs> <dcfs_test-name> [disk-spec...]`
for `qemu_test`. `--qemu`/`--qboot` are mandatory in both modes (step 4.4; see
"Firmware: qboot" above), and so are the mkfs tools for the scratch disks
(`--mke2fs`, `--mke2fs-conf`, `--mkfs-xfs`, `--mkfs-btrfs`). The macros pass the
rest from the test's attributes: `--scripts` (the one test's guest scripts),
`--mem`, `--cpus`, `--expected-skips`, `--ram-disks`, `--rootfs`,
`--systemd-image` with `--qemu-img`, `--boots`, `--power-cut`,
`--expect-kernel-failure`, `--flight-check` and the `--cov-*` flags of a
coverage run; `--kill-on`, `--keep-disks`, `--log-name` and `--cmdline` are the
ones `--boots` and `--power-cut` use for their child runs. Each `disk-spec` is
`<device>:<fstype>:<size>[:<mke2fs options>]`, e.g. `vdb:ext4:256M` (options for
ext4 only); disks are attached in `<letter>` order, with a small unformatted
filler drive for any skipped letter, so the guest kernel enumerates the
requested disk at exactly `/dev/vd<letter>`. A spec named `sd<letter>` is a SCSI
disk found by its LUN; see "SCSI disks".

## A UML guest with time travel

`uml_runner --time-travel` boots the guest with the kernel's plain
`time-travel` (`third_party/linux/README.md`, "User-Mode Linux"), and
`guest/init` then runs the memory sampler once a second (`mem_sampler --slow`,
not ten times: a background process that wakes the guest a hundred times a
second keeps its clock from jumping; one a second costs no wall time on
`idle_long_test_uml`, 50.6 s of guest wall time against 46 to 62 s without it)
and the MEM line carries the true peaks. Under time travel a wait on time may
end while host-side I/O is still outstanding: an idle guest jumps to its next
timer without waiting for the ubd I/O thread, and the clock may jump far (the
1 GiB race of `time_travel_iowait_test` ended with the guest at 20 days of
uptime). So a test waits on the event it needs (the read's completion, the
file's appearance), never on a time bound, and a test whose verdict needs real
time carries the `real_time` need and is refused under the flag.

The weekly noisy job (`DCFS_NOISY=1`) reaches a UML guest as the kernel word
`dcfs_noisy=1`, which `guest/init` reads: the writeback sysctls stay at the
kernel's defaults. The second vCPU of a noisy QEMU guest is not there (UML
6.18 has one CPU), so a noisy UML run shakes out the timers, not the races
between CPUs. A target with a file of expected numbers (`uml_expect`) boots
noisy like the others and runs every verdict of its guest, but its rows are
judged in quiet runs only (they are the quiet kernel's to the request, and
writeback changes them); a noisy run prints one line saying so.

A shell test asks for it with `time_travel = True` on `qemu_test` (with
`uml = True`): the macro then declares `<name>_uml` alone, with no QEMU
target, as `qemu_cc_test` does. `idle_long_test` is the first (600 s of the
guest's clock in about a minute of wall time; no QEMU run of it at all:
russ, 2026-12-13, "Drop it"). What `guest/idle.sh` does to wait on events:
it reads the disk's counters only when `/proc/diskstats` shows no request in
flight on it, in a loop that does not sleep (a sleeping guest jumps to its
next timer without waiting for the host), and `quiesce_daemon` does not
count a daemon blocked in the kernel as quiet. The disk's name is the
kernel's (`disk_kernel_name` in `guest/lib.sh`: vdb under virtio-blk, ubdb
under UML). The weekly ASan and UBSan runs are of its UML target
(`uml_sanitizers = True`: its guest is told the sanitizer, as a QEMU guest
is). What is lost is that kernel's idle behaviour with virtio disks over ten
minutes (`idle_short_test` keeps it for 60 s).

The pjdfstest `chown` shards (`pjdfstest_chown_test_<fstype>_uml`, three file
systems) run on UML with `time_travel = "ext"` and have no QEMU target (russ,
2026-12-18). Their time was the suite's own one-second sleeps between
timestamps, which the virtual clock skips: measured 2026-12-18, one QEMU run
took 99 to 126 s and five UML runs averaged 27 to 32 s, with the same totals
line (ext4: 1497 checks, 27 failed, all 27 listed, none dcfs's own) in both.
The disks are a raw `vda` (the ext disks have no gap) and the `vdb` the suite
mounts, and the targets run in the ASan and UBSan builds as their UML targets
(`uml_sanitizers = True`). The `rest`, `rename` and `rename2` shards stay on
QEMU: `rest` gained nothing beyond the noise (UML 65 to 82 s on average against
88 to 103 s, its worst runs slower than QEMU's).
The chown shards' `pjdfstest_chown_native_test_<fstype>_uml` targets run on
UML too, so the backing failures listed for chown in the `backing_failures`
files and guest/pjdfstest.checks are those of the one kernel the dcfs runs use.
The other shards' lists are checked on QEMU's kernel. Without KVM the chown
targets run on all three file systems: UML has no emulation cost.

`time_travel = "ext"` (row F1540) boots the guest with `time-travel=ext:` and
its disks, up to three (`kUmlExtMaxDisks`: a test, a scratch and a spare),
served over vhost-user by `uml_time_travel_host`, one socket and one image
each. The kernel registers a `virtio_uml.device=` word's device when it reads
the word and virtio_blk names them in the order it probes them, so the disks
are `vda`, `vdb` and `vdc` in the order of the words, which `uml_runner` writes
in the order of the disk names (`time_travel_disks_test` tells them apart by
size). All of them are on the host program's one calendar, so requests on two
disks overlap and each completes at its own time. `uml_runner` starts the host
before the kernel, and it holds the guest's clock
while a request is in flight: a request takes the latency of its kind
(`kUmlExtDiskLatencies` in `uml_verdict.h`, on the command line as
`dcfs_disk_read_ns=` and its kin) of guest time, and a timer pending meanwhile
fires at its own time (`time_travel_disk_clock_test`). A test with no `disks`
gets an unformatted 16 MiB `vda`, which no init mounts; one `vda` disk is
formatted and mounted as under QEMU, and with several guest/init mounts the
first only. A disk of fstype `raw` is an unformatted sparse file that nothing
mounts: the disk tests use it, because a mounted ext4 starts ext4lazyinit at a
random guest time, which would shift their `TT-LOG` lines (the host seeds the
guest's randomness). `uml_boots = 2` boots the guest twice and
fails unless the `TT-LOG` lines of the boots are the same bytes
(`time_travel_determinism_test`: 20 of 20 boots equal). A shell test
(`qemu_test`) prints no `TT-LOG` lines unless its script echoes some
(`cancel.sh` and `cancel_inventory.sh` print their numbers so), so its
`uml_boots = 2` needs `time_travel_request_log = True`
(`uml_shell_boots_refusal`) and the boots are
compared on the host's request lines, less their `boot=N` field:
`uml_runner` sends the host's standard error to `requests.log` in the boot's
directory, prints it to its own standard error after the boot, and
`UmlBootRequestsDifference` names the first line that differs; when the guest
printed `TT-LOG` lines too, those are compared after them. The targets that
do it are `cancel_test` and `cancel_inventory_test` (their numbers, above)
and `time_travel_stress_determinism_test` (`guest/stress.sh`,
`fsstress -p 8 -n 60` and `fsx -N 600` at fixed seeds): a seeded guest under a
dcfs workload must submit the same requests at the same virtual times on
every boot (row F1600). What made it fail: the UML kernel adds the gap
between its end and the host's randomized `brk` to the guest's memory
(`arch/um/kernel/um_arch.c`, `linux_main`, "Adding N bytes to physical memory
to account for exec-shield gap") and reserves memory up to the `brk` rounded to
4 MiB, so the guest had 16 MiB to 1 GiB more memory on each boot (150 boots
measured), and its page allocator, writeback and request splits followed.
An executor refuses `personality(ADDR_NO_RANDOMIZE)` (ENOSYS), so the fix is
in the kernel: `third_party/linux/0003-um-no-exec-shield-gap.patch` reserves
the address space to the end of the largest `brk` the host gives a 64-bit
`ET_EXEC` (1 GiB, `arch_randomize_brk` in `arch/x86/kernel/process.c`), a
constant after the image, and adds that much to the memory it is asked for,
so the layout does not depend on the `brk`; a `brk` beyond the reserve
refuses to boot. `UmlVerdict` fails a boot whose kernel prints the gap's
line, and `time_travel_memory_test` boots twice and compares MemTotal and the
zones' spanned and present pages (it failed 3 of 3 on an executor before the
patch: MemTotal 177312 against 179508 kB, spanned 105215 against 268211
pages; after, 158616 kB and 312320 pages in every boot; the oracle passes 50
of 50 there, uncached). The memory map of the reserve costs the guest 16 MiB
of its memory (64 bytes for each 4 KiB page of the 1 GiB). At
`stress_ops=250 stress_fsx_ops=2500` the boots still differed (one write
batch merged in one boot and split in the other), and so did
`cancel_inventory_test` and `cancel_test` booted twice: a second cause, the
ARCH=um defconfig's `UML_RANDOM`, whose kernel thread `hwrng` reads 64 bytes
of the host's `/dev/random` about a second after boot into the entropy pool,
so the CRNG's next reseed and everything randomized after it differ.
`third_party/linux/uml/base.config` turns it off (and `HW_RANDOM`); the oracle
now runs at
250/2500 (it failed 5 of 5 before, and passes, as 500/5000 and the two
cancel workloads do, 5 of 5 after). The guest's
randomness is a function of the test, not the host: uml_runner puts
`dcfs_seed=<hex>` (`uml_seed`, default `dcf5`) on the command line, and
`third_party/linux/0002-um-seeded-random.patch` makes the two places where
a UML kernel calls for host entropy (`setup_arch`'s seed and
`arch_get_random_longs`, which the CRNG calls at each reseed; the third,
the `UML_RANDOM` hardware generator, is off) draw from a
SplitMix64 stream of the seed instead (`time_travel_random_test`). With
`uml_seed = None` the host's randomness stays in and the boots must
differ (`time_travel_unseeded_random_test`). The boots of one run start from
the same disks (`uml_images.h`): `uml_runner` formats each disk once in the
test's directory and gives each boot a sparse copy
(`time_travel_mounted_xfs_test`, `time_travel_mounted_btrfs_test`; the host
test `uml_images_test` checks the copies byte for byte). A second format of
one disk is not the same bytes, measured with the pinned tools on 320 MiB
images. ext4 is pinned in ext mode: `-U` and `-E hash_seed=` are UUIDs derived
from the seed and the disk's letter (`UmlSeededUuid`) and
`E2FSPROGS_FAKE_TIME=1700000000`, and three formats gave one md5. xfs
(6.13) and btrfs (6.14) cannot be pinned by options or environment: xfs
gives each inode of its first chunk a random `di_gen` and the time of mkfs, to
the nanosecond, for its three timestamps (and so a different checksum; 6 of 6
formats differed with `-m uuid=` set); btrfs draws the chunk tree uuid and the
FS tree's root uuid at random and writes the FS tree's creation time (`-U` and
`--device-uuid` set only the other two uuids; 4 of 4 formats differed). So
xfs and btrfs images differ from one test run to the next, though not from one
boot to the next. If a verdict ever depends on those bytes, build the images
once as a Bazel artifact, or patch mkfs. `run-qemu.sh` pins each file system's
UUID, and ext4's directory hash seed (`-U`, `-E hash_seed=`; xfs `-m uuid=`;
btrfs `-U`), from the same derivation (`pressure_probe --mkfs`, seed `dcf5`,
the whole device name: vdb and sdb differ; `seeded_uuid.h`), so the order of
an htree directory and its inode numbers are the same in every run (row F4017;
before, each run's random hash seed changed them). Only ext4's hash seed
changes a listing: xfs hashes names with no per-filesystem seed and btrfs
lists in creation order (the comment in `make_image`). The time is not pinned
(the bytes still differ), and the UML images keep their letter as the
distinguisher. The guest's clock
counts nanoseconds (patch 0005; it counted steps of 256 ns, `TIMER_MULTIPLIER`,
`timer_read`) and a read adds nothing once init runs (patch 0004;
`time_travel_disk_clock_test`). The latencies stay whole multiples of 256 ns
(1,048,576, 2,097,152 and 4,194,304 ns), and a request takes its latency plus
the small fixed cost of the code around it, the same every boot (the
determinism test).

### Disk request counts

The number of requests a time-travel guest sends its disks is a function of
dcfs's I/O and of five things of the guest's, which the harness fixes
(measured 2026-12-19 on `cancel_inventory_test_uml`, plain build, over the
TT-REQ lines of the guest's boot: a script padded with 4 KiB or 1 MiB of
comment, of one letter or of random letters, and a guest of 384, 512 or 768
MiB gave the same counts and bytes for every disk):

- Segments. A guest whose block device does not offer virtio-blk's
  `SEG_MAX` takes one segment for a request (Linux v6.18
  `drivers/block/virtio_blk.c`, `virtblk_read_limits`), so a request is a run of
  physically contiguous pages and the count follows where the page allocator
  put them. Before the device offered it (`vhost_user_blk.cc`, `kSegMax`, the
  queue's 256 less two, as a default QEMU virtio-blk offers) a script one
  page longer, or an initramfs of other size, moved the inventory's writes
  to its cache disk from 16191 to 16235 requests (the same bytes within
  0.1%). Text of the same size moved nothing: one changed character, one
  added byte, `x` for `y` over 4 KiB gave the same counts.
- Segment size. With `SEG_MAX` alone, pages that are physically adjacent
  merge into one segment, so a request of more than 254 pages is possible
  when enough of them are, and where a request ends follows where the page
  allocator put its pages (Linux v6.18 `block/blk-merge.c`, `bvec_split_segs`
  counts a segment for each `max_segment_size` of a contiguous bvec;
  `ll_new_hw_segment` refuses a merge past `max_segments`;
  `drivers/block/virtio_blk.c`, `virtblk_read_limits`, takes
  `max_segment_size` from the DMA limit unless the device offers
  `SIZE_MAX`). The device offers `SIZE_MAX` of one page (`vhost_user_blk.cc`,
  `kSizeMax`), so each page is
  a segment and a request is at most 254 pages. That bounds a request, not
  where it ends: a bio is allocated with `BIO_MAX_VECS` = 256 bvecs
  (include/linux/bio.h; ext4's `io_submit_init_bio`, fs/ext4/page-io.c),
  adjacent pages share a bvec (`bio_add_page`, `bvec_try_merge_page`,
  block/bio.c), a bio is cut at 254 segments from its own start
  (`bio_split_rw`, block/blk-merge.c), ext4 ends its bio at each extent it
  maps (`ext4_do_writepages`, fs/ext4/inode.c) and the plug joins a piece with
  the request before it only within 254 segments (`ll_back_merge_fn`,
  `ll_new_hw_segment`), all Linux v6.18.68. So where a request ends, and
  sometimes how many there are, follows the page allocator and not the
  sequence of pages written. The disk rows count runs, not requests
  ("Expected numbers"). With the device offering it, a
  one-page array added to the daemon (and a 150000-byte one) moved the
  first big writeback's boundary between two requests by a page: the
  clock, below, was the other lever.
- The clock. In `time-travel=ext` the guest's virtual clock moved 256 ns
  on every read of it (Linux v6.18 `arch/um/kernel/time.c`, `timer_read`,
  `TIMER_MULTIPLIER`), so the instant of a guest event was a function of
  how many times the kernel had read the clock, which follows page faults,
  the scheduler and every program's own reads: a one-page array in dcfs
  moved the requests (F1638; requests 0 to 2971 identical, then a burst
  53,208 ns earlier). `third_party/linux/0004-um-ext-time-by-events.patch`
  stops the step in `TT_MODE_EXTERNAL` once `system_state` is
  `SYSTEM_RUNNING`; during boot it stays, because without it the guest
  stops at 1 ns of virtual time in the initcall `calibrate_xor_blocks`
  (`crypto/xor.c`, `module_init`), whose `do_xor_speed` loops
  `while ((start = ktime_get()) == t0)` and needs the clock to move on a read
  (found with a host print in `do_one_initcall` and `nm` of the built
  vmlinux). `CONFIG_MODULES` is not set (`linux.bzl` fails the build when
  Kconfig changes a line of `uml/base.config`), so that code
  cannot run after `SYSTEM_RUNNING`; what was shown is this spin, not that no
  other path waits for `ktime_get` in a loop, and none ran in the guests
  measured. The boot's length
  follows the initramfs, so `uml_guest` sleeps to the fixed instant
  `kUmlStartNs`
  (`uml_start.h`, 1 s of virtual time, which costs no real time) before the
  guest's init runs, refuses a boot that ran past it, and checks that a
  thousand reads of the clock move nothing (`uml_start_test`). The same
  patch limits the place that moves the clock by a count of user-space
  events (Linux v6.18 `arch/um/kernel/skas/syscall.c`, `handle_syscall`):
  each failing system call added 1000 ns, which keeps a loop on EAGAIN from
  running with time standing still, but ASan's allocator makes a
  `madvise(MADV_NOHUGEPAGE)` that fails with EINVAL for each region it maps
  (UML has no THP), 34 times in one image of dcfs and 27 in another over one
  directory listing. Now only a retry-class error (EAGAIN, EINTR, EBUSY,
  ETIMEDOUT, EINPROGRESS, EALREADY and the kernel's restart codes) is
  charged. `sched_yield` keeps its 1000 ns; charging either only when the
  caller is the only runnable task was measured and dropped, since that
  follows scheduling (plain's disk requests moved under a layout probe).
  Linux v6.18.68 charges `sched_yield` 1000 ns of virtual time in
  `handle_syscall` (`time_travel_ndelay`): it is no jiffy of the scheduler's
  clock.
- The hang dump's count of calls.
  `third_party/linux/0007-um-ext-syscall-counts-in-the-dump.patch` keeps,
  per task in `thread_struct`, the system calls made since the task last saw
  virtual time advance and the number and return value of the last
  (`tt_note_syscall`, `handle_syscall`), and `show_stack` prints them in the
  dump (sysrq-t and -w) as a line that begins `tt:` with N, the last nr and
  ret (x86-64 numbers; kill is 62). Only the dump reads them; no time is
  charged and no pick moves. The 16 bytes are `thread_struct.request`'s, in
  a union (a larger task_struct moved the rows by its addresses). A task
  runnable in user space, with no I/O and the clock still, is the spinner of
  0004's and 0006's limits when N is large. `sysrq_count_test_uml` expects
  that line (`expect_dump`) from a guest that makes 5000 failing `kill` calls
  and blocks. A spin on `access` of a name that is not there made a negative
  dentry per call and, the clock still, RCU never freed them: the guest ran
  out of memory in 6 s, and with 0008 it still does (measured: out of memory
  before the 4000000th call).
- The bound on calls with no step.
  `third_party/linux/0008-um-ext-bound-on-calls-without-a-step.patch`: when
  a task's count of 0007 reaches 4000000 (20 times the 168960 the dcfs
  daemon reached in the cancel tests under asan, the largest of the four
  builds), the guest prints a `tt-bound:` line (comm, pid, count, last nr and
  ret) and charges a tick (10 ms), so that
  the loops 0004 and 0006 accept to hang end: a sleeper's timer fires. The
  runner fails a guest that has such a line unless the target declares it
  (`expect_bound`, `tt_bound_test_uml`). A step of 1000 ns would move no
  jiffy.
- The room for FPU state.
  `third_party/linux/0009-um-fixed-fpu-room.patch`: `arch_task_struct_size`
  was `sizeof(struct task_struct) + host_fp_size`, the FPU state of a signal
  frame of the host (2440 bytes on the executors), so every task, the slabs
  and the guest's free memory followed the host's CPU. The room is now a
  constant (`UML_FP_RESERVE`, 4096 bytes) and a host that saves more
  refuses to boot the guest; a CPU with AMX saves the default features
  only (its tile data is dynamic: `host_default_mask`,
  arch/x86/kernel/fpu/xstate.c), so every size a real CPU saves there fits.
  `time_travel_memory_test_uml` reads the size of a `task_struct` from
  `/sys/kernel/slab`. This removes one dependence on the host. It is not
  shown to be the cause of CI run 51236694270's one request more in
  cancel_inventory_test_uml (`disk1-write` `requests` 838 against 837, the
  bytes the same, both boots of the run the same; its MEM line had
  `min_avail` 213920 kB against 213888 and `peak_slab` 32788 against
  32884): sizes of 2440 to 4096 give 837 here. Any change of the kernel's
  binary moved other rows (one that changed `ROUND_4M(&_end)` moved
  `min_avail` by 2 MB), so the rows follow the whole of the guest's memory.
- The scheduler's clock. `arch/um/os-Linux/skas/process.c`, `userspace`, adds
  a jiffy to `tt_extra_sched_jiffies`, which `sched_clock` reads, every
  `CONFIG_UML_MAX_USERSPACE_ITERATIONS` (10000) kernel/user switches of a
  task: a count of faults, calls and signals, which follows the binary's
  layout and the sanitizer runtime (the same principle as the clock's read
  step). `third_party/linux/0006-um-ext-no-switch-count-jiffies.patch` does
  not keep it in `TT_MODE_EXTERNAL` once `SYSTEM_RUNNING`; INFCPU, basic mode
  and the Kconfig default are upstream's. The count is a real input:
  with it off (as CONFIG=0, measured before the patch) every absolute row
  of both `.expected` files moved, the ASan and UBSan builds most.
  With it every submit time, the wall clock and the random bytes of two
  images agree at every step of the inventory (measured with a
  per-step print); the last two are pinned as the rows `clock-at-end` and
  `rng-at-end` of the `.expected` files, which the guest prints when it
  powers off (`uml_start.h`, `UmlEndPinLines`).
- The clock's grid. `third_party/linux/0005-um-ext-exact-clock.patch`: the
  clock source counted 256 ns units (3.90625 MHz), so the timekeeper's
  chunk, one tick (10 ms) of units, was 39,063 units, 10.000128 ms, and the
  grid of `CLOCK_REALTIME_COARSE` slid 12.8 us a second off the wall clock's.
  A read within that slip after a tick's boundary found the coarse clock a
  chunk behind (13 ms at 12.003 s), and xfstests generic/313 (write, `sleep(1)`,
  truncate, compare seconds: a fine stamp, then a coarse one) failed when its
  write fell in the first fraction of a second: on real hardware about one
  run in a hundred, under the exact clock a function of the image. In
  `TT_MODE_EXTERNAL` the clock source now counts nanoseconds (boot's step per
  read is still 256 ns, of a nanosecond clock), the chunk is exactly a tick,
  and `CLOCK_REALTIME_COARSE` is `CLOCK_REALTIME` rounded down to 10 ms at
  every instant (`time_travel_disk_clock_test`), so a coarse stamp a second
  or more after a fine one is in a later second. Every row of both expected
  files moved with it (the guest's clock and so its phases), re-measured in
  all four builds.
- What ext mode guarantees, and what it does not. Virtual time moves by
  events only: an idle guest jumps to the next event, a charged retry delay
  or a yield moves it a little, and nothing else does (not a read, not a
  count of switches, not work). So: a sleep ends at its instant plus the
  task's timer slack (50 us), `CLOCK_REALTIME_COARSE` is
  `CLOCK_REALTIME` rounded down to 10 ms, and the guest's start lands in
  `[kUmlStartNs, kUmlStartNs + kUmlStartSlackNs]` (refused otherwise, and
  refused for anything the guest could not read). Known limits: (1) a task
  that loops on calls that succeed or fail with a
  non-retry errno (ENOENT, EINVAL, ESRCH), or that wakes another task
  without blocking or yielding (`futex_wake`, a write to a pipe or an
  eventfd, `kill`), makes no time pass and is preempted by no tick: with no
  runtime to account, `update_curr` sees 0 and `pick_eevdf` keeps the current
  task, so the other tasks and every timer starve (a `clock_gettime` loop
  starved a runnable thread for the whole timeout, with the switch count of
  0006 and without it; `while (access(p, F_OK) != 0);` waiting for a
  CPU-bound thread to create `p` and a producer that writes to a pipe in a
  loop while the consumer is runnable hang the same way; upstream's step on a
  read hid the wait on a deadline, python.org issue 37026, `select(0)` while
  `deadline - now == 0`). Nothing in our guests does it, and a new target
  that hangs at a fixed virtual time is this: it is a bug in the test code,
  and the dump of the hung guest names it. A loop on a retry errno (EAGAIN,
  EINTR, ...) or that yields is charged 1000 ns and does not hang.
  (2) The guest's random
  stream is one stream: a tmpfs inode takes a draw (`shmem_get_inode`,
  `get_random_u32` for `i_generation`), so does an ext4 inode, and dcfs
  stores ext4's `i_generation` as `backing_gen`, whose varint width follows
  the draw: one more tmpfs file anywhere before a backing inode's creation
  moves the bytes dcfs writes by a few, and so can the cut of a writeback.
  That is a change in what the guest does (it moved when `guest/init` put
  the cost counters in `/run` instead of `/tmp`), not in layout, and the rows
  rightly move with it.
- Dirty thresholds. `vm.dirty_bytes` and `vm.dirty_background_bytes` are fixed
  in every quiet `time-travel=ext` guest by the kernel's command line
  (`sysctl.vm.*` words, `UmlExtKernelWords` in `uml_verdict.cc`; Linux v6.18
  `fs/proc/proc_sysctl.c`, `process_sysctl_arg`, applies them before init
  runs, so before dcfs starts; dcfs reads neither, only the writeback and
  expiry times and the dirtytime expiry): the kernel's percentages are of the
  free and reclaimable memory, so with them the batches of writeback, and with
  them the merged writes, followed the guest's memory. A noisy guest keeps the
  kernel's. `dirty_pin_test_uml` reads them back, and its canned trees refuse
  a pin that is lost or set where none belongs.
- Reclaim. Memory pressure scans pages when it likes and evicts what dcfs and
  the tests read next: `require_no_reclaim` (`guest/lib.sh`; "Guest memory")
  fails a measured target whose guest scanned any page, and the fix is its
  `mem=`. `cancel_inventory_test_uml` scanned 1022 pages at the default 256
  MiB and none at 384 (`cancel_test_uml` has 384).

What stays is what dcfs does: its allocation and the order in which it
iterates a hash table on an I/O path, which are its own I/O.

How a row may move, and the acceptance procedure. A row moves when dcfs's
I/O moves it, and for no other reason: not for a larger or smaller binary, a
moved static, or another file in the initramfs, except one open residual in
the asan build (below). To check that, boot images that differ only in
layout, none of which changes what the guest does: (1) a 150000-byte
`[[gnu::used, gnu::retain]] static const char kProbe[150000] = {1};` at the
end of `bedrock/subprocess.cc`; (2) the same, 4096 bytes, at the end of
`dcfs/main.cc`; (3) a comment line of 4000 bytes at the end of `guest/init`.
(Not `DCFS_COUNTERS_DIR` moved to `/run/cost-counters`, the old third probe:
it puts files on the rootfs instead of tmpfs, so the guest takes one random
draw fewer, ext4's `i_generation` of every later inode moves, dcfs stores it
as `backing_gen`, and a varint two bytes longer moves the bytes it writes: a
changed guest, not a layout.) Run `cancel_test_uml` and
`cancel_inventory_test_uml` with `--cache_test_results=no --runs_per_test=2`
in the four builds (plain, `--config=asan`, `--config=ubsan`,
`bazel coverage`) with and without the edits (never commit the edits).
Measured 2026-12-20 on this branch over main 4f3e09869 with the three
together: plain, ubsan and coverage hold in both tests, and clock-at-end and
rng-at-end hold in all four builds. Under asan alone, `disk1-write` requests
still move by a few with probes (1) and (2): 78 against 80 in
`cancel_test_uml` and 848 against 840 in `cancel_inventory_test_uml` (probe
(3) alone holds). On main 4f3e09869 without this branch the same probes move
asan more: 76 against 82 and 838 against 810 requests, and 28584960 against
28593152 bytes read from disk 1 in the inventory. The daemon is not the
cause: an `strace -f` of its `pread64`, `pwrite64`, `preadv`, `pwritev`,
`fsync`, `fdatasync`, `ftruncate` and `fallocate` from mount to end (13970
lines, 7192 of them `pwrite64`) is byte-identical between the probed and
the unprobed image, so the cut is below the daemon, in the guest's
writeback or scheduling under asan; open (row F4004; since 2026-12-20 only
the backing disk's `max` bounds see it, as the most of the builds). Someone
who sees asan
move by a few requests must not hunt a daemon I/O change, and a real asan
change must not pass as this residual: take the same trace (the daemon
under `strace -f -s 0 -e trace=pread64,pwrite64,...` with its `-o` on tmpfs,
printed at the end of the script; not `-k`) of the image before and after
the change: if the daemon's calls differ, the change is the daemon's; if
they are identical, it is this residual. What 0004 to 0006 left out of
this: the scheduler's count of 0006 moves the absolute rows, but removing
it alone left a residual of two requests in asan, so it is not the cause.

### The request log

To write a `disk D write K` rule, you must learn which write a guest's
SQLite write is. `time_travel_request_log = True` on a `time_travel = "ext"`
target (default off; refused with any other `time_travel`) makes the host
print its requests to the test's standard error, which
`bazel test --test_output=all` shows. Each line is a function of what the guest
submitted and of the controller's virtual time (no host clock, no
addresses), so two runs of one target print the same lines:

```text
TT-REQ boot=1 index=7 disk=0 kind=write k=3 sector=2048 bytes=4096 submit_ns=1049600 complete_ns=2098176
TT-HELD boot=1 index=8 disk=0 kind=write k=4 sector=64 bytes=512 submit_ns=2100
TT-CUT boot=1 index=9 disk=0 kind=flush k=2 sector=0 bytes=0 submit_ns=3000000
TT-INFLIGHT boot=1 index=8 disk=0 kind=write k=4 sector=64 bytes=512 submit_ns=2100000 held=1
```

`TT-REQ` is a request at its completion; `TT-HELD` is a request an `order`
rule holds back when it is submitted; `TT-CUT` is the request whose
submission cut the power, and the `TT-INFLIGHT` lines after it are the
requests neither completed nor cut, ordered by disk, then by `index`
(`held=1` if a rule still holds the request). `boot` is the boot's number
from 1: a target with a cut and `uml_boots = 2` logs its second boot too,
whose `index` and `k` count from 0 again, so a line is named by its `boot`
as well. `index` is the number of the rule's
`request N` form; `kind` is read, write, flush or other; `k` is the
ordinal among the disk's requests of that kind, so `disk 0 write 3` names
the first line above. A `kind=other` request (GET_ID, an unsupported type
or a malformed chain) can be named only by its `index`, as `request N`: there
is no `disk D other K` selector, though the line shows its `k`. The times
are the controller's virtual nanoseconds. A guest lines its own steps up
with these lines by marking them with `CLOCK_MONOTONIC`, which is virtual
time under `ext`, and printing the value; the guest side needs nothing else.
`grep TT-` the output. After a cut no request is submitted, so no line
follows the `TT-INFLIGHT` lines until the boot after the cut. `uml_time_travel_host_test`
and `uml_verdict_test` pin the lines and the host's command line, but not the
runner's call that fills it in: that the flag and the boot number reach the
host is checked by hand, by setting the attribute on `time_travel_cut_test`
and reading `boot=1` and `boot=2` in its output.
