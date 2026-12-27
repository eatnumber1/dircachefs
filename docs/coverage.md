# Coverage

[Never lower coverage](/docs/rules/style/never-lower-coverage.md) says new
code arrives covered, error paths included, and the gaps that cannot be
covered are listed here with a reason. `test/qemu/README.md` ("Coverage")
describes how the guests' profiles become the report, and
`dcfs/coverage_baseline.txt` holds the gated numbers. The gaps that cannot be
covered are listed below, each with its reason.

## Gaps that cannot be covered

Lines that no test reaches, and why none can (step 15.6b; measured as the
union of `//test/qemu:mount_dcfs_test` (now its `_uml`
target) and the two unit tests of the helper
under `bazel coverage`).

- **`dcfs/umount_helper.cc`, `LockOldFile`'s blocking `flock(2)` failing
  with `EINTR`** (a shutdown signal while the daemon waits for an earlier
  daemon of its device number): it needs a signal to land while the process is
  blocked in `flock(2)`. A test can know the process has not yet reached the
  call, or that it has returned, but there is no event for "blocked in it":
  the only way to land the signal there is a delay, and the project does not
  wait on timers (`docs/style.md`, "No timers"). (The umount helper's own
  wait has no `EINTR` loop: it installs no handler, so the kernel restarts
  the call.)
- **`LockOldFile`, a `flock` failure other than `EWOULDBLOCK`** (a lock the
  kernel refuses): it needs `ENOLCK` or `EBADF` from a valid descriptor. It has
  no syscall fault fake in the tests (`--wrap` fakes exist for the backing
  syscalls, not for `flock` of the helper's own files). It returns the error
  with the path in it; nothing else runs after it.
- **`RunUmount`, a `waitpid` failure**: the child is ours and is never
  reaped by anything else, so `ECHILD` cannot happen, and the helper installs
  no handler, so there is no `EINTR`; a failure would be an invalid argument
  of our own call.
- **A fork whose child never returns**: `RunUmount` forks `umount` and its
  child execs or exits, so the profile artifact of the "returns twice" entry
  below cannot occur; the parent-leg branch of `child == 0` may read 0
  although it ran.

## The analysis of the tree

`bazel coverage` first analyses every target it is given, and a tree that does
not analyse under coverage fails CI's coverage job before any test runs (on
2026-12-19 a label put twice into the data of every guest test under
`coverage_build` did: "Label //test/qemu:host_tools is found more than once in
'targets' list"). Diff coverage builds only the tests of the changed `tools/`
files, so it cannot see that. The history gate therefore runs, on every
range, at TIP, right before diff coverage and the tests (coverage has a Bazel
server of its own, so the tests keep their analysis), `bazel coverage --nobuild`
with the flags of CI's coverage job and `--test_size_filters=small,medium` over
the tests AFTER runs (`//...`): nothing is built or run, the tree is only
analysed. No list of the files that can change the analysis is complete (a
repository patch, a lock file, a build file named in `MODULE.bazel`), so there
is none. Bazel exits 1 after an analysis that succeeded, since nothing is left
to run; the gate reads that exit with its one `Couldn't start the build` line
as a pass. An analysis that fails refuses the range, naming the invocation's
link, the first three errors with the line after each, and the command that
reproduces it,
`bazel coverage --test_size_filters=small,medium --nobuild //...`; a run that
gives no verdict (Bazel's exit 2, or 34 for the remote service) is the gate's
no verdict. CI's modes and `--local` run it as they run diff coverage. What
analysis cannot see stays for CI: a data file missing at run time under
coverage.

## The coverage set

The history gate's test run is the plain build's, and diff coverage runs only
the tests of the changed lines, so a range that changes the options of the
coverage build could break a test that only CI's coverage job runs (on
2026-12-25 three did, F4090). For such a range the gate runs that job's tests,
`bazel coverage --test_size_filters=small,medium --build_tests_only -- //...`,
after the analysis. The options are the lines of `.bazelrc` for the command
`coverage` and for every configuration they name with `--config=`, at any depth
(`CoverageOptions` in `tools/history_gate.h`); comments do not count. A test
that fails and a target that does not build refuse the range. It took 348 s for
2481 tests, 462 of them run (2026-12-25), and 2 of 346 landings would have run
it. CI's modes leave it to the coverage job. An option of every build changes
the coverage build too, and the gate judges it by the plain build alone; the
total against the baseline stays CI's.

## Diff coverage

The coverage gate compares only the total with the baseline, so a new
uncovered branch can pass while the total stays above it. The diff-coverage
check (`bazel run //tools/diff_coverage:check`, step 25.39a) holds the rule
that new code arrives covered
([never lower coverage](/docs/rules/style/never-lower-coverage.md)), line by
line: every added or touched line and every branch of one has a hit in the
combined lcov report, or is listed below with its reason. It fails naming each
line (`dcfs/a.cc:12: branch 0.1 was never taken: <text>`) and each changed
non-test `.cc` or `.c` (under `dcfs/`, `bench/` or `tools/`) that no
instrumented binary links.

It checks `.cc`, `.h` and `.c` files under `dcfs/`, `bench/` and `tools/`.
The `.c` files are the guest helpers (`tools/base/testutil.c`, `tools/base/waitexit.c`,
`tools/base/fhtest.c`): built by the same clang with the coverage flags, they write
profiles in the guest as dcfs does, and a changed one with no record is named
like a `.cc`. Not judged: `tools/kernel_bugs/*/*.c` (`casefold_helper.c`,
`handle_helper.c`), the reproducers of kernel bugs, which run by hand against
a kernel or in manual guest tests that expect the kernel to fail, and are in
no coverage object, so the report has no record of them (F4022). A line
with no DA record in the report (a comment, a declaration) is not executable
and is not checked. The report is the one
`bazel coverage --test_size_filters=small,medium` writes, so a line that only a
large test reaches counts as uncovered: list it below, or cover it in a small
or medium test. The commands, inputs and cost are in `docs/testing.md`
("Coverage") and `docs/plan/process.md` (4a).

To see the untaken branches of one change in a minute or two, before the gate
does: commit it, measure the tests that cover it, and judge its files alone.

```bash
python3 -I tools/agents/bazel_gate.py bazel coverage --config=remote \
    --test_size_filters=small,medium --combined_report=lcov \
    //dcfs:backing_test
python3 -I tools/agents/bazel_gate.py bazel run --config=remote \
    //tools/diff_coverage:check -- --base=main --head=HEAD \
    --workspace="$PWD" --prefix=dcfs/backing --lcov=REPORT
```

`REPORT` is `execroot/_main/bazel-out/_coverage/_coverage_report.dat` in the
lane's coverage output base, which is the lane's output base with `-coverage`
after its name. The report under the lane's own `bazel-out` is an old one: look
at its date.

The history gate runs this check early, so that an untaken branch is refused
before it reaches main (`tools/history_gate_main.cc`). For the `.cc` and `.h`
files of `dcfs/` it measures in two rounds. Nearly every guest test runs the
daemon, so about a thousand tests depend on each of these files; the first round
is dcfs's own (`//dcfs:` and `//dcfs/...`) with the tests that the range
itself brings (the tests among the others that depend on a file the range adds
or changes outside `dcfs/` and `tools/`, a `.cc`, `.c` or `.sh` file, found by
one Bazel query, at most 40: a change to `guest/init` brings hundreds, which
are the first batches of the second round), and only if they leave a changed
line of `dcfs/` uncovered does the second run the others that CI's coverage job
would, without the ones the first measured. The log says how many of the
range's own guests are in the first round.

The second round measures only the tests that depend on a file of `dcfs/` with
an open line (one more query): no other test's program holds that line. A record
can show a line of a header that none before it had; if that opens one more
file, its tests are measured then. On 2026-12-26 a gate waited 224 s for
`kernel_facts_nfs_test`, which does not run the daemon, with a line of
`dcfs/main.cc` open.

It runs in batches, the first of 40 guests and each next twice as
large (488 guests are four), in one fixed order: the tests whose own sources the
range changes or adds, then the rest, each group by the measured seconds of
`test/qemu/guest_limits.bzl`, quick first, so the slowest come last; a test with
no row there is unmeasured (the class eternal) and comes after the measured ones
of its group, ties by label. What each batch covers is added to the first
round's report and to the batches before it, and the check judges the whole
after each batch: the round ends once no changed line or branch of `dcfs/` is
open (these guests cover no line of a tool, so for an open one there the range
is refused at once), and the batches left are not run (the log says how many
guests). A report still refused for a line of `dcfs/` after the last batch has
seen every guest that can cover it, so the coverage verdict is what running them
all would give: a line that only an end-to-end test takes is covered, as in CI.
A guest that fails only in the coverage build and is not run here does not
refuse the range: the gate's plain run of the same guests and CI's nightly
coverage job judge it. The order and the size of a batch decide cost, never the
verdict, and every run chooses the same. What the first round covers CI covers:
of 24,696 lines and branches on 2026-12-23 there was no exception, and 5 of the
last 20 landings that changed `dcfs/` had a line for the second round.

The gate can count more than CI does: its tests run as root on the executors,
and CI's host tests don't, so a path that only root takes in a host test passes
here and is red there (`tools/stage.cc`, 2026-12-24). A guest runs as root in
both.

For each `.cc` and `.h` file of `tools/` the range changes (not
`tools/agents/`), and each `.cc` and `.h` file of `bench/`, it takes the tests
CI's coverage job would run for it: the tests that depend on it, small and
medium, not tagged manual and not incompatible with a coverage build, guest
(QEMU) tests included. For a file of `bench/` those are the host tests and the
guest tests named `bench_*` only: `dcfs_bench` is carried in the initramfs of
every guest test, which makes about 760 of them depend on it, and the others run
at most its helper subcommands (`mktree`, `dm-delay`), which the host tests and
`bench_test.cc` cover (F4042). A line of a helper that is refused here needs a
host test. However many files the range changes, Bazel is asked once for these
tests, once for those the run holds and once for the files that those depend on;
a query and a listing for each file took 16 minutes for 137 files on 2026-12-26.
The gate runs `bazel coverage` of their union with the flags of CI's coverage
job, then this check, BASE's version, over those files alone: the same tests,
tiers and check as CI's. A file none of whose tests CI would run (no test, or
only `HOST_ONLY_COMPATIBLE` ones) has no record there either, and the gate
leaves it to CI with a line saying why. Its refusal refuses the range, with the
check's own message; its "no verdict" is the gate's. A range that changes no
such file pays nothing.

To know what this stage says of a range before taking a slot, run the gate with
`--record-in ~/Sources/dircachefs --before-tests MAIN HEAD`
(`tools/agents/README.md`, "The gate's cheap groups as a tool"): the same code
runs it, as part of group 2 (the run set, the analyzer's dependents, the tree
checks, the build of the tree, its analysis and this stage, in the order that
brings the verdicts soonest), after group 1 (the range checks) passed; no
formal models and no AFTER. It records nothing (F4051, F4055). It is a tool,
not a step of a landing.

A change that only drops the qualifier of a namespace the range retires
(`testonly::F(x)` to `F(x)`, and `dcfs::testonly::F` to `dcfs::F` or `F`,
when no file of the head declares the namespace `testonly`, nested or inline
declarations included), reflows the same tokens across lines, or edits a
comment has no changed line to judge. `//tools:unchanged_lines`
(`tools/unchanged_lines.h`) lists them for `git diff -U0 BASE HEAD`, the
diff CI makes: per hunk, the added lines read as the removed ones once `Q::`
or `dcfs::Q::` is deleted for each retired Q, either all of them (the same
tokens, reflowed) or, when the hunk adds as many lines as it removes, line by
line in place (a line that moves past another is a change). White space and
`//` comments are no tokens, except in a file that holds a raw string, where
`//` may be text. An `#include` of a header and the three lines of a header
guard hold no code, so no coverage run counts them, and they are left out too
(in a file with a raw string, those above the first one): a header that moves
changes one such line in every file that includes it. The history gate asks
that tool before it queries any tests: a file with no changed line left (a file
that only loses lines, or that only moved, too) is skipped, with its tests; a
file with no hunk that did not move (a mode change) is judged as it always was.
`//tools/diff_coverage:check` asks the same tool and leaves those
lines out of the changed lines, in CI as in the gate. A reflow that also
changes a token, a qualifier of a namespace the head still declares, and a
qualifier that is a member of another namespace (`absl::testonly::F`) stay
judged.

## Exempt changed lines

One row per exemption: the file, a substring of the line's text (the line as
the change wrote it) and the reason. A changed line is listed when the file is
the changed file and the text occurs in the line; it then needs no hit, and no
branch of it needs one. Write a `|` in a cell as `\|`; the backticks around the
text are dropped. A changed non-test `.cc` or `.c` file that no instrumented
binary links (a `main` that no test runs, under `tools/` or `bench/` as
under `dcfs/`) is listed by the text `(no coverage record)`. A changed file
with no record is also listed when rows match every one of its changed lines,
as a line row lists a changed line of a file that has a record; one changed
line no row matches leaves the file unlisted. A changed `.cc` under
`bedrock/proof/proof_only/`, `tools/parser_proof/proof_only/` or
`tools/sqlite_proof/proof_only/` (the harnesses and stubs that only crux-llvm
runs on bitcode) with no record needs no row: it is listed by its directory, and
one that has a record is judged by it. A row without a reason is an error, and
so is a table that is missing. The rows of "Gaps that cannot be covered" above
are prose: when a change touches one of those lines, add its row here.

| File | Text of the line | Reason |
|---|---|---|
| `tools/release/bundle_main.cc` | `(no coverage record)` | the program the `bundle` rule runs on the executor to write the release directory; no test runs it, and no instrumented binary links it. What it does is in `tools/release/notices.cc`, which notices_test covers, and `bundle_test` checks the files it wrote, byte for byte against their sources |
| `bedrock/subprocess.cc` | `BackingRead(forwarding.signals, &info, sizeof(info));` | Forward reads only after poll found the signalfd readable, and it is the one reader; signalfd(2) gives whole signalfd_siginfo records, so a failed or short read does not happen (F1615) |
| `bedrock/subprocess.cc` | `absl::Status ForwardUntilExit(const Forwarding &forwarding) {` | the never-taken branch is the false side of its `while (true)`, which `true` has not; the loop is left only by its returns (F1615) |
| `dcfs/disk_counters.cc` | `while (true) {` | NamesIn's loop, whose false side `true` has not; it is left only by its returns |
| `dcfs/disk_counters.cc` | `RETURN_IF_ERROR(length.status());` | getdents64(2) of a directory just opened: sysfs, which answers it from memory, gives no error, and the test's directories of files neither |
| `dcfs/disk_counters.cc` | `ASSIGN_OR_RETURN(FileDescriptor whole,` | every directory has a `..` |
| `dcfs/main.cc` | `ASSIGN_OR_RETURN(struct stat source_root, BackingFstat(source_fd));` | ProbeRoot read the same descriptor's attributes just before |
| `tools/history_gate_main.cc` | `while (true) {` | NamesIn's loop, whose false side `true` has not; it is left only by its return at the end of the directory |
| `tools/history_gate_main.cc` | `ASSIGN_OR_RETURN(pid_t pid, syscalls::fork());` | fork(2) fails only for RLIMIT_NPROC or kernel memory; no test lowers either |
| `tools/history_gate_main.cc` | `ASSIGN_OR_RETURN(dcfs::FileDescriptor ended, syscalls::pidfd_open(pid));` | pidfd_open(2) of a child that has not been waited for fails only for a full descriptor table or kernel memory |
| `tools/history_gate_main.cc` | `if (!child.ok()) return Die(child.status().ToString());` | the failure of one of the two calls above |
| `tools/history_gate_main.cc` | `bool judged = syscalls::getppid() == gate && CoverageStages();` | the false side of its first term is a gate that is killed between its fork and the prctl(2) of the child just before this line |
| `tools/history_gate_main.cc` | `ASSIGN_OR_RETURN(auto count, Records(dir, buffer));` | the error side of a getdents64 on a directory just opened and being read by the one reader; the open is covered by the unreadable-directory case, and a read that fails after it does not happen on a local directory |
| `tools/directories.cc` | `ASSIGN_OR_RETURN(count,` | the error side of a getdents64 on a directory just opened and being read by the one reader; the open is covered |
| `tools/parser_proof/table_header_gen.cc` | `(no coverage record)` | the program the `row_shapes` and `reply_rules` genrules run to write row_shapes.h and reply_rules.h from the table; it is a few lines over row_shapes_text.cc and reply_rules_text.cc, which their own tests cover, and every proof builds with its output |
| `bedrock/proof/guid_list_main.cc` | `(no coverage record)` | the program that crux_module (`bedrock/proof/crux.bzl`) runs in the builds of the proofs, which the sanitizer and coverage builds skip; it is a few lines over guid_list.cc, which guid_list_test covers, and crux-llvm refuses every module that it did not change |
| `bedrock/tsan_fork.cc` | `(no coverage record)` | empty in every build but the ThreadSanitizer one, which has no coverage; there tsan_runtime_test, and each guest test that forks, run it |
| `bedrock/proof/verdict_main.cc` | `(no coverage record)` | the main of the proof and canary tests, which the sanitizer and coverage builds skip; verdict.cc, which it calls, is covered by verdict_unit_test |
| `tools/parser_proof/real_thread_native.cc` | `sets.ok() ? sets->effective.ToKernel() : 0` | capget(2) of the thread itself, with a version the kernel knows, does not fail; the EXPECT_THAT above fails the test if it does |
| `tools/parser_proof/real_thread_native.cc` | `sets.ok() ? sets->permitted.ToKernel() : 0` | capget(2) of the thread itself, with a version the kernel knows, does not fail; the EXPECT_THAT above fails the test if it does |
| `tools/parser_proof/real_thread_native.cc` | `int FirstRefusal() { return 0; }` | a PROVED_TEST asks for it only once a call was refused, and the kernel refuses root none (as_caller_test); the proof has a function of its own (proof_only/credential_stubs.cc) |
| `tools/kernel_proof/credential_calls.cc` | `(no coverage record)` | the stand-ins of the kernel's calls: crux-llvm alone runs them, on bitcode, and proves them against the kernel's code (tools/kernel_proof/README.md) |
| `tools/kernel_proof/kernel_glue.c` | `(no coverage record)` | compiled as a file of the kernel, for the bitcode of that proof alone |
| `tools/kernel_proof/harness_credential_calls.cc` | `(no coverage record)` | the harness of that proof, which crux-llvm alone runs |
| `tools/kernel_proof/name_calls.cc` | `if (refusal != 0) return refusal;` | a kernel without memory: no guest test can ask for one, so kernel_facts_name_calls_test passes no refusal; the proof of the stand-ins takes this branch (its plant `a_refused_link_counted`) |
| `tools/kernel_proof/name_calls.cc` | `if (whiteout && !tree.makes_whiteouts) return -EINVAL;` | a file system without whiteouts, which ext4, xfs and btrfs are not; the proof takes this branch on ramfs (its plant `a_whiteout_on_ramfs`) |
| `tools/kernel_proof/name_calls.cc` | `if ((flags & O_DIRECT) != 0 && !tree.opens_direct) return -EINVAL;` | a file system without O_DIRECT, which ext4, xfs and btrfs are not; the proof takes this branch on ramfs (its plant `a_direct_open_on_ramfs`) |
| `tools/kernel_proof/name_glue.c` | `(no coverage record)` | compiled as a file of the kernel, for the bitcode of that proof alone |
| `tools/kernel_proof/harness_name_calls.cc` | `(no coverage record)` | the harness of that proof, which crux-llvm alone runs |
| `tools/fuse_extract/extract_main.cc` | `(no coverage record)` | the program the rows genrules run on the executor over a kernel's prepared tree; it links Clang, so no instrumented binary links it. table_check_test compares what it prints, byte for byte |
| `tools/fuse_extract/table_regen.cc` | `(no coverage record)` | the one-command regeneration of the checked-in table (`bazel run`): no test runs it; table_check_test fails with its command when a file is stale, and compares the result |
| `tools/licence_use/fixtures/approved_use.cc` | `(no coverage record)` | a source that //tools/licence_use:tree_test has read by the check, as text: no test binary links it, and nothing runs it |
| `tools/licence_use/fixtures/refused_use.cc` | `(no coverage record)` | as approved_use.cc: the use that the check refuses |
| `tools/stage.cc` | `BackingOpenat(cwd, map, O_WRONLY));` | the helper opens the uid_map of a process it has just seen unshare, as root with the privilege over it; a refusal is the trial's, which says so and makes the launcher stage on the disk (the stage_main_test case for no /dev/shm covers that path of the trial) |
| `tools/stage.cc` | `BackingWrite(fd, kIdentityMap.data(),` | write(2) of a short line to a map file that the kernel takes whole or refuses with an error |
| `tools/stage.cc` | `if (wrote != kIdentityMap.size()) return InternalErrorBuilder() << "short";` | a short write of that line does not happen (see above) |
| `tools/stage.cc` | `syscalls::eventfd(0));` | eventfd(2) fails only for a full descriptor table or kernel memory, at the launcher's start, where it holds a few descriptors; no test lowers RLIMIT_NOFILE to that (stage_main_test's few-descriptors case runs the launcher with 3 to 7, which refuses before this) |
| `tools/stage.cc` | `syscalls::fork());` | fork(2) fails only for RLIMIT_NPROC or kernel memory; no test lowers either |
| `tools/stage.cc` | `syscalls::socketpair(AF_UNIX, SOCK_STREAM, 0));` | socketpair(2) fails only for a full descriptor table or kernel memory |
| `tools/stage.cc` | `absl::Status written = ready.ok() ? WriteIdentityMaps(target) : ready;` | poll(2) of one eventfd, with no time limit, fails only with EINTR, which a launcher that blocks its signals does not get, or memory |
| `tools/stage.cc` | `syscalls::_exit(written.ok() ? 0 : 2);` | the helper's exit; the 2 is the refused map (see the open above) |
| `tools/stage.cc` | `RETURN_IF_ERROR(syscalls::waitpid(` | waitpid(2) of a child of this process that has not been waited for fails only with EINTR, which a launcher that blocks its signals does not get |
| `tools/stage.cc` | `RETURN_IF_ERROR(OfStep(` | unshare(2) and the make-private mount fail where the trial child, which does the same first, has failed already, and the launcher then stages on the disk; the trial of a host with no namespaces is the executors' own, and stage_main_test covers the trial's failing path with no /dev/shm |
| `tools/stage.cc` | `bool mapped = WIFEXITED(wait_status)` | the helper ends 0 when the maps were written, and is not killed by a signal (see the open above) |
| `tools/stage.cc` | `if (!mapped) return` | the helper ends 0 when the maps were written (see the open above) |
| `tools/stage.cc` | `RETURN_IF_ERROR(UnshareWithMaps());` | the launcher itself does what its trial child has just done, and a failure of the same step is the trial's, which stage_main_test covers with no /dev/shm |
| `tools/stage.cc` | `return WithCleanup(failure, operations.LeaveNamespace(made));` | the cleanup of a step that failed after the root was made; the steps are the mounts below, which the trial has just done in a child |
| `tools/stage.cc` | `a step below failed: the namespace is left` | the end of that cleanup's lambda (see above) |
| `tools/stage.cc` | `if (!mounted.ok()) return` | mount(2) of a tmpfs on a directory just made in /dev/shm fails where the trial's own mount has failed, and the launcher stages on the disk |
| `tools/stage.cc` | `return undone(OfStep("mount a tmpfs", mounted));` | the same |
| `tools/stage.cc` | `if (!dirs.ok()) return` | mkdir in the tmpfs just mounted; its failure is a full memory |
| `tools/stage.cc` | `return undone(OfStep("make the store's directory", dirs));` | the same |
| `tools/stage.cc` | `if (!opened.ok()) return undone(` | open(2) of the execroot, a directory the runfiles are below and that the launcher has just stat'ed |
| `tools/stage.cc` | `if (!vfs.ok()) return undone(` | fstatvfs(2) of that directory, which does not fail |
| `tools/stage.cc` | `if (!bound.ok()) return` | the bind of a directory that exists; where the trial's own bind has failed the launcher stages on the disk |
| `tools/stage.cc` | `return undone(OfStep("bind the execroot", bound));` | the same |
| `tools/stage.cc` | `if (!read_only.ok()) return undone(` | the remount that keeps the flags of the bound mount, which the kernel allows when they are kept; where the trial's own has failed the launcher stages on the disk |
| `tools/stage.cc` | `if (WIFEXITED(wait_status) && WEXITSTATUS(wait_status) == 0) {` | a trial child that dies of a signal and writes nothing |
| `tools/stage.cc` | `ASSIGN_OR_RETURN(std::string text, ReadAll(sockets.first));` | reading the end of a socket whose other end is closed; it fails only for memory |
| `tools/stage.cc` | `if (text.empty()) text =` | the trial that dies of a signal and writes nothing (see above) |
| `tools/stage.cc` | `if (now.has_value() && pressure_.has_value()) {` | the false side of its second term is a file that could not be read at the start and can later; the file is a container fact, and a fake that changes it between two looks is a test of nothing the launcher decides |
| `tools/ci_signal_child.cc` | `(no coverage record)` | the testonly program ci_test_driver_main_test runs in place of the Bazel gate, as a child of the driver; the coverage report has no record of it, and its three signal cases fail unless it reports the signal it got (F1615) |
| `tools/ci_system_host.cc` | `RETURN_IF_ERROR(syscalls::pthread_sigmask(SIG_BLOCK, forwarded));` | pthread_sigmask(3) fails only with EINVAL for an invalid `how`, and SIG_BLOCK is valid (F1615) |
| `tools/ci_system_host.cc` | `ASSIGN_OR_RETURN(FileDescriptor signals, syscalls::signalfd(forwarded));` | signalfd(2) fails for a full descriptor table or kernel memory, at the driver's start, where it holds three descriptors; no test lowers RLIMIT_NOFILE of the driver. ci_test_driver_main reports it as it reports a workspace it cannot enter, which AWorkspaceThatCannotBeEnteredExitsOneNamingIt tests (F1615) |
| `dcfs/dir_cache_fs.cc` | `ASSIGN_OR_RETURN(CachedAttr parent_row, RequireAttr(stub.parent));` | a placeholder's `subvolumes` row cascades from its parent's `inodes` row (dcfs/schema.sql, `ON DELETE CASCADE`), and StubEntry has just read it in the same request, so the parent's row exists; only a failed database read remains, which no fault fake of dir_cache_fs_test injects between two reads of one request. The refresh's failure after it is tested (`DirCacheFSTest.APlaceholderWhoseParentCannotBeReadFails`) |
| `dcfs/main.cc` | `if (timer.ok()) {` | timerfd_create(2) fails only for a full descriptor table or kernel memory, at the daemon's start; the wrapper's own failure is tested (`SyscallsTimerfdTest.AFailedCallSaysSo`), and a daemon with no timer does what each test of one with a period of zero shows (F3061) |
| `dcfs/sync_point.cc` | `switch (part_) {` | the switch names every SyncPoint::Part, so -Wswitch fails the build if one is added unhandled; its no-match edge is taken only by a value outside them (F3061) |
| `dcfs/disk_counters.h` | `const DiskIos &) = default;` | as `const HandleIdentity &) = default;` below: DiskIosTest.OtherCountsAreNotEqual compares an unequal pair, and the record of CI's run of 2026-12-27 counts nothing for it |
| `dcfs/spinup_estimate.h` | `const Disks &) = default;` | as `const HandleIdentity &) = default;` below: SpinupEstimateTest.OtherCountsAreNotEqual compares an unequal pair, and the record of CI's run of 2026-12-27 counts nothing for it |
| `dcfs/handle_identity.h` | `const HandleIdentity &) = default;` | the compiler counts the calls of a defaulted comparison but never its unequal side: the three unequal pairs of HandleIdentityValueTest.EachPartTellsTwoObjectsApart add calls to the record and nothing to that branch (measured with and without them, 2026-12-26) |
| `dcfs/handle_identity.cc` | `switch (format) {` | the same of HandleFormat in MakeHandle |
| `dcfs/backing.cc` | `ASSIGN_OR_RETURN(const FileDescriptor *source, ctx.mounts.Get());` | MountFds::Get fails only before the start has set the source; no request comes before that |
| `dcfs/backing.cc` | `ASSIGN_OR_RETURN(const FileDescriptor *asked, ToAskXfs(ctx, proc));` | IsWholeFilesystem asks after FindByNumber did, which keeps the descriptor (MountFds::SetUnmapped); FindByNumber's own failure is tested (ObjectByNumberOnXfsTest.WhenXfsCannotBeAskedItIsAnotherError) |
| `dcfs/backing.cc` | `ASSIGN_OR_RETURN(uint64_t of_filesystem, XfsRootInode(*asked));` | the ioctl(2) fails only on a descriptor or a filesystem that XfsGeneration, on the same descriptor just before, would have failed on, which is tested |
| `dcfs/backing.cc` | `ASSIGN_OR_RETURN(bool whole,` | the failure of one of the two calls above |
| `dcfs/backing.cc` | `RET_CHECK(ctx.filesystem.handle_format.has_value());` | the one caller, DirCacheFS::RecordObjectOfHandle, asks first (HandleOfNoRowTest.WhereNodeidsCountUpNoInodeIsAskedFor) |
| `dcfs/backing.cc` | `RET_CHECK_EQ(found.stx.stx_ino, wanted.ino);` | the kernel opens a handle only as the inode that its number names (kernel_facts_handle_bytes_test); a filesystem that broke this would otherwise give one object the nodeid of another |
| `dcfs/migrate.cc` | `if (!reset.ok()) return reset;` | sqlite3_reset(3) repeats the error of the statement's last step, and that step gave the row or the end |
| `dcfs/migrate.cc` | `RET_CHECK_EQ(sqlite3_create_function_v2(` | it fails only out of memory, or for a name or a count of arguments out of range, and both are constants |
| `dcfs/migrate.cc` | `switch (format) {` | the switch names every HandleFormat, so -Wswitch fails the build if one is added unhandled; its no-match edge is taken only by a value outside them |
| `dcfs/migrate.cc` | `RET_CHECK_EQ(still_on, 0);` | SQLite leaves foreign keys on only inside a transaction, and the conversion begins its own after this |
| `dcfs/migrate.cc` | `if (status.ok()) RET_CHECK_EQ(*on, 1);` | as the row above: the transaction has ended by then |
| `dcfs/migrate.cc` | `while (true) {` | Renumber's loop, whose false side `true` has not; it is left only by its returns |
| `dcfs/migrate.cc` | `RET_CHECK_EQ(db.Changes(), 1) << "the cache_state row is missing";` | SetUnnamedRows: every start reads that row before it serves, and nothing deletes it |
| `dcfs/mounts_below.h` | `const MountedDevice &) = default;` | the compiler counts the calls of a defaulted comparison but never its unequal side, as of handle_identity.h's |
| `dcfs/unmapped_mount.cc` | `ASSIGN_OR_RETURN(FileDescriptor context, syscalls::fsopen(mounted.fstype, 0));` | fsopen(2) of the type of a filesystem that is mounted fails only for a full descriptor table or kernel memory |
| `dcfs/metadata_cache.cc` | `switch (kind) {` | the same of DirtyKind in StretchSql (F3061) |
| `dcfs/fsck_source.cc` | `switch (repair.kind) {` | the same of Repair::Kind in Forget (F3220) |
| `dcfs/fsck_source.cc` | `ASSIGN_OR_RETURN(ProcDir proc, ProcDir::Open());` | the check has read the boot's id from the same /proc just before (HeldMountsOfThisBoot), so this fails only for a full descriptor table, kernel memory or a /proc of another pid namespace, which proc_dir_test covers; the error is returned as it is (F3220) |
| `dcfs/fsck_source.cc` | `bool is_known = id_map != kIdMapNotShown \|\| next.keeps_carried_rows;` | a kernel that does not show how a mount maps ids is older than 6.15; source_id_map_test_6_12 runs both sides on one (TheCheckLeavesOutWhatTheNextStartForgets), and the coverage run has no guest of an older kernel (F3220) |
| `dcfs/fsck_source.cc` | `next.forgets_owners = last != IdMapRecord(id_map, shown) \|\| !is_known;` | the same |
| `dcfs/dir_cache_fs.cc` | `ASSIGN_OR_RETURN(entry.attr, StatOf(found.attr));` | StatOf fails only for a reply with no times (its RET_CHECK) or a time TimespecFromTime refuses; FindSubvolume's attributes come from a statx through WithStatx, which keeps times FromTimespec accepted or carries the raw ones, which StatOf copies unchecked |
| `dcfs/dir_cache_fs.cc` | `EntryFor(up, InterruptionPoint("a lookup of \"..\"'s refresh")));` | after SubvolumeParent, `up` is the root or the row it just recorded; EntryFor then fails only if the request is interrupted before a refresh, or the refresh fails, and this path runs only over a real btrfs subvolume, which dir_cache_fs_test (ext4, fake subvolumes) has not; subvolume_test reaches the success (HandleSurvivesRestartAndWipe) |
| `dcfs/dir_cache_fs.cc` | `if (!dropped.ok()) {` in `SweepPins` | the only error of `GetSubvolumeRowsDropped` is a failed database read of one prepared point read of `cache_state`'s one row, which no fault fake of dir_cache_fs_test injects; the branch keeps every pin and logs at WARNING, as the PinGone failure after it, which `SweepTest.ASweepKeepsAPinItCannotCheck` tests |
| `dcfs/dir_cache_fs.cc` | `if (stepped.ok()) return *std::move(stepped);` | StepLifetime's false branch: the reason of the two lines behind it, which are the next two rows; it goes with them |
| `dcfs/dir_cache_fs.cc` | `LOG(ERROR) << "lifetime table: " << stepped.status();` | StepLifetime: the lifetime table refuses an input only while a hold it asked for (OpenHold) is unanswered, and DirCacheFS asks for none while the table holds only the counts (row F2004, slice 1.3a); slices 1.3b and 1.4 make a pending hold reachable, and must then test this arm and delete this row. The table's own refusals are tested (`LifetimeTableTest.AnInputWhileAHoldIsAskedForIsRefused`) |
| `dcfs/dir_cache_fs.cc` | `return DaemonLifetimes::Effects{};` | StepLifetime: the lifetime table refuses an input only while a hold it asked for (OpenHold) is unanswered, and DirCacheFS asks for none while the table holds only the counts (row F2004, slice 1.3a); slices 1.3b and 1.4 make a pending hold reachable, and must then test this arm and delete this row. The table's own refusals are tested (`LifetimeTableTest.AnInputWhileAHoldIsAskedForIsRefused`) |
| `dcfs/dir_cache_fs.cc` | `if (held.has_value() && row.has_value() && lookups_.Counted(id).has_value()) {` | RetiredInMemory: `held` comes from HoldForRemoval, only for a nodeid the table counts, with the removal's phase 3 in the same request, or from a last release's shared descriptor, while the file is open and the kernel keeps a lookup of it (formal/lifetime.tla, MayForgetS), so a held descriptor of an uncounted nodeid has no input; the table's own branch for it is tested (`LifetimeTableTest.ARetirementOfANodeidNotHeldClosesTheHeldDescriptor`) |
| `dcfs/testonly/btrfs_source_fixture.h` | `ASSIGN_OR_RETURN(` | a fixture's own setup call failing fails the test that made it; nothing injects that |
| `dcfs/testonly/btrfs_source_fixture.h` | `RETURN_IF_ERROR(` | a fixture's own setup call failing fails the test that made it; nothing injects that |
| `dcfs/main.cc` | `ASSIGN_OR_RETURN(MountFlags backing_flags, SourceMountFlags(source_fd));` | fstatvfs(2) of the clone's root fails only on an I/O error or out of memory. The link-time hold hooks that fail named backing calls (dcfs/testonly/hold_hooks.cc, by --wrap in //dcfs:main_static_hold) wrap none of fstatvfs, and the error is returned as it is, one statement of the macro; a hook, an armed guest test and its limit would test the macro's return and nothing of dcfs; InitRoot's own fstatvfs of the same descriptor has the same branch, covered by no test either |
| `dcfs/main.cc` | `ASSIGN_OR_RETURN(std::string path, read_link(number));` | readlinkat(2) of a descriptor that dcfs holds, in the procfs that InPrivateMountNamespace has just opened, fails only out of memory; the error is returned as it is, before the mount |
| `dcfs/main.cc` | `ASSIGN_OR_RETURN(struct statx root,` | statx(2) of the mount just cloned, by its descriptor and with no attribute asked for, makes no request (DetachedMountFactsTest.TheDeviceNumberIsToldWithNoRequest), so it fails only out of memory; a start that fails with the clone held is tested (ARecordOfTheConnectionThatFailsLeavesNothing) |
| `dcfs/main.cc` | `ASSIGN_OR_RETURN(struct stat st, BackingFstat(directory),` | fstat(2) of the mount point just opened fails only if its file system fails or is gone in that instant; the open's failure, reported by the same words, is tested (AMountPointThatIsNoDirectoryIsRefused) |
| `dcfs/main.cc` | `ASSIGN_OR_RETURN(SourceClones clones, CloneSourceToServe(opened),` | the daemon meets a CloneSource error when SOURCE is covered by a mount or removed between PrepareDaemon's open of it and the clone (backing_test: ACloneOfACoveredSourceIsRefused, ACloneOfARemovedSourceFails), or when a call fails that clone_source_test fails by --wrap; no test can make that window or wrap the daemon's own calls |
| `bedrock/syscalls.cc` | `if (::uname(&names) == -1) return ErrnoToStatus(errno, "uname");` | uname(2) fails only with EFAULT for a bad pointer, and the buffer is a local struct |
| `bedrock/syscalls.cc` | `if (header->cmsg_level == SOL_SOCKET && header->cmsg_type == SCM_RIGHTS) {` | another kind of control message comes only to a socket with an option such as SO_PASSCRED or SO_TIMESTAMP set, and nothing here sets one: there is no setsockopt wrapper |
| `bedrock/syscalls.cc` | `struct cmsghdr *header = CMSG_FIRSTHDR(&message);` | the macro's branch for a control buffer shorter than one header; the line is reached only with a buffer of CMSG_SPACE, which is longer |
| `fusewire/session_loop.cc` | `while (true) {` | the false branch of an infinite loop does not exist (ServeForgetsBefore serves the FORGETs read ahead until it returns) |
| `dcfs/backing.cc` | `RET_CHECK(taken.has_value());` | AfterTakenName: its one caller, ReplaceAt, calls it only where TakeName has just said that it took the name, which it does only after HiddenFiles::Take, and nothing between gives it back |
| `dcfs/clone_namespace.cc` | `ASSIGN_OR_RETURN(std::string mountinfo, ReadProcFile(file));` | a read of the process's own mountinfo, just opened, fails only for kernel memory (fs/proc_namespace.c, Linux v6.18); the failure of its open is tested (`CloneSourceFaultTest.EachFailureOfTheMountStatsComesBack`) |
| `dcfs/clone_namespace.cc` | `RET_CHECK_GT(fields.size(), kMountPoint) << line;` | the kernel writes each line of mountinfo with at least ten fields (proc_pid_mountinfo(5)) |
| `dcfs/hidden_files.h` | `const NameInDirectory &) = default;` | llvm-cov (LLVM 22) counts each comparison by a defaulted `operator==` as true, also of values that `HiddenFilesTest.ANameIsThatOfItsFileInItsDirectory` finds unequal by one |
| `dcfs/hidden_files.h` | `friend bool operator==(const HiddenName &, const HiddenName &) = default;` | llvm-cov (LLVM 22) counts each comparison by a defaulted `operator==` as true, also of values that `HiddenFilesTest.ANameIsThatOfItsFileInItsDirectory` finds unequal by one |
| `dcfs/hidden_name_notes.h` | `const NotedDirectory &) = default;` | llvm-cov (LLVM 22) counts each comparison by a defaulted `operator==` as true, also of values that `HiddenNameNotesTest.WhatDiffersInOneThingIsAnother` finds unequal by one |
| `dcfs/hidden_name_notes.h` | `friend bool operator==(const TakenName &, const TakenName &) = default;` | llvm-cov (LLVM 22) counts each comparison by a defaulted `operator==` as true, also of values that `HiddenNameNotesTest.WhatDiffersInOneThingIsAnother` finds unequal by one |
| `dcfs/hidden_name_notes.h` | `friend bool operator==(const Before &, const Before &) = default;` | llvm-cov (LLVM 22) counts each comparison by a defaulted `operator==` as true, also of values that `HiddenNameNotesTest.WhatDiffersInOneThingIsAnother` finds unequal by one |
| `dcfs/main.cc` | `RETURN_IF_ERROR(syscalls::getrandom(seed));` | getrandom(2) of 256 bytes or fewer fails only for a signal early in a boot, before the kernel has its first random numbers (getrandom(2), "Interruption by a signal handler") |
| `bedrock/syscalls.h` | `if (::getrandom(bytes.data(), bytes.size(), 0) != -1) return absl::OkStatus();` | as for `dcfs/main.cc`'s |
| `bedrock/syscalls.h` | `return ErrnoToStatus(errno, "getrandom");` | as for `dcfs/main.cc`'s |
| `dcfs/umount_helper.cc` | `RETURN_IF_ERROR(syscalls::getrandom(bits));` | as for `dcfs/main.cc`'s |
| `dcfs/dir_cache_fs.cc` | `while (true) {` | the false branch of an infinite loop does not exist (ListCached resolves a listing's unknown names until it returns) |
| `dcfs/backing.cc` | `ASSIGN_OR_RETURN(bool all_known, IsDirComplete(ctx, dir));` | the error of a read of the cache in a recovering start, right after the listing that it asks about was committed to the same database; the start's re-read logs it and counts it as every other failure of it (RereadFailed) |
| `dcfs/umount_helper.cc` | `while (true) {` | the false branch of an infinite loop does not exist (ReadFileAt reads until it returns); russ, 2026-12-12 |
| `dcfs/main.cc` | `ASSIGN_OR_RETURN(std::unique_ptr<SqliteFilesAt> sqlite_files,` | SqliteFilesAt::Install fails only when it is already installed or SQLite's unix VFS lacks or refuses the calls, none of which a start can meet; covered directly in sqlite_files_at_test; russ, 2026-12-12 |
| `dcfs/main.cc` | `if (!forked.ok()) return FailedStart(forked.status());` | ForkDaemon fails only when the socketpair of its channel or fork(2) fails (descriptors, processes or memory out). No test can make that happen as the helper runs: it raises its own RLIMIT_NOFILE to fs.nr_open before MountHelperMain (RaiseFileLimit, as root), so a limit the caller sets does not hold; one tight enough to survive that (tried: 3, with the two descriptors the channel needs) is passed only because the helper cannot read fs.nr_open, and fails in the dynamic loader of the sanitized build (libm.so.6, error 24). The one line only logs the error and takes its exit status, as the failure of the request check does (FailedStart, covered by MountDcfsRefusesTheNamespaceOption) |
| `bedrock/syscalls_process.cc` | `switch (action.kind) {` | the switch names every SpawnAction::Kind, so -Wswitch fails the build if a kind is added unhandled; its no-match edge is taken only by an enum value outside the kinds, which no SpawnAction factory makes |
| `dcfs/main.cc` | `RETURN_IF_ERROR(SqliteFilesAt::Reaches(db));` | SqliteFilesAt::Reaches fails only if the database is renamed between the readlink of its directory and SQLite's open; the mismatch is tested in sqlite_files_at_test; russ, 2026-12-12 |
| `dcfs/metadata_cache.cc` | `RETURN_IF_ERROR(stmt.Bind(first + kNumAttrColumns - 2,` | binding an integer to a parameter of a statement that was just prepared fails only on SQLITE_RANGE or SQLITE_NOMEM, neither of which a test can cause without fault injection |
| `dcfs/metadata_cache.cc` | `RETURN_IF_ERROR(stmt.Bind(first + kNumAttrColumns - 2, std::nullopt));` | binding NULL to a parameter of a statement that was just prepared fails only on SQLITE_RANGE or SQLITE_NOMEM, which no test can cause without fault injection |
| `tools/approved_settings_fixture.cc` | `(no coverage record)` | the fixture is input of the approved_settings self-check, which reads its sources through shipped_sources as it reads the shipped binaries'; the binary is built so that its flag is in the file of a main, and no test runs it |
| `tools/banned_symbols_fixture.cc` | `SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0` | a comment, on which no build can record a hit; F1073 changes only this line of the file |
| `tools/dedup/defined_functions.cc` | `if (unreadable) return {};` | the first token of a body that Clang has parsed is there to be read again |
| `tools/dedup/defined_functions.cc` | `while (token.has_value() &&` | the last token of a body comes before the end of its file |
| `tools/dedup/testdata/functions_fixture.cc` | `(no coverage record)` | the fixture is input of defined_functions_test, which has Clang read it; nothing links or runs it, so no instrumented binary contains it |
| `tools/dedup/testdata/functions_fixture.h` | `(no coverage record)` | a part of the fixture above |
| `tools/dedup/testdata/copied_one.cc` | `(no coverage record)` | the fixture is input of report_test, whose report is of what Clang reads in it; nothing links or runs it |
| `tools/dedup/testdata/copied_two.cc` | `(no coverage record)` | the other half of the fixture above |
| `tools/dedup/testdata/copied.h` | `(no coverage record)` | the declarations of the fixture above |
| `tools/dedup/functions.bzl` | `(no coverage record)` | Starlark, run by Bazel's analysis and actions and not by an instrumented binary; report_test reads the report its aspect and rules make of two fixtures |
| `tools/format_bad_fixture.cc` | `SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0` | a comment, on which no build can record a hit; F1073 changes only this line of the file |
| `tools/disk_cache_artifact_main.cc` | `(no coverage record)` | the glue of disk_cache_artifact, run only by CI's disk-cache restore action (`bazel run //tools:disk_cache_artifact`), which no test of the coverage build runs; it reads the environment and prints, and the decision is in disk_cache_artifact_lib, whose test covers it |
| `tools/last_judged_main.cc` | `(no coverage record)` | the glue of last_judged, run only by CI's coverage and history jobs (`bazel run //tools:last_judged`), which no test of the coverage build runs; it reads the flags and the environment and prints, and the lookup is in last_judged_lib, whose test covers it |
| `tools/ci_kernel_key_main.cc` | `(no coverage record)` | the glue of ci_kernel_key, run only by CI's key steps (`bazel run //tools:ci_kernel_key`), which no test of the coverage build runs; it reads the environment and prints, and everything else (the request from the environment, the host that runs the programs, the key) is in ci_kernel_key_lib, whose tests cover it |
| `tools/ci_kernel_key.cc` | `ASSIGN_OR_RETURN(ProgramRun run,` | RunProgram fails only when socketpair(2), fork(2), poll(2), read(2), send(2) or waitpid(2) does (descriptor, memory or process exhaustion), which no test of this tool injects; the failing exit status of the same calls is tested (ProcessKernelKeyHost, RunSha256sum), and a missing program through ProcessKernelKeyHost |
| `tools/trace_validate_main.cc` | `(no coverage record)` | the main of trace_validate_tool, run by the trace validation tests of formal/trace.bzl (tla_trace_test, a QEMU guest and TLC; tla_trace_log_test, host-only), which the coverage build does not run; its logic is in trace_validate, which has its own tests (F1523) |
| `tools/gated_files_main.cc` | `SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0` | a comment, on which no build can record a hit; F1073 changes only this line of the file |
| `tools/repro_date_fixture.cc` | `SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0` | a comment, on which no build can record a hit; F1073 changes only this line of the file |
| `tools/gate_child.cc` | `bool out` | ExecChild runs in the forked child between fork(2) and exec, whose coverage profile is never written; history_gate_test runs both of its streams (a hanging tool, the queries of the tests) |
| `tools/gate_child.cc` | `bool err` | ExecChild runs in the forked child between fork(2) and exec, whose coverage profile is never written; history_gate_test runs both of its streams (a hanging tool, the queries of the tests) |
| `tools/gate_child.cc` | `out && !syscalls::dup2` | ExecChild runs in the forked child between fork(2) and exec, whose coverage profile is never written; history_gate_test runs both of its streams (a hanging tool, the queries of the tests) |
| `tools/gate_child.cc` | `err && !syscalls::dup2` | ExecChild runs in the forked child between fork(2) and exec, whose coverage profile is never written; history_gate_test runs both of its streams (a hanging tool, the queries of the tests) |
| `tools/gate_child.cc` | `ASSIGN_OR_RETURN(size_t n, BackingRead(pipe.first, buffer, sizeof(buffer)));` | read(2) of the gate's own pipe, after poll(2) said it is readable, fails only on a bad descriptor or buffer, which no history_gate test injects; the change only drops `backing::` and the formatter joined the call onto this line |
| `tools/history_gate_fixtures.cc` | `(no coverage record)` | the file holds only the text of the fake Bazel gates as string constants, which the compiler initialises at build time: it has no executable line for a profile to count, and history_gate_test runs the text it holds |
| `tools/history_gate_main.cc` | `ASSIGN_OR_RETURN(dcfs::ChildResult run,` | RunWatched fails only when socketpair(2) or fork(2) fails (descriptor or process exhaustion) or waitpid(2) does; none of them can be caused in a test, and the same call's failing exit status is tested (AnOutputPathBazelCannotNameIsNoVerdict) |
| `tools/history_gate_fixture.cc` | `"FIXTURE_HANG") == "busctl"` | the process that takes this arm is the fake busctl hanging, which the gate ends by a signal (SIGTERM during the call, ASigtermWhileBusctlWaitsEndsTheGate), so it never writes its coverage profile |
| `tools/history_gate_fixture.cc` | `if (hang) return Tool("busctl"` | the process that takes this arm is the fake busctl hanging, which the gate ends by a signal (SIGTERM during the call, ASigtermWhileBusctlWaitsEndsTheGate), so it never writes its coverage profile |
| `tools/history_gate_fixture.cc` | `if (name == "history_gate_serve")` | the fixture as a "server" (a stand-in for a Bazel server) waits in pause(2) until its wrapper kills it with SIGKILL, so the process that takes this arm never writes its coverage profile; LaneServers is tested through it |
| `tools/history_gate_fixture.cc` | `while (true) syscalls::pause()` | the fixture as a "server" (a stand-in for a Bazel server) waits in pause(2) until its wrapper kills it with SIGKILL, so the process that takes this arm never writes its coverage profile; LaneServers is tested through it |
| `tools/style_checks.bzl` | `(no coverage record)` | Starlark, run by Bazel's analysis; the change renames `_flags` to `compile_flags`, used by style_checks and by tools/dedup/functions.bzl |
| `bench/dcfs_bench.cc` | `if (!Cfg().slow_src.empty()) {` | the guest test that runs the benchmarks passes --slow_src (test/qemu/guest/bench_test.cc makes the delay device before it starts dcfs_bench); without it SetupBench builds only the two plain targets, and running it needs a mounted dcfs, which no host test has |
| `bench/dcfs_bench.cc` | `for (uint64_t i = 0; ok && i < Cfg().dirty; ++i) {` | the loop leaves early only when the daemon's start or the mkdir failed, the failure above |
| `bench/dcfs_bench.cc` | `if (!StartDcfs("memory", Cfg().src, {})) {` | StartDcfs failing for BM_Memory's own instance: the failure of the daemon's start, as above |
| `bench/dcfs_bench.cc` | `if (BenchSkipWithoutRss(state, rss0)) return;` | the daemon has just mounted, so its status file has a VmRSS line; the skip itself is tested in bench_error_reporter_test (NoResidentSetSkipsWithAnErrorThatSaysSo) and the parse in bench_process_test |
| `bench/dcfs_bench.cc` | `ASSIGN_OR_RETURN(ssize_t n,` | getdents64 of a directory the benchmark has just opened fails only on an I/O error, which no guest of the benchmark provokes |
| `bench/dcfs_bench.cc` | `RETURN_IF_ERROR(ForEachDirentName(` | no kernel writes a record that does not fit; the walk's errors are tested in dirents_test |
| `bench/dcfs_bench.cc` | `if (!read.ok()) {` | ForEachEntry failed: the two errors above |
| `bench/dcfs_bench.cc` | `state.SkipWithError(absl::StrCat("getdents64: ", read));` | ForEachEntry failed: the two errors above |
| `tools/stage.cc` | `RETURN_IF_ERROR(ForEachDirentName(` | no kernel writes a record that does not fit; the walk's errors are tested in dirents_test |
| `tools/stage.cc` | `if (helper == 0) {` | the false arm is the parent's: in the guest the line is counted once before the fork(2) and the true arm once by the child, in one mapped profile (%c), so llvm's false count, line minus true, is 0; the parent's lines after it are covered |
| `tools/stage.cc` | `if (child == 0) {` | the false arm is the parent's: in the guest the line is counted once before the fork(2) and the true arm once by the child, in one mapped profile (%c), so llvm's false count, line minus true, is 0; the parent's lines after it are covered |
| `tools/stage.cc` | `RETURN_IF_ERROR(released.ok()` | a write of 1 to an eventfd that was just made does not block or fail (eventfd(2): only at the counter's maximum, which a fresh one is not at), so the helper is always released |
| `tools/stage.cc` | `: Joined(OfStep("release the id-map helper", released),` | a write of 1 to an eventfd that was just made does not block or fail (eventfd(2): only at the counter's maximum, which a fresh one is not at), so the helper is always released |
| `tools/stage.cc` | `"the id-map helper stays",` | a write of 1 to an eventfd that was just made does not block or fail (eventfd(2): only at the counter's maximum, which a fresh one is not at), so the helper is always released |
| `tools/stage.cc` | `syscalls::kill(helper, SIGKILL)));` | a write of 1 to an eventfd that was just made does not block or fail (eventfd(2): only at the counter's maximum, which a fresh one is not at), so the helper is always released |
| `tools/gate_child.cc` | `if (fields.size() < 2 \|\| !absl::SimpleAtoi(fields[1], &parent)) return 0;` | the kernel writes the state and the parent's pid in every /proc/PID/stat (proc_pid_stat(5)), and a file that cannot be read is given a text that has both; no test makes a line without them |
| `tools/gate_child.cc` | `LogIfFailed(syscalls::pthread_sigmask(SIG_UNBLOCK, all),` | it runs in the forked child, whose counters are lost: the exec that follows replaces the process, and a failed exec ends it with _exit, which writes no coverage. gate_child_test sees what it does: the program run, or exit status 127 |
| `tools/gate_child.cc` | `"the program runs with the gate's signals blocked");` | it runs in the forked child, whose counters are lost: the exec that follows replaces the process, and a failed exec ends it with _exit, which writes no coverage. gate_child_test sees what it does: the program run, or exit status 127 |
| `tools/gate_child.cc` | `LogIfFailed(syscalls::execv(program, argv), "the program is not run");` | it runs in the forked child, whose counters are lost: the exec that follows replaces the process, and a failed exec ends it with _exit, which writes no coverage. gate_child_test sees what it does: the program run, or exit status 127 |
| `tools/trim_disk_cache.cc` | `RETURN_IF_ERROR(ForEachDirentName(` | no kernel writes a record that does not fit; the walk's errors are tested in dirents_test |
| `dcfs/migrate.cc` | `if (!reset.ok()) value = std::move(reset);` | sqlite3_reset(3) repeats the error of the statement's last step, and the step before it gave the row; the RETURN_IF_ERROR it replaces had the same untaken branch |
| `dcfs/backing.cc` | `if (absl::IsNotFound(status)) status = absl::OkStatus();` | ForgetStale: its callers read the row in the same request, and dcfs serves one request at a time, so the row is there to forget; the return it replaces had the same untaken branch |
| `dcfs/metadata_cache.cc` | `RETURN_IF_ERROR(insert->BindAll(` | binding to a parameter of a statement that was just prepared fails only on SQLITE_RANGE or SQLITE_NOMEM, neither of which a test can cause without fault injection; the change is the parameters' numbers and one fewer |
| `dcfs/metadata_cache.cc` | `RETURN_IF_ERROR(BindHandle(*insert,` | binding to a parameter of a statement that was just prepared fails only on SQLITE_RANGE or SQLITE_NOMEM, neither of which a test can cause without fault injection; the change is the parameters' numbers and one fewer |
| `dcfs/metadata_cache.cc` | `RETURN_IF_ERROR(BindAttrs(*insert,` | binding to a parameter of a statement that was just prepared fails only on SQLITE_RANGE or SQLITE_NOMEM, neither of which a test can cause without fault injection; the change is the parameters' numbers and one fewer |
| `dcfs/migrate.cc` | `RETURN_IF_ERROR(state_stmt->Bind(2,` | binding to a parameter of a statement that was just prepared fails only on SQLITE_RANGE or SQLITE_NOMEM, neither of which a test can cause without fault injection; the change is the parameters' numbers and one fewer |
| `dcfs/migrate.cc` | `RETURN_IF_ERROR(inode_stmt->Bind(` | binding to a parameter of a statement that was just prepared fails only on SQLITE_RANGE or SQLITE_NOMEM, neither of which a test can cause without fault injection; the change is the parameters' numbers and one fewer |
| `dcfs/dir_cache_fs.cc` | `ASSIGN_OR_RETURN(Credentials caller, req.Caller(opts_.proc_dir));` | AskAsCaller's: fails only for a request that is replied to already (CallerShowing's RET_CHECK), and it asks before any reply |
| `dcfs/backing.cc` | `ASSIGN_OR_RETURN(ctx.unsupported_xattrs, UnsupportedXattrs(source_fd));` | as the next row's question, right after it: only a server that goes away in between fails it |
| `dcfs/backing.cc` | `ASSIGN_OR_RETURN(ctx.derived_xattr_names,` | asked only on NFS, where it fails if the server goes away between the start's look at the root and this question; the start then fails with the errno, as for any other error of the start (DerivedXattrNames's own errors are tested) |
| `dcfs/periodic_sync.cc` | `ASSIGN_OR_RETURN(bool committed, ctx.db.CommittedSinceDurable());` | it reads the data version with sqlite3_file_control(3), which fails for this request only without a database "main", which every connection has |
| `dcfs/sqlite.cc` | `RET_CHECK_EQ(sqlite3_file_control(db_, "main", SQLITE_FCNTL_JOURNAL_POINTER,` | sqlite3_file_control(3) fails for this request only without a database "main", which every connection has |
| `dcfs/sqlite.cc` | `RET_CHECK_EQ(wal->pMethods->xFileSize(wal, &size), SQLITE_OK);` | xFileSize is fstat(2) of the open log, which fails on no file system the guests have |
| `dcfs/sqlite.cc` | `RET_CHECK_EQ(sqlite3_db_config(db_, SQLITE_DBCONFIG_NO_CKPT_ON_CLOSE, 1,` | sqlite3_db_config(3) fails only for an option that the library does not know, and ours is of the version that is linked |
| `dcfs/main.cc` | `RETURN_IF_ERROR(db.LeaveWalAsFound());` | it fails only if SQLite has no file for the log of the database it has just opened in WAL mode, if fstat(2) of that file fails, or if it does not know SQLITE_DBCONFIG_NO_CKPT_ON_CLOSE; crashed_daemon_test's ACrashedCacheOfAnotherSourceIsLeftAsItWas fails without the call |
| `dcfs/migrate.cc` | `ASSIGN_OR_RETURN(sqlite3::Statement * stmt, db.Prepared(kSqlRowsToTry));` | the statement names only tables and columns that kSqlRootRow, prepared just before, has found (query_plan_test prepares both), so its preparation fails only out of memory |
| `dcfs/migrate.cc` | `RETURN_IF_ERROR(stmt->Bind(1, kMaxRowsToTry));` | binding to a parameter of a statement that was just prepared fails only on SQLITE_RANGE or SQLITE_NOMEM, neither of which a test can cause without fault injection |
| `dcfs/main.cc` | `ASSIGN_OR_RETURN(std::string options, SuperblockOptions(source));` | PrepareDaemon has just opened SOURCE and holds it: its statx and its line of /proc/self/mountinfo are there unless the kernel is out of memory; SuperblockOptionsIn's own answer for a missing line is tested (mounts_below_test) |
| `dcfs/backing.cc` | `RETURN_IF_ERROR(watch.Read(which)) << path;` | WritebackWatch::Open fails here only if a /proc/sys/vm file it has just opened cannot be read or holds no number, which no kernel shows; the change is the argument's type |
| `dcfs/dir_cache_fs.cc` | `case Op::kForget:` | a FORGET is not served through Serve (fuse_dispatch.cc), so ServeMountpoint never sees one; the case is there because the switch names every Op |
| `dcfs/dir_cache_fs.cc` | `case Op::kBatchForget:` | as `case Op::kForget:` |
| `dcfs/dir_cache_fs.cc` | `case Op::kOther:` | no handler of fuse_dispatch.cc passes it; the case is there because the switch names every Op |
| `dcfs/dir_cache_fs.cc` | `case Op::kCount:` | the number of operations, no operation (dcfs/protocol_events.h) |
| `tools/unchanged_lines_main.cc` | `ASSIGN_OR_RETURN(` | the error branch of each macro has no input: the environment is /proc/self/environ (as in weakens_main.cc), and once the diff of BASE..HEAD succeeded the greps at HEAD and the spawn of git fail only on resource exhaustion; the failures that can be caused (no git on the path, a bad revision, no such workspace, a bad argument) are tested in unchanged_lines_test |
| `tools/unchanged_lines_main.cc` | `if (run.wait_status == 0 \|\| (grep && run.wait_status == kExitedWithOne)) {` | the third operand is git grep exiting with a status other than 0 and 1, which only a bad pattern or a corrupt repository gives; a bad revision (git diff) and no match (exit 1) are tested |
| `tools/weakens_main.cc` | `ASSIGN_OR_RETURN(dcfs::FileDescriptor fd,` | open(2) of /proc/self/environ fails only without procfs, which the guest and the host have; the error branch of the macro has no input |
| `tools/weakens_main.cc` | `ASSIGN_OR_RETURN(std::string text, dcfs::ReadAll(fd));` | read(2) of /proc/self/environ fails only on an I/O error or fault injection; the error branch of the macro has no input |
| `tools/weakens_main.cc` | `if (!env_workspace.ok()) return NoVerdict(env_workspace.status());` | EnvValue fails only on the two exempt calls above; the branch has no input |
| `tools/weakens_main.cc` | `if (!path.ok()) return NoVerdict(path.status());` | EnvValue fails only on the two exempt calls above; the branch has no input |
| `tools/grows_main.cc` | `ASSIGN_OR_RETURN(dcfs::FileDescriptor fd,` | open(2) of /proc/self/environ fails only without procfs, which the guest and the host have; the error branch of the macro has no input |
| `tools/grows_main.cc` | `ASSIGN_OR_RETURN(std::string text, dcfs::ReadAll(fd));` | read(2) of /proc/self/environ fails only on an I/O error or fault injection; the error branch of the macro has no input |
| `tools/grows_main.cc` | `if (!workspace.ok()) return dcfs::GrowsNoVerdict(workspace.status());` | EnvValue fails only on the two exempt calls above; the branch has no input |
| `tools/grows_main.cc` | `if (!path.ok()) return dcfs::GrowsNoVerdict(path.status());` | EnvValue fails only on the two exempt calls above; the branch has no input |
| `dcfs/dir_cache_fs.cc` | `caller.cap_fsetid_over_inode,` | the only error of FuseRequest::CallerCapFsetid is its RET_CHECK that the request is not yet replied, an invariant Setattr cannot break because it replies after; the seam would be a fake FuseRequest (it is a concrete class over fuse_req_t) (F846) |
| `dcfs/dir_cache_fs.cc` | `RETURN_IF_ERROR(SetCapFsetidOverInode(req, opts_.proc_dir, to_set,` | the only error of FuseRequest::CallerCapFsetid is its RET_CHECK that the request is not yet replied, an invariant Setattr cannot break because it replies after; the seam would be a fake FuseRequest (it is a concrete class over fuse_req_t) (F846) |
| `dcfs/dir_cache_fs.cc` | `SetCapFsetidOverInode(req, opts_.proc_dir, to_set, current.st, caller));` | the only error of FuseRequest::CallerCapFsetid is its RET_CHECK that the request is not yet replied, an invariant Setattr cannot break because it replies after; the seam would be a fake FuseRequest (it is a concrete class over fuse_req_t) (F846) |
| `dcfs/dir_cache_fs.cc` | `ASSIGN_OR_RETURN(caller.cap_fsetid_wrt_inode,` | the only error of FuseRequest::CallerCapFsetid is its RET_CHECK that the request is not yet replied, an invariant Setattr cannot break because it replies after; the seam would be a fake FuseRequest (it is a concrete class over fuse_req_t) (F846, F1048) |
| `dcfs/dir_cache_fs.cc` | `RETURN_IF_ERROR(SetCapFsetidForChown(req, opts_.proc_dir, to_set,` | the only error of FuseRequest::CallerCapFsetid is its RET_CHECK that the request is not yet replied, an invariant Setattr cannot break because it replies after; the seam would be a fake FuseRequest (it is a concrete class over fuse_req_t) (F846, F1048) |
| `dcfs/dir_cache_fs.cc` | `SetCapFsetidForChown(req, opts_.proc_dir, to_set, current.st, caller));` | the only error of FuseRequest::CallerCapFsetid is its RET_CHECK that the request is not yet replied, an invariant Setattr cannot break because it replies after; the seam would be a fake FuseRequest (it is a concrete class over fuse_req_t) (F846, F1048) |
| `dcfs/dir_cache_fs.cc` | `RETURN_IF_ERROR(SetCapFsetidForAcl(req, opts_.proc_dir, name,` | the only error of FuseRequest::CallerCapFsetid is its RET_CHECK that the request is not yet replied, an invariant Setxattr cannot break because it replies after; the seam would be a fake FuseRequest (it is a concrete class over fuse_req_t) (F846) |
| `dcfs/dir_cache_fs.cc` | `SetCapFsetidForAcl(req, opts_.proc_dir, name, current.st, caller));` | the only error of FuseRequest::CallerCapFsetid is its RET_CHECK that the request is not yet replied, an invariant Setxattr cannot break because it replies after; the seam would be a fake FuseRequest (it is a concrete class over fuse_req_t) (F846) |
| `dcfs/backing.cc` | `if (n == 0) return ErrnoToStatus(EIO, "a write of no bytes");` | pwritev2(2) of a buffer that is not empty writes a byte or fails on every file system the guests have; without the check a file system that broke this would keep the loop, and the daemon, going for ever |
| `fusewire/fuse_request.cc` | `ASSIGN_OR_RETURN(bool maps_owner, proc_dir.MapsUid(pid, file_uid));` | the propagation of an id map that cannot be read, of a thread whose status and namespace were read just before: it waits for the reply, so its /proc entry stays; as the row of IdMapMaps |
| `fusewire/fuse_request.cc` | `ASSIGN_OR_RETURN(bool maps_group, proc_dir.MapsGid(pid, file_gid));` | as the row before it |
| `dcfs/dir_cache_fs.cc` | `ASSIGN_OR_RETURN(entry.attr, StatOf(reply));` | EntryForThisReply: StatOf fails only for a reply with no times (its RET_CHECK) or a time that TimespecFromTime refuses; both callers have looked that the row has times, or carry the probe's raw ones |
| `dcfs/dir_cache_fs.cc` | `ASSIGN_OR_RETURN(keeps_bits, req.CallerHasCapFsetid(opts_.proc_dir));` | fails only on a request already replied to (its RET_CHECK), and Setattr has not replied yet; an unreadable /proc is the answer "no" |
| `dcfs/dir_cache_fs.cc` | `ASSIGN_OR_RETURN(Mutation begun, BeginAttrChange(ctx_, id, xattrs));` | Ioctl's: `//tools/parser_proof:ioctl_set_flags_proof_test` proves that a flag change which cannot be recorded is not made (asked-before-phase-1), and the coverage build skips the proofs |
| `tools/badges/badge_json_main.cc` | `if (absl::PrintF("%s", json) < 0 \|\| std::fflush(stdout) != 0) {` | the never-taken branch is a failed PrintF: the one short line stays in the buffer until the fflush, whose failure and success badge_json_test covers |
| `dcfs/backing.cc` | `ASSIGN_OR_RETURN(bool maps, IdMapMaps(map, id));` | the propagation of IdMapMaps's error, which needs a malformed /proc/<tid>/uid_map that the kernel never writes, at a hard-coded path; IdMapMaps's own malformed-line case is tested directly (proc_status_test); the seam would be an injectable proc root (F846) |
| `dcfs/clone_source.cc` | `ASSIGN_OR_RETURN(std::optional<std::string> maps,` | statmount(2) of a mount that the statmount just before it has answered for, and that dcfs holds open; the wrapper's own error is tested directly (TheKernelShowsAMountsMapsSince615) |
| `tools/style_matchers/banned_std_good.cc` | `(no coverage record)` | the fixture is input of clang-tidy in style_matchers_test (as every matcher fixture): compiled for the matcher and never linked or run, so no instrumented binary contains it |
| `tools/style_matchers/banned_std_bad.cc` | `(no coverage record)` | the fixture is input of clang-tidy in style_matchers_test (as every matcher fixture): compiled for the matcher and never linked or run, so no instrumented binary contains it |
| `tools/style_matchers/raw_syscall_bad.cc` | `(no coverage record)` | the fixture is input of clang-tidy in style_matchers_test (as every matcher fixture): compiled for the matcher and never linked or run, so no instrumented binary contains it |
| `tools/style_matchers/raw_syscall_good.cc` | `(no coverage record)` | the fixture is input of clang-tidy in style_matchers_test (as every matcher fixture): compiled for the matcher and never linked or run, so no instrumented binary contains it |
| `tools/style_matchers/raw_syscall_paths/dcfs/fortify.cc` | `(no coverage record)` | the fixture is input of clang-tidy in style_matchers_test (as every matcher fixture): compiled for the matcher and never linked or run, so no instrumented binary contains it |
| `tools/style_matchers/raw_syscall_paths/bedrock/syscalls.cc` | `(no coverage record)` | the fixture is input of clang-tidy in style_matchers_test (as every matcher fixture): compiled for the matcher and never linked or run, so no instrumented binary contains it |
| `tools/style_matchers/backing_access_bad.cc` | `(no coverage record)` | the fixture is input of clang-tidy in style_matchers_test (as every matcher fixture): compiled for the matcher and never linked or run, so no instrumented binary contains it |
| `tools/style_matchers/backing_access_good.cc` | `(no coverage record)` | the fixture is input of clang-tidy in style_matchers_test (as every matcher fixture): compiled for the matcher and never linked or run, so no instrumented binary contains it |
| `tools/style_matchers/nested_dcfs_namespace_bad.cc` | `(no coverage record)` | the fixture is input of clang-tidy in style_matchers_test (as every matcher fixture): compiled for the matcher and never linked or run, so no instrumented binary contains it |
| `tools/style_matchers/nested_dcfs_namespace_good.cc` | `(no coverage record)` | the fixture is input of clang-tidy in style_matchers_test (as every matcher fixture): compiled for the matcher and never linked or run, so no instrumented binary contains it |
| `tools/style_matchers/top_level_namespace_bad.cc` | `(no coverage record)` | the fixture is input of clang-tidy in style_matchers_test (as every matcher fixture): compiled for the matcher and never linked or run, so no instrumented binary contains it |
| `tools/style_matchers/unordered_walk_bad.cc` | `(no coverage record)` | the fixture is input of clang-tidy in style_matchers_test (as every matcher fixture): compiled for the matcher and never linked or run, so no instrumented binary contains it |
| `tools/style_matchers/unordered_walk_good.cc` | `(no coverage record)` | the fixture is input of clang-tidy in style_matchers_test (as every matcher fixture): compiled for the matcher and never linked or run, so no instrumented binary contains it |
| `tools/style_matchers/function_names_bad.cc` | `(no coverage record)` | the fixture is input of clang-tidy in style_matchers_test (as every matcher fixture): compiled for the matcher and never linked or run, so no instrumented binary contains it |
| `tools/style_matchers/function_names_good.cc` | `(no coverage record)` | the fixture is input of clang-tidy in style_matchers_test (as every matcher fixture): compiled for the matcher and never linked or run, so no instrumented binary contains it |
| `tools/style_matchers/top_level_namespace_good.cc` | `(no coverage record)` | the fixture is input of clang-tidy in style_matchers_test (as every matcher fixture): compiled for the matcher and never linked or run, so no instrumented binary contains it |
| `tools/style_matchers/flags_outside_main_bad.cc` | `(no coverage record)` | the fixture is input of clang-tidy in style_matchers_test (as every matcher fixture): compiled for the matcher and never run, so no instrumented binary that a test runs contains it |
| `tools/style_matchers/flags_outside_main_good.cc` | `(no coverage record)` | the fixture is input of clang-tidy in style_matchers_test (as every matcher fixture): compiled for the matcher and never run, so no instrumented binary that a test runs contains it; it is linked into matcher_fixture_programs only so that a main with a flag is not in a cc_library |
| `tools/style_matchers/flags_outside_main_paths/dcfs/header_main.cc` | `(no coverage record)` | the fixture is input of clang-tidy in style_matchers_test (as every matcher fixture): compiled for the matcher and never run, so no instrumented binary that a test runs contains it; it is linked into matcher_fixture_header_main only so that no target holds two mains |
| `tools/style_matchers/friend_of_testonly_bad.cc` | `(no coverage record)` | the fixture is input of clang-tidy in style_matchers_test (as every matcher fixture): compiled for the matcher and never linked or run, so no instrumented binary contains it |
| `tools/style_matchers/friend_of_testonly_good.cc` | `(no coverage record)` | the fixture is input of clang-tidy in style_matchers_test (as every matcher fixture): compiled for the matcher and never linked or run, so no instrumented binary contains it |
| `tools/style_matchers/thin_syscall_twin_good.cc` | `(no coverage record)` | the fixture is input of clang-tidy in style_matchers_test (as every matcher fixture): compiled for the matcher and never linked or run, so no instrumented binary contains it |
| `tools/style_matchers/door_twin_call_bad.cc` | `(no coverage record)` | the fixture is input of clang-tidy in style_matchers_test (as every matcher fixture): compiled for the matcher and never linked or run, so no instrumented binary contains it |
| `tools/style_matchers/door_twin_call_good.cc` | `(no coverage record)` | the fixture is input of clang-tidy in style_matchers_test (as every matcher fixture): compiled for the matcher and never linked or run, so no instrumented binary contains it |
| `tools/style_matchers/exit_after_failed_restore_good.cc` | `(no coverage record)` | the fixture is input of clang-tidy in style_matchers_test (as every matcher fixture): compiled for the matcher and never linked or run, so no instrumented binary contains it |
| `tools/style_matchers/exit_after_failed_restore_bad.cc` | `(no coverage record)` | the fixture is input of clang-tidy in style_matchers_test (as every matcher fixture): compiled for the matcher and never linked or run, so no instrumented binary contains it |
| `tools/style_matchers/thin_syscall_twin_layer_bad.cc` | `(no coverage record)` | the fixture is input of clang-tidy in style_matchers_test (as every matcher fixture): compiled for the matcher and never linked or run, so no instrumented binary contains it |
| `tools/base/nfs_stock_trace_test.cc` | `gnu::section("dcfs_wrappers")` | the fault branches of nfs_stock_trace_test's wrappers (its arm, dump and control-write failure tests) run in the guest with a kprobes kernel and the nfsv4 modules (test/qemu/test_needs.txt), which the gate's coverage run does not hit; the wrapper's counter fails that test's run when a branch never fires (bedrock/testonly/wrapper_calls.h) |
| `tools/base/nfs_stock_trace_test.cc` | `gnu::used]] static constinit` | the fault branches of nfs_stock_trace_test's wrappers (its arm, dump and control-write failure tests) run in the guest with a kprobes kernel and the nfsv4 modules (test/qemu/test_needs.txt), which the gate's coverage run does not hit; the wrapper's counter fails that test's run when a branch never fires (bedrock/testonly/wrapper_calls.h) |
| `tools/base/nfs_stock_trace_test.cc` | `calls asm(` | the fault branches of nfs_stock_trace_test's wrappers (its arm, dump and control-write failure tests) run in the guest with a kprobes kernel and the nfsv4 modules (test/qemu/test_needs.txt), which the gate's coverage run does not hit; the wrapper's counter fails that test's run when a branch never fires (bedrock/testonly/wrapper_calls.h) |
| `tools/base/nfs_stock_trace_test.cc` | `"__dcfs_wrapper_calls_"` | the fault branches of nfs_stock_trace_test's wrappers (its arm, dump and control-write failure tests) run in the guest with a kprobes kernel and the nfsv4 modules (test/qemu/test_needs.txt), which the gate's coverage run does not hit; the wrapper's counter fails that test's run when a branch never fires (bedrock/testonly/wrapper_calls.h) |
| `tools/base/nfs_stock_trace_test.cc` | `WrapperScope::kScenario` | the fault branches of nfs_stock_trace_test's wrappers (its arm, dump and control-write failure tests) run in the guest with a kprobes kernel and the nfsv4 modules (test/qemu/test_needs.txt), which the gate's coverage run does not hit; the wrapper's counter fails that test's run when a branch never fires (bedrock/testonly/wrapper_calls.h) |
| `tools/base/nfs_stock_trace_test.cc` | `calls.Fired();` | the fault branches of nfs_stock_trace_test's wrappers (its arm, dump and control-write failure tests) run in the guest with a kprobes kernel and the nfsv4 modules (test/qemu/test_needs.txt), which the gate's coverage run does not hit; the wrapper's counter fails that test's run when a branch never fires (bedrock/testonly/wrapper_calls.h) |
| `tools/base/nfs_stock_trace_test.cc` | `EXPECT_THAT(BackingFstatat(DirFd::kCwd, kInstance),` | the line is in a test after a successful arm of nfs_stock_trace, which needs the guest with a kprobes kernel and the nfsv4 modules (test/qemu/test_needs.txt) that the gate's coverage run does not hit; the change only renames the door it calls (Write to BackingWrite and the like), and the test passes in its guest |
| `tools/base/nfs_stock_trace_test.cc` | `ASSERT_OK_AND_ASSIGN(auto trace,` | the line is in a test after a successful arm of nfs_stock_trace, which needs the guest with a kprobes kernel and the nfsv4 modules (test/qemu/test_needs.txt) that the gate's coverage run does not hit; the change only renames the door it calls (Write to BackingWrite and the like), and the test passes in its guest |
| `tools/base/nfs_stock_trace_test.cc` | `BackingOpenat(DirFd::kCwd, trace_path,` | the line is in a test after a successful arm of nfs_stock_trace, which needs the guest with a kprobes kernel and the nfsv4 modules (test/qemu/test_needs.txt) that the gate's coverage run does not hit; the change only renames the door it calls (Write to BackingWrite and the like), and the test passes in its guest |
| `tools/base/nfs_stock_trace_test.cc` | `O_CREAT \| O_WRONLY, 0600));` | the line is in a test after a successful arm of nfs_stock_trace, which needs the guest with a kprobes kernel and the nfsv4 modules (test/qemu/test_needs.txt) that the gate's coverage run does not hit; the change only renames the door it calls (Write to BackingWrite and the like), and the test passes in its guest |
| `tools/base/nfs_stock_trace_test.cc` | `ASSERT_THAT(BackingWrite(trace, capture.data(), capture.size()),` | the line is in a test after a successful arm of nfs_stock_trace, which needs the guest with a kprobes kernel and the nfsv4 modules (test/qemu/test_needs.txt) that the gate's coverage run does not hit; the change only renames the door it calls (Write to BackingWrite and the like), and the test passes in its guest |
| `tools/base/nfs_stock_trace_test.cc` | `auto saved,` | the line is in a test after a successful arm of nfs_stock_trace, which needs the guest with a kprobes kernel and the nfsv4 modules (test/qemu/test_needs.txt) that the gate's coverage run does not hit; the change only renames the door it calls (Write to BackingWrite and the like), and the test passes in its guest |
| `tools/base/nfs_stock_trace_test.cc` | `BackingOpenat(DirFd::kCwd, "/proc/self/fd/1", O_WRONLY));` | the line is in a test after a successful arm of nfs_stock_trace, which needs the guest with a kprobes kernel and the nfsv4 modules (test/qemu/test_needs.txt) that the gate's coverage run does not hit; the change only renames the door it calls (Write to BackingWrite and the like), and the test passes in its guest |
| `tools/base/nfs_stock_trace_test.cc` | `ASSERT_OK_AND_ASSIGN(auto output,` | the line is in a test after a successful arm of nfs_stock_trace, which needs the guest with a kprobes kernel and the nfsv4 modules (test/qemu/test_needs.txt) that the gate's coverage run does not hit; the change only renames the door it calls (Write to BackingWrite and the like), and the test passes in its guest |
| `tools/base/nfs_stock_trace_test.cc` | `BackingOpenat(DirFd::kCwd, output_path,` | the line is in a test after a successful arm of nfs_stock_trace, which needs the guest with a kprobes kernel and the nfsv4 modules (test/qemu/test_needs.txt) that the gate's coverage run does not hit; the change only renames the door it calls (Write to BackingWrite and the like), and the test passes in its guest |
| `tools/base/nfs_stock_trace_test.cc` | `auto fd,` | the line is in a test after a successful arm of nfs_stock_trace, which needs the guest with a kprobes kernel and the nfsv4 modules (test/qemu/test_needs.txt) that the gate's coverage run does not hit; the change only renames the door it calls (Write to BackingWrite and the like), and the test passes in its guest |
| `tools/base/nfs_stock_trace_test.cc` | `BackingOpenat(DirFd::kCwd, absl::StrCat(kInstance, suffix),` | the line is in a test after a successful arm of nfs_stock_trace, which needs the guest with a kprobes kernel and the nfsv4 modules (test/qemu/test_needs.txt) that the gate's coverage run does not hit; the change only renames the door it calls (Write to BackingWrite and the like), and the test passes in its guest |
| `tools/base/nfs_stock_trace_test.cc` | `O_WRONLY \| O_TRUNC));` | the line is in a test after a successful arm of nfs_stock_trace, which needs the guest with a kprobes kernel and the nfsv4 modules (test/qemu/test_needs.txt) that the gate's coverage run does not hit; the change only renames the door it calls (Write to BackingWrite and the like), and the test passes in its guest |
| `tools/base/nfs_stock_trace_test.cc` | `EXPECT_THAT(BackingWrite(fd, text.data(), text.size()),` | the line is in a test after a successful arm of nfs_stock_trace, which needs the guest with a kprobes kernel and the nfsv4 modules (test/qemu/test_needs.txt) that the gate's coverage run does not hit; the change only renames the door it calls (Write to BackingWrite and the like), and the test passes in its guest |
| `tools/commit_subjects.cc` | `file.ok() ? BackingWrite(*file, text.data(), text.size())` | the false branch needs mkstemp(3) in /tmp to fail, which no test of ReadTrailers injects; the change only renames the door (Write to BackingWrite) |
| `tools/history_gate_main.cc` | `ASSIGN_OR_RETURN(size_t n,` | WriteFile writes a gate's own scratch file, and a failed write(2) there is not injected by any history_gate test; the change only renames the door (Write to BackingWrite) |
| `tools/buildbuddy_log_main.cc` | `(no coverage record)` | the main of buildbuddy_log, which no test runs (it reads ~/.bazelrc and calls BuildBuddy); its logic is in buildbuddy_log_lib, which buildbuddy_log_test covers |
| `tools/buildbuddy_log.cc` | `while (true) {` | the false branch of an infinite loop does not exist (the loop ends by break when the lexer has no more tokens) |
| `tools/fake_curl.cc` | `;` | tools/fake_curl.cc runs only as the child that stands for curl in buildbuddy_log_test (RunProgram gives the child an environment of its own, which carries no profile file), so no profile of it reaches the report; the test judges what it records and prints |
| `tools/fake_curl.cc` | `{` | tools/fake_curl.cc runs only as the child that stands for curl in buildbuddy_log_test (RunProgram gives the child an environment of its own, which carries no profile file), so no profile of it reaches the report; the test judges what it records and prints |
| `tools/fake_curl.cc` | `}` | tools/fake_curl.cc runs only as the child that stands for curl in buildbuddy_log_test (RunProgram gives the child an environment of its own, which carries no profile file), so no profile of it reaches the report; the test judges what it records and prints |
| `tools/fake_curl.cc` | `ASSIGN_OR_RETURN(` | tools/fake_curl.cc runs only as the child that stands for curl in buildbuddy_log_test (RunProgram gives the child an environment of its own, which carries no profile file), so no profile of it reaches the report; the test judges what it records and prints |
| `tools/fake_curl.cc` | `dcfs::FileDescriptor record,` | tools/fake_curl.cc runs only as the child that stands for curl in buildbuddy_log_test (RunProgram gives the child an environment of its own, which carries no profile file), so no profile of it reaches the report; the test judges what it records and prints |
| `tools/fake_curl.cc` | `dcfs::BackingOpenat(` | tools/fake_curl.cc runs only as the child that stands for curl in buildbuddy_log_test (RunProgram gives the child an environment of its own, which carries no profile file), so no profile of it reaches the report; the test judges what it records and prints |
| `tools/fake_curl.cc` | `std::string entry = absl::StrCat(` | tools/fake_curl.cc runs only as the child that stands for curl in buildbuddy_log_test (RunProgram gives the child an environment of its own, which carries no profile file), so no profile of it reaches the report; the test judges what it records and prints |
| `tools/fake_curl.cc` | `actions =` | tools/fake_curl.cc runs only as the child that stands for curl in buildbuddy_log_test (RunProgram gives the child an environment of its own, which carries no profile file), so no profile of it reaches the report; the test judges what it records and prints |
| `tools/fake_curl.cc` | `std::string page = absl::StrContains(` | tools/fake_curl.cc runs only as the child that stands for curl in buildbuddy_log_test (RunProgram gives the child an environment of its own, which carries no profile file), so no profile of it reaches the report; the test judges what it records and prints |
| `tools/fake_curl.cc` | `O_WRONLY \| O_CREAT` | tools/fake_curl.cc runs only as the child that stands for curl in buildbuddy_log_test (RunProgram gives the child an environment of its own, which carries no profile file), so no profile of it reaches the report; the test judges what it records and prints |
| `tools/trim_disk_cache.cc` | `while (true) {` | the never-taken branch is the false side of the `while (true)`, which `true` has not; each loop (getdents64 of a directory, read of a file) is left only by its return at the end of the data |
| `tools/trim_disk_cache.cc` | `ASSIGN_OR_RETURN(auto count,` | getdents64(2) on a directory just opened with O_DIRECTORY fails only for an I/O error or a removed directory, which a fake tree on a local file system does not produce, and no fault fake of the Backing* calls reaches a tool's test |
| `tools/trim_disk_cache.cc` | `ASSIGN_OR_RETURN(struct stat info,` | fstatat(2) of a name just listed in the same directory fails only if the entry is deleted between the listing and the call, which nothing in the trim does and the tests cannot interleave |
| `tools/trim_disk_cache.cc` | `ASSIGN_OR_RETURN(size_t count, BackingRead(fd, chunk.data(), chunk.size()));` | read(2) of a regular file just opened for reading fails only for an I/O error, which a fake tree on a local file system does not produce |
| `tools/banned_symbols_fixture.cc` | `(no coverage record)` | the fixture is linked, never run: banned_symbols_self_check_test reads its symbols, and no instrumented binary contains it |
| `tools/repro_date_fixture.cc` | `(no coverage record)` | the fixture is built twice by repro_compare_self_check_test and the two outputs compared; the coverage report has no record of it |
| `tools/base/testutil.c` | `(no coverage record)` | the guest helper of the QEMU tests (waitexit, fhtest and the rest link it), run in guests; this host coverage run does not include them |
| `tools/style_matchers/pointer_without_nullability_good.cc` | `(no coverage record)` | the fixture is input of clang-tidy in style_matchers_test (as every matcher fixture): compiled for the matcher and never linked or run, so no instrumented binary contains it |
| `tools/style_matchers/char_pointer_string_bad.cc` | `(no coverage record)` | the fixture is input of clang-tidy in style_matchers_test (as every matcher fixture): compiled for the matcher and never linked or run, so no instrumented binary contains it |
| `tools/style_matchers/char_pointer_string_exempt.cc` | `(no coverage record)` | the fixture is input of clang-tidy in style_matchers_test (as every matcher fixture): compiled for the matcher and never linked or run, so no instrumented binary contains it |
| `bench/dm_delay.cc` | `if (fd.ok()) return *std::move(fd);` | the false side is the control node missing, where devtmpfs made none and OpenControl makes it from /proc/misc: the bench guests run on a kernel whose devtmpfs makes it, and no test removes it |
| `bench/dm_delay.cc` | `if (!Check(BackingIoctl<DM_DEV_CREATE>(control, &buffer.io),` | the false side is the ioctl of the device-mapper control failing, which a guest with the control node does not do; the failure prints its step and returns an empty name |
| `bench/dm_delay.cc` | `if (!Check(BackingIoctl<DM_TABLE_LOAD>(control, &buffer.io),` | as DM_DEV_CREATE: a failing ioctl of the control is not made by the bench guests |
| `bench/dm_delay.cc` | `if (!Check(BackingIoctl<DM_DEV_SUSPEND>(control, &buffer.io),` | as DM_DEV_CREATE: a failing ioctl of the control is not made by the bench guests |
| `tools/gated_files_main.cc` | `return found == environment.end() ? "" : found->second;` | the glue of gated_files_tool, run by `bazel run` and by the history gate, not by a test: the name is missing from the environment only when BUILD_WORKSPACE_DIRECTORY is, outside bazel run, and the lookup is two map operations |
| `tools/gated_files_main.cc` | `if (auto read = dcfs::ReadEnvironment(); read.ok()) {` | the glue of gated_files_tool: /proc/self/environ unreadable does not happen on a Linux that has /proc, and an empty environment is what the tool already does without it |
| `tools/format_main.cc` | `ASSIGN_OR_RETURN((absl::flat_hash_map<std::string, std::string> environment),` | the glue of the formatter: /proc/self/environ unreadable does not happen on a Linux that has /proc |
| `tools/gated_files_main.cc` | `args.workspace = Env(environment, "BUILD_WORKSPACE_DIRECTORY");` | the glue of gated_files_tool: no test runs the binary without --workspace; gated_files_test covers the library it calls |
| `tools/style_matchers/switch_exhaustive_bad.cc` | `(no coverage record)` | the fixture is input of clang-tidy's matchers in style_checks_test (as every matcher fixture): compiled for the matcher and never linked or run, so no instrumented binary contains it |
| `tools/style_matchers/switch_exhaustive_good.cc` | `(no coverage record)` | the fixture is input of clang-tidy's matchers in style_checks_test (as every matcher fixture): compiled for the matcher and never linked or run, so no instrumented binary contains it |
| `tools/style_matchers/kept_element_address_bad.cc` | `(no coverage record)` | the fixture is input of clang-tidy's matchers in style_checks_test (as every matcher fixture): compiled for the matcher and never linked or run, so no instrumented binary contains it |
| `tools/style_matchers/kept_element_address_good.cc` | `(no coverage record)` | the fixture is input of clang-tidy's matchers in style_checks_test (as every matcher fixture): compiled for the matcher and never linked or run, so no instrumented binary contains it |
| `tools/style_matchers/function_pointer_bad.cc` | `(no coverage record)` | the fixture is input of clang-tidy's matchers in style_checks_test (as every matcher fixture): compiled for the matcher and never linked or run, so no instrumented binary contains it |
| `tools/style_matchers/function_pointer_good.cc` | `(no coverage record)` | the fixture is input of clang-tidy's matchers in style_checks_test (as every matcher fixture): compiled for the matcher and never linked or run, so no instrumented binary contains it |
| `tools/style_matchers/optional_ref_argument_bad.cc` | `(no coverage record)` | the fixture is input of clang-tidy's matchers in style_checks_test (as every matcher fixture): compiled for the matcher and never linked or run, so no instrumented binary contains it |
| `tools/style_matchers/optional_ref_argument_good.cc` | `(no coverage record)` | the fixture is input of clang-tidy's matchers in style_checks_test (as every matcher fixture): compiled for the matcher and never linked or run, so no instrumented binary contains it |
| `tools/style_matchers/program_output_bad.cc` | `(no coverage record)` | the fixture is input of clang-tidy's matchers in style_checks_test (as every matcher fixture): compiled for the matcher and never linked or run, so no instrumented binary contains it |
| `tools/style_matchers/program_output_good.cc` | `(no coverage record)` | the fixture is input of clang-tidy's matchers in style_checks_test (as every matcher fixture): compiled for the matcher and never linked or run, so no instrumented binary contains it |
| `tools/style_matchers/banned_libc_bad.cc` | `(no coverage record)` | the fixture is input of clang-tidy's matchers in style_checks_test (as every matcher fixture): compiled for the matcher and never linked or run, so no instrumented binary contains it |
| `tools/style_matchers/banned_libc_good.cc` | `(no coverage record)` | the fixture is input of clang-tidy's matchers in style_checks_test (as every matcher fixture): compiled for the matcher and never linked or run, so no instrumented binary contains it |
| `tools/style_matchers/status_without_builder_bad.cc` | `(no coverage record)` | the fixture is input of clang-tidy's matchers in style_checks_test (as every matcher fixture): compiled for the matcher and never linked or run, so no instrumented binary contains it |
| `tools/style_matchers/status_without_builder_good.cc` | `(no coverage record)` | the fixture is input of clang-tidy's matchers in style_checks_test (as every matcher fixture): compiled for the matcher and never linked or run, so no instrumented binary contains it |
| `tools/style_matchers/adl_hook_not_hidden_bad.cc` | `(no coverage record)` | the fixture is input of clang-tidy's matchers in style_checks_test (as every matcher fixture): compiled for the matcher and never linked or run, so no instrumented binary contains it |
| `tools/style_matchers/adl_hook_not_hidden_good.cc` | `(no coverage record)` | the fixture is input of clang-tidy's matchers in style_checks_test (as every matcher fixture): compiled for the matcher and never linked or run, so no instrumented binary contains it |
| `tools/style_matchers/context_not_first_bad.cc` | `(no coverage record)` | the fixture is input of clang-tidy's matchers in style_checks_test (as every matcher fixture): compiled for the matcher and never linked or run, so no instrumented binary contains it |
| `tools/style_matchers/context_not_first_good.cc` | `(no coverage record)` | the fixture is input of clang-tidy's matchers in style_checks_test (as every matcher fixture): compiled for the matcher and never linked or run, so no instrumented binary contains it |
| `tools/style_matchers/static_new_state_bad.cc` | `(no coverage record)` | the fixture is input of clang-tidy's matchers in style_checks_test (as every matcher fixture): compiled for the matcher and never linked or run, so no instrumented binary contains it |
| `tools/style_matchers/static_new_state_good.cc` | `(no coverage record)` | the fixture is input of clang-tidy's matchers in style_checks_test (as every matcher fixture): compiled for the matcher and never linked or run, so no instrumented binary contains it |
| `tools/style_matchers/syscalls_helper_bad.cc` | `(no coverage record)` | the fixture is input of clang-tidy's matchers in style_checks_test (as every matcher fixture): compiled for the matcher and never linked or run, so no instrumented binary contains it |
| `tools/style_matchers/syscalls_helper_good.cc` | `(no coverage record)` | the fixture is input of clang-tidy's matchers in style_checks_test (as every matcher fixture): compiled for the matcher and never linked or run, so no instrumented binary contains it |
| `tools/ci_test_driver_main.cc` | `if (environment.ok()) {` | /proc/self/environ of the process unreadable: the driver ends with that error before it runs a job (it says which job); no test can make a process's own environment unreadable |
| `tools/ci_test_driver_main.cc` | `if (started.ok()) started = dcfs::CiEnterWorkspace(variables);` | the false side is the unreadable environment of the line above, which ends the driver with its error; no test can make it so |
| `tools/install_hooks.cc` | `std::string_view option = args.size() > 1 ? args[1] : "";` | the form with no option installs into the checkout it is run in: only githooks_test.py (Python, not instrumented) runs it, the instrumented tests run `--guard-main` and the usage errors |
| `tools/install_hooks.cc` | `if (args.size() > 2 \|\| (!option.empty() && option != "--guard-main")) {` | the false side of `!option.empty()` is the form with no option, which installs into the checkout it is run in: only githooks_test.py (Python, not instrumented) runs it; the instrumented tests run `--guard-main` and the usage errors |
| `tools/install_hooks.cc` | `if (absl::IsNotFound(removed)) removed = absl::OkStatus();` | the old history_gate.sh is absent in every test; one that exists and cannot be removed (unlink fails other than NotFound) needs a hooks directory the test cannot make unremovable as root |
| `tools/install_hooks.cc` | `RETURN_IF_ERROR(removed);` | the error of an unlink that fails other than NotFound: as the line above |
| `tools/weakens_lists.cc` | `if (!entry.has_value() \|\| entry->key.empty()) {` | no kind of expectation file gives an entry with an empty key once the whitespace of its line is stripped; the guard is for a kind that would |
| `tools/style_matchers/const_local_value_bad.cc` | `(no coverage record)` | the fixture is input of clang-tidy's matchers in style_checks_test (as every matcher fixture): compiled for the matcher and never linked or run, so no instrumented binary contains it |
| `tools/style_matchers/const_local_value_good.cc` | `(no coverage record)` | the fixture is input of clang-tidy's matchers in style_checks_test (as every matcher fixture): compiled for the matcher and never linked or run, so no instrumented binary contains it |
| `tools/style_matchers/tidy_bad.cc` | `(no coverage record)` | the fixture is input of clang-tidy's matchers in style_checks_test (as every matcher fixture): compiled for the matcher and never linked or run, so no instrumented binary contains it |
| `tools/style_matchers/tidy_good.cc` | `(no coverage record)` | the fixture is input of clang-tidy's matchers in style_checks_test (as every matcher fixture): compiled for the matcher and never linked or run, so no instrumented binary contains it |
| `tools/style_matchers/failure_dropped_bad.cc` | `(no coverage record)` | the fixture is input of clang-tidy's matchers in style_checks_test (as every matcher fixture): compiled for the matcher and never linked or run, so no instrumented binary contains it |
| `tools/style_matchers/failure_dropped_good.cc` | `(no coverage record)` | the fixture is input of clang-tidy's matchers in style_checks_test (as every matcher fixture): compiled for the matcher and never linked or run, so no instrumented binary contains it |
| `tools/style_matchers/failure_dropped_bad.cc` | `bedrock::LogIfFailed(` | a line of a matcher fixture, which is compiled for the matcher and never run: a coverage run that builds the fixture records the line with no hit |
| `tools/style_matchers/failure_dropped_good.cc` | `bedrock::LogIfFailed(` | a line of a matcher fixture, which is compiled for the matcher and never run: a coverage run that builds the fixture records the line with no hit |
| `tools/style_matchers/failure_dropped_good.cc` | `"the coarse clock reads zero");` | a line of a matcher fixture, which is compiled for the matcher and never run: a coverage run that builds the fixture records the line with no hit |
| `tools/style_matchers/dcfs_qualified_inside_dcfs_bad.cc` | `(no coverage record)` | the fixture is input of clang-tidy's matchers in style_checks_test (as every matcher fixture): compiled for the matcher and never linked or run, so no instrumented binary contains it |
| `tools/style_matchers/dcfs_qualified_inside_dcfs_bad.cc` | `bedrock::Shared()` | a line of a matcher fixture, which is compiled for the matcher and never run: a coverage run that builds the fixture records the line with no hit |
| `tools/style_matchers/dcfs_qualified_inside_dcfs_good.cc` | `(no coverage record)` | the fixture is input of clang-tidy's matchers in style_checks_test (as every matcher fixture): compiled for the matcher and never linked or run, so no instrumented binary contains it |
| `tools/style_matchers/dcfs_qualified_inside_dcfs_good.cc` | `int OfDcfs() { return dcfs::Helper(); }` | a line of a matcher fixture, which is compiled for the matcher and never run: a coverage run that builds the fixture records the line with no hit |
| `tools/style_matchers/dcfs_qualified_inside_dcfs_good.cc` | `bedrock::Shared()` | a line of a matcher fixture, which is compiled for the matcher and never run: a coverage run that builds the fixture records the line with no hit |
| `tools/style_matchers/raw_fd_access_bad.cc` | `(no coverage record)` | the fixture is input of clang-tidy's matchers in style_checks_test (as every matcher fixture): compiled for the matcher and never linked or run, so no instrumented binary contains it |
| `tools/style_matchers/raw_fd_access_good.cc` | `(no coverage record)` | the fixture is input of clang-tidy's matchers in style_checks_test (as every matcher fixture): compiled for the matcher and never linked or run, so no instrumented binary contains it |
| `tools/style_matchers/thin_syscall_twin_bad.cc` | `(no coverage record)` | the fixture is input of clang-tidy's matchers in style_checks_test (as every matcher fixture): compiled for the matcher and never linked or run, so no instrumented binary contains it |
| `tools/style_matchers/pointer_without_nullability_bad.cc` | `(no coverage record)` | the fixture is input of clang-tidy's matchers in style_checks_test (as every matcher fixture): compiled for the matcher and never linked or run, so no instrumented binary contains it |
| `tools/style_matchers/status_uninitialized_bad.cc` | `(no coverage record)` | the fixture is input of clang-tidy's matchers in style_checks_test (as every matcher fixture): compiled for the matcher and never linked or run, so no instrumented binary contains it |
| `tools/style_matchers/absent_value_default_bad.cc` | `(no coverage record)` | the fixture is input of clang-tidy in style_matchers_test (as every matcher fixture): compiled for the matcher and never linked or run, so no instrumented binary contains it |
| `tools/style_matchers/absent_value_default_good.cc` | `(no coverage record)` | the fixture is input of clang-tidy in style_matchers_test (as every matcher fixture): compiled for the matcher and never linked or run, so no instrumented binary contains it |
| `bench/dcfs_bench.cc` | `if (!BackingFstatat(DirFd::kCwd, p).ok()) {` | a stat that fails under a benchmark is a broken dcfs, which fails the guest test that runs the benchmark |
| `bench/dcfs_bench.cc` | `Start(Cfg().dcfs, Cfg().src, db, mnt, {}).ok()` | a dcfs that does not mount again under BM_Startup or BM_Recovery fails the guest test that runs them; a first start that fails is covered by dcfs_bench_args_test |
| `bench/dcfs_bench.cc` | `BackingFstatat(DirFd::kCwd, mnt` | a stat that fails through the mount just made is a broken dcfs, which fails the guest test that runs the benchmark |
| `bench/dm_delay.cc` | `BackingMkdirat(DirFd::kCwd, "/dev/mapper", kDirMode).IgnoreError();` | the fallback for a guest whose devtmpfs does not make /dev/mapper/control; ours all do |
| `bench/dm_delay.cc` | `BackingMknodat(DirFd::kCwd, "/dev/mapper/control",` | the same fallback |
| `bench/dm_delay.cc` | `return BackingOpenat(DirFd::kCwd, "/dev/mapper/control", O_RDWR);` | the same fallback |
| `bench/process.cc` | `ASSIGN_OR_RETURN(` | the error sides of fork(2), of the open of /proc/self/mountinfo and of pidfd_open(2) of a child not yet waited for: each fails only for a full process or descriptor table or kernel memory, and no test lowers either |
| `bench/process.cc` | `absl::FPrintF(stderr, "drop_caches: wrote %zu of 1 byte: %s\n",` | a write of one digit from 1 to 3 to a drop_caches that root has opened is taken whole (fs/drop_caches.c) |
| `bench/process.cc` | `n.ok() ? *n : size_t{0}, n.status().ToString());` | the arguments of that message |
| `tools/base/progress.cc` | `return printed >= 0 && std::fflush(stdout) == 0 ? 0 : 1;` | the never-taken branch is a standard output that refuses the line; the C programs of the guests that call this have the console, and none is given a full one |
| `tools/toolchain_hermetic_filter.cc` | `(no coverage record)` | the program the `cc_toolchain_probe` genrule runs on the executor; no instrumented binary links it. What it does is in `tools/toolchain_hermetic.cc`, which toolchain_hermetic_test covers |
| `tools/act_launcher_main.cc` | `ASSIGN_OR_RETURN(std::string here, dcfs::syscalls::getcwd());` | getcwd(2) fails only in a directory that has been removed; the launcher starts in the repository or in its runfiles |
| `tools/act_launcher_main.cc` | `ASSIGN_OR_RETURN(dcfs::ProgramRun` | the error side of starting /usr/bin/env, which fails only for a full process or descriptor table or a host without env(1); a program that env does not find is an exit status, which act_launcher_test covers |
| `bedrock/context_switches.cc` | `ASSIGN_OR_RETURN(` | the perf buffer is not mapped only without kernel memory, or over the limit on locked pages, from which `CAP_IPC_LOCK` frees the daemon; a test that refuses `mmap(2)` ends AddressSanitizer's allocator (F1045) |
| `fusewire/proc_dir.cc` | `while (true) {` | ReadFileBeneath's loop, whose false side `true` has not; it is left only by its returns |
| `fusewire/proc_dir.cc` | `return theirs.st_dev == user_namespace_dev_ &&` | the never-taken branch is another device: every namespace's inode is of the kernel's one nsfs, whose device number is one; the inode numbers, compared next, are tested both ways |
| `tools/approved_macros_main.cc` | `ASSIGN_OR_RETURN(environment, dcfs::ReadEnvironment());` | the glue of approved_macros: /proc/self/environ unreadable does not happen on a Linux that has /proc |
| `tools/sbom/sbom_main.cc` | `ASSIGN_OR_RETURN(environment, dcfs::ReadEnvironment());` | the glue of sbom: /proc/self/environ unreadable does not happen on a Linux that has /proc |
| `tools/sbom/sbom_main.cc` | `ASSIGN_OR_RETURN(struct timespec now,` | clock_gettime(2) of CLOCK_REALTIME fails only for a bad pointer or an unknown clock |
| `tools/sbom/fake_git.cc` | `ASSIGN_OR_RETURN(` | the fake git of sbom_tool_test: its own setup failing (its environment, or the pins it is given) fails the test that runs it; nothing injects that |
| `tools/sbom/sbom.cc` | `builder.view().get(quoted) != simdjson::SUCCESS) {` | a string_builder that holds valid UTF-8 has no view only when it could not allocate; text that is not UTF-8 is tested |
| `tools/sbom/sbom.h` | `const DebianPackage &) = default;` | the report counts no false result of this defaulted comparison, though sbom_test compares packages that differ in each of the four fields |
| `tools/module_file.cc` | `while (true) {` | the false branch of an infinite loop does not exist (each reads tokens until it returns at the end of the call or of the text) |
| `tools/gpl_link.cc` | `switch (license.verdict) {` | the switch names every LicenseVerdict, so -Wswitch fails the build if one is added unhandled; its no-match edge is taken only by a value outside them |
| `tools/banned_symbols.cc` | `if (!via.has_value() \|\| !GlobMatches(*via, function)) continue;` | UseWholeLines has returned already if one of the lines has no `via`; the test of it is there for the read of the optional behind it |
| `tools/style/function_listing.cc` | `friend auto operator<=>(const Event &, const Event &) = default;` | the report counts no hit of this defaulted comparison, though the set that puts the events in order calls it for each one |
| `tools/style/function_listing.cc` | `switch (event.kind) {` | the switch names every EventKind, so -Wswitch fails the build if one is added unhandled; its no-match edge is taken only by a value outside them |
| `tools/style/fake_python.cc` | `ASSIGN_OR_RETURN(` | the fake Bazel of style_check_main_test: its own setup failing (its environment, or the answers it is given) fails the test that runs it; nothing injects that |
| `tools/style/tidy_output.h` | `friend auto operator<=>(const StyleFinding &, const StyleFinding &) = default;` | the report counts no hit of this defaulted comparison, though the set that keeps each finding once calls it for each one |
| `tools/style/scoped_check.cc` | `ASSIGN_OR_RETURN(ProgramRun run, RunProgram(argv.front(), argv, capture,` | RunProgram fails only when socketpair(2), fork(2), poll(2), read(2), send(2) or waitpid(2) does, which no test of this tool injects; the failing exit and the death by signal of the program are tested |
| `tools/diff_coverage/check_main.cc` | `ASSIGN_OR_RETURN(dcfs::ProgramRun run,` | RunProgram fails only when socketpair(2), fork(2), poll(2), read(2), send(2) or waitpid(2) does, which no test of this tool injects; the failing exit status of the same calls and a missing program are tested (check_test) |
| `tools/google_section_main.cc` | `ASSIGN_OR_RETURN(dcfs::ProgramRun run,` | RunProgram fails only for a full descriptor table or kernel memory; a pandoc that is missing or fails is a wait status, which rule_programs_test covers |
| `tools/write_or_check.cc` | `ASSIGN_OR_RETURN(Environment environment, ReadEnvironment());` | /proc/self/environ unreadable does not happen on a Linux that has /proc |
| `tools/diff_coverage/check_main.cc` | `ASSIGN_OR_RETURN(Environment environment, dcfs::ReadEnvironment());` | /proc/self/environ unreadable does not happen on a Linux that has /proc |
| `tools/style/style_check_main.cc` | `ASSIGN_OR_RETURN(Environment environment, dcfs::ReadEnvironment());` | /proc/self/environ unreadable does not happen on a Linux that has /proc |
| `tools/sqlite_proof/module_text.cc` | `ASSIGN_OR_RETURN(std::vector<std::string> arguments,` | SplitAtCommas fails only on an open bracket, and the line before has found the closing one of this list, so what is between them has none; an open bracket in the types and one in the list are tested (module_text_test) |
| `tools/mutation/fixture.cc` | `(no coverage record)` | the fixture is input of cpp_mutants_test, which has the pinned clang print its AST and runs the mutation operators on that; nothing links or runs it, so no instrumented binary contains it |
| `tools/mutation/candidates.cc` | `ASSIGN_OR_RETURN(std::vector<std::string> names, ListNames(directory));` | the module of this directory was just read, so it can be listed; only a directory that another program deletes in between fails here |
| `tools/mutation/command_harness.cc` | `ASSIGN_OR_RETURN(TestRepository repository,` | the harness of the command tests: git init failing in a directory just made fails the test that asked for it; nothing injects that |
| `tools/mutation/cpp_operators.cc` | `switch (which) {` | the two switches name every CppOperator, so -Wswitch fails the build if one is added unhandled; their no-match edge is taken only by a value outside them |
| `tools/mutation/fake_program_host.cc` | `ASSIGN_OR_RETURN(std::string program,` | the fake host of the command tests: chmod, git, rm or tar missing on the executor fails the test that needs it; nothing injects that |
| `tools/mutation/mutate_commands.cc` | `ASSIGN_OR_RETURN(mutants, MutantsOfGroup(found, entries, *group));` | it fails only for two mutants of one key and nth, and the finders count the nth of each key; selection_test covers the failure itself |
| `tools/mutation/mutate_main.cc` | `ABSL_FLAG(` | a flag is a constant that ABSL_FLAG makes, with functions the compiler alone evaluates; llvm-cov gives their count of zero to each line from the first flag to the body of the first function, and mutate_main_test runs the program with and without flags |
| `tools/mutation/mutate_main.cc` | `          "` | a flag is a constant that ABSL_FLAG makes, with functions the compiler alone evaluates; llvm-cov gives their count of zero to each line from the first flag to the body of the first function, and mutate_main_test runs the program with and without flags |
| `tools/mutation/mutate_main.cc` | `// chosen: ` | a flag is a constant that ABSL_FLAG makes, with functions the compiler alone evaluates; llvm-cov gives their count of zero to each line from the first flag to the body of the first function, and mutate_main_test runs the program with and without flags |
| `tools/mutation/mutate_main.cc` | `// NOLINTEND(misc-use-internal-linkage)` | a flag is a constant that ABSL_FLAG makes, with functions the compiler alone evaluates; llvm-cov gives their count of zero to each line from the first flag to the body of the first function, and mutate_main_test runs the program with and without flags |
| `tools/mutation/mutate_main.cc` | `namespace {` | a flag is a constant that ABSL_FLAG makes, with functions the compiler alone evaluates; llvm-cov gives their count of zero to each line from the first flag to the body of the first function, and mutate_main_test runs the program with and without flags |
| `tools/mutation/mutate_main.cc` | `std::string VariableOr(const Environment &environment, std::string_view name,` | a flag is a constant that ABSL_FLAG makes, with functions the compiler alone evaluates; llvm-cov gives their count of zero to each line from the first flag to the body of the first function, and mutate_main_test runs the program with and without flags |
| `tools/mutation/mutate_main.cc` | `                       std::string_view otherwise) {` | a flag is a constant that ABSL_FLAG makes, with functions the compiler alone evaluates; llvm-cov gives their count of zero to each line from the first flag to the body of the first function, and mutate_main_test runs the program with and without flags |
| `tools/mutation/mutate_main.cc` | `ASSIGN_OR_RETURN(dcfs::FileDescriptor signals,` | signalfd(2) of a valid mask fails only for a full descriptor table or kernel memory |
| `tools/mutation/mutate_main.cc` | `ASSIGN_OR_RETURN(Environment environment, dcfs::ReadEnvironment());` | /proc/self/environ unreadable does not happen on a Linux that has /proc |
| `tools/mutation/mutate_main.cc` | `ASSIGN_OR_RETURN(timespec now,` | clock_gettime(2) of CLOCK_MONOTONIC fails only for a bad pointer or an unknown clock |
| `tools/mutation/mutate_main.cc` | `ASSIGN_OR_RETURN(struct statfs disk,` | the copy of the tree was just made in this directory, so statfs(2) of it answers |
| `tools/mutation/scratch_tree.cc` | `if (!removed.ok() && !absl::IsNotFound(removed)) return removed;` | the edge of an entry that is not found needs another program to delete it between the listing and the unlink; the removal and the error are covered |
| `tools/mutation/test_repository.cc` | `ASSIGN_OR_RETURN(std::string git, ResolveProgram("git", ScriptEnv("PATH")));` | the repository of the command tests: git missing on the executor fails the test that needs it; nothing injects that |
| `tools/mutation/test_repository.cc` | `ASSIGN_OR_RETURN(ScriptOutcome run,` | RunScript fails only when a pipe, fork(2) or waitpid(2) does; a git that fails is an exit status, which command_harness_test covers |
| `tools/repo_shape/git_files.cc` | `ASSIGN_OR_RETURN(` | RunProgram fails only when a pipe, fork(2) or waitpid(2) does; a git that fails is the case below it, which git_files_test has |
| `tools/repo_shape/repo_shape_main.cc` | `ASSIGN_OR_RETURN(auto environment, dcfs::ReadEnvironment());` | /proc/self/environ unreadable does not happen on a Linux that has /proc |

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
  Guard: `tools/coverage_gate.cc` fails on any branch count of 3 * 2^30 or more,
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
  llvm-cov assumes when it derives a region's count from the others
  (`false = condition - true`): a branch after the fork gets a negative count, a
  line `2^64-1`. Measured in `notes/coverage-fork-artifacts-2026-10-09.md`: 22
  forks in `mount_dcfs_test` gave -21 to -27 on seven branches; the same test
  with `%m.profraw` (no continuous mode: the child works on a private copy of
  the counters) gave none; a 25-line program with this shape shows it with one
  fork. Not a lost update (atomic counters do not help), not the helper that
  execs mount(8) (it is not instrumented), not a truncated profile. Fix: no
  function returns in both processes. `bedrock/fork_split.h`'s
  `ForkSplit(child, parent)` runs the child's side in the child and returns its
  value there, and runs the parent's side, which exits, in the parent;
  `ForkDaemon` returns the daemon's reporter in the child only and the wrapper
  exits inside it. `ForkSplit` is not instrumented (it is the one function that
  returns twice). Guards: `test/qemu/scripts/cov-lcov.sh` fails a test whose
  lcov has a count of 2^31 or more and names the lines (so `bazel coverage` of
  the one test shows it, not only the combined report), and
  `//test/qemu:coverage_pipeline_test` runs a fixture that forks both ways (it
  must be refused when a function returns twice, and accepted, with every count
  1, through `ForkSplit`). A new fork that returns in both processes needs the
  same shape. Not fixed: the fork of `bench/process.cc`, whose child never
  returns (it execs or exits) but whose `fork()` wrapper does: it cannot go
  negative, and its parent-leg branch (`child == 0` false) reads 0 although it
  ran (an undercount of two branches).
- **A fork whose child execs, inline** (found in the Mechanization pass of
  2026-12-19: `bazel coverage` of `//test/qemu:fault_freeze_test` and its UML
  targets, `tools/base/testutil.c` `sync-point`, line count 2^64-1 and two branch
  counts 4294967295, 3 of 3 runs). The same artifact as the one above, with
  a child that never returns: the child bumps the caller's counters in the
  shared profile and execs, so the caller's continuation, derived as entry
  minus the child's branch, goes negative. Fix: the function boundary: the
  child's whole life is in a function that is not the one whose parent side
  continues (`fork_exec` in `tools/base/testutil.c`; its
  `no_profile_instrument_function` only keeps the child's zero lines out of
  the report). `//test/qemu:coverage_pipeline_test` guards the shapes of its
  fixture (the inline one refused, the separate function accepted), not
  testutil.c; a caller of `testutil sync-point` under `bazel coverage` does
  (e.g. `//test/qemu:fault_freeze_test`). The same inline shape remains in
  `dcfs/umount_helper.cc` (RunUmount) and `bedrock/subprocess.cc` (RunProgram).
- **A defaulted operator<=>** (found 2026-12-27 in `tools/style`: a branch count
  of 12884899944 in CI run 52032925153, and the same in a run on BuildBuddy).
  Clang 22 gives every member's "are they unequal" the same place in the source,
  so their counts are added up: 648 calls that compared three members gave 1944
  true and 648 - 1944 false. It is negative in every run, as soon as the
  members are mostly equal. A defaulted operator== is counted the same way. Fix:
  compare `std::tie` of the members, and make `==` of `<=>`.
- **Line and branch status that depends on scheduling** (FORGET vs
  BATCH_FORGET, the session loop's read-ahead and `-EINTR` paths, the daemon's
  shutdown path): not artifacts of the tooling but of the tests, listed in
  `notes/coverage-determinism-2026-10-08.md` (steps 26.14b and later).

Debugging knobs of the harness (`test/qemu/scripts/run-qemu.sh`, for use
with `bazel coverage --test_env=...`): `DCFS_KEEP_PROFRAW=1` keeps each test's
raw and merged profiles as undeclared outputs (`test.outputs/profraw/`, for
`llvm-profdata show --counts` and `llvm-cov export`); `DCFS_FORCE_CPUS=<n>`
overrides the guest's vCPU count.
