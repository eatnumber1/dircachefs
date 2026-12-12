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
  `//tools:guest_tests_without_needs.txt`, generated. Mechanization.
  `//tools:test_needs_test` reads the generated file and checks it against
  the test graph and the needs list, both ways.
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

## Mechanization's side

Product wrote the sections above. The ones below are Mechanization's:
how a test reaches an environment, how tests are selected and admitted,
the time policy, xfstests, and the open work on that side. They describe
main as of 2026-12-11; a change that makes a line false corrects it in
the same commit. They replace the outside document "How dircachefs tests
run".

### The environments, by what they provide

The need words are those of `test/qemu/test_needs.txt`.

| Environment | Runs where | Provides | Lacks |
|---|---|---|---|
| Host-native | this machine, an executor, a GitHub runner | nothing a guest test needs: it runs the host tests (unit tests, the tools' tests, the model checks) | a kernel of ours, root |
| QEMU with KVM | this machine; a GitHub runner | every need on main, `kvm`, `smp`, `held_budgets` and `stable_timing` among them | nothing |
| QEMU under TCG | BuildBuddy's executors (`--config=remote`); any machine without `/dev/kvm` | the needs that are kernel options or QEMU's own devices, and a second vCPU | `kvm`, `smp`, `held_budgets`, `stable_timing` |
| User-Mode Linux | an executor | see Product's sections above | not on main |

- QEMU picks KVM when `/dev/kvm` is writable and TCG otherwise
  (`test/qemu/README.md`). An executor has no `/dev/kvm`.
- Under TCG a guest test is slower and its duration varies more, which
  is why time decides nothing (below).
- `run-qemu.sh` holds a test's I/O budgets only under plain KVM, so a
  test with budget lines (`held_budgets`) stays here.
- A race test needs two vCPUs running at once on real hardware (`smp`):
  TCG has two vCPUs, but not the hardware's interleavings.

### How a test reaches an environment

- **A test says what it needs, not where it runs**
  (`docs/rules/style/test-says-what-it-needs.md`).
- **The needs list**, `test/qemu/test_needs.txt`: one row for each need
  of a guest test, with evidence. `//tools:test_needs_test` derives most
  needs from the test's sources and arguments and fails on a missing, a
  stale or an unsorted row; `smp`, `real_time` and `stable_timing` are
  hand-listed.
- **The option table**, `test/qemu/need_kernel_config.txt`: the kernel
  options each need implies beyond the `baseline` row, each with its
  source in the kernel tree. The same test checks it.
- **The fit set**, `//tools:guest_tests_without_needs.txt`, is generated
  from the test graph and the needs list: the guest tests with no row, or
  only `cpus_faster` rows.
- **What keeps a test on this machine today** is still Bazel's
  `no-remote-exec` tag. A test carries it when it declares
  `needs = ["smp"]` (the macro adds it), when it has I/O budget lines, or
  when its own script or source reads the accelerator.
  `//tools:no_remote_exec_budgets_test` and
  `//tools:no_remote_exec_accel_test` fail on a test that should carry
  the tag and does not. Deriving the tag, and each environment's targets,
  from the needs list is Product's slices 3 and 5.

### Selection: the history gate

`tools/history_gate.sh BASE TIP` judges a range before main moves; the
main checkout's hook refuses a fast-forward the gate has not passed. It
builds its tools at BASE, so a change cannot loosen its own checker, and
the first refusal ends it. In order:

1. **Commit subjects**, by BASE's `.github/ci/commit_subjects.sh`.
2. **Gated files** (`//tools:gated_files_tool`): the coverage baseline
   never drops, and a file of `tools/gated_files.txt` changes only with a
   `Russ-approved:` line.
3. **Weakened tests** (`//tools:weakens_tool`): a commit that deletes a
   test case or changes an expected value carries `Weakens: REASON`.
4. **BEFORE, once for the range** (`//tools:test_first_tool`; russ,
   2026-12-12: "I want to change how the gate works. A full stack should be
   tests-first, not each commit"). The test files the range adds or changes,
   as TIP has them, are put on BASE's code, and the tests they own, with
   those a `Fixes-test:` names, run there and must fail. The commits may
   come in any order; none need build or pass alone. It is skipped only if
   every code commit carries `No-behaviour-change:`. Known limit: a BUILD
   file that loads a symbol the range's own `.bzl` adds cannot load on BASE's
   code, and the failure it gives is judged as any build failure.
5. **AFTER, at TIP**: `bazel test --keep_going` of the targets BEFORE ran
   (each must be reported PASSED; a `Fixes-test:` one must have run, not
   been served from the cache), the test roots
   (`tools/test_roots.bzl`) and the checks that read the whole tree. A
   result Bazel serves from its cache is a pass (russ, 2026-12-12: "Also,
   cached passes count"), so an unchanged tree reruns almost nothing
   (measured, F1487: 12 never-cached tool checks) and a one-line change
   reruns exactly what depends on it. No reader selection remains.
   Known limits, which stacking widens (F1491): a build failure on BASE is
   accepted as red when its error names a file or target of the range, and
   under a stack any API change of the range makes its users' test files red
   without a case failing; the BUILD-file retry can turn a refusal into an
   acceptance when dropping the BUILD file makes the test fail to compile.

| Trailer | What it does |
|---|---|
| `No-behaviour-change: REASON` | on every code commit of the range: no test has to fail first |
| `Fixes-test: //pkg:target` | on any commit: names existing tests that run in BEFORE and must fail on BASE |
| `Weakens: REASON` | permits a deleted test case or a changed expected value |
| `Russ-approved: PATH (...)` | permits a change to a gated file |
| `Local-tests-deferred: REASON` | on every commit of the range (russ, 2026-12-12: "Every commit in the stack needs the trailer"; a docs- or rows-only commit needs only the trailer with a reason naming a need, Mechanization's reading): BEFORE and AFTER leave out the tests tagged `no-remote-exec`; the gate lists them with the command that runs them after landing |

- A range with a code commit that lacks `No-behaviour-change:`, and no
  test and no `Fixes-test:` in any commit, is refused at once, before any
  Bazel run.
- `Local-tests-deferred:` is refused unless its reason names
  `no-remote-exec` or a need, the commit changes nothing under `dcfs/`,
  and it changes a path under `test/qemu` or `third_party/linux`, each
  judged per commit. Whoever lands such a commit runs
  the listed tests on main afterwards; a red one is fixed first.
- **Exit status**: 0 passed, 1 refused, 2 no verdict (the gate could not
  run).
- **Where it runs.** On this machine the judged runs use
  `--config=remote`: remote executors, except for the tagged tests, which
  run here under KVM. With `--local` everything runs where the gate does.

### Admission

`tools/agents/bazel_gate.py` admits Bazel clients on this machine
(`tools/agents/README.md`, "Remote invocations"). The budget is 4 units
of 2 CPUs each.

| Invocation | Reserves | Local caps |
|---|---|---|
| a query or another known cheap command | nothing | none |
| `--config=remote` with no locally executing target and only selecting, filtering or reporting flags | nothing | `cpu=2` as a backstop |
| `--config=remote` with a locally tagged test, a flag that may undo remote execution, or a selection that cannot be read | 2 units | `cpu=4`, two local tests at once |
| a local test run | 2 units | `cpu=4`, two local tests at once |

So two runs with local tests fit the machine at once, and remote-only
runs are not limited.

### CI on GitHub

GitHub's runners have KVM and no BuildBuddy key, so CI runs everything
on the runner, without BuildBuddy (russ, 2026-12-11: "On Github, it
should run without BuildBuddy. GitHub has KVM."). The jobs of
`.github/workflows/ci.yml`: `subjects`, `fast`, `presubmit`, `coverage`,
`reproducible`, `mutation-changed`, `history` (the history gate with
`--local` over the pushed range), `full`, `xfstests` (one runner per
backing file system), `asan`, `ubsan`, `osv`, `noisy`,
`sanitizers-weekly` and `badges`. A runner that lost KVM runs less:
`.github/ci/test.sh` leaves out the xfstests shards and the xfs and
btrfs pjdfstest targets there, and says so.

### Time

- **One generous limit.** Every guest test has Bazel's `eternal` timeout,
  set by its macro, which refuses a `timeout` argument; there is no
  per-test tuning and no factor for KVM against TCG
  (`docs/rules/style/load-agnostic-tests.md`; `test/qemu/README.md`,
  "Guest timeout").
- **A fired limit is not a failure.** A guest the limit stopped, with no
  failed check in its log, is reported `== RESULT: HANG-SUSPECTED ... ==`,
  distinct from `FAIL`.
- **No watchdog on a wait that can signal**
  (`docs/rules/style/no-timers.md`). The gate does not bound how long it
  waits for an executor.
- A count may decide a verdict; a duration may not. The replacements for
  the remaining time verdicts are Product's (row F1436).

### xfstests

- **Shards.** Each backing file system's normal set runs in 23 shards (a
  prime: with 20, three of the longest btrfs tests, whose hashes differ
  by multiples of 60, shared one). A test's shard is a hash of its name
  (`guest/xfstests.shard.awk`), so adding or removing a test moves no
  other test.
- **Exact lists, both ways.** A test that fails must be on the file
  system's `expected_failures` list and one that is "not run" on its
  `notrun` list; a listed test that passes or runs fails the shard, and
  so does a shard with no results. There is no "enough tests ran" floor.
- **No timers in the runner.** It logs which test started, so a run the
  one limit stops names the test.
- **The slow set** (`xfstests_slow_<n>_test_<fstype>`, tagged `manual`
  and `xfstests-slow`) is meant for the weekly run and stays on a machine
  with KVM.
- **The device-backed runner** is decided and not started (row F1460):
  xfstests' device tests against real scratch and test devices, with dcfs
  in between. russ's rulings for it are in
  `docs/rules/style/power-failure-is-machine-kill.md`: dcfs is stopped
  cleanly before a disk discards writes; the cache is kept across clean
  unmounts and wiped when xfstests re-makes the file system; where a test
  is about crashes both disks are rolled back, otherwise the cache is
  wiped. The served-equals-backing comparison, by the checker the diff
  tests already use, is to run where the runner is about to wipe a cache
  and at the end of a shard.

### Known gaps and open work

- **A data file's local-only readers are skipped silently** (row F1486).
  The gate neither runs nor lists the `no-remote-exec` readers of a file
  that a tests-only or data-file commit changes.
- **Whether Bazel's test cache can replace the gate's reader selection**
  (row F1487, not on main yet): a measurement, in progress, no result.
- **A commit whose BUILD file loads a symbol its own `.bzl` adds gets no
  verdict**: its tests cannot load on the parent's code. The way through
  is to split the commit so the `.bzl` lands first. A fix is not on main.
- **A remote infrastructure failure reads as a refusal** (row F1449; not
  on main): an executor or cache error during a judged run is reported
  as failing tests. Rerun the gate.
- **UML hides an undeclared need** (Product's open questions, above):
  every feature is built in, so a test that uses one it did not declare
  passes there.
- **`Local-tests-deferred:` rests on its reason being read**: any commit
  that touches `test/qemu` or `third_party/linux` and nothing under
  `dcfs/` can carry it.
