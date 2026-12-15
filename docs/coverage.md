# Coverage

`AGENTS.md` says new code arrives fully covered and that the gaps that cannot
be covered are listed here with a reason. `test/qemu/README.md` ("Coverage")
describes how the guests' profiles become the report and `dcfs/coverage_baseline.txt`
holds the gated numbers. The gaps that cannot be covered are listed below,
each with its reason.

## Gaps that cannot be covered

Lines that no test reaches, and why none can (step 15.6b; measured as the
union of `//test/qemu:mount_dcfs_test` and the two unit tests of the helper
under `bazel coverage`).

- **`dcfs/umount_helper.cc`, `HoldDaemonLock`'s blocking `flock(2)` failing
  with `EINTR`** (a shutdown signal while the daemon waits for an earlier
  daemon of its device number): it needs a signal to land while the process is
  blocked in `flock(2)`. A test can know the process has not yet reached the
  call, or that it has returned, but there is no event for "blocked in it":
  the only way to land the signal there is a delay, and the project does not
  wait on timers (`docs/style.md`, "No timers"). (The umount helper's own
  wait has no `EINTR` loop: it installs no handler, so the kernel restarts
  the call.)
- **`HoldDaemonLock`, a `flock` failure other than `EWOULDBLOCK`, and an
  `fstatat` failure other than `ENOENT` on the lock's path** (a lock the
  kernel refuses, a path that changes under the daemon): the first needs
  `ENOLCK` or `EBADF` from a valid descriptor, the second a directory that is
  swapped for a file between the `openat` and the `fstatat`. Neither has a
  syscall fault fake in the tests (`--wrap` fakes exist for the backing
  syscalls, not for `flock`/`fstatat` of the helper's own files), and the swap
  has no event to key on. Both return the error with the path in it; nothing
  else runs after them.
- **`UmountAndWait`, a `waitpid` failure other than `EINTR`**: the child is
  ours and is never reaped by anything else, so `ECHILD` cannot happen; a
  failure would be an invalid argument of our own call.
- **A fork whose child never returns**: `UmountAndWait` forks `umount` and its
  child execs or exits, so the profile artifact of `docs/coverage.md`'s "returns
  twice" entry cannot occur; the parent-leg branch of `child == 0` may read 0
  although it ran.

## Diff coverage

The coverage gate compares only the total with the baseline, so a new
uncovered branch can pass while the total stays above it. The diff-coverage
check (`bazel run //tools/diff_coverage:check`, step 25.39a) holds the
rule of `AGENTS.md`, "new code arrives fully covered", line by line: every
added or touched line and every branch of one has a hit in the combined lcov
report, or is listed below with its reason. It fails naming each line
(`dcfs/a.cc:12: branch 0.1 was never taken: <text>`) and each changed
non-test `.cc` (under `dcfs/`, `bench/` or `tools/`) that no instrumented
binary links.

It checks `.cc` and `.h` files under `dcfs/`, `bench/` and `tools/`. A line
with no DA record in the report (a comment, a declaration) is not executable
and is not checked. The report is the one `bazel coverage --config=presubmit`
writes, so a line that only a large test reaches counts as uncovered: list it
below, or cover it in a small or medium test. The commands, inputs and cost
are in `docs/testing.md` ("Coverage") and `docs/plan/process.md` (4a).

The history gate runs this check early, so that an untaken branch in a
`tools/` change is refused before it reaches main
(`tools/history_gate_main.cc`). For each `.cc` and `.h` file of `tools/` the
range changes (not `tools/agents/`) it takes the tests CI's coverage job would
run for it: the tests that depend on it, small and medium (`--config=presubmit`),
not tagged manual and not incompatible with a coverage build, guest (QEMU)
tests included. It runs `bazel coverage` of their union with the flags of
`.github/ci/coverage.sh`, then this check, BASE's version, over those files
alone: the same tests, tiers and check as CI's. A file none of whose tests CI
would run (no test, or only `HOST_ONLY_COMPATIBLE` ones) has no record there
either, and the gate leaves it to CI with a line saying why. Its refusal
refuses the range, with the check's own message; its "no verdict" is the
gate's. A range that changes no such file pays nothing.

## Exempt changed lines

One row per exemption: the file, a substring of the line's text (the line as
the change wrote it) and the reason. A changed line is listed when the file is
the changed file and the text occurs in the line; it then needs no hit, and no
branch of it needs one. Write a `|` in a cell as `\|`; the backticks around the
text are dropped. A changed non-test `.cc` file that no instrumented
binary links (a `main` that no test runs, under `tools/` or `bench/` as
under `dcfs/`) is listed by the text `(no coverage record)`. A changed file
with no record is also listed when rows match every one of its changed lines,
as a line row lists a changed line of a file that has a record; one changed
line no row matches leaves the file unlisted. A row without a
reason is an error, and so is a table that is missing. The rows of "Gaps that
cannot be covered" above are prose: when a change touches one of those lines,
add its row here.

| File | Text of the line | Reason |
|---|---|---|
| `dcfs/syscalls.cc` | `if (::uname(&names) == -1) return ErrnoToStatus(errno, "uname");` | uname(2) fails only with EFAULT for a bad pointer, and the buffer is a local struct |
| `dcfs/umount_helper.cc` | `while (true) {` | the false branch of an infinite loop does not exist (ReadFileAt reads until it returns); russ, 2026-12-12 |
| `dcfs/main.cc` | `ASSIGN_OR_RETURN(std::unique_ptr<SqliteFilesAt> sqlite_files,` | SqliteFilesAt::Install fails only when it is already installed or SQLite's unix VFS lacks or refuses the calls, none of which a start can meet; covered directly in sqlite_files_at_test; russ, 2026-12-12 |
| `dcfs/syscalls_process.cc` | `switch (action.kind) {` | the switch names every SpawnAction::Kind, so -Wswitch fails the build if a kind is added unhandled; its no-match edge is taken only by an enum value outside the kinds, which no SpawnAction factory makes |
| `dcfs/main.cc` | `RETURN_IF_ERROR(SqliteFilesAt::Reaches(db));` | SqliteFilesAt::Reaches fails only if the database is renamed between the readlink of its directory and SQLite's open; the mismatch is tested in sqlite_files_at_test; russ, 2026-12-12 |
| `dcfs/metadata_cache.cc` | `RETURN_IF_ERROR(stmt.Bind(first + kNumAttrColumns - 2,` | binding an integer to a parameter of a statement that was just prepared fails only on SQLITE_RANGE or SQLITE_NOMEM, neither of which a test can cause without fault injection |
| `dcfs/metadata_cache.cc` | `RETURN_IF_ERROR(stmt.Bind(first + kNumAttrColumns - 2, std::nullopt));` | binding NULL to a parameter of a statement that was just prepared fails only on SQLITE_RANGE or SQLITE_NOMEM, which no test can cause without fault injection |
| `tools/agents/foreman_backends.cc` | `SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0` | a comment, on which no build can record a hit; F1073 changes only this line of the file (its tests are host-only: F1418) |
| `tools/agents/foreman_children.cc` | `SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0` | a comment, on which no build can record a hit; F1073 changes only this line of the file (its tests are host-only: F1418) |
| `tools/agents/foreman_claim.cc` | `SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0` | a comment, on which no build can record a hit; F1073 changes only this line of the file (its tests are host-only: F1418) |
| `tools/agents/foreman_history.cc` | `(no coverage record)` | its tests run git, bash and python3 (foreman_history_test, host cc_tests with HOST_ONLY_COMPATIBLE), which the guest's busybox rootfs does not have, and the coverage build skips host-only tests; foreman_finish_test, foreman_prompt_test and foreman_opencode_test are guest tests and have records (F108 slice 1) |
| `tools/agents/foreman_journal.cc` | `SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0` | a comment, on which no build can record a hit; F1073 changes only this line of the file (its tests are host-only: F1418) |
| `tools/agents/foreman_launch.cc` | `(no coverage record)` | its tests run git, bash and python3 (foreman_launch_test, host cc_tests with HOST_ONLY_COMPATIBLE), which the guest's busybox rootfs does not have, and the coverage build skips host-only tests; foreman_finish_test, foreman_prompt_test and foreman_opencode_test are guest tests and have records (F108 slice 1) |
| `tools/agents/foreman_main.cc` | `(no coverage record)` | its tests run git, bash and python3 (foreman_launch_test, host cc_tests with HOST_ONLY_COMPATIBLE), which the guest's busybox rootfs does not have, and the coverage build skips host-only tests; foreman_finish_test, foreman_prompt_test and foreman_opencode_test are guest tests and have records (F108 slice 1) |
| `tools/agents/foreman_outbox.cc` | `SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0` | a comment, on which no build can record a hit; F1073 changes only this line of the file (its tests are host-only: F1418) |
| `tools/agents/foreman_owner.cc` | `(no coverage record)` | its tests run git, bash and python3 (foreman_owner_run_test, host cc_tests with HOST_ONLY_COMPATIBLE), which the guest's busybox rootfs does not have, and the coverage build skips host-only tests; foreman_finish_test, foreman_prompt_test and foreman_opencode_test are guest tests and have records (F108 slice 1) |
| `tools/agents/foreman_preflight.cc` | `SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0` | a comment, on which no build can record a hit; F1073 changes only this line of the file (its tests are host-only: F1418) |
| `tools/agents/foreman_wait.cc` | `(no coverage record)` | its test (foreman_wait_test) is a host cc_test with HOST_ONLY_COMPATIBLE, and the coverage build skips host-only tests; the drain it shares with the spool client is in inotify_drain.h, which the spool client tests cover in a guest |
| `tools/agents/foreman_wrapup.cc` | `(no coverage record)` | its tests run git, bash and python3 (foreman_owner_run_test, host cc_tests with HOST_ONLY_COMPATIBLE), which the guest's busybox rootfs does not have, and the coverage build skips host-only tests; foreman_finish_test, foreman_prompt_test and foreman_opencode_test are guest tests and have records (F108 slice 1) |
| `tools/banned_symbols_fixture.cc` | `SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0` | a comment, on which no build can record a hit; F1073 changes only this line of the file |
| `tools/dedup/testdata/ir_sim_fixture.cc` | `(no coverage record)` | the fixture is input of ir_sim_test, which compiles it to LLVM IR with the pinned clang and never links or runs it; no instrumented binary contains it (F427) |
| `tools/dedup/ir.bzl` | `(no coverage record)` | Starlark, run by Bazel's analysis and actions and not by an instrumented binary; ir_subset_test builds its aspect and rules over a subset of //dcfs and checks the report (F427) |
| `tools/format_bad_fixture.cc` | `SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0` | a comment, on which no build can record a hit; F1073 changes only this line of the file |
| `tools/gate_trace_validate_main.cc` | `(no coverage record)` | the main of gate_trace_validate_tool, run only by host-only tests (HOST_ONLY_COMPATIBLE, step 6.4a): the trace validation tests of formal/trace.bzl and gate_trace_validate_progress_test, which the coverage build skips; its logic is in gate_trace_validate, which has its own tests (F941) |
| `tools/gated_files_main.cc` | `SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0` | a comment, on which no build can record a hit; F1073 changes only this line of the file |
| `tools/history_gate.cc` | `(no coverage record)` | its only test is history_gate_test, a host cc_test with HOST_ONLY_COMPATIBLE, which runs the gate as a program in scratch git repositories (git is on the host only) and which the coverage build skips; no instrumented binary links the file |
| `tools/history_gate_main.cc` | `(no coverage record)` | the main of the history gate, run only by history_gate_test, a host cc_test with HOST_ONLY_COMPATIBLE that runs it in scratch git repositories (git is on the host only); the coverage build skips it |
| `tools/noisy_verdicts.cc` | `(no coverage record)` | testonly, linked by noisy_verdicts and noisy_verdicts_test, a host cc_test with HOST_ONLY_COMPATIBLE that runs the binary over scripts and logs in a scratch directory; the coverage build skips it |
| `tools/repro_date_fixture.cc` | `SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0` | a comment, on which no build can record a hit; F1073 changes only this line of the file |
| `tools/style_checks.bzl` | `(no coverage record)` | Starlark, run by Bazel's analysis; the change renames `_flags` to `compile_flags`, used by style_checks and by tools/dedup/ir.bzl (F427) |
| `tools/weakens_main.cc` | `ASSIGN_OR_RETURN(dcfs::FileDescriptor fd,` | open(2) of /proc/self/environ fails only without procfs, which the guest and the host have; the error branch of the macro has no input |
| `tools/weakens_main.cc` | `ASSIGN_OR_RETURN(std::string text, dcfs::ReadAll(fd));` | read(2) of /proc/self/environ fails only on an I/O error or fault injection; the error branch of the macro has no input |
| `tools/weakens_main.cc` | `if (!env_workspace.ok()) return NoVerdict(env_workspace.status());` | EnvValue fails only on the two exempt calls above; the branch has no input |
| `tools/weakens_main.cc` | `if (!path.ok()) return NoVerdict(path.status());` | EnvValue fails only on the two exempt calls above; the branch has no input |
| `dcfs/dir_cache_fs.cc` | `ASSIGN_OR_RETURN(caller.cap_fsetid_over_inode,` | the only error of FuseRequest::CallerCapFsetid is its RET_CHECK that the request is not yet replied, an invariant Setattr cannot break because it replies after; the seam would be a fake FuseRequest (it is a concrete class over fuse_req_t) (F846) |
| `dcfs/dir_cache_fs.cc` | `RETURN_IF_ERROR(SetCapFsetidOverInode(req, to_set, before.st, caller));` | the only error of FuseRequest::CallerCapFsetid is its RET_CHECK that the request is not yet replied, an invariant Setattr cannot break because it replies after; the seam would be a fake FuseRequest (it is a concrete class over fuse_req_t) (F846) |
| `dcfs/dir_cache_fs.cc` | `RETURN_IF_ERROR(SetCapFsetidOverInode(req, to_set, current.st, caller));` | the only error of FuseRequest::CallerCapFsetid is its RET_CHECK that the request is not yet replied, an invariant Setattr cannot break because it replies after; the seam would be a fake FuseRequest (it is a concrete class over fuse_req_t) (F846) |
| `dcfs/dir_cache_fs.cc` | `ASSIGN_OR_RETURN(caller.cap_fsetid_wrt_inode,` | the only error of FuseRequest::CallerCapFsetid is its RET_CHECK that the request is not yet replied, an invariant Setattr cannot break because it replies after; the seam would be a fake FuseRequest (it is a concrete class over fuse_req_t) (F846, F1048) |
| `dcfs/dir_cache_fs.cc` | `RETURN_IF_ERROR(SetCapFsetidForChown(req, to_set, before.st, caller));` | the only error of FuseRequest::CallerCapFsetid is its RET_CHECK that the request is not yet replied, an invariant Setattr cannot break because it replies after; the seam would be a fake FuseRequest (it is a concrete class over fuse_req_t) (F846, F1048) |
| `dcfs/dir_cache_fs.cc` | `RETURN_IF_ERROR(SetCapFsetidForChown(req, to_set, current.st, caller));` | the only error of FuseRequest::CallerCapFsetid is its RET_CHECK that the request is not yet replied, an invariant Setattr cannot break because it replies after; the seam would be a fake FuseRequest (it is a concrete class over fuse_req_t) (F846, F1048) |
| `dcfs/dir_cache_fs.cc` | `SetCapFsetidForAcl(req, opts_.proc_dir, name, before.attr.st, caller));` | the only error of FuseRequest::CallerCapFsetid is its RET_CHECK that the request is not yet replied, an invariant Setxattr cannot break because it replies after; the seam would be a fake FuseRequest (it is a concrete class over fuse_req_t) (F846) |
| `dcfs/dir_cache_fs.cc` | `SetCapFsetidForAcl(req, opts_.proc_dir, name, current.st, caller));` | the only error of FuseRequest::CallerCapFsetid is its RET_CHECK that the request is not yet replied, an invariant Setxattr cannot break because it replies after; the seam would be a fake FuseRequest (it is a concrete class over fuse_req_t) (F846) |
| `dcfs/proc_status.cc` | `ASSIGN_OR_RETURN(bool maps, IdMapMaps(map, id));` | the propagation of IdMapMaps's error, which needs a malformed /proc/<tid>/uid_map that the kernel never writes, at a hard-coded path; IdMapMaps's own malformed-line case is tested directly (proc_status_test); the seam would be an injectable proc root (F846) |
| `tools/agents/atomic_file.cc` | `RETURN_IF_ERROR(backing::Fsync(fd));` | fsync(2) of a regular file on a working filesystem fails only on an I/O error, which no test can cause without a fault-injecting filesystem; the neighbouring write and read errors are tested |
| `tools/agents/atomic_file.cc` | `while (true) {` | the loop leaves by its `break` at end of file; the compiler's branch for a false condition cannot be taken |
| `tools/agents/atomic_file.cc` | `ASSIGN_OR_RETURN(struct stat st, backing::Fstat(fd));` | fstat(2) on an open file descriptor cannot fail without fault injection; the non-regular files it classifies (FIFO, directory) are tested |
| `tools/agents/atomic_file.cc` | `ASSIGN_OR_RETURN(size_t n, backing::Read(fd, chunk.data(), want));` | read(2) on an open regular file descriptor fails only on an I/O error or fault injection; bounded reads, the byte past the bound and EOF are tested |
| `tools/agents/inotify_drain.h` | `ASSIGN_OR_RETURN(size_t read,` | read(2) of an inotify descriptor that poll(2) reported readable does not block; inotify(7) lists EINVAL for a buffer too small for one event, which kInotifyBuffer is not, so a failure has no input |
| `tools/agents/spool_protocol.cc` | `RETURN_IF_ERROR(google::protobuf::json::MessageToJsonString(answer, &json));` | the serialization of a SpoolAnswer cannot fail: its fields are strings, and an invalid UTF-8 byte is replaced by a space (AnswerJsonOfAnAnswerWithAnInvalidUtf8OutputTail); the error branch of the macro has no input |
| `tools/agents/spool_runner.cc` | `ASSIGN_OR_RETURN(std::string answer_json, AnswerJson(answer));` | the serialization of a SpoolAnswer cannot fail: its fields are strings, and an invalid UTF-8 byte is replaced by a space (AnswerJsonOfAnAnswerWithAnInvalidUtf8OutputTail); the error branch of the macro has no input |
| `tools/agents/spool_runner.cc` | `ASSIGN_OR_RETURN(n, backing::Getdents64(` | getdents64 on an open directory descriptor fails only on fault injection; reading entries until EOF is tested |
| `tools/agents/spool_client.cc` | `syscalls::inotify_init1(0)` | inotify_init1(2) fails only with ENOMEM, EMFILE or ENFILE (memory or descriptor exhaustion), none of which a test that opens one descriptor can cause; the watch and read failures the wait depends on are the tested ones |
| `tools/agents/spool_client.cc` | `syscalls::poll(watch.inotify, POLLIN, -1)` | poll(2) on the descriptor WatchAnswers opened fails with EBADF only if it were closed (it is not) or EINTR on a signal, and the wait runs no timers or signal handlers; the loop's real exit is the answer, which is tested |
| `tools/agents/spool_client.cc` | `DrainInotifyMasks(watch.inotify)` | read(2) of an inotify descriptor that poll(2) reported readable does not block; inotify(7) lists EINVAL for a buffer too small for one event, which kInotifyBuffer is not, so a failure here is not expected and ends the wait rather than spinning on a descriptor that stays readable |
| `tools/agents/spool_client.cc` | `while (true) {` | the loop leaves by its return once the answer is read (or an error returned); the compiler's branch for a false condition cannot be taken |
| `tools/agents/spool_runner.cc` | `ASSIGN_OR_RETURN(size_t n, backing::Read(inotify, events, sizeof(events)));` | read(2) of an inotify descriptor fails with EINVAL only for a buffer smaller than one event (this one holds sizeof(struct inotify_event) + NAME_MAX + 1, inotify(7)) and with EINTR only when a signal handler runs, and the runner installs none; the reads that return events are tested (TheWaitSleepsThroughATempFileAndWakesOnItsRename) |
| `tools/agents/spool_runner.cc` | `RETURN_IF_ERROR(locked);` | flock(2) of the descriptor just opened, with LOCK_EX \| LOCK_NB, fails other than with EWOULDBLOCK only with EBADF (it is open), EINVAL (the operation is valid), EINTR ("While waiting to acquire a lock", and LOCK_NB does not wait) or ENOLCK ("The kernel ran out of memory for allocating lock records"), none of which a test can cause without fault injection; the refusal for EWOULDBLOCK is tested (TheSpoolLockRefusesASecondRunner) |
| `tools/agents/testonly/py_fake.cc` | `(no coverage record)` | the launcher of the fake programs written in Python (python_script.py) is run only by Python tests (python_script_test and the tests that install a fake: py_tests with HOST_ONLY_COMPATIBLE, which need the host's Python), and the coverage build skips host-only tests; it is testonly, so no shipped binary links it |

## Known coverage artifacts

Numbers in the report that are not counts of what ran.

- **A branch count of 4294967295 (2^32-1)** (found in step 26.14c:
  `DropLookups`, `dcfs/dir_cache_fs.cc` branch 1.2, in one run of
  `bench_smoke_test_btrfs`). llvm-cov derives a branch's count as a
  difference of region counters (`true = condition evaluated - false`); when
  the function's counters disagree the difference is negative and the lcov
  prints it as 4294967295 (the JSON export clamps it to INT64_MAX). The branch
  then counts as taken although it never was. The counters disagree because a
  plain (non-atomic) counter increment loses an update when two processes or
  threads run the same function at once, and every dcfs daemon of one test
  writes the same profile file (`%m`: one file per binary, continuous mode),
  so the daemons share their counters: `dcfs_bench` mounts four at once.
  Measured in `notes/coverage-branch-underflow-2026-10-09.md`: 17, 6 and 2
  functions with a negative branch count in three two-vCPU runs, 1 and 1 on
  one vCPU, none in five runs with atomic increments.
  Fix: `coverage --copt=-fprofile-update=atomic` in `.bazelrc`.
  Guard: `tools/coverage_gate.sh` fails on any branch count of 2^31 or more,
  naming the file, line and branch (rerun the job; the report is not
  trustworthy until the artifact is gone). A count that is merely too low
  (a lost update that does not make a difference negative) cannot be seen
  this way; the atomic increments are what prevent it.
- **A branch count of 2^32 or more, or of 2^32-1 summed with real counts**
  (found in step 26.14f: `dcfs/main.cc` 674, 685, 686 and 690 and
  `dcfs/startup_channel.cc` 110 and 111 in CI run 37973594236, counts such as
  4294967562 and 8589934575). The same artifact as the one above, one per test
  that ran the wrapper: each test's lcov holds 2^32-1 or 2^32-n, and Bazel's
  combined report adds the tests' counts (2^32-21 + 21 + 266...). The cause is a
  function that returns in two processes: `ForkDaemon` forked, and the parent
  and the child both returned through it and through `MountHelperMain`. In
  continuous mode (`%c`, what the guests need so that a daemon killed while it
  exits still leaves a complete profile) the two processes share the profile's
  counters. A function entered once and left twice breaks the flow conservation
  llvm-cov assumes when it derives a region's count from the others (`false =
  condition - true`): a branch after the fork gets a negative count, a line
  `2^64-1`. Measured in `notes/coverage-fork-artifacts-2026-10-09.md`: 22 forks
  in `mount_dcfs_test` gave -21 to -27 on seven branches; the same test with
  `%m.profraw` (no continuous mode: the child works on a private copy of the
  counters) gave none; a 25-line program with this shape shows it with one fork.
  Not a lost update (atomic counters do not help), not the helper that execs
  mount(8) (it is not instrumented), not a truncated profile. Fix: no function
  returns in both processes. `dcfs/fork_split.h`'s `ForkSplit(child, parent)`
  runs the child's side in the child and returns its value there, and runs the
  parent's side, which exits, in the parent; `ForkDaemon` returns the daemon's
  reporter in the child only and the wrapper exits inside it. `ForkSplit` is not
  instrumented (it is the one function that returns twice). Guards:
  `scripts/cov-lcov.sh` fails a test whose lcov has a count of 2^31 or more and
  names the lines (so `bazel coverage` of the one test shows it, not only the
  combined report), and `//test/qemu:coverage_pipeline_test` runs a fixture that
  forks both ways (it must be refused when a function returns twice, and
  accepted, with every count 1, through `ForkSplit`). A new fork that returns in
  both processes needs the same shape. Not fixed: the fork of
  `bench/process.cc`, whose child never returns (it execs or exits) but whose
  `fork()` wrapper does: it cannot go negative, and its parent-leg branch
  (`child == 0` false) reads 0 although it ran (an undercount of two branches).
- **Line and branch status that depends on scheduling** (FORGET vs
  BATCH_FORGET, the session loop's read-ahead and `-EINTR` paths, the daemon's
  shutdown path): not artifacts of the tooling but of the tests, listed in
  `notes/coverage-determinism-2026-10-08.md` (steps 26.14b and later).

Debugging knobs of the harness (`test/qemu/scripts/run-qemu.sh`, for use
with `bazel coverage --test_env=...`): `DCFS_KEEP_PROFRAW=1` keeps each test's
raw and merged profiles as undeclared outputs (`test.outputs/profraw/`, for
`llvm-profdata show --counts` and `llvm-cov export`); `DCFS_FORCE_CPUS=<n>`
overrides the guest's vCPU count.
