<!-- SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 -->
# Continuous integration

`.github/workflows/ci.yml` runs the whole suite on GitHub Actions
(`ubuntu-24.04` runners) in the jobs below, the tiers of `test/qemu/README.md`
and the two sanitizer suites:

| Job | Runs | Needs |
|---|---|---|
| `presubmit` | nightly: the small and medium tests, in 3 shards | `kernels` |
| `coverage` | `bazel coverage` of the small and medium tests, the lcov artifact and the coverage gate | `kernels` |
| `reproducible` | two builds of the shipped outputs in two output bases are byte-identical | `kernels` |
| `history` | a fork's pull request only: the history gate (`//tools:history_gate`) over its commits, built at its base: commit messages, the coverage baseline, weakened tests, untagged dependents of the static analyzer and diff coverage; not the tests or the tree checks, which the jobs here run | |
| `full` | nightly: the large and enormous tests (pjdfstest on all three filesystems), in 3 shards | `kernels` |
| `xfstests` | nightly: xfstests' generic tests against dcfs (`tools/bazel run //tools:ci_test_driver -- --tag=xfstests-<fstype>`), one runner per backing file system (3 runners); not in `full`, `asan` or `ubsan` | `fast` |
| `asan` | `tools/bazel test --config=asan` over every tier, in 3 shards | `kernels` |
| `ubsan` | `tools/bazel test --config=ubsan` over every tier, in 3 shards | `kernels` |
| `noisy` | weekly (and `workflow_dispatch` with `noisy`): the suite with the quiet kernel's sysctls at the kernel's defaults and two vCPUs per guest, small and medium tests three times each, plus the mixed-fault sequences' long tail; failures are findings in the job summary, not a red run, but a test whose runs print different verdicts fails the job (`test/qemu/README.md`, "A noisy run") | |
| `osv` | the dependency scan ([OSV-Scanner](../tools/sbom/README.md#what-the-scan-covers)); also weekly | |
| `sanitizers-weekly` | weekly (and `workflow_dispatch` with `weekly`): `idle_long_test`, pjdfstest and `bench_full_test` under ASan and UBSan, left out of the per-push sanitizer jobs; and every tier under TSan, in 3 shards (row F4011) | |
| `xfstests-sanitizers-weekly` | weekly (and `workflow_dispatch` with `weekly`): the xfstests shards under ASan and UBSan on each backing file system | |
| `reports` | a table of each job's Bazel profile in the summary, and the coverage badge's JSON | every job that uploads a profile, and `coverage` |
| `badges` | main only: commits the JSON of the README's coverage badge to the `badges` branch | `reports` |

These jobs run for a push to main, by the schedules, and for a pull request
from a fork. For a pull request from a branch of this repository, the merge
queue's own among them, none does: the check below judges it, and the push to
main runs the rest. So a new finding of `osv` shows on main, not before.

A push does not run again what the check ran over the same commits. So `history`
runs for a fork's pull request alone, and `presubmit`, `full` and `xfstests` run
every night. They have KVM there, which the check's machines lack. On each push
`coverage` runs the small and medium tests with KVM, and `asan`, `ubsan` and
`msan` the tests of every size. A test that fails only in the plain build and
only with KVM shows the next night, and then the commits of a day are to be
searched.

## A command on a branch

The workflow `.github/workflows/run.yml` runs one Bazel command on a pushed
branch, for whoever may push to the repository. Bazel is on a runner of
GitHub's, and the builds and tests are on BuildBuddy's executors, so it loads no
machine of ours and needs no key:

```bash
gh workflow run run.yml --ref BRANCH -f command='test //tools/...'
gh run list --workflow=run.yml --branch=BRANCH
```

With `-f commands='["test //a", "test //b"]'` instead, each command has a job of
its own, and four of them run at once.

A push to main takes up to 12 of GitHub's 20 runners for an hour or more, and
`//:redundant_tests` one for each pull request. A run waits if none is free.

## The presubmit

Two checks decide whether a pull request may be submitted: `//:presubmit`
(`buildbuddy.yaml`) and `//:redundant_tests`
(`.github/workflows/redundant_tests.yml`). `//:presubmit` runs the presubmit
that also judges a submission by hand (`tools/history_gate_main.cc`), whole:
the checks of the range, the coverage of the changed lines and every test, over
the commits that the pull request adds to main. So it runs more than a target
of that name does. BuildBuddy runs it on [a machine of its
own](https://www.buildbuddy.io/docs/workflows-config) and reports the result to
GitHub, so it takes none of GitHub's runners. The builds and tests run on
BuildBuddy's executors (`--config=remote`), so what an earlier presubmit,
worktree or pull request built is served from the cache. The tests tagged
`no-remote-exec` run on the machine, which has no KVM. One step analyzes a
module that depends on this one (`test/non_root_module`).

`//:redundant_tests` runs the target of that name, bedrock's tool, built from
the base, to refuse any new unit test that catches no mistake missed by the
existing tests and proofs. It judges the commits that `//:presubmit` judges,
with the builds and tests on BuildBuddy's executors too, but it is a job on a
runner of GitHub's: BuildBuddy's free tier ends a run after 1h, and has a quota
for its machines, while GitHub allows 6 hours. Its Bazel starts cold, which
takes 2 minutes of it; a cache of GitHub's saved nothing (2027-01-01). A change
of a pull request's base alone does not start it. If a pull request is based on
another one, change its base to `main` first and push then. If it is pushed
already, close it and reopen it.

The presubmit's machine is a saved one, with a Bazel server that has read the
tree already, as main had it at the last scheduled run (once a day). A presubmit
whose builds were all in the cache took 2.5 to 3 minutes from a saved machine, 6
on a new one and 8 to 10 on GitHub's runners (2026-12-28). It starts from main's
machine or from its own branch's, never from another branch's. Its coverage
stages have a Bazel server and an output base of their own, so that they run
beside the tests, and Bazel's repo contents cache lets the two share what one of
them unpacked. The servers have no limit of idle time (`--max_idle_secs=0`):
with Bazel's 3 hours they ended as the machine woke, and each presubmit began
with an empty server.

A merge queue tests pull requests together before it submits them. It may join
them with merge commits, which the presubmit refuses, and then submit the
commits by a rebase: the check makes that rebase first, checks that it changed
no file, and judges its commits. Main stays one line.

Mergify's queue (`.mergify.yml`) submits pull requests. Once a pull request is
reviewed, ask [Mergify's
API](https://docs.mergify.com/api/merge-queue/) to queue it (202: the request is
recorded). It may still be waiting for the two checks: it enters the queue when
they have passed.

```bash
curl -sS -w '%{http_code}\n' -X POST \
    https://api.mergify.com/v1/repos/eatnumber1/dircachefs/merge-queue/pull/NUMBER/queue
```

In a cloud thread the environment adds the key to the request, and no thread
sees it. russ's machine has no key yet. The key is for the merge queue alone. It
may also pause the queue, by a `PUT` of a `reason` to `.../merge-queue/pause`,
and end the pause, by a `DELETE` (russ, 2026-12-30: "I want you to be able to
pause the queue"). russ can also comment `@mergifyio queue`; the comments of
cloud threads do not reach a bot as written.

If main has moved since, or others wait in the queue too, Mergify joins main,
the pull requests ahead of it and a batch of up to seven in a draft pull
request, and waits for the checks there. If one fails, it splits the batch
to find the one at fault. It submits the commits by a rebase: each keeps its
message, but its id changes.

A push [cancels the request, or takes the pull request out of the
queue](https://docs.mergify.com/commands/queue/), so ask again once the new
commits are reviewed. Dequeue a pull request before you close it (`POST` to
`.../pull/NUMBER/dequeue`): GitHub reports no push to it while it is closed. A
pull request can also leave the queue because its checks failed or timed out
(its check `Mergify Merge Queue` says why). If the fault is its own, push the
fix. If not, as when a test failed that also fails on `main` at times, ask
again: it needs no push.

A ruleset on `main` keeps everyone else out: it restricts updates, and only
Mergify's app may bypass it, in the mode `exempt` (as Mergify's [page on
rulesets](https://docs.mergify.com/merge-queue/github-rulesets/) advises). The
required check alone would not do, since GitHub also takes a direct push of a
commit that has passed. No deploy key and no role is on the bypass list.
It also restricts deletions and blocks force pushes. It leaves "Require branches
to be up to date" off, which would stop the parallel checks: the queue itself
tests a pull request on top of what `main` will hold. `//:presubmit` is required
from BuildBuddy's app alone, so that no other app can report it; GitHub offers
that source once the check has run.
`.mergify.yml` names `//:presubmit` and `//:redundant_tests` twice, to enter
the queue and to be submitted, so the queue asks for them whatever GitHub's
settings say. Each is a condition by itself: in an `or`, a check that never
reports keeps a batch waiting whose other check failed, up to `checks_timeout`.
A branch whose last push is from before `redundant_tests.yml` has no such check,
and needs a rebase and a push. The ruleset covers `main` only: other branches,
`badges` among them, and release tags are pushed as before.

`//:presubmit` runs once somebody has linked the repository to BuildBuddy
(https://app.buildbuddy.io/workflows/, which installs its GitHub app).
BuildBuddy hands the app's token to each step, and with the read-write app that
token can push a branch, as whoever may change the steps can too. BuildBuddy
gives the steps its key too, and shows their log to everyone. The first step
writes the key to `~/.bazelrc`, and no other names it. A pull request from a
fork gets no key: the check fails there at its first step. To submit it, push
its commits to a branch of this repository. `//:redundant_tests`, `run.yml` and
the jobs of ci.yml take the key from the secret `BUILDBUDDY_API_KEY` of the
repository (Settings, Secrets and variables, Actions), a BuildBuddy key that may
write the cache and run actions. Only `.github/actions/buildbuddy-key` gets it.
`//tools/ci_workflow:ci_workflow_test` holds `buildbuddy.yaml`, the workflows
and the key's use to this.

A push to a branch ends the check of the push before it. Closing a pull request
does not: its check runs to its end.

A pull request runs its own version of `buildbuddy.yaml`, so whoever queues one
reads what it changes there and under `.github` first. The queue takes no pull
request from a fork (`-from-fork` in `.mergify.yml`), because it would test it
on a branch of this repository, with the key.

These jobs take from BuildBuddy what the presubmit built there
(`--config=remote_cache` in `.bazelrc`) and run their tests themselves:
`kernels`, `presubmit`, `coverage`, `static-analyzer`, `clang-tidy`, `full`,
`xfstests`, `kernels-push`, and the nightly and weekly jobs that run tests.
`asan`, `ubsan` and `msan` have BuildBuddy build their tests and run those that
boot no guest (`--config=executors`), and then run the guests themselves, under
KVM: a runner compiled for half an hour of each shard, and half of the tests'
time was of tests without a guest (run 52225192886). When BuildBuddy does not
answer, the shard does it all.
Without the secret, or when BuildBuddy no longer has a result, a job builds it;
a `cold` run builds everything. `history` builds itself; it reads the disk cache
that `presubmit`'s first shard saves, which holds only what that job built or
used. `presubmit` saves one a night, so it is about a day old at most, or two if
a night fails; the save keeps it for 3 days. A job downloads only what runs in
it (`tools/ci_workflow/build_cache.h`).

`asan`, `ubsan`, `msan`, `xfstests` and `kernels-push` save the results of their
tests, and no build, for the next push: a test whose inputs have not changed is
not run again. A test that fails once in many runs is found by running it again,
so each run of ci.yml whose number ends in 0 takes no saved result there and
runs every test of these jobs.

## The jobs of ci.yml

GitHub gives the account 20 runners at a time, for all its repositories. A push
holds at most 12 (`kRunnersOfAPush`, `tools/ci_workflow/push_jobs.h`), which
leaves room for the nightly or the weekly run. `asan`, `ubsan` and `msan` run
their three shards at once. With the sanitizers' in turn a run of main took more
than four hours (2026-12-28), and GitHub drops the older of the pushes that wait
for one: about one in seven was judged by every job. The short jobs take turns
ahead of the long ones, by `needs:`, each whatever the one before it found:

- `coverage`;
- `kernels`, then `asan` and `ubsan`;
- `clang-tidy`, `msan`;
- `static-analyzer`, `kernels-push`;
- `osv`, `reproducible`.

GitHub starts the nightly run hours after its time, beside the pushes of the
morning. It holds at most 5 runners and the weekly run 5 (`max-parallel`), so
the nightly one takes hours. `kernels`, `full`, `xfstests` and `presubmit` take
turns on one of them, a shard at a time, and `kernels-sanitizers-nightly`,
`formal-nightly` and `released-nightly` on another. `manual-nightly`, the
longest, has two. `released-nightly` only starts Bazel: BuildBuddy runs every
guest test that is not manual on the daemon built as the release is
(`--//test/qemu:release_daemon`).

`full`, `asan`, `ubsan` and `msan` leave out the tag `xfstests`, whose 23 shards
per file system (`XFSTESTS_SHARDS`, `test/qemu/BUILD.bazel`) have the job
`xfstests` and are incompatible with the sanitizers (test/qemu/README.md,
"xfstests (Phase 17)").
Each job has its own cache key and a time limit (180 minutes; `asan` 240), so no
suite's length bounds the others. A shard is a deterministic partition of the
suite's test targets (`tools/bazel run //tools:ci_test_driver -- --shard=I/N`:
the tests of `tools/ci_test_weights.h` by their seconds, the others by a hash of
their label, so an added test moves few others to a shard whose cache lacks
them; `//tools:ci_test_driver_test`), passed to Bazel as explicit targets, so
the test-result cache applies per shard. The sanitizer shards skip the host-only
tests (`HOST_ONLY_COMPATIBLE`, `test/qemu/README.md`), which leaves 215 test
targets (2026-10-17:
`tools/bazel run //tools:ci_test_driver -- --config=asan --shard=I/3 --list`),
72, 72 and 71 per shard. `full`'s 56 large and enormous targets are 19, 19 and
18 per shard (small and medium are `presubmit`'s). The same command without
`--config=asan` prints which targets a shard holds.

`presubmit` is three shards because one job did not fit its limit: run
49463938087 (2026-12-15) had 1458 of its 1487 tests done when the 150 minute
limit cancelled it (and a cancelled job saves no cache, so the next push
starts as cold). It spent 3 minutes setting up and about 46 building before
the tests flowed, then ran 13.2 tests a minute at two test jobs: 105 minutes
for the last 1383, so a single job needs about 160. A shard has a third of
the tests (about 496 targets each, within 6% of each other in measured
time): about 86 minutes, 91 with the cache saves, for 3 runners, 258 runner
minutes against the 160 of one job.

Expected wall time per shard (2026-10-08, for the shards as dealt then: the
serial sum of the targets' measured times on a shared 4-core machine at two
test jobs, divided by 1.5 for the runner running two guests at a time; the
sanitizer builds are cold in every run: fetch 24 min and build 20 min, measured
on GitHub): `full` 46, 52 and 55 min of tests serial, so 31, 35 and 37 min, 80
min with the cold part; `asan` 61, 62 and 46 min serial, 2.5 to 3 times under
ASan except the ACE and kill tests of step 11.2, which take the same under ASan
as plain (`fault_ace_fs_test_xfs`, now `fault_ace_test_xfs`: 227 s under ASan, 199-247 s plain), so
89-105, 96-114 and 71-84 min, and 116-159 min with the cold part, against a
limit of 240 min; `ubsan` about 1.5 times plain, 60 min and 105 with the cold
part, limit 180. ACE target a (568 s plain, 182 sequences) is the longest
single test of its shard after `bench_full` (761 s) and `idle_long` (691 s).
Each shard uploads `test-logs-<job>-<shard>` on failure. Dealing by index
modulo 3 balances the counts, not the time: a fourth `asan` shard would cut its
wall to about 120 min at the price of another cold 45 min of runner time, but a
cost-weighted deal (a file of measured times) would balance better than another
shard; neither is done until a `cold` run measures the shards.

- **Caches.** Bazel's disk cache, repository cache and Bazelisk's download
  are restored and saved with `actions/cache`, even when tests fail (the
  kernel build takes half an hour). The disk cache is content addressed, so
  a pin change invalidates only the actions whose inputs changed; the keys
  end in the commit and fall back to the newest entry of the same job. The
  repository cache (the downloaded archives) has its own key, the hash of
  `MODULE.bazel` and `MODULE.bazel.lock`, and the `kernels` job alone saves
  it, after it has loaded every package of the tree; the extracted
  repositories (13 GB) are never saved,
  except the extracted LLVM toolchain (`@dcfs_llvm`, 0.58 GB compressed),
  whose unpacking took 3 to 8 minutes per job: it has its own key (the hash
  of `MODULE.bazel`, the lock file, `.bazelversion` and `third_party/llvm/*`),
  is saved on a miss only, and a stale entry is refetched, never trusted
  (Bazel checks the repository's marker).
  The coverage, reproducible and mutation jobs save no disk cache.
  Pilot: the nightly `manual-nightly (plain)` job also keeps its disk cache
  (compiled files and test results) in a workflow artifact, which does not
  count towards those 10 GB: after its tests it uploads what was new or used
  (3 days, never from a pull request or a cancelled job), and the next run
  unpacks the newest artifact of a run of this repository on `main`
  (push, schedule or dispatch) and no other, on top of the actions/cache
  restore. The `cold` input skips both. See `tools/disk_cache_artifact.h`.
- **Cold runs.** Caches are evicted (10 GB per repository, seven days idle)
  and a lock-file change starts from nothing, so every job's limit covers
  the cold path, except that of `presubmit` (the `cold` input says what its
  shards take). Measured on this 4-core machine at load 18 (2026-10-07):
  fetching every repository with empty caches took 24 minutes (2.4 GB
  downloaded, 13 GB extracted, the LLVM tarball being 1.9 GB of it), the C++
  build about 20 minutes, a `//dcfs:main` build alone 6 to 10; the
  limits in `ci.yml` are twice those estimates, with the estimate and its
  date beside each. `workflow_dispatch` has a `cold` input: with it every
  job restores and saves no cache, to run the cold path on purpose.
- **Where the time goes.** Every job that runs Bazel at length writes its JSON
  trace profile (`--profile`) and uploads it, success or failure, as the
  `bazel-profile-<job>[-<shard>]` artifact: `coverage`, `osv` (its fetch),
  `reproducible` (one profile per build), each shard of `presubmit`, `full`,
  `asan` and `ubsan` and each backing file system of `xfstests`. The test jobs
  add Bazel's compact execution log (`<job>.execlog.zst`; 0.9 MB for a warm
  small-tier run, not measured cold). The nightly mutation rotation starts a
  Bazel per mutant and writes none.
  `tools/bazel run //tools:ci_profile -- <profiles>` (unit tested) sums a
  profile into total wall, repository fetches, the `@dcfs_llvm` extraction,
  third-party builds, dcfs's compile and link, test execution and the critical
  path. The job `reports`, the last but one of a run, puts that table for every
  job in its summary, so a run shows the breakdown without a download. To
  measure the cold path, dispatch the workflow with `cold` set (above) and read
  the tables.
- **KVM.** `.github/ci/prepare.sh` makes `/dev/kvm` usable if the runner has
  one (public repositories' standard Linux runners do; private ones do
  not) and the tests log which accelerator they used. Without KVM the tests
  run under TCG: `bazel test` gets longer timeouts (`--test_timeout`:
  7200 s for each of short, moderate, long, eternal: the classes are
  KVM's and TCG is unmeasured, so each keeps the old ceiling, and the
  guest's share follows; Phase 5.1 measured pjdfstest
  on ext4 at 3502 s) and pjdfstest runs on
  ext4 only (about 3500 s per filesystem under TCG, and xfs and btrfs have
  the other tests' variants); `.github/ci/prepare.sh` sets the timeouts and
  `ci_test_driver` leaves those two out.
- **Failures** upload every test's `test.log`, `test.xml` and `test.outputs/`
  (the guest's serial console) as the `test-logs-<job>` artifact.
- **Kernels.** The default guest kernel is the project's Linux 6.18 build
  (`@bedrock//test/env:kernel`). CI also runs the newest stable kernel.
  The push set retains two Linux 6.12 guests for the older product paths in
  F1431 D2.
- **Host tools.** `.github/ci/prepare.sh` installs the packages of
  [Host requirements](contributing.md#host-requirements) explicitly and the
  pinned
  Bazelisk (sha256-checked).

## Running CI locally with act

The workflow is developed with [nektos/act](https://github.com/nektos/act),
which runs its jobs in containers that resemble GitHub's runners, so it can
be iterated on before anything is pushed. `act` and the runner image are
pinned (`third_party/act/README.md`):

```bash
tools/bazel run //third_party/act -- -j presubmit   # also full
```

The job container gets `/dev/kvm`, so the QEMU tests run there as on a
hosted runner. Because the container has only what a fresh runner has, a
build or test that quietly depends on this machine's tools fails there:
running the `full` job under `act` is how the host requirements above were
found. Run it again after adding a tool or a test.
