# Test environments: design (2026-12-11)

Why this note exists: russ asked for it (2026-12-11: "I recommended the
design to provide some structure to your work, and to help avoid doing
duplicate work. So yes, I'd like that document. Not for me, but for
you."). It says what the work is, where each fact lives, who owns each
part and in which order it lands. Product keeps it current; a slice that
lands updates its line here in the same commit.

## Goal

A guest test runs on the cheapest machine that provides what the test
needs, chosen by Bazel, on remote executors where possible. Today every
guest test boots a QEMU guest with Alpine's kernel; under emulation on an
executor that costs seconds to minutes a test, and the tests that need
this machine's KVM run one or two at a time in the landing gate.

Measured (2026-12-11, BuildBuddy): a User-Mode Linux 6.18 guest boots in
about 1 s and ran `xattr_limits_test_ext4` in 2.0 to 2.7 s, against 5.9
to 6.7 s for the same test's QEMU target in the same session (whether
that QEMU run had KVM was not checked).

## Decisions (russ)

- We build our own kernels through Bazel. (2026-12-10)
- Linux 6.12 stays the minimum; FUSE over io_uring is optional.
  (2026-12-10: "Keep 6.12 as the minimum and make io_uring optional.")
- User-Mode Linux 6.18 in seccomp mode is the environment for general
  testing. (2026-12-10: "I agree with 6.18 for general testing".) No 6.12
  UML: it has only ptrace mode, which crashed on executors with AMX.
- Race tests require KVM: the interleavings they look for are the
  hardware's.
- Tests specific to a kernel version run regularly as part of
  development. (2026-12-10)
- A test says what it needs, not where it runs
  (docs/rules, "a test says what it needs"). An environment declares what
  it provides; "cannot run on UML" is derived, never written down.
- One generous time limit; a fired limit is "hang suspected", not a
  failure. A timeout never decides a verdict. (2026-12-11)
- A behaviour is tested one way. Killing the machine is the one
  definition of power failure. (2026-12-11)
- One CPU unless a test needs two. (2026-12-11)
- `Local-tests-deferred:` exists for this work only. (2026-12-11)

## Vocabulary

- **Need**: a word a guest test declares (`smp`, `kvm`, `kprobes`,
  `module_xfs`, ...). The vocabulary is the one of
  `test/qemu/test_needs.txt`.
- **Environment**: a kernel plus a runner plus what the pair provides.
  Three are planned: `uml-6.18` (general), `qemu-6.12` (the minimum
  kernel, for acceptance and for needs UML lacks), `qemu-latest` (the
  newest stable kernel). KVM is a property of where a QEMU environment
  runs, provided only on this machine today.
- **Fit**: a test fits an environment when the environment provides every
  need of the test.

## Where each fact lives (one place each)

Each item: the fact; its source; its owner; what checks it.

- **What a test needs.** `test/qemu/test_needs.txt`. Mechanization.
  `//tools:test_needs_test`, which derives most rows from the test's
  sources and arguments, both ways.
- **Which kernel options a need implies.**
  `test/qemu/need_kernel_config.txt`, with a `baseline` row.
  Mechanization. `//tools:test_needs_test`.
- **Tests that need nothing beyond baseline.**
  `//tools:guest_tests_without_needs.txt`, generated. Mechanization. A
  partition test.
- **A kernel's configuration.** Fragments under
  `third_party/linux/<env>/`, to be generated from the table for the
  needs the kernel claims. Product. The kernel rule's own check: every
  requested option is in the built `.config`, in both actions.
- **What an environment provides.** `test/qemu/uml_provides.txt` today,
  to be derived from the kernel's claimed needs plus the runner's.
  Product. The runner refuses a test with a need outside the list; to
  become a build-time check.
- **That a test needs real parallelism.** The `needs = ["smp"]`
  attribute. Product. `NoRemoteExecBudgetsTest.EverySmpTestIsTagged`.
- **Options of today's Alpine QEMU kernel.**
  `third_party/linux/required_options.txt`. Product.
  `//third_party/linux:kernel_config_test`. It shrinks to the QEMU
  runner's device options once our own QEMU kernel is built.

Known disagreement to remove: `uml_provides.txt` and
`third_party/linux/uml/needs.config` state the same thing twice. One is
to be generated from the other (slice 3).

## Parts

1. **Kernels** (Product; `third_party/linux`). Macro `uml_kernel`, which
   takes a name, a tarball and the config fragments; pinned kernel.org
   tarball; static binary;
   byte-identical across executors (two uncached builds compared). Not
   hermetic yet: compiler, linker, make and perl come from the executor
   image. A QEMU kernel macro follows the same shape.
2. **Runners** (Product; `test/qemu`). `scripts/run-qemu.sh` for QEMU
   (Main owns its verdict lines and the one limit). `uml_runner.cc` for
   UML: same initramfs and guest init as QEMU, an overlay that names the
   disks as tests expect and powers off, the same verdict rules, no
   timeout of its own.
3. **Selection** (Product). Today: a `uml = True` attribute declares a
   second target `<name>_uml`. Kept while both environments must be seen
   failing separately. End state: each guest test has one target per
   environment it fits, generated from fit, so nobody writes `uml =`.
4. **Classification** (Mechanization). The needs list, the option table,
   the fit set.

## Slices, in landing order

1. **UML 6.18 kernel** under `third_party/linux`, with a boot test.
   State: reviewed; on branch `uml-runner` (lane 104).
2. **UML runner and one test** (`xattr_limits_test_ext4_uml`). State:
   built, in review.
3. **Fit made honest and derived.** Needs for tests that name the disk by
   its kernel name and for tests whose verdict reads I/O counters (unless
   the counter cause is a kernel option); `uml_provides` generated; the
   needs check at build time. State: not started; needs Mechanization's
   rows.
4. **Shell-driven guest tests and the TLA trace tests** on the runner
   (the trial's e2e mode; the trace rule's post-run step). State: the
   trial passed for one shell test; the trace rule is not tried.
5. **Every fitting test gets its UML target**, generated from fit; the
   QEMU target of a test that fits UML stops running in the default suite
   once both have agreed for a stated period. State: not started.
6. **Power-cut on the runner** (kill the UML process), then the power
   tests move; sanitizer and coverage builds under UML. State: not
   started.
7. **Our own QEMU kernels**: 6.12 (acceptance; `fuse_io_uring` not
   provided) and latest; `required_options.txt` per kernel (row F1431);
   the Debian 6.12 guest branch folds in. State: not started.
8. **Version-specific tests** run on every kernel they name, regularly.
   State: not started.

Alongside, not part of this note's slices but feeding the fit set: the
count-based replacements for time verdicts (row F1436), exact I/O budgets
(F1439), per-test xfstests budgets (F1440), one CPU for the tests kept at
two for speed (F1438).

## Open questions

- Why the cost cgroup's `io.stat` read counter for the disk does not move
  under UML (`RenameDiffCounterTest.SeesAReadOfTheBackingDevice`). Until
  known, tests with such a verdict do not fit UML.
- Disk names: UML disks are `ubdX`. Tests that read `/sys/block/vdX` or
  `/sys/fs/<fs>/vdX` either stay on QEMU or the guest gets real renaming.
- Whether the UML kernel's features that are built in but unexercised
  (dm targets, NFS, quota, casefold, fscrypt) work; each is first
  exercised when a test needing it moves.
- A test that uses a kernel feature it did not declare fails under QEMU
  (the guest init's modprobe trap) and passes under UML, where every
  feature is built in. While a test's QEMU target still runs this is
  caught; before any test runs on UML only (slice 5), UML needs its own
  guard.
- The runners' verdict rules are two implementations of one rule.
- Hermetic toolchain for the kernel build.
- UML time-travel (needs a non-SMP kernel, true of 6.18): its own
  environment, only if a test needs virtual time.

## What not to build twice

- No second need-to-option table: Mechanization's is the source.
- No hand-kept list of tests that fit an environment: fit is derived.
- No second definition of a verdict: the UML runner mirrors
  `run-qemu.sh`'s rules and the two are compared by review until they
  share code.
- No second power-failure definition (see Decisions).
- No time limits inside runners or guest scripts: the one outer limit.
