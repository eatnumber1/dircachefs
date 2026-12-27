// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The history gate (tools/history_gate.h): the protections of AGENTS.md that
// compare a change with main, which no hermetic Bazel test can see.

//   history_gate [--local] [--record-in REPO] BASE TIP
//   history_gate [--local] --pushed BEFORE TIP        (CI, a push)
//   history_gate [--local] --pull-request BEFORE TIP  (CI, a pull request)
//   history_gate [--local] [--record-in REPO] --before-tests BASE TIP
//                                          (what precedes the tests)

// Bazel runs on BuildBuddy (.bazelrc's --config=remote) unless --local says
// to run it all here (every invocation then carries --config=local, which
// beats a remote default of the machine's own rc): a runner without a
// BuildBuddy key (GitHub's) has KVM for the guest tests instead (russ,
// 2026-12-11). Run remotely with no key, the gate says so (no verdict, exit 2).

// CI's modes pick BASE. A pull request, a new branch (an all-zero BEFORE) or a
// BEFORE the clone lacks is judged from where TIP left origin/main (`git
// merge-base`), so that every commit it adds is judged; a push whose BEFORE is
// no ancestor of TIP rewrote the branch and is refused, since main only
// fast-forwards (AGENTS.md).

// TIP must descend from BASE with no merge commit between. The stages run in
// three groups, cheapest first (russ, 2026-12-24: the cheap refusals within a
// minute or two, and the uncovered lines before the long run):
//
// Group 1, over BASE..TIP, once, not once per commit; they all run, every
// refusal is said, and if there is one the gate ends there, before the run
// set:
//   - the tools built at BASE;
//   - //tools:commit_subjects: every commit names its co-author (a
//     `Co-Authored-By:` trailer, N/A if none);
//   - //tools:gated_files_tool: the coverage baseline never drops (a raise
//     cites a run in a `Coverage-run:` line);
//   - //tools:weakens_tool: a commit that deletes a test case or changes an
//     expected value carries a `Weakens: REASON` trailer;
//   - //tools:grows_tool: a commit that adds a row to a list that only shrinks
//     (a `# shrink-only:` line in its header), or raises a count in one,
//     carries a `Grows: PATH REASON` trailer naming it (tools/grows.h);
//   - no `Weakens:` entry gives a reason that waives a lost test to a label
//     that does not come first (dcfs::MisplacedWaiver), or gives it in a wrong
//     form (dcfs::UnusableWaivers): it waives nothing.
//
// Group 2, at TIP, in the order that brings the verdicts soonest. A refusal,
// here and in the groups after, is said whole, text and fix, the moment it is
// known (`REFUSED so far:`: a session starts mending at the first it sees), the
// stages of the group go on, and the gate ends after the group with all its
// refusals once more, and a line that says the range's build, coverage and
// tests were not judged: they take minutes, and one landing runs at a time.
// Only --before-tests goes on to the coverage stages. A stage with
// no verdict (exit 2) ends the gate at once, as does a tree that the tree
// checks cannot build:
//   - the untagged targets that depend on the static analyzer's library
//     (tools/analyzer_dependents.h, F4024), as CI's test driver refuses them:
//     one to three `bazel query` calls at TIP, on every range and in CI's modes
//     too;
//   - the named tree checks of kAfterExtra, at TIP (not in CI's modes, see
//     below): they need no build of the product, and one that fails is a
//     refusal, with all their failures;
//   - the run set: a test that AFTER would run at BASE and does not at TIP is
//     refused unless a `Weakens:` entry names it and gives a reason that holds
//     (TIP's list of tests is kept as soon as this comparison finds nothing
//     lost, see RunSetStage).
//
// The coverage stages and group 3 then run side by side, since each has a Bazel
// server of its own (BothHalves): the first in a process forked for them, whose
// refusals join the gate's when it ends. The range passes only if both do, and
// a refusal of one does not stop the other. CI's modes and --before-tests have
// the coverage stages alone (CoverageAlone),
// after a build of every target of the tree (not in CI's modes), which
// otherwise is AFTER's to do.
//
// The coverage stages, at TIP:
//   - the analysis of the tree under coverage (docs/coverage.md, "The analysis
//     of the tree"), on every range: at TIP, CI's `bazel coverage` with
//     --nobuild over the tests AFTER runs. A tree that cannot be analysed
//     fails CI's coverage job, which no build of the tests of a changed tools/
//     file reads (F1609). It runs in CI's modes and with --local too;
//   - CI's coverage set (docs/coverage.md, "The coverage set"), only for a
//     range that changes an option of the coverage build in .bazelrc
//     (dcfs::CoverageOptions): every other stage runs the plain build, or the
//     tests of the changed lines alone. Not in CI's modes;
//   - diff coverage, a subset of CI's check by construction (docs/coverage.md,
//     "Diff coverage"): for the changed .cc, .h and .c files of tools/
//     (not tools/agents/ nor tools/kernel_bugs/), .cc and .h files of dcfs/
//     (its own tests first; the others that depend on them, nearly every
//     guest, only if those leave a changed line uncovered) and of bench/
//     (judged by the host tests and the bench_ guests alone: the other guests
//     run its helper subcommands at most), one `bazel coverage
//     --config=presubmit` of the tests CI's coverage job would run for them
//     (guest tests included), then the check's own run over those files. A file
//     none of whose tests CI runs (no test, only HOST_ONLY ones, or only large
//     ones) has no record in CI either and is left to it, with a line saying
//     why. It costs a coverage run, and only a range that changes such a file
//     pays it. The check is BASE's (//tools/diff_coverage:check). Not in CI's
//     modes, see below.
//
// Group 3, at TIP, once groups 1 and 2 passed:
//   - every test of //tools (kToolTests; not in CI's modes), but for the few
//     that Bazel never caches (tagged external) and those that need an action
//     of minutes (tagged slow-build), which are left to AFTER. They
//     are quick and refuse many ranges, so one that fails, or does not build,
//     ends the gate at once, and the coverage stages with it. They run beside
//     these, on the server of AFTER, which then finds them in Bazel's cache: a
//     range that passes hardly waits for them;
//   - the manual formal model checks the range affects (FormalModels): the
//     manual tests that depend on a .tla or .cfg under formal/ the range
//     changed (every manual one if a BUILD file or .bzl under formal/, a file
//     of third_party/tlaplus/ or the pin of the TLC jar in MODULE.bazel
//     changed), found by one query and run as further labels of AFTER's first
//     invocation (AFTER's targets leave out the manual ones, and `bazel test`
//     runs a manual test that is named): the models and the tests of the tree
//     take the longer of the two, not their sum, on the executors. A failed
//     model refuses the range by its own name, a model Bazel says nothing of
//     is no pass, and none of them is in the run set or the list kept of it;
//   - the kernel variants of the guest tests whose own source the range
//     changed (KernelVariants): every guest test has variants on two more
//     kernels (test/qemu/kernel_variants.bzl), which only the night's run and
//     the push set run, so a changed test could be green here and red on
//     another kernel. The files the range adds or changes under test/ and in
//     the testonly/ directories of bedrock/, dcfs/ and fusewire/ that a target
//     names (not BUILD files, .bzl and .md)
//     bring the variants that depend on them, found by one query of the
//     variants' dependencies (cut to the repository's own) and a search in
//     process; they run as further labels of AFTER's first invocation, as the
//     formal ones do. A file that more than kVariantLimit variants depend on
//     runs none, and is printed with the command to run them by hand. A
//     variant that Bazel skips as incompatible with the platform is left out
//     by name, since naming it would end the run, and so is one tagged
//     no-remote-exec, which has no verdict in the remote part; one whose test
//     is manual, which the gate runs on no kernel, is left to the night, by
//     name too; a changed
//     file's test that has no variant on a kernel
//     (test/qemu/kernel_not_on.txt) is named, and refuses nothing. A failed
//     variant refuses the range by its own name, one with no verdict is no
//     pass, and none is in the run set or the kept list. A graph that lacks a
//     variant is no verdict: a file that no variant depends on cannot be told
//     from one the graph does not show. What did not run (a file over the
//     limit, a script that other scripts source: only a test's own script has
//     an edge to its variants) is said again right before the PASSED line, and
//     each gate that ran the stage keeps a line in
//     GIT_COMMON_DIR/dcfs-history-gate/kernel_variants.log (the variants run,
//     the seconds of the stage, the failed ones).
//     Not covered: a change of dcfs/ product code that breaks only on another
//     kernel (the push set and the night run it), and a variant that a BUILD
//     file or .bzl alone creates or changes.
//   - AFTER (not in CI's modes, see below): at TIP, `bazel test
//     --keep_going` of the test roots (tools/test_roots.bzl) and `//...`: the
//     tests build only what they need, so a library no test depends on could
//     break the build unseen (3d568d441's did), and `//...` builds every
//     target as CI's presubmit does (it leaves out the targets tagged
//     manual); a build failure refuses the range, naming the first few
//     targets. Every test passes, and a result Bazel serves
//     from its cache counts (russ, 2026-12-12: "Also, cached passes count").
//     The gate is only as green as main (russ, 2026-12-12: "I'll take your
//     recommendation."): a test that fails intermittently on main is a red
//     test on main and is fixed first.

// Whether each behaviour change has a test that fails without it is not the
// gate's to judge (russ, 2026-12-14: "Test-first becomes a review question:
// one reader checks that each behaviour change has a test that fails without
// it. Running every test on the tip and the weakening check stay.").
// CI's modes (--pushed and --pull-request) run everything above except diff
// coverage, which CI's coverage job runs over all changed files on the same
// push (and pull request), AFTER and the named checks of kAfterExtra, which
// presubmit runs there (tools/ci_push_jobs_test.cc pins that every one is
// in its run); presubmit, full, asan and ubsan run the tests, on runners
// with a cache. One runner with none got 75 of 1487 tests in 40 minutes (run
// 49463938087, cancelled at its limit), and the checks took 5690 s of the
// 5805 s of run 51099173520 (history's runner restores presubmit's disk cache
// alone, so it rebuilt style_checks_test's 4,321 actions). The gate says both
// were not run. On a push presubmit checks out the commit the gate judges as
// TIP (github.sha); on a pull request, GitHub's merge commit, not the head. A
// range passed so is no landing pass: it is never recorded, and --record-in
// is refused with the modes. The mode is what skips AFTER, not a flag, so no
// landing can skip it; the gate of BASE is handed the mode with the range.
// `--before-tests` (F4051, F4055) is a tool, not a step of a landing: it runs
// groups 1 and 2 over BASE..TIP in the lane (the tools built at BASE, the range
// checks, the run set, the analyzer's dependents, the tree checks, the analysis
// of the tree and diff coverage: the same code as the gate's stages), so that
// a worker knows what the gate would refuse before it takes a slot. No formal
// stage, no kernel variants and no AFTER, and no CPU group, since it is no
// landing. It records nothing and says so: its closing line is no "PASSED" (the
// main checkout's guard reads that); CI's modes are refused with it, and
// --record-in only says where to read the kept lists of passed gates (F4059),
// which it never writes. The gate that judges is BASE's, as for the whole gate,
// so the verdict is BASE's own; a BASE whose gate does not know the flag would
// run a whole gate for it, so that is said and nothing runs. Exit status as the
// gate's. A gate with no verdict (exit 2) ends at once.

// AFTER's whole-tree test run is two Bazel invocations (russ, 2026-12-12, the
// design note of that date, section 7): the tests that run on BuildBuddy
// (--test_tag_filters=-no-remote-exec), a remote run that runs nothing here;
// and then the no-remote-exec tests alone, which run here. Neither waits for
// another landing: the wrapper (tools/agents/bazel_gate.py) queues nothing.
// With --local there is one invocation. Each stage prints `history gate: time:
// STAGE N s`; the times are a report: no verdict reads them, and nothing here
// waits on a

// clock.

// It runs in the checkout it is started in (a lane, or CI's checkout): no new
// clone or worktree (AGENTS.md), and that checkout's Bazel output base stays
// warm. The checkout must be clean; the gate checks out other commits there
// and puts HEAD back when it ends. The gate that judges is BASE's, not the
// one started, which may be TIP's own: the started gate builds
// //tools:history_gate at BASE and runs it (a BASE that predates it, with
// tools/history_gate.sh, is judged by that script). The tools are built at
// BASE too, so a change cannot loosen its own checker. A pass is recorded as
// GIT_COMMON_DIR/dcfs-history-gate/passed/BASE..TIP (full ids), and with

// `--record-in REPO` in REPO's too: tools/githooks/reference-transaction reads
// it in the main checkout before main moves. The self-check
// (//tools:history_gate_test) sets HISTORY_GATE_TOOLS to a directory holding
// the tools, so that no Bazel builds them.

// CPU group (default mode only): so that a landing is not starved by the
// dozen Bazel commands of this machine, the gate asks the user's systemd once
// (`busctl`, StartTransientUnit) for a scope dcfs-landing-PID.scope, weight
// 300, holding itself and the lane's running Bazel servers (the output bases
// of the links bazel-out and bazel-coverage-out, by Bazel's pid file, and only
// a server whose working directory is the checkout). Whatever ends the gate,
// the servers still alive then go to dcfs-after-PID.scope, weight 100, in the
// slice where tools/agents/bazel_gate.py starts every lane's client. A call
// that fails is one line, and no verdict reads it. The gate of BASE, which it
// hands over to, is told by HISTORY_GATE_SCOPE and asks for none.

// Exit status: 0 passed, 1 refused, 2 no verdict (the gate could not run).

#include <fcntl.h>

#include <cstddef>
// include-cleaner attributes sigset_t and CLOCK_MONOTONIC to these headers.
#include <bits/time.h>
#include <bits/types/sigset_t.h>
// WEXITSTATUS: misc-include-cleaner attributes the POSIX macro to this C
// header (docs/style.md, "A POSIX macro").
// NOLINTNEXTLINE(modernize-deprecated-headers): the macro is defined here.
#include <stdlib.h>
// The signal names.
// NOLINTNEXTLINE(modernize-deprecated-headers): they are defined here.
#include <signal.h>
// The PR_ names.
#include <linux/prctl.h>
#include <sys/poll.h>
#include <sys/signalfd.h>
#include <sys/stat.h>
#include <sys/types.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <ctime>
#include <iterator>
#include <memory>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/base/nullability.h"
#include "absl/container/btree_map.h"
#include "absl/container/btree_set.h"
#include "absl/container/fixed_array.h"
#include "absl/container/flat_hash_map.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_replace.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "absl/time/time.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/dirents.h"
#include "bedrock/environment.h"
#include "bedrock/fd.h"
#include "bedrock/span_of.h"
#include "bedrock/status.h"
#include "bedrock/subprocess.h"
#include "bedrock/syscalls.h"
#include "bedrock/syscalls_process.h"
#include "tools/analyzer_dependents.h"
#include "tools/command_runner.h"
#include "tools/gate_child.h"
#include "tools/history_gate.h"
#include "tools/process_runner.h"
#include "tools/unchanged_lines.h"
#include "tools/weakens_lines.h"

namespace {

using Pairs = std::vector<std::pair<std::string, std::string>>;
namespace syscalls = dcfs::syscalls;

// What the gate runs at TIP before the whole tree, and not again: the checks
// that read the whole tree, named so that they run even if TIP tags them
// manual, and without the tag filter of the remote part (they are all tagged
// no-remote-exec). A refusal is a verdict too: they
// test with the flags of tree_flags.
constexpr auto kAfterExtra = std::to_array<std::string_view>(
    {"//tools:repo_shape_test", "//tools:format_test",
     "//tools:style_checks_test", "//tools:repo_shape_self_check_test",
     "//tools:gpl_link_test", "//tools:google_stubs_current_test",
     "//tools:test_scope_test", "//tools:totw_citations_test"});
// The tests of //tools, which run before the others: no list of those a range
// reaches, since Bazel serves the others from its cache. On 2026-12-26
// each took 40 s at most, but for the gate's own test (105 s), and they had
// refused 5 of the 14 gates that ended so in a day, after 374 to 2117 s.
constexpr char kToolTests[] = "//tools/...";
// The tools the gate builds at BASE, and the tool of the range checks that
// refuses with exit 3 (the others refuse with 1).
constexpr auto kBuiltTools = std::to_array<std::string_view>(
    {"weakens_tool", "gated_files_tool", "grows_tool", "commit_subjects"});
constexpr int kToolRefusal = 3;
// What a refusal of a push to main says: CI runs --pushed only on a push that
// already landed, so only russ can put main back (never-push.md).
constexpr char kPushedFix[] =
    "tell russ; only he pushes, and main on the remote must be put back "
    "(docs/rules/process/never-push.md)";
// The diff-coverage check, built at BASE when a range needs it (it refuses
// with exit 1, and its exit 2 is no verdict).
constexpr char kCoverageNoVerdict[] = "the coverage run gave no verdict";
// The link to the output path of coverage's own output base, which the wrapper
// has a coverage run leave in the checkout (bazel_gate.py, apart).
constexpr char kCoverageLink[] = "bazel-coverage-out";
constexpr char kDiffCoverageTool[] = "diff_coverage/check";
// How many errors of a failed analysis its refusal quotes: chosen, enough to
// show the cause, not the hundreds a broken macro makes.
constexpr size_t kErrorsShown = 3;
// The error line with which Bazel ends an analysis that succeeded under
// --nobuild (the coverage analysis stage).
constexpr char kNothingToRun[] =
    "Couldn't start the build. Unable to run tests";
// A tag no test has, and the error line with which Bazel ends a build that it
// leaves no test to run (the tree build stage).
constexpr char kNoTestFilter[] = "--test_tag_filters=dcfs-no-test-has-this-tag";
constexpr char kNoTestTargets[] =
    "No test targets were found, yet testing was requested";
// The tool that tells which added lines change no behaviour, built at BASE
// when a range needs it (it gives no refusal: any failure is no verdict).
constexpr char kUnchangedTool[] = "unchanged_lines";
// Which tests SelectToolTests asks for, in the reason when Bazel fails.
constexpr char kToolFiles[] = "of the changed files of tools/ and bench/";
constexpr int kNoRefusal = -1;
constexpr int kSubjectsRefusal = 1;
// What Bazel exits with when a test failed, and when a tag filter left no test
// to run (`bazel help test`, "Exit codes").
constexpr int kBazelTestsFailed = 3;
constexpr int kBazelNoTests = 4;
// What Bazel exits with when a remote execution failed (`bazel help test`,
// "Exit codes": a remote executor error).
constexpr int kBazelRemoteFailure = 34;
// What Bazel exits with when a build failed (`bazel help build`, "Exit
// codes").
constexpr int kBazelBuildFailed = 1;
// How many failed targets of the build of the tree a refusal names: chosen, a
// handful, with the count of the rest.
constexpr size_t kBuildFailuresShown = 5;
// Arguments: `--record-in REPO` is two words, and the range BASE TIP is two.
constexpr size_t kOptionWithValue = 2;
constexpr size_t kRangeArguments = 2;
// The length of `cd ` in Bazel's script.
constexpr size_t kCdPrefix = 3;
// Modes of what the gate writes: rwxr-xr-x for a directory or a program,
// rw-r--r-- for a file, as git creates them.
constexpr mode_t kExecutableMode = 0755;
constexpr mode_t kFileMode = 0644;
// Where a gate's scratch directory is made, and where the stale ones are.
constexpr std::string_view kScratchRoot = "/tmp";
// bash(1), "Exit Status": 128+N for a fatal signal N; the gate ends 143 on
// SIGTERM, 130 on SIGINT and 129 on SIGHUP.
constexpr int kSignalStatusBase = 128;
// A program that could not be run, as a shell reports it (bash(1), "Exit
// Status").
constexpr int kNotRun = 127;
// What a shell adds to the number of the signal that ended a program.
constexpr int kKilledBySignal = 128;
// The file in a checkout's git directory while a gate runs there.
constexpr char kRunningMark[] = "dcfs-gate-running";
// The environment variables the gate hands to the gate that judges.
constexpr char kJudgeVariable[] = "HISTORY_GATE_JUDGE";
constexpr char kHeadVariable[] = "HISTORY_GATE_HEAD";
constexpr char kCheckoutVariable[] = "HISTORY_GATE_CHECKOUT";
constexpr char kStartVariable[] = "HISTORY_GATE_T0";
constexpr char kToolsVariable[] = "HISTORY_GATE_TOOLS";
// Set in what the gate starts, to the name of the CPU group it made: a gate it
// hands over to is born in that group and asks for none.
constexpr char kScopeVariable[] = "HISTORY_GATE_SCOPE";
// The CPU weights of the landing's group and of the one the lane's servers
// leave it for (systemd.resource-control(5): 1 to 10000, 100 the default).
// The landing's is in the user manager's app.slice beside the slice of all
// lanes, whose weight is the default: a landing gets three quarters of what
// the two use and the lanes a quarter. At 1000 the lanes would get an
// eleventh, and Bazel's client kills a server that does not answer for 20 s
// (measured with Bazel 9.2.0; --connect_timeout_secs does not change it).
constexpr int kLandingCpuWeight = 300;
constexpr int kAfterCpuWeight = 100;
// The slice of the lanes (tools/agents/bazel_gate.py, lanes_slice).
constexpr std::string_view kLanesSlice = "app-dcfs_lanes.slice";
// Where Bazel writes the pid of its server, under the output base.
constexpr char kServerPidFile[] = "/server/server.pid.txt";
constexpr char kBeforeTestsFlag[] = "--before-tests";
// The most tests that depend on the files a range itself changes (outside
// dcfs/ and tools/, as BringsOwnTests says) that go to the first round of diff
// coverage, with dcfs's own: a change to guest/init or another file nearly
// every guest reads brings hundreds, which are left to the second round. The
// bound decides cost only, never the verdict: either way the same tests are
// measured when a line is left uncovered.
constexpr size_t kMostRangeTests = 40;
// The guests of the first batch of the second round of diff coverage; each
// batch after it is twice as large (40, 80, 160, ...). A line that a quick
// guest covers ends the round after the first, and a range that is truly
// refused takes few invocations (488 guests are four). The sizes decide cost
// only, never the verdict.
constexpr size_t kFirstBatchGuests = 40;
// How many actions the remote part of AFTER, or the tree build without it, has
// at BuildBuddy at once; .bazelrc's 64 is for every other command. It decides
// cost only: AFTER is the gate's longest part. A test that a stalled executor
// makes red at this number and not at 64 is the sign to go back to 64.
constexpr char kAfterJobs[] = "--jobs=100";
// What ends a refusal in the file the coverage stages leave for the gate, and
// what ends that file: no refusal holds a NUL.
constexpr char kRefusalEnd = '\0';
constexpr char kJudgedEnd[] = "judged";
constexpr char kUsage[] =
    "usage: history_gate [--local] [--record-in REPO] [--before-tests]"
    " [--pushed|--pull-request] BASE TIP";

void Say(std::string_view line) {
  absl::FPrintF(stdout, "%s\n", line);
  // A failed flush of standard output has nowhere to be reported.
  static_cast<void>(std::fflush(stdout));
}

// One write a line, however long: the two halves of the gate (BothHalves) say
// theirs on the same descriptor.
void Warn(std::string_view line) {
  absl::FPrintF(stderr, "%s", absl::StrCat(line, "\n"));
}

absl::StatusOr<std::string> ReadFile(std::string_view path) {
  ASSIGN_OR_RETURN(dcfs::FileDescriptor fd, syscalls::open(path, O_RDONLY));
  return dcfs::ReadAll(fd);
}

absl::Status WriteFile(std::string_view path, std::string_view text,
                       mode_t mode) {
  ASSIGN_OR_RETURN(dcfs::FileDescriptor fd,
                   syscalls::open(path, O_WRONLY | O_CREAT | O_TRUNC, mode));
  while (!text.empty()) {
    ASSIGN_OR_RETURN(size_t n,
                     dcfs::BackingWrite(fd, text.data(), text.size()));
    text.remove_prefix(n);
  }
  return syscalls::chmod(path, mode);
}

// `mkdir -p`.
void MakeDirectories(std::string_view path) {
  // A directory that is there is what `-p` wants; a failure of any other
  // kind shows again at the first write into it.
  auto make = [](std::string_view directory) {
    dcfs::LogIfFailed(
        dcfs::OkIfErrno(syscalls::mkdir(directory, kExecutableMode), EEXIST),
        "a directory is not made");
  };
  for (size_t at = path.find('/', 1); at != std::string_view::npos;
       at = path.find('/', at + 1)) {
    make(path.substr(0, at));
  }
  make(path);
}

// Whether `path` is a regular file (Bazel's BUILD file is no directory).
bool IsFile(std::string_view path) {
  absl::StatusOr<struct stat> found = syscalls::stat(path);
  return found.ok() && S_ISREG(found->st_mode);
}

bool IsExecutable(std::string_view path) {
  absl::StatusOr<struct stat> found = syscalls::stat(path);
  // The three execute bits of st_mode (S_IXUSR, S_IXGRP, S_IXOTH: inode(7)).
  constexpr int kAnyExecute = 0111;
  return found.ok() && S_ISREG(found->st_mode) &&
         (found->st_mode & kAnyExecute) != 0;
}

// The lines of `text`, owned: the text is often a temporary.
std::vector<std::string> SplitLines(std::string_view text) {
  std::vector<std::string> lines = absl::StrSplit(text, '\n');
  if (!lines.empty() && lines.back().empty()) lines.pop_back();
  return lines;
}

std::string Trimmed(std::string_view text) {
  return std::string(absl::StripAsciiWhitespace(text));
}

// The text of a refusal's reason: a commit's first digits.
std::string Short(std::string_view id) {
  return std::string(id.substr(0, dcfs::kShortIdLength));
}

// Seconds of CLOCK_MONOTONIC, for the length of a stage.
std::int64_t Monotonic() {
  absl::StatusOr<struct timespec> now =
      syscalls::clock_gettime(CLOCK_MONOTONIC);
  return now.ok() ? now->tv_sec : 0;
}

// Seconds since the epoch, for the time a gate started and a pass was made.
std::int64_t Realtime() {
  absl::StatusOr<struct timespec> now = syscalls::clock_gettime(CLOCK_REALTIME);
  return now.ok() ? now->tv_sec : 0;
}

void StageTime(std::string_view stage, std::int64_t seconds) {
  Say(absl::StrCat("history gate: time: ", stage, " ", seconds, " s"));
}

// What the Bazel runs of `outputs` did: every attempt's tests added up, the
// total of the last attempt of each run, and how often Bazel restarted a run
// by itself and how many inputs the remote cache lost
// (dcfs::AttemptsOf).
struct TestsCounted {
  int run = 0;
  int total = 0;
  int restarts = 0;
  int lost_inputs = 0;
  std::vector<int> attempts;  // the tests each attempt ran, in order
};

std::optional<TestsCounted> CountTests(
    const std::vector<std::string> &outputs) {
  std::optional<TestsCounted> sum;
  for (const std::string &output : outputs) {
    dcfs::TestAttempts attempts = dcfs::AttemptsOf(output);
    if (attempts.run.empty()) continue;
    if (!sum.has_value()) sum = TestsCounted{};
    for (int run : attempts.run) {
      sum->run += run;
      sum->attempts.push_back(run);
    }
    sum->total += attempts.total;
    sum->restarts += static_cast<int>(attempts.run.size()) - 1;
    sum->lost_inputs += attempts.lost_inputs;
  }
  return sum;
}

// What to add to a line of counts when Bazel restarted a run by itself: how
// often, what each attempt ran (`detail`), and what the remote cache lost;
// empty when it did not.
std::string RestartNote(const TestsCounted &counts, bool detail) {
  if (counts.restarts == 0 && counts.lost_inputs == 0) return "";
  std::string note = absl::StrCat("; Bazel restarted ", counts.restarts,
                                  counts.restarts == 1 ? " time" : " times");
  if (detail) {
    absl::StrAppend(&note, " (", absl::StrJoin(counts.attempts, ", "),
                    " run in its attempts)");
  }
  return absl::StrCat(note, ", ", counts.lost_inputs,
                      counts.lost_inputs == 1 ? " input" : " inputs",
                      " lost from the remote cache");
}

// The tests served from Bazel's cache: those of the last attempt that no
// attempt ran.
int ServedFromCache(const TestsCounted &counts) {
  return std::max(0, counts.total - counts.run);
}

// What the output of a run has of the log of the failed test `target`: its
// failing verdict lines, and the last lines of the log.
void ShowFailureLog(const std::string &target, const std::string &output) {
  std::vector<std::string> verdicts = dcfs::FailingVerdicts(target, output);
  if (!verdicts.empty()) {
    Warn(absl::StrCat("history gate: the failing verdict lines of the log of ",
                      target, ":"));
    for (const std::string &line : verdicts) Warn(absl::StrCat("  ", line));
  }
  std::vector<std::string> tail = dcfs::LogTail(target, output);
  if (tail.empty()) return;
  Warn(
      absl::StrCat("history gate: the last lines of the log of ", target, ":"));
  for (const std::string &line : tail) Warn(absl::StrCat("  ", line));
}

// Whether a `--nobuild` run (the analysis of the tree under coverage, or a
// listing of tests) that ended with `code` and printed `output` succeeded:
// Bazel exits 1 after one that did, with nothing to run (`ERROR: Couldn't
// start the build. Unable to run tests` since Bazel 8, 2026-12-19). The one
// predicate of CoverageAnalysis and Gate::ListTests.
bool ListingSucceeded(int code, const std::string &output) {
  if (code == 0) return true;
  std::vector<std::string> failed = dcfs::FailedBuilds(output);
  std::erase(failed, kNothingToRun);
  return code == kBazelBuildFailed && failed.empty() &&
         absl::StrContains(output, "Build completed successfully");
}

// The query of the tests among `set` (a query expression) that CI's coverage
// run (bazel coverage --config=presubmit over //...) holds by size and tag:
// not a large or enormous one (`test:presubmit --test_size_filters`), not one
// tagged manual (which a wildcard leaves out). The listing of the build
// events does not show these (a large test is configured and not skipped, and
// a named manual test too); what coverage cannot run at all is what Bazel
// skips as incompatible, which CoverageRunSet reads from the listing.
std::string CoverageRunQuery(std::string_view set) {
  return absl::StrCat("let t = ", set,
                      " in $t except (attr(size, 'large|enormous', $t) + "
                      "attr(tags, 'manual', $t))");
}

// The pids of the Bazel servers of the lane `checkout` (its top directory): the
// output bases the links bazel-out and bazel-coverage-out name, by the pid
// Bazel wrote there, and only a server whose working directory is the checkout.
std::vector<pid_t> LaneServers(const std::string &checkout) {
  std::vector<pid_t> servers;
  for (std::string_view link : {"bazel-out", kCoverageLink}) {
    absl::StatusOr<std::string> target =
        syscalls::readlink(absl::StrCat(checkout, "/", link));
    // No link: the checkout has had no such run, and has no server.
    dcfs::LogIfFailed(dcfs::OkIfErrno(target.status(), ENOENT),
                      "a server of the checkout may be missed");
    std::optional<std::string> base =
        dcfs::OutputBaseOfLink(target.value_or(""));
    if (!base) continue;
    absl::StatusOr<std::string> text =
        ReadFile(absl::StrCat(*base, kServerPidFile));
    int pid = 0;
    if (!text.ok() || !absl::SimpleAtoi(Trimmed(*text), &pid)) continue;
    absl::StatusOr<std::string> cwd =
        syscalls::readlink(absl::StrCat("/proc/", pid, "/cwd"));
    if (cwd.ok() && *cwd == checkout) servers.push_back(pid);
  }
  return servers;
}

// What a program says on standard error, as it arrives.
struct Said {
  std::string text;
  void operator()(std::string_view chunk) { text.append(chunk); }
};

// `value`, or `fallback` if it is empty.
std::string OrDefault(std::string value, std::string_view fallback) {
  return value.empty() ? std::string(fallback) : std::move(value);
}

// What the second round has covered so far: the text of the reports, and the
// first failure of reading or removing one, which refuses to judge (no branch
// of its own: the failures are taken together where the reports are put).
struct CoveredSoFar {
  absl::StatusOr<std::string> text = std::string();
  absl::Status trouble;
};

class Gate {
 public:
  Gate(absl::flat_hash_map<std::string, std::string> environment,
       dcfs::FileDescriptor signals)
      : environment_(std::move(environment)), signals_(std::move(signals)) {
    path_ = Env("PATH");
  }
  Gate(const Gate &) = delete;
  Gate &operator=(const Gate &) = delete;
  Gate(Gate &&) = delete;
  Gate &operator=(Gate &&) = delete;

  // Ends the run: HEAD back where it was, and the scratch directory and the
  // mark of a running gate removed.
  ~Gate() {
    if (!head_.empty()) {
      std::string_view name = head_;
      absl::ConsumePrefix(&name, "refs/heads/");
      if (Git({"checkout", "-q", std::string(name)}).code != 0) {
        Warn(
            absl::StrCat("history gate: cannot put ", wt_, " back on ", head_));
      }
    }
    if (!scratch_.empty()) {
      absl::StatusOr<std::string> rm = dcfs::ResolveProgram("rm", path_);
      if (rm.ok()) {
        std::vector<std::string> argv = {"rm", "-rf", scratch_};
        dcfs::LogIfFailed(dcfs::RunProgram(*rm, argv, dcfs::Capture::kNothing),
                          "the scratch directory stays");
      }
    }
    if (!mark_.empty()) {
      dcfs::LogIfFailed(dcfs::OkIfErrno(syscalls::unlink(mark_), ENOENT),
                        "the mark of a gate that has ended stays");
    }
  }

  int Run(const std::vector<std::string> &args);

 private:
  struct GitResult {
    int code = kNotRun;
    std::string out;
  };

  std::string Env(std::string_view name) const {
    auto found = environment_.find(name);
    return found == environment_.end() ? "" : found->second;
  }

  // Runs git with the arguments, standard output captured, standard error the
  // gate's own.
  GitResult Git(std::vector<std::string> args) const {
    args.insert(args.begin(), "git");
    absl::StatusOr<std::string> git = dcfs::ResolveProgram("git", path_);
    absl::StatusOr<dcfs::ProgramRun> run =
        git.ok() ? dcfs::RunProgram(*git, args, dcfs::Capture::kStdout)
                 : absl::StatusOr<dcfs::ProgramRun>(git.status());
    if (run.ok()) {
      int status = run->wait_status;
      return {.code = WIFEXITED(status) ? WEXITSTATUS(status)
                                        : kKilledBySignal + WTERMSIG(status),
              .out = std::move(run->output)};
    }
    return {};
  }

  // The output of a git whose silence would read as an answer (a clean
  // checkout, a range of no commits), without the space at its ends. False if
  // it failed, which is no verdict.
  bool GitText(const std::vector<std::string> &args,
               std::string *absl_nonnull text) {
    GitResult run = Git(args);
    if (run.code != 0) {
      if (SignalPending()) return Interrupted();
      return Die(absl::StrCat("`git ", absl::StrJoin(args, " "),
                              "` failed (exit ", run.code,
                              "); fix: run the gate again"));
    }
    *text = Trimmed(run.out);
    return true;
  }

  std::optional<std::string> RevParse(std::string_view what) const {
    GitResult run =
        Git({"rev-parse", "--verify", "--quiet", std::string(what)});
    if (run.code != 0) return std::nullopt;
    return Trimmed(run.out);
  }

  // A refusal that stops the run (exit 1).
  bool Refuse(std::string_view reason) {
    Warn(absl::StrCat("history gate: REFUSED: ", reason));
    exit_ = 1;
    return false;
  }

  // No verdict (exit 2): what is found so far is said too.
  bool Die(std::string_view reason) {
    Warn(absl::StrCat("history gate: ", reason));
    for (const std::string &refusal : refusals_) {
      Warn(absl::StrCat("history gate: also refused: ", refusal));
    }
    exit_ = 2;
    return false;
  }

  // A SIGTERM, SIGINT or SIGHUP is waiting on the descriptor.
  bool SignalPending() const {
    syscalls::PollEntry entries[] = {{.fd = signals_, .events = POLLIN}};
    absl::StatusOr<int> ready = syscalls::poll(entries, absl::ZeroDuration());
    dcfs::LogIfFailed(ready, "a signal that is waiting may not be seen");
    return ready.value_or(0) > 0;
  }

  // The run ends with the signal that came, which is waiting on the
  // descriptor (RunWatched leaves it there; SignalPending says), as a shell
  // reports it (128+N): false, for the callers to unwind. The destructor
  // puts the checkout back.
  bool Interrupted() {
    struct signalfd_siginfo info = {};
    info.ssi_signo = SIGTERM;
    dcfs::LogIfFailed(dcfs::BackingRead(signals_, &info, sizeof(info)),
                      "the signal is taken as SIGTERM");
    exit_ = kSignalStatusBase + static_cast<int>(info.ssi_signo);
    return false;
  }

  // Seconds since the first gate of this run started.
  std::int64_t SinceStart() const { return Realtime() - start_; }

  bool Parse(const std::vector<std::string> &args);
  bool ParseRecordIn(const std::vector<std::string> &args, size_t at);
  void CopyAgents();
  bool BazelRun(std::string_view name, std::string_view script);
  bool CopyTool(std::string_view name, const std::string &bin);
  std::vector<std::string> ToolCommand(std::string_view name) const;
  bool RunRangeTools();
  bool RunSetStage();
  absl::StatusOr<std::vector<std::string>> OwnSources(
      std::string_view label, std::optional<bool> *absl_nonnull at_base);
  bool JudgeLosses(const absl::btree_set<std::string> &base_tests,
                   const absl::btree_set<std::string> &tip_tests);
  bool UseKeptList(absl::btree_set<std::string> *absl_nonnull tests);
  std::string TryKeptList(const std::string &repo,
                          const std::vector<std::string> &key,
                          absl::btree_set<std::string> *absl_nonnull tests);
  bool ListBase(absl::btree_set<std::string> *absl_nonnull tests);
  std::vector<std::string> ListKey(const std::string &commit,
                                   const std::vector<std::string> &roots);
  void KeepList(const std::string &repo);
  void KeepTipList();
  bool WaiverForms();
  bool WeakensLines(
      std::vector<std::pair<std::string, dcfs::WeakensEntry>> *lines);
  std::vector<std::string> BazelTestArguments(
      std::string_view mode, const std::vector<std::string> &targets,
      const std::vector<std::string> &build_flags = {}) const;
  // Shows a line of Bazel's worth reading. The error for a run that a filter
  // left no test is none: the tree build asks for that.
  static void ShowRunLine(std::string_view line);
  void TakeOutput(std::string_view chunk, std::string *output,
                  std::string *partial);
  void TakeFailures(const std::string &output);
  bool TakeBuildFailures(const std::string &output);
  bool TakeExit(std::string_view mode, int code, const std::string &output,
                const std::string &no_verdict, bool builds);
  void TakeTime(std::string_view mode, std::int64_t seconds,
                const std::string &output);
  bool CheckRange();
  bool OpenLog(const std::vector<std::string> &modes);
  std::vector<std::string> LogModes() const;
  bool After();
  std::string ProfilePath(std::string_view mode) const;
  std::vector<std::string> Outputs() const;
  bool Resolve();
  bool Handover();
  bool EnterCpuGroup();
  void LeaveCpuGroup();
  absl::Status StartScope(std::string_view name, std::span<const pid_t> pids,
                          int cpu_weight, std::string_view slice);
  bool Judge();
  bool JudgeBeforeTests();
  bool CheckTheRange();
  bool JudgeHere();
  bool BeforeTestsOptions();
  bool NoFileJudged() const;
  bool ParseOptions(const std::vector<std::string> &args,
                    size_t *absl_nonnull at);
  bool BaseKnowsBeforeTests();
  bool Prepare();
  bool BuildTool(std::string_view name);
  bool RunBuiltTool(std::string_view name, std::vector<std::string> args,
                    int refusal_code, bool *refused,
                    std::string *output = nullptr);
  bool BuildAtBase(std::string_view name);
  bool Delegate(std::vector<std::string> command,
                const std::vector<std::string> &args, const std::string &head);
  bool RunLegacy();
  absl::StatusOr<std::string> BazelOutput(std::vector<std::string> args) const;
  bool ChangedFiles(std::vector<std::string> *absl_nonnull files);
  bool OwnFileLabels(const std::vector<std::string> &changed,
                     std::vector<std::string> *absl_nonnull labels);
  bool RangeOwnTests(const std::vector<std::string> &changed,
                     const std::vector<std::string> &others,
                     std::vector<std::string> *absl_nonnull brought);
  absl::StatusOr<const absl::btree_set<std::string> *> PackageTargets(
      const std::string &package) const;
  bool DependentTests(const std::vector<std::string> &labels,
                      std::string_view which,
                      std::vector<std::string> *absl_nonnull tests);
  std::optional<std::string> PackageOf(const std::string &file) const;
  // The files of a range's diff coverage, by what the gate does with each.
  struct Selection {
    // Every file the range adds or changes.
    std::vector<std::string> changed;
    std::vector<std::string> judged;
    std::vector<std::string> skipped;
    std::vector<std::string> unpackaged;
    std::vector<std::string> tests;
    // The files of dcfs/ and their labels, whose tests are asked for at once
    // (SelectProductTests), and of those tests the ones for a second round.
    std::vector<std::string> product;
    std::vector<std::string> product_labels;
    std::vector<std::string> others;
    // The files of tools/ and of bench/ by their labels (SelectToolTests).
    absl::btree_map<std::string, std::string> tools;
    absl::btree_map<std::string, std::string> bench;
  };
  bool FilesOfTests(const std::vector<std::string> &labels,
                    const std::vector<std::string> &tests,
                    absl::btree_set<std::string> *absl_nonnull files);
  bool SelectToolTests(const absl::btree_map<std::string, std::string> &files,
                       Selection *absl_nonnull chosen);
  bool SelectProductTests(Selection *absl_nonnull chosen);
  bool SelectTests(Selection *absl_nonnull chosen);
  // The tests whose own sources the range changes or adds, of the second
  // round: the first of its batches (dcfs::CoverageBatches).
  std::vector<std::string> range_own_;
  // The label of each changed file of dcfs/ that a Bazel target names.
  absl::btree_map<std::string, std::string> product_labels_;
  bool SelectFile(const std::string &file,
                  const absl::btree_map<std::string, dcfs::AddedLines> &rows,
                  Selection *chosen);
  bool ListTests(std::vector<std::string> argv, const std::string &where,
                 absl::btree_set<std::string> *tests, bool filtered = false);
  // How many listings have been made: each one's event file has a name of its
  // own, so that none is read that an earlier listing left.
  int listings_ = 0;
  bool RunCoverage(const std::vector<std::string> &tests,
                   const std::vector<std::string> &flags, std::string *output,
                   int *code);
  std::vector<std::string> TreeTargets() const;
  bool RunBazelWatched(const std::vector<std::string> &argv,
                       std::string_view no_verdict, std::string *output,
                       int *code);
  void WriteScratchOwner() const;
  void MarkRunning();
  void RemoveStaleScratch() const;
  bool FormalModels();
  bool FormalQuery(std::string *expression);
  bool ListManualFormal(const std::string &expression,
                        std::vector<std::string> *tests);
  bool CheckerPinChanged(bool *changed);
  bool CheckerCalls(const std::string &rev, std::vector<std::string> *calls);
  std::string FormalRefusal(const std::vector<std::string> &failed,
                            const std::string &link) const;
  bool Judged(const std::vector<std::string> &labels, std::string_view what,
              std::string_view stage);
  std::vector<std::string> AfterTargets() const;
  bool NamedLabels(const std::vector<std::string> &files,
                   std::string_view fallback_package,
                   absl::btree_set<std::string> *absl_nonnull labels);
  bool KernelVariants();
  bool VariantFiles(std::vector<std::string> *absl_nonnull files);
  bool FindVariants(const std::vector<std::string> &files);
  bool GraphIsWhole(const dcfs::DependencyGraph &graph,
                    const absl::btree_set<std::string> &variants);
  bool ListLabels(const std::string &expression, std::string_view what,
                  absl::btree_set<std::string> *absl_nonnull labels);
  bool TakeTagged(std::string_view tag, std::string_view what,
                  absl::btree_set<std::string> *absl_nonnull run,
                  std::vector<std::string> *absl_nonnull taken);
  bool LeaveOutNightOnly(absl::btree_set<std::string> *absl_nonnull run);
  bool LeaveOutLocalOnly(absl::btree_set<std::string> *absl_nonnull run);
  void SayNotRun(std::string line);
  void KeepVariantsLine();
  bool ReadVariantGraph(const std::vector<dcfs::NotOnRow> &not_on,
                        dcfs::DependencyGraph *absl_nonnull graph);
  void SayVariantChoice(
      const dcfs::VariantChoice &choice,
      const std::vector<dcfs::NotOnRow> &not_on,
      const std::vector<std::string> &sourced,
      const absl::btree_map<std::string, absl::btree_set<std::string>> &reach);
  bool LeaveOutIncompatible(const absl::btree_set<std::string> &run);
  std::string VariantRefusal(const std::vector<std::string> &failed,
                             const std::string &link) const;
  bool CoverageRunSet(const std::vector<std::string> &candidates,
                      std::vector<std::string> *run,
                      std::vector<std::string> *dropped);
  static std::vector<std::string> CoverageTestFlags();
  std::vector<std::string> CoverageArguments(
      const std::vector<std::string> &tests,
      const std::vector<std::string> &flags) const;
  bool Group2();
  bool BeforeCoverage();
  bool CoverageStages();
  bool CoverageAlone();
  bool EndEarly();
  bool ToolTests();
  bool TestStages();
  // The process that runs the coverage stages beside the tests.
  struct CoverageChild {
    // 0 in that process.
    pid_t pid = 0;
    // Readable once it has ended.
    dcfs::FileDescriptor ended;
  };
  bool BuildCoverageTools();
  bool DefaultOutputBase(std::string_view no_verdict,
                         std::string *absl_nonnull base);
  bool BothHalves();
  static absl::StatusOr<CoverageChild> StartCoverage();
  bool RunAsCoverageChild(pid_t gate);
  bool JoinCoverage(const CoverageChild &child);
  bool TakeCoverage();
  std::string CoverageRefusals() const;
  bool TreeChecks();
  bool TreeBuild();
  void ReportNew();
  std::vector<std::string> RecordRepos() const;
  bool AnalyzerDependents();
  bool CoverageAnalysis();
  bool CoverageOptionsAt(const std::string &rev,
                         std::vector<std::string> *absl_nonnull options);
  bool CoverageOptionsChanged(bool *absl_nonnull changed);
  bool CoverageSet();
  bool TakeCoverageSet(int code, const std::string &output);
  void RefuseFailedCoverage(const std::vector<std::string> &judged,
                            const std::vector<std::string> &tests,
                            const std::string &output);
  bool MeasureCoverage(const std::vector<std::string> &judged,
                       const std::vector<std::string> &tests,
                       std::string *report);
  bool JudgeCoverage(const std::vector<std::string> &judged,
                     const std::string &report, bool *absl_nonnull refused,
                     std::string *absl_nonnull verdict);
  bool ProductUncovered(const std::vector<std::string> &judged,
                        const std::string &report,
                        bool *absl_nonnull uncovered);
  std::vector<std::vector<std::string>> BatchesOfRoundTwo(
      const std::vector<std::string> &run);
  bool JoinBatchReport(const std::string &part,
                       CoveredSoFar *absl_nonnull covered,
                       std::string *absl_nonnull report);
  // What a batch of the second round leaves: a test of it refused the range, a
  // changed line or branch of dcfs/ is still open, or none is.
  enum class BatchEnd { kTestFailed, kProductOpen, kProductClosed };
  bool MeasureBatch(const std::vector<std::string> &judged,
                    const std::vector<std::string> &batch,
                    CoveredSoFar *absl_nonnull covered,
                    std::string *absl_nonnull report,
                    BatchEnd *absl_nonnull end, bool *absl_nonnull refused,
                    std::string *absl_nonnull verdict);
  bool TakeGuestsOfOpenFiles(const std::vector<std::string> &judged,
                             const std::string &verdict,
                             std::vector<std::string> *absl_nonnull others,
                             std::vector<std::string> *absl_nonnull guests);
  bool MeasureBatches(const std::vector<std::string> &judged,
                      const std::vector<std::string> &run,
                      CoveredSoFar *absl_nonnull covered,
                      std::string *absl_nonnull report,
                      BatchEnd *absl_nonnull end, bool *absl_nonnull refused,
                      std::string *absl_nonnull verdict);
  bool SecondRound(const std::vector<std::string> &judged,
                   std::vector<std::string> others,
                   std::string *absl_nonnull report, bool *absl_nonnull refused,
                   std::string *absl_nonnull verdict);
  bool CheckDiffCoverage(const std::vector<std::string> &judged,
                         std::vector<std::string> tests,
                         const std::vector<std::string> &others);
  bool UnchangedLines(absl::btree_map<std::string, dcfs::AddedLines> *files);
  bool DiffCoverage();
  bool ReadRoots(const std::string &commit);
  bool SplitRun() const;
  bool ListRun(const std::string &commit, absl::btree_set<std::string> *run);
  bool AtTip();
  bool StillTip();
  bool NoKey(std::string_view output);
  bool AfterRun(std::string_view mode, const std::vector<std::string> &targets);
  void FlushRefusals();
  void ReportTimes();
  void RefuseFailures();
  bool Record();
  bool Checkout(std::string_view commit);
  std::vector<std::string> AfterFlags(
      std::string_view mode, const std::vector<std::string> &build_flags) const;

  absl::flat_hash_map<std::string, std::string> environment_;
  dcfs::FileDescriptor signals_;
  std::string path_;
  int exit_ = 0;
  std::vector<std::string> refusals_;
  // How many of refusals_ have been printed as they were found (ReportNew).
  size_t reported_ = 0;

  // The command line.
  bool local_ = false;
  // --before-tests: what the gate judges before its tests, and nothing else.
  bool before_tests_ = false;
  std::string record_arg_;
  std::string record_dir_;
  std::string mode_;
  // The --output_base coverage names in CI's modes (CoverageAnalysis); here
  // the wrapper gives it one of its own.
  std::string coverage_base_;
  // In a landing, the --output_base of coverage's own server; and, in the
  // process of the coverage stages once the analysis has started that server,
  // the one its queries name.
  std::string coverage_server_;
  std::string query_base_;
  std::string base_arg_;
  std::string tip_arg_;

  std::string base_;
  std::string tip_;
  std::string wt_;
  // The commit the gate checked out last, "" before the first.
  std::string at_;
  // The labels of the targets of each package that the queries have listed.
  // Boxed: PackageTargets hands out a pointer into it, and a btree moves
  // its elements when another package is added.
  mutable absl::btree_map<std::string,
                          std::unique_ptr<const absl::btree_set<std::string>>>
      targets_;
  std::string common_;
  std::string head_;
  // The file that says a gate runs in this checkout; empty in the process of
  // the coverage stages.
  std::string mark_;
  std::string scratch_;
  std::string tools_;
  // What env(1) is given for each tool the gate built (ScriptEnvironment).
  absl::btree_map<std::string, std::vector<std::string>> tool_environment_;
  bool prepared_ = false;
  // The CPU group this gate made (EnterCpuGroup), "" if it made none, and the
  // top of the checkout whose servers it holds.
  std::string scope_;
  std::string lane_;
  std::vector<std::string> commits_;
  std::vector<std::string> roots_;
  // The manual formal tests the range affects, which AFTER's first invocation
  // runs beside the roots (FormalModels).
  std::vector<std::string> formal_;
  // The kernel variants the range affects, run beside them (KernelVariants).
  std::vector<std::string> variants_;
  // The variants of AFTER's run that failed, the lines that say what the stage
  // did not run (said again before the pass), and the seconds the stage took
  // (-1: it did not run).
  std::vector<std::string> variants_failed_;
  std::vector<std::string> not_run_;
  std::int64_t variants_seconds_ = -1;
  std::vector<std::string> tree_flags_;
  // TIP's listing, the key it depends on and its roots, for the kept list a
  // pass writes.
  absl::btree_set<std::string> tip_list_;
  std::vector<std::string> tip_key_;
  std::vector<std::string> tip_roots_;
  std::int64_t start_ = 0;

  // AFTER.
  dcfs::FileDescriptor log_fd_;
  // The log's path: the profile of each AFTER run is a file beside it.
  std::string log_path_;
  std::vector<std::string> failures_;
  bool build_failed_ = false;
  std::vector<std::string> outs_remote_;
  std::vector<std::string> outs_local_;
  std::int64_t secs_remote_ = 0;
  std::int64_t secs_local_ = 0;
  std::int64_t secs_checks_ = 0;
  std::int64_t secs_build_ = 0;
  std::int64_t secs_tools_ = 0;
  bool ran_remote_ = false;
  bool ran_local_ = false;
};

// `--record-in REPO`, at `args[at]`: where the pass is recorded besides this
// repository.
bool Gate::ParseRecordIn(const std::vector<std::string> &args, size_t at) {
  if (at + 1 >= args.size()) return Die(kUsage);
  if (!Env(kToolsVariable).empty()) {
    return Die(
        "HISTORY_GATE_TOOLS judges with tools it did not build: no record");
  }
  // Absolute: the gate of BASE starts in the checkout, not where this did.
  absl::StatusOr<std::string> absolute = syscalls::realpath(args[at + 1]);
  if (!absolute.ok()) {
    return Die(absl::StrCat("no repository at ", args[at + 1], ": ",
                            absolute.status().ToString()));
  }
  record_arg_ = *std::move(absolute);
  GitResult common = Git({"-C", record_arg_, "rev-parse",
                          "--path-format=absolute", "--git-common-dir"});
  if (common.code != 0) {
    return Die(absl::StrCat("no repository at ", record_arg_));
  }
  record_dir_ = Trimmed(common.out);
  return true;
}

// The options that come before BASE and TIP.
bool IsOption(std::string_view argument) {
  return argument == "--local" || argument == "--record-in" ||
         argument == kBeforeTestsFlag;
}

// Reads the options from `*at` on, which it moves past them.
bool Gate::ParseOptions(const std::vector<std::string> &args,
                        size_t *absl_nonnull at) {
  while (*at < args.size() && IsOption(args[*at])) {
    if (args[*at] == "--record-in") {
      if (!ParseRecordIn(args, *at)) return false;
      *at += kOptionWithValue;
    } else {
      (args[*at] == "--local" ? local_ : before_tests_) = true;
      ++*at;
    }
  }
  return true;
}

bool Gate::Parse(const std::vector<std::string> &args) {
  size_t at = 0;
  if (!ParseOptions(args, &at)) return false;
  if (at < args.size() &&
      (args[at] == "--pushed" || args[at] == "--pull-request")) {
    mode_ = args[at++];
  }
  if (args.size() - at != kRangeArguments) return Die(kUsage);
  base_arg_ = args[at];
  tip_arg_ = args[at + 1];
  if (!mode_.empty() && !record_arg_.empty()) {
    return Die(absl::StrCat("CI's modes run no AFTER, so no pass is recorded: ",
                            mode_, " takes no --record-in"));
  }
  return !before_tests_ || BeforeTestsOptions();
}

// What --before-tests takes beside itself: --local, and --record-in to read
// the kept lists there (it records and keeps nothing), and no CI mode.
bool Gate::BeforeTestsOptions() {
  if (!mode_.empty()) {
    return Die(absl::StrCat("--before-tests takes no CI mode: ", mode_,
                            " runs the coverage job's own judgement"));
  }
  return true;
}

// Resolves BASE and TIP, with CI's modes.
bool Gate::Resolve() {
  std::optional<std::string> tip = RevParse(tip_arg_ + "^{commit}");
  if (!tip) return Die(absl::StrCat("no commit ", tip_arg_));
  tip_ = *tip;
  if (mode_ == "--pushed") {
    // A push to main: BEFORE is main's old tip. Main is never created again,
    // and a BEFORE that is gone or no ancestor means the push rewrote it.
    if (base_arg_.find_first_not_of('0') == std::string::npos) {
      return Refuse(absl::StrCat(
          "the push created main (BEFORE is all zeros); fix: ", kPushedFix,
          "; for a hand run, use BASE TIP or --pull-request"));
    }
    if (!RevParse(base_arg_ + "^{commit}")) {
      return Refuse(absl::StrCat("the push rewrote main (", base_arg_,
                                 " is gone); fix: ", kPushedFix));
    }
    if (Git({"merge-base", "--is-ancestor", base_arg_, tip_}).code != 0) {
      return Refuse(absl::StrCat("the push rewrote main (", base_arg_,
                                 " is no ancestor of ", tip_arg_,
                                 "); fix: ", kPushedFix));
    }
  } else if (mode_ == "--pull-request") {
    // What the branch adds to main, wherever main is now.
    GitResult before = Git({"merge-base", "origin/main", tip_});
    if (before.code != 0) {
      return Die(
          absl::StrCat("no common ancestor of origin/main and ", tip_arg_));
    }
    base_arg_ = Trimmed(before.out);
    tip_arg_ = tip_;
  }
  std::optional<std::string> base = RevParse(base_arg_ + "^{commit}");
  if (!base) return Die(absl::StrCat("no commit ", base_arg_));
  base_ = *base;
  return true;
}

// Not again where it is already: the two halves of the gate share the checkout,
// and git lets one process at a time write its index. (Who else moved it is
// StillTip's to find.)
bool Gate::Checkout(std::string_view commit) {
  if (at_ == commit) return true;
  if (Git({"checkout", "-q", "--detach", std::string(commit)}).code != 0) {
    return Die(absl::StrCat("cannot check out ", commit));
  }
  at_ = commit;
  return true;
}

// BASE's Bazel gate, through which the gate queries and runs the tests at TIP,
// and how to read the test roots (ReadRoots): its Python, copied out of BASE's
// tree.
void Gate::CopyAgents() {
  MakeDirectories(absl::StrCat(scratch_, "/agents"));
  GitResult listed = Git({"ls-tree", "--name-only", base_, "tools/agents/"});
  for (const std::string &name : SplitLines(listed.out)) {
    if (!absl::EndsWith(name, ".py")) continue;
    GitResult text = Git({"show", absl::StrCat(base_, ":", name)});
    if (text.code != 0) continue;
    std::string file = name.substr(name.rfind('/') + 1);
    dcfs::LogIfFailed(WriteFile(absl::StrCat(scratch_, "/agents/", file),
                                text.out, kFileMode),
                      "a tool of BASE's tools/agents is not copied");
  }
}

// The checkout must be clean: the gate checks out other commits in it. Notes
// where HEAD was, makes the scratch directory and checks out BASE.
bool Gate::Prepare() {
  if (prepared_) return true;
  GitResult top = Git({"rev-parse", "--show-toplevel"});
  if (top.code != 0) return Die("no work tree here");
  wt_ = Trimmed(top.out);
  if (!syscalls::chdir(wt_).ok()) {
    return Die(absl::StrCat("cannot enter ", wt_));
  }
  std::string changed;
  if (!GitText({"status", "--porcelain"}, &changed)) return false;
  if (!changed.empty()) {
    return Die(absl::StrCat("the checkout ", wt_,
                            " is not clean; fix: commit "
                            "or stash what it holds (untracked files count), "
                            "then gate again"));
  }
  head_ = Env(kHeadVariable);
  if (head_.empty()) {
    GitResult symbolic = Git({"symbolic-ref", "-q", "HEAD"});
    if (symbolic.code == 0) {
      head_ = Trimmed(symbolic.out);
    } else if (!GitText({"rev-parse", "HEAD"}, &head_)) {
      return false;
    }
  }
  absl::StatusOr<std::string> scratch = syscalls::mkdtemp(
      absl::StrCat(kScratchRoot, "/", dcfs::kScratchPrefix, "XXXXXX"));
  if (!scratch.ok()) {
    return Die(absl::StrCat("cannot make a scratch directory: ",
                            scratch.status().ToString()));
  }
  scratch_ = *scratch;
  WriteScratchOwner();
  RemoveStaleScratch();
  MarkRunning();
  if (!Checkout(base_)) return false;
  CopyAgents();
  tools_ = Env(kToolsVariable);
  if (tools_.empty()) tools_ = absl::StrCat(scratch_, "/tools");
  tree_flags_.clear();
  // --local runs everything here, whatever rc a machine has (its own may make
  // remote the default); without it the tests run on BuildBuddy.
  tree_flags_ = {local_ ? "--config=local" : "--config=remote"};
  prepared_ = true;
  return true;
}

// The target of the tool `name`: `//tools:NAME`, or for a name with a
// directory (`diff_coverage/check`) `//tools/diff_coverage:check`.
std::string ToolTarget(std::string_view name) {
  size_t slash = name.rfind('/');
  if (slash == std::string_view::npos) return absl::StrCat("//tools:", name);
  return absl::StrCat("//tools/", name.substr(0, slash), ":",
                      name.substr(slash + 1));
}

// Runs `bazel run --script_path=SCRIPT //tools:NAME` through BASE's wrapper,
// its output the gate's own standard error.
bool Gate::BazelRun(std::string_view name, std::string_view script) {
  std::string target = ToolTarget(name);
  std::string failure = absl::StrCat("cannot build ", target, " at ", base_);
  absl::StatusOr<std::string> python = dcfs::ResolveProgram("python3", path_);
  if (!python.ok()) {
    return Die(absl::StrCat(failure, ": ", python.status().ToString()));
  }
  // Built remotely unless --local; Bazel still downloads the binary the
  // script names.
  std::vector<std::string> argv = {
      "python3", "-I", "tools/agents/bazel_gate.py", "bazel", "run"};
  for (const std::string &flag : tree_flags_) argv.push_back(flag);
  argv.emplace_back(absl::StrCat("--script_path=", script));
  argv.push_back(target);
  Pairs environment = {{"BAZELISK_SKIP_WRAPPER", "1"}};
  absl::StatusOr<dcfs::ChildResult> run = dcfs::RunWatched(
      *python, argv, {.environment = environment, .path = path_}, signals_,
      [](std::string_view chunk) { absl::FPrintF(stderr, "%s", chunk); });
  if (run.ok() && run->interrupted) return Interrupted();
  if (!run.ok() || run->exit_code != 0) return Die(failure);
  return true;
}

// The BIN of Bazel's script (`cd BIN/tools/NAME.runfiles/_main && exec env
// ...`), empty if it has another shape.
std::string ScriptBin(std::string_view text, std::string_view name) {
  std::string marker = absl::StrCat("/tools/", name, ".runfiles/_main ");
  for (const std::string &line : SplitLines(text)) {
    if (!absl::StartsWith(line, "cd /")) continue;
    size_t at = line.find(marker);
    if (at != std::string::npos) return line.substr(kCdPrefix, at - kCdPrefix);
  }
  return "";
}

// Copies the binary of `name` and its runfiles out of `bin`, for ToolCommand.
bool Gate::CopyTool(std::string_view name, const std::string &bin) {
  std::string target = ToolTarget(name);
  // The directory of a name with one (`diff_coverage/check`), with its slash.
  size_t slash = name.rfind('/');
  std::string directory = slash == std::string_view::npos
                              ? ""
                              : absl::StrCat("/", name.substr(0, slash));
  std::string copy = absl::StrCat(tools_, "/bin/tools", directory);
  MakeDirectories(copy);
  absl::StatusOr<std::string> cp = dcfs::ResolveProgram("cp", path_);
  std::string uncopied = absl::StrCat("cannot copy ", target, " out of ", bin);
  if (!cp.ok()) {
    return Die(absl::StrCat(uncopied, ": ", cp.status().ToString()));
  }
  std::string binary = absl::StrCat(bin, "/tools/", name);
  for (const std::vector<std::string> &argv :
       {std::vector<std::string>{"cp", "-L", binary, copy + "/"},
        std::vector<std::string>{"cp", "-RL", binary + ".runfiles",
                                 copy + "/"}}) {
    absl::StatusOr<dcfs::ProgramRun> copied =
        dcfs::RunProgram(*cp, argv, dcfs::Capture::kNothing);
    if (!copied.ok() || copied->wait_status != 0) return Die(uncopied);
  }
  return true;
}

// The tool, built at BASE through the gate. `bazel run --script_path=FILE`
// builds the target and writes a script that begins, with Bazel 9.2.0, `cd
// BIN/tools/NAME.runfiles/_main && exec env ...`, BIN in the worktree's output
// base. Only BIN and what env(1) is given (ScriptEnvironment) are read of it:
// under a --run_under, which .bazelrc may set for every command, it ends in
// `/bin/bash -c 'LAUNCHER TOOL' "$@"`, which hands the script's arguments to
// the shell and not to the tool. AFTER's `bazel test` of TIP runs in that same
// output base, which may rebuild the tools there; so each binary and its
// runfiles are copied out (cp -L follows the runfiles' symlinks), and
// ToolCommand starts the copy. A script of another shape is no verdict.
bool Gate::BuildTool(std::string_view name) {
  std::string script = absl::StrCat(
      scratch_, "/", absl::StrReplaceAll(name, {{"/", "_"}}), ".bazel");
  if (!BazelRun(name, script)) return false;
  absl::StatusOr<std::string> text = ReadFile(script);
  std::string bin = text.ok() ? ScriptBin(*text, name) : "";
  // A path into BIN is one into the copy.
  std::optional<std::vector<std::string>> environment =
      bin.empty()
          ? std::nullopt
          : dcfs::ScriptEnvironment(absl::StrReplaceAll(
                *text,
                {{absl::StrCat(bin, "/"), absl::StrCat(tools_, "/bin/")}}));
  if (!environment.has_value()) {
    return Die(absl::StrCat("cannot read the script bazel wrote for ",
                            ToolTarget(name)));
  }
  tool_environment_[std::string(name)] = *std::move(environment);
  return CopyTool(name, bin);
}

// The command that runs the tool `name`, which its arguments follow: the one a
// self-check brought, or env(1), which starts the copy in its runfiles with
// what Bazel's script gives env(1) (BuildTool).
std::vector<std::string> Gate::ToolCommand(std::string_view name) const {
  if (!Env(kToolsVariable).empty()) return {absl::StrCat(tools_, "/", name)};
  std::string tool = absl::StrCat(tools_, "/bin/tools/", name);
  std::vector<std::string> command = {"/usr/bin/env", "-C",
                                      absl::StrCat(tool, ".runfiles/_main")};
  // BuildTool has run: nothing else gives the gate a tool of its own.
  for (const std::string &word : tool_environment_.at(std::string(name))) {
    command.push_back(word);
  }
  command.push_back(std::move(tool));
  return command;
}

// Builds the tool `name` at BASE and puts TIP back (a self-check brings its
// own tools).
bool Gate::BuildAtBase(std::string_view name) {
  if (!Env(kToolsVariable).empty()) return true;
  return Checkout(base_) && BuildTool(name) && Checkout(tip_);
}

// Runs one tool of the range checks (`--workspace` is the checkout, which the
// tool's own working directory is not); its refusal code is `refusal_code`,
// any other failure is no verdict. The tool's messages are shown when it ends;
// with `output`, its standard output is collected there instead (and its
// messages are the gate's own as they come).
bool Gate::RunBuiltTool(std::string_view name, std::vector<std::string> args,
                        int refusal_code, bool *refused, std::string *output) {
  std::string errors;
  std::string *sink = output == nullptr ? &errors : output;
  args.insert(args.begin(), absl::StrCat("--workspace=", wt_));
  std::vector<std::string> command = ToolCommand(name);
  command.insert(command.end(), args.begin(), args.end());
  dcfs::ChildStreams streams = output == nullptr ? dcfs::ChildStreams::kStderr
                                                 : dcfs::ChildStreams::kStdout;
  absl::StatusOr<dcfs::ChildResult> run = dcfs::RunWatched(
      command.front(), command, {.streams = streams, .path = path_}, signals_,
      [sink](std::string_view chunk) { sink->append(chunk); });
  if (!run.ok()) {
    return Die(
        absl::StrCat(name, " gave no verdict (", run.status().ToString(), ")"));
  }
  if (run->interrupted) return Interrupted();
  absl::FPrintF(stderr, "%s", errors);
  // Bazel's exit 1 for a failed build can read as a refusal: with no key, the
  // tool's refusal is no verdict either.
  if (run->exit_code != 0 && !NoKey(errors)) return false;
  if (run->exit_code == 0) return true;
  if (run->exit_code == refusal_code) {
    *refused = true;
    return true;
  }
  return Die(
      absl::StrCat(name, " gave no verdict (exit ", run->exit_code, ")"));
}

// A remote run on a machine with no BuildBuddy key fails every action with
// "PERMISSION_DENIED: Missing API key" in Bazel's output: say what to do,
// instead of "no verdict". False once it has said so.
bool Gate::NoKey(std::string_view output) {
  if (!local_ && absl::StrContains(output, "Missing API key")) {
    return Die("no BuildBuddy key: run with --local");
  }
  return true;
}

bool Gate::ReadRoots(const std::string &commit) {
  absl::StatusOr<std::string> text = ReadFile("tools/test_roots.bzl");
  roots_ = text.ok() ? dcfs::ReadRoots(*text) : std::vector<std::string>();
  if (roots_.empty()) {
    return Die(absl::StrCat(Short(commit),
                            " has no test roots (tools/test_roots.bzl)"));
  }
  if (!syscalls::stat(absl::StrCat(scratch_, "/agents/bazel_gate.py")).ok()) {
    return Die(absl::StrCat(base_, " has no Bazel gate to run the tests with"));
  }
  return true;
}

// The tools of the range checks over the range: the commit messages, then the
// baseline, the weakened tests and the grown lists over the commits.
bool Gate::RunRangeTools() {
  bool refused = false;
  if (!RunBuiltTool("commit_subjects", {absl::StrCat(base_, "..", tip_)},
                    kSubjectsRefusal, &refused)) {
    return false;
  }
  if (refused) {
    refusals_.push_back(absl::StrCat(
        base_, "..", tip_,
        " has a commit that fails commit_subjects; fix: "
        "fix the subject, body or trailers that commit_subjects names above "
        "(docs/rules/style/commit-subject.md, commit-body.md)"));
  }
  if (commits_.empty()) return true;
  std::vector<std::string> range = {absl::StrCat("--first=", commits_.front()),
                                    absl::StrCat("--last=", tip_)};
  for (std::string_view name :
       {"gated_files_tool", "weakens_tool", "grows_tool"}) {
    refused = false;
    if (!RunBuiltTool(name, range, kToolRefusal, &refused)) return false;
    if (refused) {
      refusals_.push_back(absl::StrCat(name, " refused ", base_, "..", tip_,
                                       "; fix: the report above from ", name,
                                       " says what to change"));
    }
  }
  return WaiverForms();
}

// The entries that waive no test because their label does not come first or
// their reason is written wrongly: the messages alone say so, and the run set
// would only minutes later.
bool Gate::WaiverForms() {
  std::vector<std::pair<std::string, dcfs::WeakensEntry>> weakens;
  if (!WeakensLines(&weakens)) return false;
  std::vector<dcfs::WeakensEntry> entries;
  entries.reserve(weakens.size());
  for (const auto &[commit, entry] : weakens) {
    entries.push_back(entry);
    if (!dcfs::MisplacedWaiver(entry.text)) continue;
    refusals_.push_back(absl::StrCat(
        Short(commit), ": `Weakens: ", entry.text,
        "` waives no test, since its label does not come first; fix: ",
        dcfs::WaiverGrammar()));
  }
  for (const dcfs::UnusableWaiver &unusable : dcfs::UnusableWaivers(entries)) {
    const auto &[commit, entry] = weakens[unusable.entry];
    refusals_.push_back(absl::StrCat(Short(commit), ": `Weakens: ", entry.text,
                                     "` waives no test: ", unusable.problem,
                                     "; fix: ", dcfs::WaiverGrammar()));
  }
  return true;
}

// Every refusal that needs no test run, together, before the expensive
// stages; the last one ends the run.
void Gate::FlushRefusals() {
  for (size_t n = 0; n + 1 < refusals_.size(); ++n) {
    Warn(absl::StrCat("history gate: REFUSED: ", refusals_[n]));
  }
  StageTime("total", SinceStart());
  Refuse(refusals_.back());
}

// What the stages took, and the tests of each part that ran for long: a report
// only, which no verdict reads.
void Gate::ReportTimes() {
  auto counts_line = [](std::string_view stage,
                        const std::vector<std::string> &outputs) {
    std::optional<TestsCounted> counts = CountTests(outputs);
    if (!counts.has_value()) return;
    Say(absl::StrCat("history gate: tests: ", stage, ": ", counts->run,
                     " run, ", ServedFromCache(*counts),
                     " served from Bazel's cache", RestartNote(*counts, true)));
  };
  if (ran_remote_) {
    StageTime("AFTER remote part", secs_remote_);
    counts_line("AFTER remote part", outs_remote_);
  }
  if (ran_local_) {
    StageTime("AFTER local part", secs_local_);
    counts_line("AFTER local part", outs_local_);
  }
  // The wall time of one run on whichever executor took the test: the same
  // test took 0.5 to 6 times as long on another (F1567), and the gate sees no
  // calibration of a passing test's guest, so the lines say what they are.
  bool any_slow = false;
  for (const std::string &slow : dcfs::SlowTests(Outputs())) {
    size_t space = slow.find(' ');
    Say(absl::StrCat("history gate: slow in this run: ", slow.substr(0, space),
                     " ", slow.substr(space + 1), " s"));
    any_slow = true;
  }
  if (any_slow) {
    Say("history gate: slow note: wall seconds of one run on one executor; "
        "the same test on another executor takes 0.5 to 6 times as long, so "
        "this is no finding about the test");
  }
}

// The output of every part of AFTER that ran.
std::vector<std::string> Gate::Outputs() const {
  std::vector<std::string> all = outs_remote_;
  all.insert(all.end(), outs_local_.begin(), outs_local_.end());
  return all;
}

// A refusal of AFTER: every failure so far, once, after what the stages took.
void Gate::RefuseFailures() {
  ReportTimes();
  for (const std::string &failure : failures_) {
    if (!absl::c_linear_search(refusals_, failure)) {
      refusals_.push_back(failure);
    }
  }
  ReportNew();
}

// The flags of one AFTER run. MODE is `whole` (the flags as given), `remote`
// (only the tests that run on BuildBuddy), `local` (only the no-remote-exec
// tests, which Bazel exits 4 for when there are none: nothing to run),
// `checks` (the named tree checks, not timed as a part), `tools` (the tests of
// //tools, nor are they) or `build` (no test:
// the targets are built as `remote` or `whole` builds them).
std::vector<std::string> Gate::AfterFlags(
    std::string_view mode, const std::vector<std::string> &build_flags) const {
  std::vector<std::string> use = tree_flags_;
  use.insert(use.end(), build_flags.begin(), build_flags.end());
  if (mode == "remote") {
    use.emplace_back("--test_tag_filters=-no-remote-exec");
    // The run builds every target of the tree (`//...`), whose outputs would
    // all be top-level ones, downloaded by default (guest kernels, images):
    // they stay on BuildBuddy, and a failing test's log still comes down.
    use.emplace_back("--remote_download_outputs=minimal");
    use.emplace_back(kAfterJobs);
  } else if (mode == "tools") {
    // What no test needs is AFTER's to build.
    use.emplace_back("--build_tests_only");
    // Bazel never caches the external ones: AFTER would run them a second time.
    // One tagged slow-build waits minutes for an action: beside AFTER's others.
    use.emplace_back("--test_tag_filters=-external,-slow-build");
    if (!local_) {
      use.emplace_back("--remote_download_outputs=minimal");
      use.emplace_back(kAfterJobs);
    }
  } else if (mode == "local") {
    use.emplace_back("--test_tag_filters=no-remote-exec");
  } else if (mode == "build") {
    use.emplace_back(kNoTestFilter);
    if (!local_) {
      use.emplace_back("--remote_download_outputs=minimal");
      use.emplace_back(kAfterJobs);
    }
  }
  return use;
}

// The arguments of `bazel test` through BASE's wrapper for one AFTER run (see
// AfterFlags).
std::vector<std::string> Gate::BazelTestArguments(
    std::string_view mode, const std::vector<std::string> &targets,
    const std::vector<std::string> &build_flags) const {
  std::vector<std::string> argv = {
      "python3", "-I", absl::StrCat(scratch_, "/agents/bazel_gate.py"), "bazel",
      "test", "--keep_going",
      // --test_summary=short on every run: a lane's user.bazelrc says terse,
      // which prints no line for a passing test, and the gate reads PASSED
      // lines. It also says -info, which drops a failing test's log (an INFO
      // event, "From Testing") and the BuildBuddy link: +info keeps both in
      // the whole output.
      "--test_summary=short", "--test_output=errors",
      "--ui_event_filters=+info,+error,+warning"};
  for (std::string &flag : AfterFlags(mode, build_flags)) {
    argv.push_back(std::move(flag));
  }
  argv.emplace_back("--");
  argv.insert(argv.end(), targets.begin(), targets.end());
  return argv;
}

// What the gate makes of the output of a Bazel run as it arrives: all of it
// in the log file and in `output`, and the lines a reader needs on standard
// error.
void Gate::ShowRunLine(std::string_view line) {
  if (dcfs::IsShownLine(line) && !absl::StrContains(line, kNoTestTargets)) {
    Warn(line);
  }
}

void Gate::TakeOutput(std::string_view chunk, std::string *output,
                      std::string *partial) {
  output->append(chunk);
  if (log_fd_.valid()) {
    dcfs::LogIfFailed(dcfs::BackingWrite(log_fd_, chunk.data(), chunk.size()),
                      "a part of Bazel's output is not in the log");
  }
  partial->append(chunk);
  for (size_t newline = partial->find('\n'); newline != std::string::npos;
       newline = partial->find('\n')) {
    std::string_view line = std::string_view(*partial).substr(0, newline);
    ShowRunLine(line);
    partial->erase(0, newline + 1);
  }
}

// The failures of a run that exited 3 (Bazel's tests failed): each target
// Bazel's summary names, with the run's BuildBuddy link, and the tail of its
// log.
void Gate::TakeFailures(const std::string &output) {
  std::vector<std::string> failed = dcfs::FailedTargets(output);
  if (failed.empty()) failed.emplace_back("a test of the tree");
  std::string link = dcfs::InvocationLink(output);
  std::vector<std::string> models;
  std::vector<std::string> kernels;
  for (const std::string &target : failed) {
    ShowFailureLog(target, output);
    if (absl::c_linear_search(formal_, target)) {
      models.push_back(target);
      continue;
    }
    if (absl::c_linear_search(variants_, target)) {
      kernels.push_back(target);
      continue;
    }
    failures_.push_back(
        absl::StrCat("AFTER: ", target, " fails at ", Short(tip_),
                     link.empty() ? "" : absl::StrCat(" (", link, ")")));
  }
  if (!models.empty()) failures_.push_back(FormalRefusal(models, link));
  if (!kernels.empty()) {
    failures_.push_back(VariantRefusal(kernels, link));
    variants_failed_.insert(variants_failed_.end(), kernels.begin(),
                            kernels.end());
  }
}

// The refusal of the kernel variants `failed` (of AFTER's run, whose BuildBuddy
// link is `link`): the test fails on that kernel, and is fixed as any red test.
std::string Gate::VariantRefusal(const std::vector<std::string> &failed,
                                 const std::string &link) const {
  return absl::StrCat(
      "kernel variants fail at ", Short(tip_), ": ",
      absl::StrJoin(failed, ", "),
      link.empty() ? "" : absl::StrCat(" (", link, ")"),
      "; the test fails on that kernel; fix: run `bazel test ",
      local_ ? "--config=local " : "--config=remote ",
      absl::StrJoin(failed, " "),
      "` and fix the change or the test: it is fixed like any other red test "
      "(AGENTS.md)");
}

// The refusal of the manual formal tests `failed` (of AFTER's run, whose
// BuildBuddy link is `link`), in the words of the stage they had of their own.
std::string Gate::FormalRefusal(const std::vector<std::string> &failed,
                                const std::string &link) const {
  return absl::StrCat(
      "manual formal model checks fail at ", Short(tip_), ": ",
      absl::StrJoin(failed, ", "),
      link.empty() ? "" : absl::StrCat(" (", link, ")"),
      "; fix: run `bazel test ", absl::StrJoin(failed, " "),
      "` and fix the change or the model; if it fails on main too, that is a "
      "red test on main, and is fixed first (AGENTS.md)");
}

// The failures of a run that exited 1 (Bazel's build failed): the first few
// targets Bazel names, with the run's BuildBuddy link, and how many more.
// False if Bazel names none: the wrapper exits 1 too, for its own refusals,
// and a refusal of the range must come from the build.
bool Gate::TakeBuildFailures(const std::string &output) {
  std::vector<std::string> failed = dcfs::FailedBuilds(output);
  std::erase(failed, kNoTestTargets);
  if (failed.empty()) return false;
  build_failed_ = true;
  std::string link = dcfs::InvocationLink(output);
  // A model file a rule names that is not in the tree breaks a manual formal
  // test's build: named as such, with the fix, in place of the error lines.
  std::vector<std::string> missing;
  for (std::string &file : dcfs::MissingInputs(output)) {
    if (file.starts_with("//formal")) missing.push_back(std::move(file));
  }
  if (!formal_.empty() && !missing.empty()) {
    std::erase_if(failed, [](const std::string &line) {
      return absl::StrContains(line, "missing input file '//formal");
    });
    failures_.push_back(absl::StrCat(
        "a manual formal test cannot be built at ", Short(tip_), ": ",
        absl::StrJoin(missing, ", "),
        " is named by a rule but is not in the tree; fix: remove it from the "
        "rule, or restore the file"));
  }
  size_t shown = std::min(failed.size(), kBuildFailuresShown);
  for (size_t n = 0; n < shown; ++n) {
    failures_.push_back(absl::StrCat(
        "the build of //... fails at ", Short(tip_), ": ", failed[n],
        link.empty() ? "" : absl::StrCat(" (", link, ")")));
  }
  if (failed.size() > shown) {
    failures_.push_back(absl::StrCat("the build of //... fails at ",
                                     Short(tip_), ": and ",
                                     failed.size() - shown, " more"));
  }
  return true;
}

// What a finished AFTER run took, and its output, kept by the part it was.
void Gate::TakeTime(std::string_view mode, std::int64_t seconds,
                    const std::string &output) {
  if (mode == "remote") {
    secs_remote_ += seconds;
    outs_remote_.push_back(output);
    ran_remote_ = true;
  } else if (mode == "checks") {
    secs_checks_ += seconds;
  } else if (mode == "build") {
    secs_build_ += seconds;
  } else if (mode == "tools") {
    secs_tools_ += seconds;
  } else {
    secs_local_ += seconds;
    outs_local_.push_back(output);
    ran_local_ = true;
  }
}

// What a no-verdict line says of Bazel's exit `code`: exit 34 is any remote
// failure, so it also says which kind, from the errors in `output`.
std::string ExitReason(int code, const std::string &output) {
  std::string kinds =
      code == kBazelRemoteFailure ? dcfs::RemoteFailureKinds(output) : "";
  return absl::StrCat("bazel exit ", code, kinds.empty() ? "" : ": ", kinds);
}

// What a finished AFTER run's exit status says: a pass, failures the gate
// names (true: the caller refuses them), or no verdict.
bool Gate::TakeExit(std::string_view mode, int code, const std::string &output,
                    const std::string &no_verdict, bool builds) {
  if (code == 0) return true;
  // Bazel exits 1 for a build that failed, whichever tests failed too (it
  // names both): only a run given `//...` or `//tools/...` can fail the range's
  // build; in another, exit 1 is a fetch or a sandbox that failed.
  if (code == kBazelBuildFailed && builds) {
    if (!NoKey(output)) return false;
    if (TakeBuildFailures(output)) {
      if (!dcfs::FailedTargets(output).empty()) TakeFailures(output);
      return true;
    }
  }
  if (code == kBazelTestsFailed) {
    TakeFailures(output);
    return true;
  }
  // No test was left by a filter (Bazel's exit 4): nothing to run in the local
  // part, and what the tree build asks for. The whole-tree roots always hold
  // tests in the remote part.
  if (code == kBazelNoTests && (mode == "local" || mode == "build")) {
    return true;
  }
  if (!NoKey(output)) return false;
  return Die(absl::StrCat(no_verdict, " (", ExitReason(code, output), ")"));
}

// AFTER: at TIP, every test of the tree's test roots passes. Bazel exits 3
// when a test failed and names it in its summary, `//x:y FAILED in 1.2s`; any
// other failure is no verdict. Every run keeps going, so one attempt caches
// every pass and names every failure. A summary line this cannot read can only
// refuse, never pass.
bool Gate::AfterRun(std::string_view mode,
                    const std::vector<std::string> &targets) {
  std::int64_t started = Monotonic();
  std::vector<std::string> argv = BazelTestArguments(mode, targets);
  // A profile of this run, which Bazel writes and nothing here reads, after
  // the arguments BazelTestArguments always starts with (the interpreter, the
  // script, `bazel test` and the four flags it names) and before the flags
  // that differ by run.
  constexpr std::ptrdiff_t kFixedArguments = 9;
  argv.insert(argv.begin() + kFixedArguments,
              absl::StrCat("--profile=", ProfilePath(mode)));
  absl::StatusOr<std::string> python = dcfs::ResolveProgram("python3", path_);
  Pairs environment = {{"BAZELISK_SKIP_WRAPPER", "1"}};
  std::string output;
  std::string partial;
  absl::StatusOr<dcfs::ChildResult> run =
      python.ok() ? dcfs::RunWatched(
                        *python, argv,
                        {.environment = environment, .path = path_}, signals_,
                        [&](std::string_view chunk) {
                          TakeOutput(chunk, &output, &partial);
                        })
                  : absl::StatusOr<dcfs::ChildResult>(python.status());
  if (!partial.empty()) ShowRunLine(partial);
  std::string no_verdict =
      absl::StrCat("the tests gave no verdict at ", Short(tip_));
  if (!run.ok()) {
    return Die(absl::StrCat(no_verdict, " (", run.status().ToString(), ")"));
  }
  if (run->interrupted) return Interrupted();
  if (!StillTip()) return false;
  TakeTime(mode, Monotonic() - started, output);
  return TakeExit(mode, run->exit_code, output, no_verdict,
                  absl::c_any_of(targets, [](std::string_view target) {
                    return absl::EndsWith(target, "/...");
                  }));
}

bool Gate::AtTip() {
  if (!Checkout(tip_)) return false;
  // A judged run's leftovers would be read in place of TIP's tree.
  std::string leftovers;
  if (!GitText({"status", "--porcelain"}, &leftovers)) return false;
  if (!leftovers.empty()) {
    return Die(absl::StrCat(
        "the checkout ", wt_, " is not clean at ", Short(tip_), " (",
        absl::StrJoin(absl::StrSplit(leftovers, '\n', absl::SkipEmpty()), ", "),
        "); fix: a tool of the gate wrote that into the checkout; delete it, "
        "and fix the tool on main that writes there"));
  }
  return ReadRoots(tip_);
}

// Whether the checkout is still TIP and nothing in it changed while Bazel ran
// there. If somebody else worked in it, what Bazel judged may not be TIP: no
// verdict, whether it passed or failed. (A change that was undone before the
// run's end is not seen.)
bool Gate::StillTip() {
  std::string head;
  std::string changed;
  if (!GitText({"rev-parse", "HEAD"}, &head) ||
      !GitText({"status", "--porcelain"}, &changed)) {
    return false;
  }
  if (head == tip_ && changed.empty()) return true;
  return Die(absl::StrCat(
      "the tree changed under the gate: ", wt_, " was at ", Short(tip_),
      " and is at ", Short(head), " (",
      absl::StrJoin(absl::StrSplit(changed, '\n', absl::SkipEmpty()), ", "),
      "); fix: let nobody work in a checkout while its gate runs; put the "
      "tree right and run the gate again"));
}

// The repositories a gate that records writes in: the lane's own and the one
// --record-in names.
std::vector<std::string> Gate::RecordRepos() const {
  std::vector<std::string> repos = {common_};
  if (!record_dir_.empty()) repos.push_back(record_dir_);
  return repos;
}

bool Gate::Record() {
  for (const std::string &line : not_run_) Say(line);
  if (!Env(kToolsVariable).empty()) {
    Say(absl::StrCat("history gate: PASSED ", base_, "..", tip_,
                     " (HISTORY_GATE_TOOLS: not recorded)"));
    return true;
  }
  std::string stamp = absl::StrCat(
      "passed ",
      absl::FormatTime("%Y-%m-%dT%H:%M:%SZ", absl::FromUnixSeconds(Realtime()),
                       absl::UTCTimeZone()),
      "\n");
  for (const std::string &repo : RecordRepos()) {
    std::string dir = absl::StrCat(repo, "/dcfs-history-gate/passed");
    MakeDirectories(dir);
    if (!WriteFile(absl::StrCat(dir, "/", base_, "..", tip_), stamp, kFileMode)
             .ok()) {
      return Die(absl::StrCat("cannot record the pass in ", dir));
    }
  }
  Say(absl::StrCat("history gate: PASSED ", base_, "..", tip_));
  return true;
}

// The refusals that need no history: TIP descends from BASE with no merge
// commit between. Reads the commits of the range.
bool Gate::CheckRange() {
  if (Git({"merge-base", "--is-ancestor", base_, tip_}).code != 0) {
    return Refuse(absl::StrCat(tip_arg_, " does not descend from ", base_arg_,
                               "; fix: rebase the lane on main, then gate "
                               "again"));
  }
  std::string range = absl::StrCat(base_, "..", tip_);
  std::string merges;
  if (!GitText({"rev-list", "--min-parents=2", range}, &merges)) return false;
  if (!merges.empty()) {
    // CI's --pushed judges a range that already landed: only russ can fix it.
    std::string_view fix =
        mode_ == "--pushed"
            ? kPushedFix
            : "rebase the lane on main, which keeps no merge (AGENTS.md)";
    return Refuse(absl::StrCat(range, " has a merge commit; fix: ", fix));
  }
  std::string commits;
  if (!GitText({"rev-list", "--reverse", range}, &commits)) return false;
  commits_ = SplitLines(commits);
  return GitText({"rev-parse", "--path-format=absolute", "--git-common-dir"},
                 &common_);
}

// The file of Bazel's profile of the AFTER run MODE, beside the log.
std::string Gate::ProfilePath(std::string_view mode) const {
  return absl::StrCat(log_path_, ".", mode, ".profile.gz");
}

// The log file Bazel's whole output goes to: all of it, and only what a reader
// needs to find a refusal is shown.
bool Gate::OpenLog(const std::vector<std::string> &modes) {
  std::string tmpdir = Env("TMPDIR");
  std::string pattern =
      absl::StrCat(tmpdir.empty() ? "/tmp" : tmpdir, "/history_gate.XXXXXX");
  absl::StatusOr<dcfs::FileDescriptor> log = syscalls::mkstemp(pattern);
  if (!log.ok()) {
    return Die(absl::StrCat("cannot make the log of Bazel's output: ",
                            log.status().ToString()));
  }
  log_fd_ = *std::move(log);
  log_path_ = pattern;
  Say(absl::StrCat("history gate: Bazel's whole output is in ", pattern));
  // Bazel's own profile of each run, one file a run, never read here: the
  // time of a slow run (an input fetch, a setup) is in them.
  std::vector<std::string> profiles;
  profiles.reserve(modes.size());
  for (const std::string &mode : modes) profiles.push_back(ProfilePath(mode));
  Say(absl::StrCat("history gate: Bazel's profiles are in ",
                   absl::StrJoin(profiles, " ")));
  return true;
}

// The log Bazel's output of the tree checks and AFTER goes to, and the modes
// of their runs.
std::vector<std::string> Gate::LogModes() const {
  std::string first_mode = local_ ? "whole" : "remote";
  if (before_tests_) return {"checks", "build"};
  std::vector<std::string> modes = {"checks", "tools", first_mode};
  if (SplitRun()) modes.emplace_back("local");
  return modes;
}

// The named tree checks at TIP (kAfterExtra), in group 2: they need no build
// of the product and take a minute or so, so they run before the coverage
// stages, which take longest. A check that fails is a refusal, said at once
// like the others, and the group goes on; a tree they cannot be built from is
// no verdict, and ends the gate: nothing after it can be judged. Every Bazel
// command goes through tools/agents/bazel_gate.py, which starts it at once.
bool Gate::TreeChecks() {
  if (!mode_.empty()) {
    // CI's modes run neither the named tree checks nor the tests. presubmit
    // runs the eight checks on the same push and pull request (a runner with
    // presubmit's disk cache only rebuilt nearly all of style_checks_test
    // here: 5690 s of the 5805 s of run 51099173520), and it, full, asan and
    // ubsan run the tests.
    Say("history gate: tree checks: not run in CI's modes; CI's presubmit "
        "runs them");
    return true;
  }
  // Group2 has checked TIP out.
  if (!OpenLog(LogModes())) return false;
  std::vector<std::string> extra(kAfterExtra.begin(), kAfterExtra.end());
  if (!AfterRun("checks", extra)) return false;
  StageTime("tree checks", secs_checks_);
  refusals_.insert(refusals_.end(), failures_.begin(), failures_.end());
  failures_.clear();
  return true;
}

// Every target of the tree builds at TIP: `bazel test` with the flags of
// AFTER's first run and no test. A build that fails is a refusal. Only where no
// AFTER runs beside the coverage stages (CoverageAlone), whose run of `//...`
// says the same.
bool Gate::TreeBuild() {
  if (!mode_.empty()) return true;
  if (!AfterRun("build", {"//..."})) return false;
  StageTime("tree build", secs_build_);
  refusals_.insert(refusals_.end(), failures_.begin(), failures_.end());
  failures_.clear();
  return true;
}

// AFTER: the test roots as one run, or as the remote and the local part, once
// the tree checks of group 2 have passed. Every Bazel command goes through
// tools/agents/bazel_gate.py, which starts it at once.
bool Gate::After() {
  if (!mode_.empty()) {
    Say("history gate: AFTER: not run in CI's modes; presubmit, full, asan "
        "and ubsan run the tests");
    return true;
  }
  // Where the whole-tree run goes (the header): `remote` and `local` are the
  // two invocations; with --local there is one.
  bool split = SplitRun();
  std::string first_mode = local_ ? "whole" : "remote";
  if (!AtTip()) return false;
  // `//...` joins the roots in the first run, so that a target no test
  // depends on (a library, a binary) is built too, as `bazel test //...` does
  // when it is not --build_tests_only: a build failure refuses with the
  // targets that broke (TakeBuildFailures), and a test of the tree, which the
  // roots hold, is run once.
  // The manual formal tests and the kernel variants the range affects
  // (FormalModels, KernelVariants) are labels of this run too.
  if (!AfterRun(first_mode, AfterTargets())) return false;
  // A range whose build failed is refused now, with the tests of this run
  // that failed too: the run here is no use to it.
  if (!build_failed_ && split && !AfterRun("local", roots_)) return false;
  if (!failures_.empty()) {
    RefuseFailures();
    return true;
  }
  ReportTimes();
  if (!Judged(formal_, "the manual formal test", "formal models") ||
      !Judged(variants_, "the kernel variant", "kernel variants")) {
    return false;
  }
  // Bazel's last line says how many of the tests it ran (`Executed 11 out of
  // 1453 tests: ...`): the rest were served from its cache, or skipped.
  std::optional<TestsCounted> counts = CountTests(Outputs());
  if (counts.has_value()) {
    Say(absl::StrCat("history gate: AFTER: PASSED ", counts->total, " tests, ",
                     counts->run, " run, ", ServedFromCache(*counts),
                     " served from Bazel's cache",
                     RestartNote(*counts, false)));
  } else {
    Say("history gate: AFTER: PASSED (Bazel gave no count of the tests it "
        "ran)");
  }
  return true;
}

// The lines of `text` that are not blank.
std::vector<std::string> NonBlankLines(std::string_view text) {
  std::vector<std::string> lines = SplitLines(text);
  std::erase_if(lines,
                [](const std::string &line) { return Trimmed(line).empty(); });
  return lines;
}

// The standard output of `bazel ARGS` through BASE's wrapper, in the checkout
// as it is; nothing if Bazel failed. A query's expression, its one argument
// that is no option, goes to Bazel in a file: a set of the tests of a widely
// used file is longer than the 128 KiB that execve(2) takes in one argument.
absl::StatusOr<std::string> Gate::BazelOutput(
    std::vector<std::string> args) const {
  absl::StatusOr<std::string> python = dcfs::ResolveProgram("python3", path_);
  if (!python.ok()) return python.status();
  std::vector<std::string> argv = {
      "python3", "-I", absl::StrCat(scratch_, "/agents/bazel_gate.py"),
      "bazel"};
  if (!query_base_.empty()) argv.push_back(query_base_);
  // A query or `info` expands a machine's remote default too: under --local
  // it says --config=local, right after the command.
  for (const std::string &arg : args) {
    bool command = &arg == &args.front();
    if (!command && args.front() == "query" && !absl::StartsWith(arg, "--")) {
      // The pid: diff coverage asks in a process of its own beside this one.
      std::string file = absl::StrCat(scratch_, "/query_", syscalls::getpid());
      RETURN_IF_ERROR(WriteFile(file, arg, kFileMode));
      argv.push_back(absl::StrCat("--query_file=", file));
      continue;
    }
    argv.push_back(arg);
    if (local_ && command) argv.emplace_back("--config=local");
  }
  Pairs environment = {{"BAZELISK_SKIP_WRAPPER", "1"}};
  std::string output;
  auto collect = [&output](std::string_view chunk) { output.append(chunk); };
  dcfs::ChildOptions options = {.environment = environment,
                                .streams = dcfs::ChildStreams::kStdout,
                                .path = path_};
  ASSIGN_OR_RETURN(dcfs::ChildResult run,
                   dcfs::RunWatched(*python, argv, options, signals_, collect));
  // The signal stays on its descriptor: the gate ends at its next look.
  if (run.interrupted) return absl::CancelledError("a signal ended the run");
  if (run.exit_code != 0) {
    return absl::InternalError(absl::StrCat("bazel exit ", run.exit_code));
  }
  return output;
}

// The files the range adds or changes (a deleted one has nothing to cover). A
// git that fails to list them is no verdict: the range would read as changing
// nothing.
bool Gate::ChangedFiles(std::vector<std::string> *absl_nonnull files) {
  GitResult names =
      Git({"-c", "core.quotePath=false", "diff", "--name-only", "--no-renames",
           "--diff-filter=AM", base_, tip_, "--"});
  if (names.code != 0) {
    return Die(absl::StrCat("`git diff --name-only ", Short(base_), " ",
                            Short(tip_), "` failed (exit ", names.code,
                            "); fix: run the gate again"));
  }
  *files = SplitLines(names.out);
  return true;
}

// The labels of the targets of `package` at the checkout (those a source file
// is named by included), asked once.
absl::StatusOr<const absl::btree_set<std::string> *> Gate::PackageTargets(
    const std::string &package) const {
  auto known = targets_.find(package);
  if (known == targets_.end()) {
    ASSIGN_OR_RETURN(std::string listed,
                     BazelOutput({"query", "--output=label",
                                  absl::StrCat("//", package, ":*")}));
    std::vector<std::string> names = NonBlankLines(listed);
    absl::btree_set<std::string> labels(names.begin(), names.end());
    known = targets_
                .emplace(package,
                         std::make_unique<const absl::btree_set<std::string>>(
                             std::move(labels)))
                .first;
  }
  return known->second.get();
}

// The tests that depend on one of `labels`, by one query; `which` tests these
// are, for the reason when it fails. False once the gate ended.
bool Gate::DependentTests(const std::vector<std::string> &labels,
                          std::string_view which,
                          std::vector<std::string> *absl_nonnull tests) {
  absl::StatusOr<std::string> found =
      BazelOutput({"query", "--output=label",
                   absl::StrCat("kind('.*_test rule', rdeps(//..., set(",
                                absl::StrJoin(labels, " "), ")))")});
  if (!found.ok()) {
    if (SignalPending()) return Interrupted();
    return Die(absl::StrCat("the tests ", which,
                            " cannot be queried: ", found.status().ToString()));
  }
  *tests = NonBlankLines(*found);
  return true;
}

// The Bazel package of `file` at TIP: its nearest ancestor directory with a
// BUILD file ("" is the root), or none (Bazel cannot be asked which tests
// depend on a file in no package). A directory below the root with a
// MODULE.bazel is another module, whose packages are none of this one's.
std::optional<std::string> Gate::PackageOf(const std::string &file) const {
  std::optional<std::string> nearest;
  std::string directory = file;
  while (!directory.empty()) {
    size_t slash = directory.rfind('/');
    directory = slash == std::string::npos ? "" : directory.substr(0, slash);
    std::string base = absl::StrCat(wt_, "/", directory, "/");
    if (!directory.empty() && IsFile(absl::StrCat(base, "MODULE.bazel"))) {
      return std::nullopt;
    }
    if (!nearest.has_value() && (IsFile(absl::StrCat(base, "BUILD.bazel")) ||
                                 IsFile(absl::StrCat(base, "BUILD")))) {
      nearest = directory;
    }
  }
  return nearest;
}

// Runs `bazel coverage` of `tests` (CI's tiers, CI's report) with the `flags`
// besides; `output` is its output and `code` its exit. False once the run
// ended the gate. The one place that knows the flags of CI's coverage run.
bool Gate::RunCoverage(const std::vector<std::string> &tests,
                       const std::vector<std::string> &flags,
                       std::string *output, int *code) {
  return RunBazelWatched(CoverageArguments(tests, flags), kCoverageNoVerdict,
                         output, code);
}

// The command of CI's coverage run through BASE's wrapper, for `tests` with
// the `flags` besides: the run (RunCoverage) and the listing of what it would
// run (CoverageRunSet) are both made from it, so they cannot differ.
std::vector<std::string> Gate::CoverageArguments(
    const std::vector<std::string> &tests,
    const std::vector<std::string> &flags) const {
  std::vector<std::string> argv = {
      "python3", "-I", absl::StrCat(scratch_, "/agents/bazel_gate.py"),
      "bazel"};
  if (!coverage_base_.empty()) argv.push_back(coverage_base_);
  argv.emplace_back("coverage");
  for (const std::string &flag : tree_flags_) argv.push_back(flag);
  // The flags of coverage.sh --config=presubmit, then the caller's, and the
  // tests it selects.
  for (std::string_view flag :
       {"--keep_going", "--config=presubmit", "--combined_report=lcov",
        "--skip_incompatible_explicit_targets"}) {
    argv.emplace_back(flag);
  }
  argv.insert(argv.end(), flags.begin(), flags.end());
  argv.emplace_back("--");
  argv.insert(argv.end(), tests.begin(), tests.end());
  return argv;
}

// Runs `argv` (a Bazel command through BASE's wrapper), keeping its output
// in `output` and its exit in `code`. False once the run ended the gate: it
// could not start (`no_verdict` says what gave no verdict) or a signal came.
bool Gate::RunBazelWatched(const std::vector<std::string> &argv,
                           std::string_view no_verdict, std::string *output,
                           int *code) {
  absl::StatusOr<std::string> python = dcfs::ResolveProgram("python3", path_);
  Pairs environment = {{"BAZELISK_SKIP_WRAPPER", "1"}};
  absl::StatusOr<dcfs::ChildResult> run =
      python.ok()
          ? dcfs::RunWatched(
                *python, argv, {.environment = environment, .path = path_},
                signals_,
                [output](std::string_view chunk) { output->append(chunk); })
          : absl::StatusOr<dcfs::ChildResult>(python.status());
  if (!run.ok()) {
    return Die(absl::StrCat(no_verdict, " (", run.status().ToString(), ")"));
  }
  if (run->interrupted) return Interrupted();
  *code = run->exit_code;
  return StillTip();
}

// A test of `tests` failed under coverage (Bazel's exit 3, `output` is its
// output): the range is refused, with the tests that failed.
void Gate::RefuseFailedCoverage(const std::vector<std::string> &judged,
                                const std::vector<std::string> &tests,
                                const std::string &output) {
  std::vector<std::string> failed = dcfs::FailedTargets(output);
  if (failed.empty()) failed = tests;
  for (const std::string &line : SplitLines(output)) {
    if (dcfs::IsShownLine(line)) Warn(line);
  }
  std::string link = dcfs::InvocationLink(output);
  refusals_.push_back(absl::StrCat(
      "the tests that cover ", absl::StrJoin(judged, ", "),
      " fail under coverage at ", Short(tip_), ": ",
      absl::StrJoin(failed, ", "),
      link.empty() ? "" : absl::StrCat(" (", link, ")"),
      "; fix: run `bazel coverage --config=presubmit ",
      absl::StrJoin(tests, " "),
      "` and fix the change; if the test fails under coverage on main too, "
      "that is a red test on main, and is fixed first (AGENTS.md)"));
}

// Measures `tests` and finds the combined report. `report` stays empty when
// there is none to judge: a test failed (Bazel's exit 3: a refusal of the
// range, since AFTER runs the default build only and nothing else runs the
// test under coverage) or the tiers left no test (exit 4: left to AFTER and
// CI). Any other exit is no verdict.
bool Gate::MeasureCoverage(const std::vector<std::string> &judged,
                           const std::vector<std::string> &tests,
                           std::string *report) {
  std::string output;
  int code = 0;
  // An earlier run's link would lead to that run's report.
  std::string link = absl::StrCat(wt_, "/", kCoverageLink);
  absl::Status removed = dcfs::OkIfErrno(syscalls::unlink(link), ENOENT);
  if (!removed.ok()) {
    return Die(absl::StrCat(kCoverageNoVerdict, " (the link ", kCoverageLink,
                            " of an earlier run cannot be removed from ", wt_,
                            ": ", removed.ToString(), ")"));
  }
  if (!RunCoverage(tests, CoverageTestFlags(), &output, &code)) return false;
  if (code == kBazelTestsFailed) {
    RefuseFailedCoverage(judged, tests, output);
    return true;
  }
  if (code == kBazelNoTests) {
    Say("history gate: diff coverage: no report (bazel exit 4): left to AFTER "
        "and CI");
    return true;
  }
  if (code != 0) {
    for (const std::string &line : SplitLines(output)) {
      if (dcfs::IsShownLine(line)) Warn(line);
    }
    if (!NoKey(output)) return false;
    return Die(absl::StrCat(kCoverageNoVerdict, " (bazel exit ", code, ")"));
  }
  if (!syscalls::stat(link).ok()) {
    return Die(absl::StrCat(kCoverageNoVerdict, " (it left no link ",
                            kCoverageLink, " in ", wt_, ")"));
  }
  *report = absl::StrCat(link, "/_coverage/_coverage_report.dat");
  return true;
}

// The check's own run over `judged` and the `report` of their tests, its
// findings in `verdict`. False when it gives no verdict.
bool Gate::JudgeCoverage(const std::vector<std::string> &judged,
                         const std::string &report, bool *absl_nonnull refused,
                         std::string *absl_nonnull verdict) {
  std::vector<std::string> args = {absl::StrCat("--base=", base_),
                                   absl::StrCat("--head=", tip_),
                                   absl::StrCat("--lcov=", report)};
  for (const std::string &file : judged) {
    args.push_back(absl::StrCat("--prefix=", file));
  }
  *refused = false;
  verdict->clear();
  return RunBuiltTool(kDiffCoverageTool, args, kSubjectsRefusal, refused,
                      verdict);
}

// Whether, of the changed lines that `report` leaves uncovered, one is in dcfs/
// (`uncovered`). The second round covers no other: the tests of a tool are all
// in the first. False when the check gives no verdict.
bool Gate::ProductUncovered(const std::vector<std::string> &judged,
                            const std::string &report,
                            bool *absl_nonnull uncovered) {
  std::vector<std::string> product;
  absl::c_copy_if(judged, std::back_inserter(product), dcfs::IsProductFile);
  *uncovered = true;
  std::string verdict;
  return product.size() == judged.size() ||
         JudgeCoverage(product, report, uncovered, &verdict);
}

// The batches of the second round: `run` in the order of
// dcfs::CoverageBatches, by the medians of test/qemu/guest_limits.bzl. A table
// that cannot be read leaves the order to the labels: cost only.
std::vector<std::vector<std::string>> Gate::BatchesOfRoundTwo(
    const std::vector<std::string> &run) {
  dcfs::BatchOrder order;
  order.range_own = range_own_;
  absl::StatusOr<std::string> limits = ReadFile("test/qemu/guest_limits.bzl");
  if (limits.ok()) {
    order.seconds = dcfs::MeasuredSeconds(*limits);
  } else {
    Say(absl::StrCat("history gate: diff coverage: no guest_limits.bzl (",
                     limits.status().ToString(), "): the batches go by label"));
  }
  return dcfs::CoverageBatches(run, order, kFirstBatchGuests);
}

// Adds the report `part` of a batch to `covered` (the text of the reports so
// far) and writes it all to `report`, where the next judgement reads it. A
// report that cannot be read or written is the same refusal to judge. False
// once the gate ended.
bool Gate::JoinBatchReport(const std::string &part,
                           CoveredSoFar *absl_nonnull covered,
                           std::string *absl_nonnull report) {
  absl::StatusOr<std::string> text =
      part.empty() ? absl::StatusOr<std::string>(std::string())
                   : ReadFile(part);
  absl::Status put = covered->text.status();
  put.Update(covered->trouble);
  put.Update(text.status());
  if (!part.empty()) put.Update(syscalls::unlink(part));
  std::string both = absl::StrCat(scratch_, "/coverage_rounds.dat");
  if (put.ok()) {
    covered->text->append(*text);
    put = WriteFile(both, *covered->text, kFileMode);
  }
  if (!put.ok()) {
    return Die(absl::StrCat(kCoverageNoVerdict,
                            " (the reports of the two rounds could not be "
                            "put together: ",
                            put.ToString(), ")"));
  }
  *report = both;
  return true;
}

// Moves to `guests` those of `others` that depend on a file of dcfs/ that
// `verdict` leaves a line of open: no other test's program holds the line. A
// file no target names has none. False once the gate ended.
bool Gate::TakeGuestsOfOpenFiles(
    const std::vector<std::string> &judged, const std::string &verdict,
    std::vector<std::string> *absl_nonnull others,
    std::vector<std::string> *absl_nonnull guests) {
  guests->clear();
  std::vector<std::string> open = dcfs::OpenProductFiles(verdict, judged);
  auto product =
      static_cast<size_t>(absl::c_count_if(judged, dcfs::IsProductFile));
  if (open.size() == product) {
    guests->swap(*others);
    return true;
  }
  std::vector<std::string> labels;
  for (const std::string &file : open) {
    auto label = product_labels_.find(file);
    if (label != product_labels_.end()) labels.push_back(label->second);
  }
  std::vector<std::string> lines;
  if (!DependentTests(labels, "of the files with an open line", &lines)) {
    return false;
  }
  absl::btree_set<std::string> dependents(lines.begin(), lines.end());
  size_t all = others->size();
  auto taken = std::ranges::stable_partition(
      *others, [&dependents](const std::string &test) {
        return !dependents.contains(test);
      });
  guests->assign(taken.begin(), taken.end());
  others->erase(taken.begin(), taken.end());
  Say(absl::StrCat("history gate: diff coverage: a changed line is open in ",
                   absl::StrJoin(open, ", "), ": ", guests->size(), " of the ",
                   all, " other tests can cover it"));
  return true;
}

// Measures `run` in batches (BatchesOfRoundTwo), each report added to those
// before it, until no changed line or branch of dcfs/ is open: `end` says what
// is left. False once the gate ended.
bool Gate::MeasureBatches(const std::vector<std::string> &judged,
                          const std::vector<std::string> &run,
                          CoveredSoFar *absl_nonnull covered,
                          std::string *absl_nonnull report,
                          BatchEnd *absl_nonnull end,
                          bool *absl_nonnull refused,
                          std::string *absl_nonnull verdict) {
  std::vector<std::vector<std::string>> batches = BatchesOfRoundTwo(run);
  size_t measured = 0;
  for (size_t n = 0; n < batches.size(); ++n) {
    Say(absl::StrCat("history gate: diff coverage: batch ", n + 1, " of ",
                     batches.size(), ": ", batches[n].size(), " guests"));
    if (!MeasureBatch(judged, batches[n], covered, report, end, refused,
                      verdict)) {
      return false;
    }
    measured += batches[n].size();
    if (*end == BatchEnd::kProductOpen) continue;
    if (*end == BatchEnd::kProductClosed && measured < run.size()) {
      Say(absl::StrCat(
          "history gate: diff coverage: no changed line or "
          "branch of dcfs/ is open after batch ",
          n + 1, ": the other ", run.size() - measured, " guests are not run"));
    }
    return true;
  }
  return true;
}

// The second round of a range that changes dcfs/: `refused` and `verdict` are
// the first's before it and those of both after it. Of the `others`, those that
// can cover an open line are measured, until none of dcfs/ is open. What they
// show can open a line of one more file, whose guests are measured then: a
// report still refused has seen every guest that can cover the line. A guest
// that fails only in the coverage build and is not run does not refuse the
// range: the gate's plain run and CI's nightly coverage job judge it. `report`
// is empty when a test that failed has refused it. False once the gate ended.
bool Gate::SecondRound(const std::vector<std::string> &judged,
                       std::vector<std::string> others,
                       std::string *absl_nonnull report,
                       bool *absl_nonnull refused,
                       std::string *absl_nonnull verdict) {
  CoveredSoFar covered;
  if (!report->empty()) {
    covered.text = ReadFile(*report);
    covered.trouble = syscalls::unlink(*report);
  }
  BatchEnd end = BatchEnd::kProductOpen;
  while (end == BatchEnd::kProductOpen) {
    std::vector<std::string> guests;
    if (!TakeGuestsOfOpenFiles(judged, *verdict, &others, &guests)) {
      return false;
    }
    if (guests.empty()) return true;
    std::vector<std::string> run;
    std::vector<std::string> dropped;
    if (!CoverageRunSet(guests, &run, &dropped)) return false;
    Say(
        absl::StrCat("history gate: diff coverage: dcfs's own tests leave a "
                     "changed line uncovered: measuring the ",
                     run.size(), " others CI's coverage run holds"));
    if (!MeasureBatches(judged, run, &covered, report, &end, refused,
                        verdict)) {
      return false;
    }
  }
  return true;
}

// One batch of the second round: its report is added to `covered` and put in
// `report`, and the check judges all of it (`refused`, `verdict`). `end` says
// what it leaves. The guests cover lines of dcfs/ alone, so an open line of a
// tool asks for no next batch: the range is refused for it at once. `report` is
// empty when a test of the batch failed. False once the gate ended.
bool Gate::MeasureBatch(const std::vector<std::string> &judged,
                        const std::vector<std::string> &batch,
                        CoveredSoFar *absl_nonnull covered,
                        std::string *absl_nonnull report,
                        BatchEnd *absl_nonnull end, bool *absl_nonnull refused,
                        std::string *absl_nonnull verdict) {
  size_t refusals = refusals_.size();
  std::string part;
  if (!MeasureCoverage(judged, batch, &part)) return false;
  if (refusals_.size() != refusals) {
    report->clear();
    *end = BatchEnd::kTestFailed;
    return true;
  }
  if (!JoinBatchReport(part, covered, report) ||
      !JudgeCoverage(judged, *report, refused, verdict)) {
    return false;
  }
  bool open = *refused;
  if (open && !ProductUncovered(judged, *report, &open)) return false;
  *end = open ? BatchEnd::kProductOpen : BatchEnd::kProductClosed;
  return true;
}

// The check of CI's coverage job, over `judged` and the combined report of
// their `tests`, and of `others` too if those leave a line of dcfs/ uncovered:
// its refusal refuses the range, its no verdict is the gate's.
bool Gate::CheckDiffCoverage(const std::vector<std::string> &judged,
                             std::vector<std::string> tests,
                             const std::vector<std::string> &others) {
  absl::c_sort(tests);
  tests.erase(std::ranges::unique(tests).begin(), tests.end());
  std::string report;
  size_t refusals = refusals_.size();
  if (tests.empty() && others.empty()) {
    // Files in no package have no test, so no record: the check reads an
    // empty report (a write that fails leaves it no report, which is no
    // verdict).
    report = absl::StrCat(scratch_, "/no_coverage.dat");
    dcfs::LogIfFailed(WriteFile(report, "", kFileMode),
                      "the check finds no report and gives no verdict");
  } else if (!tests.empty() && !MeasureCoverage(judged, tests, &report)) {
    return false;
  }
  // A test failed under coverage (refusals the range checks found are not
  // that).
  if (refusals_.size() != refusals) return true;
  bool refused = false;
  std::string verdict;
  if (!report.empty() && !JudgeCoverage(judged, report, &refused, &verdict)) {
    return false;
  }
  bool again = report.empty();
  if (refused && !others.empty() && !ProductUncovered(judged, report, &again)) {
    return false;
  }
  if (!others.empty() && again &&
      !SecondRound(judged, others, &report, &refused, &verdict)) {
    return false;
  }
  absl::FPrintF(stderr, "%s", verdict);
  if (refused) {
    refusals_.push_back(
        absl::StrCat(kDiffCoverageTool, " refused ", base_, "..", tip_,
                     "; fix: the report above from ", kDiffCoverageTool,
                     " says what to change"));
  }
  return true;
}

// What the range changes of the lines it adds, from the tool that the check
// asks too (tools/unchanged_lines.h): `files` has a row for each file with a
// hunk. The tool is built at BASE like the others (a self-check brings its
// own); its failure is no verdict.
bool Gate::UnchangedLines(
    absl::btree_map<std::string, dcfs::AddedLines> *files) {
  std::string rows;
  bool refused = false;
  if (!RunBuiltTool(
          kUnchangedTool,
          {absl::StrCat("--base=", base_), absl::StrCat("--head=", tip_)},
          kNoRefusal, &refused, &rows)) {
    return false;
  }
  *files = dcfs::ParseUnchangedRows(rows);
  return true;
}

// Of `labels`, files of tools/ or of bench/, those that one of `tests` depends
// on. False once the gate ended.
bool Gate::FilesOfTests(const std::vector<std::string> &labels,
                        const std::vector<std::string> &tests,
                        absl::btree_set<std::string> *absl_nonnull files) {
  if (tests.empty()) return true;
  absl::StatusOr<std::string> found = BazelOutput(
      {"query", "--output=label",
       absl::StrCat("set(", absl::StrJoin(labels, " "), ") intersect deps(set(",
                    absl::StrJoin(tests, " "), "))")});
  if (!found.ok()) {
    if (SignalPending()) return Interrupted();
    return Die(absl::StrCat("the tests ", kToolFiles,
                            " cannot be queried: ", found.status().ToString()));
  }
  for (std::string &label : NonBlankLines(*found)) {
    files->insert(std::move(label));
  }
  return true;
}

// Judges those of `files` (of tools/, or of bench/; by label) that a test of
// CI's coverage run depends on, with those tests, and skips the others. CI's
// coverage job (.github/ci/coverage.sh --config=presubmit) runs `bazel coverage
// //...` over the small and medium tests (.bazelrc, `test:presubmit`), guests
// included: the gate runs those same tests, so its report holds what CI's holds
// for the file, and a file none of whose tests CI runs has no record there
// either. However many the files are, Bazel is asked for the tests that depend
// on them, for those of these that the run holds (CoverageRunSet), and for the
// files that these depend on: once each. False once the gate ended.
bool Gate::SelectToolTests(
    const absl::btree_map<std::string, std::string> &files,
    Selection *absl_nonnull chosen) {
  if (files.empty()) return true;
  std::vector<std::string> labels;
  labels.reserve(files.size());
  for (const auto &[label, file] : files) labels.push_back(label);
  std::vector<std::string> found;
  if (!DependentTests(labels, kToolFiles, &found)) return false;
  std::vector<std::string> tests =
      dcfs::TestsThatCover(files.begin()->second, found);
  std::vector<std::string> run;
  std::vector<std::string> dropped;
  if (!tests.empty() && !CoverageRunSet(tests, &run, &dropped)) return false;
  if (!dropped.empty()) {
    Say(
        absl::StrCat("history gate: diff coverage: CI's coverage run leaves "
                     "out ",
                     absl::StrJoin(dropped, ", ")));
  }
  absl::btree_set<std::string> covered;
  if (!FilesOfTests(labels, run, &covered)) return false;
  for (const auto &[label, file] : files) {
    if (covered.contains(label)) {
      chosen->judged.push_back(file);
    } else {
      chosen->skipped.push_back(
          absl::StrCat(file, " (no test of CI's coverage run depends on it)"));
    }
  }
  chosen->tests.insert(chosen->tests.end(), run.begin(), run.end());
  return true;
}

// Sorts `file` into `chosen`: skipped, among the files whose tests are asked
// for together (SelectProductTests, SelectToolTests), or judged with none: no
// package or target names it. Bazel fails a query of a source file that no
// target names, so it is told by the package's targets. False once the gate has
// ended: these cannot be queried, or a signal came.
bool Gate::SelectFile(
    const std::string &file,
    const absl::btree_map<std::string, dcfs::AddedLines> &rows,
    Selection *chosen) {
  // A file with no hunk that did not move (a mode change) is judged as it
  // always was.
  auto found = rows.find(file);
  if (found != rows.end() && found->second.unchanged.size() ==
                                 static_cast<size_t>(found->second.added)) {
    chosen->skipped.push_back(
        absl::StrCat(file,
                     " (no changed line to judge: a dropped retired "
                     "qualifier, a reflow, a comment, an #include or a move "
                     "at most)"));
    return true;
  }
  std::optional<std::string> package = PackageOf(file);
  if (!package) {
    // No test can depend on it: it is judged as it is, with its own lines.
    chosen->unpackaged.push_back(file);
    return true;
  }
  absl::StatusOr<const absl::btree_set<std::string> *> known =
      PackageTargets(*package);
  if (!known.ok()) {
    if (SignalPending()) return Interrupted();
    return Die(absl::StrCat(
        file, ": its tests cannot be queried: ", known.status().ToString()));
  }
  std::string label = dcfs::SourceLabel(*package, file);
  if (!(*known)->contains(label)) {
    chosen->unpackaged.push_back(file);
  } else if (dcfs::IsProductFile(file)) {
    chosen->product.push_back(file);
    product_labels_[file] = label;
    chosen->product_labels.push_back(std::move(label));
  } else {
    (absl::StartsWith(file, "bench/") ? chosen->bench : chosen->tools)
        .emplace(std::move(label), file);
  }
  return true;
}

// The labels of the files the range adds or changes that bring tests of their
// own (BringsOwnTests) and that a Bazel target names; those no target names
// have none. False once the gate ended.
bool Gate::OwnFileLabels(const std::vector<std::string> &changed,
                         std::vector<std::string> *absl_nonnull labels) {
  for (const std::string &file : changed) {
    if (!dcfs::BringsOwnTests(file)) continue;
    std::optional<std::string> package = PackageOf(file);
    if (!package) continue;
    absl::StatusOr<const absl::btree_set<std::string> *> known =
        PackageTargets(*package);
    if (!known.ok()) {
      if (SignalPending()) return Interrupted();
      return Die(absl::StrCat(
          file, ": its tests cannot be queried: ", known.status().ToString()));
    }
    std::string label = dcfs::SourceLabel(*package, file);
    if ((*known)->contains(label)) labels->push_back(std::move(label));
  }
  return true;
}

// Of `others`, the tests that depend on a file the range itself adds or
// changes outside dcfs/ and tools/, a .cc, .c or .sh file (BringsOwnTests): its
// own guests, mostly. One query asks for them all; a file that no Bazel target
// names has none. False once the gate ended.
bool Gate::RangeOwnTests(const std::vector<std::string> &changed,
                         const std::vector<std::string> &others,
                         std::vector<std::string> *absl_nonnull brought) {
  std::vector<std::string> labels;
  if (!OwnFileLabels(changed, &labels)) return false;
  if (labels.empty()) return true;
  std::vector<std::string> found;
  if (!DependentTests(labels, "the range's own files bring", &found)) {
    return false;
  }
  for (const std::string &test : found) {
    if (absl::c_linear_search(others, test)) brought->push_back(test);
  }
  return true;
}

// The tests of the changed files of dcfs/, in the two rounds of RoundsOf:
// nearly every guest test depends on each of the files, so one query asks for
// all of them. The first round is narrowed to CI's coverage run here, the
// second only once it is needed (SecondRound). False once the gate ended.
bool Gate::SelectProductTests(Selection *absl_nonnull chosen) {
  if (chosen->product.empty()) return true;
  std::vector<std::string> found;
  if (!DependentTests(chosen->product_labels, "of the changed files of dcfs/",
                      &found)) {
    return false;
  }
  dcfs::CoverageRounds rounds = dcfs::RoundsOf(found);
  // The guests of the range's own files go to the first round, which then
  // measures what the range itself tests; the second does not measure them
  // again.
  std::vector<std::string> brought;
  if (!rounds.others.empty() &&
      !RangeOwnTests(chosen->changed, rounds.others, &brought)) {
    return false;
  }
  // More than kMostRangeTests of them (a change to guest/init brings
  // hundreds) are the first batches of the second round instead.
  range_own_.clear();
  if (brought.size() > kMostRangeTests) {
    Say(absl::StrCat("history gate: diff coverage: ", brought.size(),
                     " guests depend on the files the range itself changes, "
                     "more than ",
                     kMostRangeTests, ": the first batches of round two"));
    range_own_ = std::move(brought);
    brought.clear();
  }
  std::vector<std::string> first = rounds.own;
  first.insert(first.end(), brought.begin(), brought.end());
  std::erase_if(rounds.others, [&brought](const std::string &test) {
    return absl::c_linear_search(brought, test);
  });
  std::vector<std::string> own;
  std::vector<std::string> dropped;
  if (!first.empty() && !CoverageRunSet(first, &own, &dropped)) return false;
  std::string note;
  if (!brought.empty()) {
    auto guests = static_cast<size_t>(
        absl::c_count_if(own, [&brought](const std::string &test) {
          return absl::c_linear_search(brought, test);
        }));
    note = absl::StrCat("; the range's own guests in round one: ", guests,
                        " of ", brought.size());
  }
  Say(absl::StrCat(
      "history gate: diff coverage: dcfs's own tests: ", own.size(),
      " in CI's coverage run, ", dropped.size(), " not", note));
  chosen->judged.insert(chosen->judged.end(), chosen->product.begin(),
                        chosen->product.end());
  chosen->tests.insert(chosen->tests.end(), own.begin(), own.end());
  chosen->others = std::move(rounds.others);
  return true;
}

// The tests of the files that SelectFile put aside: those of tools/, of bench/
// and of dcfs/. False once the gate ended.
bool Gate::SelectTests(Selection *absl_nonnull chosen) {
  for (const auto *files : {&chosen->tools, &chosen->bench}) {
    if (!SelectToolTests(*files, chosen)) return false;
  }
  return SelectProductTests(chosen);
}

// A range that changes no file diff coverage judges pays nothing; alone, the
// mode says so.
bool Gate::NoFileJudged() const {
  if (before_tests_) {
    Say("history gate: diff coverage: the range changes no file that diff "
        "coverage judges");
  }
  return true;
}

// Diff coverage (the header): the check of CI's coverage job, early, for the
// changed files whose every dependent test the gate can run, and which have a
// line that changes behaviour (tools/unchanged_lines.h: not only a dropped
// qualifier of a retired namespace, a reflow or a comment). The tests of the
// others are not run for them; the check reads the same lines itself.
bool Gate::DiffCoverage() {
  if (!mode_.empty()) {
    // The coverage job judges every changed C++ file, these among them, from
    // the last commit it passed at, on the same push and pull request. Here it
    // was 4551 of the 4649 s of run 51236694270.
    Say("history gate: diff coverage: not run in CI's modes; CI's coverage "
        "job judges the changed files");
    return true;
  }
  Selection chosen;
  if (!ChangedFiles(&chosen.changed)) return false;
  std::vector<std::string> files;
  absl::c_copy_if(chosen.changed, std::back_inserter(files),
                  dcfs::IsDiffCoverageFile);
  if (files.empty()) return NoFileJudged();
  std::int64_t started = Monotonic();
  if (!AtTip()) return false;
  absl::btree_map<std::string, dcfs::AddedLines> rows;
  if (!UnchangedLines(&rows)) return false;
  for (const std::string &file : files) {
    if (!SelectFile(file, rows, &chosen)) return false;
  }
  if (!SelectTests(&chosen)) return false;
  std::vector<std::string> &judged = chosen.judged;
  std::vector<std::string> &skipped = chosen.skipped;
  std::vector<std::string> &unpackaged = chosen.unpackaged;
  if (SignalPending()) return Interrupted();
  std::vector<std::string> parts;
  if (!judged.empty()) {
    parts.push_back(absl::StrCat("judged ", absl::StrJoin(judged, ", ")));
  }
  if (!unpackaged.empty()) {
    parts.push_back(
        absl::StrCat("judged with no tests (no Bazel package or "
                     "target names it) ",
                     absl::StrJoin(unpackaged, ", ")));
  }
  if (!skipped.empty()) {
    parts.push_back(absl::StrCat("skipped ", absl::StrJoin(skipped, ", ")));
  }
  Say(absl::StrCat("history gate: diff coverage: ",
                   absl::StrJoin(parts, "; ")));
  judged.insert(judged.end(), unpackaged.begin(), unpackaged.end());
  bool done = judged.empty() ||
              CheckDiffCoverage(judged, std::move(chosen.tests), chosen.others);
  StageTime("diff coverage", Monotonic() - started);
  return done;
}

// What AFTER runs the tests of, and the analysis of the tree under coverage
// reads: the test roots and `//...` (see After).
std::vector<std::string> Gate::TreeTargets() const {
  std::vector<std::string> targets = roots_;
  targets.emplace_back("//...");
  return targets;
}

// What AFTER's first invocation runs the tests of: TreeTargets, the manual
// formal tests and the kernel variants of the range. The run set, its listing
// and the analysis of the tree leave the manual tests out: no listing holds
// them, so they are neither lost nor new tests.
std::vector<std::string> Gate::AfterTargets() const {
  std::vector<std::string> targets = TreeTargets();
  targets.insert(targets.end(), formal_.begin(), formal_.end());
  targets.insert(targets.end(), variants_.begin(), variants_.end());
  return targets;
}

// Whether Bazel judged each of `labels`, tests (`what`) that AFTER's first
// invocation holds besides the tree's: a summary line PASSED, run or served
// from its cache. A test no line names (a tag filter, a skip) is no pass. Says
// that the tests of `stage` passed.
bool Gate::Judged(const std::vector<std::string> &labels, std::string_view what,
                  std::string_view stage) {
  if (labels.empty()) return true;
  absl::btree_set<std::string> passed;
  for (const std::string &output : Outputs()) {
    for (std::string &label : dcfs::PassedTargets(output)) {
      passed.insert(std::move(label));
    }
  }
  for (const std::string &label : labels) {
    if (!passed.contains(label)) {
      return Die(absl::StrCat(
          what, " ", label, " has no verdict in AFTER's run at ", Short(tip_),
          " (a tag filter or a skip left it out); fix: run `bazel test ", label,
          "` and the gate again"));
    }
  }
  Say(absl::StrCat("history gate: ", stage,
                   ": passed: ", absl::StrJoin(labels, ", ")));
  return true;
}

// The flags of a coverage run of tests (diff coverage's), and of the listing
// that tells what it would run, besides CI's own (CoverageArguments): the
// tests'. The one list, so that the listing and the run cannot differ.
std::vector<std::string> Gate::CoverageTestFlags() {
  std::vector<std::string> flags = {"--test_summary=short",
                                    "--test_output=errors",
                                    "--ui_event_filters=+info,+error,+warning"};
  return flags;
}

// Of `candidates`, the tests that CI's coverage run holds, in `run`; the
// others, each with why, in `dropped`. By size and tag a query decides
// (CoverageRunQuery); of those, Bazel's own listing of the coverage run
// (ListTests, with CoverageArguments(candidates, flags) as the run itself has
// them) leaves out what coverage cannot run: a test it skips as incompatible.
// False once the gate ended.
bool Gate::CoverageRunSet(const std::vector<std::string> &candidates,
                          std::vector<std::string> *run,
                          std::vector<std::string> *dropped) {
  absl::StatusOr<std::string> kept =
      BazelOutput({"query", "--output=label",
                   CoverageRunQuery(absl::StrCat(
                       "set(", absl::StrJoin(candidates, " "), ")"))});
  if (!kept.ok()) {
    if (SignalPending()) return Interrupted();
    return Die(absl::StrCat(
        "the tests that CI's coverage run holds cannot be listed at TIP (",
        kept.status().ToString(), "); fix: run the gate again"));
  }
  std::vector<std::string> sized = NonBlankLines(*kept);
  for (const std::string &target : candidates) {
    if (!absl::c_linear_search(sized, target)) {
      dropped->push_back(
          absl::StrCat(target, " (a large, enormous or manual test)"));
    }
  }
  if (sized.empty()) return true;
  absl::btree_set<std::string> listed;
  if (!ListTests(CoverageArguments(sized, CoverageTestFlags()), Short(tip_),
                 &listed)) {
    return false;
  }
  for (const std::string &target : sized) {
    if (listed.contains(target)) {
      run->push_back(target);
    } else {
      dropped->push_back(absl::StrCat(target, " (incompatible with coverage)"));
    }
  }
  return true;
}

// The labels of those of `files` that a Bazel target names (a file's package
// is the nearest directory above it with a BUILD file, else `fallback_package`:
// formal/ has one in every package, and the root package holds the rest of the
// tree), put in `labels`: Bazel fails a query of a file no target names. False
// once a failure ended the gate.
bool Gate::NamedLabels(const std::vector<std::string> &files,
                       std::string_view fallback_package,
                       absl::btree_set<std::string> *absl_nonnull labels) {
  for (const std::string &file : files) {
    std::string package =
        PackageOf(file).value_or(std::string(fallback_package));
    absl::StatusOr<const absl::btree_set<std::string> *> known =
        PackageTargets(package);
    if (!known.ok()) {
      if (SignalPending()) return Interrupted();
      return Die(absl::StrCat(
          "the targets of ", package, " cannot be listed at TIP (",
          known.status().ToString(), "); fix: run the gate again"));
    }
    std::string label = dcfs::SourceLabel(package, file);
    if ((*known)->contains(label)) labels->insert(label);
  }
  return true;
}

// The calls of MODULE.bazel at `rev` that fetch the model checker's jar and
// its community modules, put in `calls`. False once a failure ended the gate.
bool Gate::CheckerCalls(const std::string &rev,
                        std::vector<std::string> *calls) {
  GitResult text = Git({"show", absl::StrCat(rev, ":MODULE.bazel")});
  if (text.code != 0) {
    return Die(absl::StrCat("`git show ", Short(rev), ":MODULE.bazel` failed ",
                            "(exit ", text.code, "); fix: run the gate again"));
  }
  *calls = dcfs::NamedCalls(
      text.out, std::vector<std::string_view>(dcfs::kCheckerPins.begin(),
                                              dcfs::kCheckerPins.end()));
  return true;
}

// Whether the range changes a call of MODULE.bazel that fetches the model
// checker (kCheckerPins), on any line of it (a hash alone is one): the call is
// the unit, since a pin is whichever of its lines was edited. That changes
// every model's verdict path. A rules_java bump changes the JVM of every TLC
// run too, but it is outside the ruling (model files and the checker), so it
// triggers nothing. False once a failure ended the gate.
bool Gate::CheckerPinChanged(bool *changed) {
  GitResult status = Git({"diff", "--name-status", "--no-renames", base_, tip_,
                          "--", "MODULE.bazel"});
  if (status.code != 0) {
    return Die(absl::StrCat("`git diff MODULE.bazel` failed (exit ",
                            status.code, "); fix: run the gate again"));
  }
  if (status.out.empty()) return true;
  std::vector<std::string> before;
  std::vector<std::string> after;
  if ((!status.out.starts_with("A") && !CheckerCalls(base_, &before)) ||
      (!status.out.starts_with("D") && !CheckerCalls(tip_, &after))) {
    return false;
  }
  *changed = before != after;
  return true;
}

// The query of the manual formal tests the range affects (the header), in
// `expression`, or empty with a line said for why nothing runs: the manual
// dependents, over //formal/..., of the .tla and .cfg under formal/ that
// BASE..TIP changed that a Bazel target names; every manual formal test if a
// BUILD file or .bzl under formal/, anything of third_party/tlaplus/ (the TLC
// rule and checker) or the pin of the TLC jar changed (not the rdeps of the
// targets such a file defines: Bazel gives a package's BUILD file as a
// dependency of all of them, the same set). False once a failure ended the
// gate.
bool Gate::FormalQuery(std::string *expression) {
  GitResult names = Git({"-c", "core.quotePath=false", "diff", "--name-only",
                         "--no-renames", "--diff-filter=AMD", base_, tip_, "--",
                         "formal/", "third_party/tlaplus/"});
  if (names.code != 0) {
    return Die(absl::StrCat("`git diff --name-only ", Short(base_), " ",
                            Short(tip_), " -- formal/` failed (exit ",
                            names.code, "); fix: run the gate again"));
  }
  bool every = false;
  std::vector<std::string> models;
  for (const std::string &file : SplitLines(names.out)) {
    bool formal = file.starts_with("formal/");
    if (!formal || file.ends_with("/BUILD.bazel") || file.ends_with("/BUILD") ||
        file.ends_with(".bzl")) {
      every = true;
    } else if (file.ends_with(".tla") || file.ends_with(".cfg")) {
      models.push_back(file);
    }
  }
  if (!every && !CheckerPinChanged(&every)) return false;
  if (every) {
    *expression = "attr(tags, 'manual', kind(\".*_test rule\", //formal/...))";
    return true;
  }
  if (models.empty()) {
    Say("history gate: formal models: ran nothing: no model file of formal/ "
        "(.tla, .cfg, BUILD.bazel, .bzl), file of third_party/tlaplus/ or pin "
        "of the model checker changed");
    return true;
  }
  absl::btree_set<std::string> labels;
  if (!NamedLabels(models, "formal", &labels)) return false;
  if (labels.empty()) {
    Say("history gate: formal models: ran nothing: no changed model file is "
        "named by a Bazel target");
    return true;
  }
  *expression = absl::StrCat(
      "attr(tags, 'manual', kind(\".*_test rule\", rdeps(//formal/..., set(",
      absl::StrJoin(labels, " "), "))))");
  return true;
}

// The manual formal tests Bazel lists for `expression`, put in `tests`. False
// once a failure ended the gate.
bool Gate::ListManualFormal(const std::string &expression,
                            std::vector<std::string> *tests) {
  absl::StatusOr<std::string> listed =
      BazelOutput({"query", "--output=label", expression});
  if (!listed.ok()) {
    if (SignalPending()) return Interrupted();
    return Die(absl::StrCat("the manual formal tests cannot be listed at TIP (",
                            listed.status().ToString(),
                            "); fix: run the gate again"));
  }
  *tests = NonBlankLines(*listed);
  return true;
}

// The manual formal model checks the range affects (the header): the manual
// tests FormalQuery finds, left in `formal_` for AFTER, whose first invocation
// runs them (AFTER's own targets leave out the manual ones). A failed one is a
// refusal there; CI's modes run none of it, as they run no AFTER.
bool Gate::FormalModels() {
  formal_.clear();
  if (!mode_.empty()) {
    Say("history gate: formal models: not run in CI's modes");
    return true;
  }
  std::string expression;
  if (!FormalQuery(&expression)) return false;
  if (expression.empty()) return true;
  std::vector<std::string> tests;
  if (!ListManualFormal(expression, &tests)) return false;
  if (tests.empty()) {
    Say("history gate: formal models: ran nothing: no manual test depends on a "
        "changed model file; AFTER runs the others");
    return true;
  }
  formal_ = std::move(tests);
  return true;
}

// The file of rows of the tests that have no variant on a kernel.
constexpr std::string_view kNotOnFile = "test/qemu/kernel_not_on.txt";

// The variants: the tests tagged for either series kernel.
std::string VariantSelector() {
  return absl::StrCat("attr(tags, '", dcfs::kVariantTags,
                      "', kind(\".*_test rule\", //test/...))");
}

// The files the range adds or changes that a variant can depend on
// (dcfs::IsVariantSource). A git that fails is no verdict.
bool Gate::VariantFiles(std::vector<std::string> *absl_nonnull files) {
  GitResult names =
      Git({"-c", "core.quotePath=false", "diff", "--name-only", "--no-renames",
           "--diff-filter=AM", base_, tip_, "--", "test/", "bedrock/testonly/",
           "dcfs/testonly/", "fusewire/testonly/"});
  if (names.code != 0) {
    return Die(absl::StrCat("`git diff --name-only ", Short(base_), " ",
                            Short(tip_),
                            " -- test/ bedrock/testonly/ dcfs/testonly/ "
                            "fusewire/testonly/` failed (exit ",
                            names.code, "); fix: run the gate again"));
  }
  for (std::string &file : SplitLines(names.out)) {
    if (dcfs::IsVariantSource(file)) files->push_back(std::move(file));
  }
  return true;
}

// The labels `expression` (a query of tags alone, which loads and analyses
// nothing) names at TIP, in `labels`; `what` says what they are.
bool Gate::ListLabels(const std::string &expression, std::string_view what,
                      absl::btree_set<std::string> *absl_nonnull labels) {
  absl::StatusOr<std::string> listed =
      BazelOutput({"query", "--output=label", expression});
  if (!listed.ok()) {
    if (SignalPending()) return Interrupted();
    return Die(absl::StrCat(what, " cannot be listed at TIP (",
                            listed.status().ToString(),
                            "); fix: run the gate again"));
  }
  for (std::string &label : NonBlankLines(*listed)) {
    labels->insert(std::move(label));
  }
  return true;
}

// The dependencies of the variants, and of the tests of `not_on`, in `graph`:
// one query, cut to the labels of //test, //bedrock, //dcfs and //fusewire,
// which keeps its text small (no external repository, no toolchain).
bool Gate::ReadVariantGraph(const std::vector<dcfs::NotOnRow> &not_on,
                            dcfs::DependencyGraph *absl_nonnull graph) {
  absl::btree_set<std::string> bases;
  for (const dcfs::NotOnRow &row : not_on) bases.insert(row.label);
  std::string roots = VariantSelector();
  if (!bases.empty()) {
    absl::StrAppend(&roots, " + set(", absl::StrJoin(bases, " "), ")");
  }
  absl::StatusOr<std::string> text = BazelOutput(
      {"query", "--output=graph", "--nograph:factored", "--noimplicit_deps",
       absl::StrCat("filter(\"^//(test|bedrock|dcfs|fusewire)[:/]\", deps(",
                    roots, "))")});
  if (!text.ok()) {
    if (SignalPending()) return Interrupted();
    return Die(absl::StrCat(
        "the dependencies of the kernel variants cannot be listed at TIP (",
        text.status().ToString(), "); fix: run the gate again"));
  }
  *graph = dcfs::ParseDependencyGraph(*text);
  return true;
}

// Says a line of what the stage did not run, and keeps it to say it again
// before the pass.
void Gate::SayNotRun(std::string line) {
  Say(line);
  not_run_.push_back(std::move(line));
}

// Says what was chosen: each file with more variants than the limit, with the
// command to run them by hand, each script that other scripts source, and each
// test with no variant on a kernel that depends on a file under the limit.
void Gate::SayVariantChoice(
    const dcfs::VariantChoice &choice,
    const std::vector<dcfs::NotOnRow> &not_on,
    const std::vector<std::string> &sourced,
    const absl::btree_map<std::string, absl::btree_set<std::string>> &reach) {
  for (const auto &[file, count] : choice.over) {
    SayNotRun(absl::StrCat(
        "history gate: kernel variants: NOT run for ", file, ": ", count,
        " variants depend on it (the limit is ", dcfs::kVariantLimit,
        "); run them by hand: bazel test ",
        local_ ? "--config=local" : "--config=remote",
        " --skip_incompatible_explicit_targets $(bazel query --output=label "
        "\"attr(tags, '",
        dcfs::kVariantTags, "', rdeps(//test/..., ", file, "))\")"));
  }
  for (const std::string &file : sourced) {
    SayNotRun(absl::StrCat("history gate: kernel variants: NOT run for ", file,
                           ": a script that other scripts source; the night "
                           "runs its variants"));
  }
  for (const auto &[row, file] : dcfs::NotOnHits(not_on, reach, choice.over)) {
    Say(absl::StrCat("history gate: kernel variants: ", row.label,
                     " has no variant on kernel ", row.kernel, " (", kNotOnFile,
                     ") and depends on ", file, ": it does not run there"));
  }
}

// Moves the variants tagged `tag` from `run` to `taken`; `what` says what they
// are. False once a failure ended the gate.
bool Gate::TakeTagged(std::string_view tag, std::string_view what,
                      absl::btree_set<std::string> *absl_nonnull run,
                      std::vector<std::string> *absl_nonnull taken) {
  absl::btree_set<std::string> tagged;
  if (!ListLabels(
          absl::StrCat("attr(tags, '", tag, "', ", VariantSelector(), ")"),
          what, &tagged)) {
    return false;
  }
  absl::c_set_intersection(*run, tagged, std::back_inserter(*taken));
  for (const std::string &label : *taken) run->erase(label);
  return true;
}

// Leaves out of `run` the variants of the manual tests, by name: the gate runs
// such a test on no kernel, and the night runs it and them (russ, 2026-12-26,
// asked whether they may be left to the nightly run: "ok").
bool Gate::LeaveOutNightOnly(absl::btree_set<std::string> *absl_nonnull run) {
  std::vector<std::string> left;
  if (!TakeTagged(dcfs::kNightOnlyTag,
                  "the kernel variants of night-only tests", run, &left)) {
    return false;
  }
  if (!left.empty()) {
    SayNotRun(
        absl::StrCat("history gate: kernel variants: left to the night, which "
                     "alone runs their test: ",
                     absl::StrJoin(left, ", ")));
  }
  return true;
}

// Leaves out of `run` the variants tagged no-remote-exec, by name: AFTER's
// first invocation runs only the others (a tag filter), so such a variant would
// get no verdict, and the gate would end asking for what cannot help. With
// --local one invocation runs all of them.
bool Gate::LeaveOutLocalOnly(absl::btree_set<std::string> *absl_nonnull run) {
  if (local_ || run->empty()) return true;
  std::vector<std::string> left;
  if (!TakeTagged("no-remote-exec", "the kernel variants that run only here",
                  run, &left)) {
    return false;
  }
  if (!left.empty()) {
    Say(
        absl::StrCat("history gate: kernel variants: left out, runs only on "
                     "this machine (tagged no-remote-exec): ",
                     absl::StrJoin(left, ", "),
                     "; run it by hand: bazel test --config=local ",
                     absl::StrJoin(left, " ")));
  }
  return true;
}

// Keeps in `variants_` those of `run` that Bazel runs on this platform, and
// says by name those it skips as incompatible: `bazel test` with such a label
// named ends in an error (`is incompatible and cannot be built, but was
// explicitly requested`). Bazel's own listing (ListTests) of AFTER's first
// invocation's flags decides, with --skip_incompatible_explicit_targets so
// that it does not end in the error, only for this listing; it analyses the
// targets AFTER builds next, with its flags, so it adds no analysis of its own
// that AFTER does not need.
bool Gate::LeaveOutIncompatible(const absl::btree_set<std::string> &run) {
  std::vector<std::string> wanted(run.begin(), run.end());
  std::vector<std::string> argv =
      BazelTestArguments(local_ ? "whole" : "remote", wanted);
  argv.insert(std::ranges::find(argv, "--"),
              "--skip_incompatible_explicit_targets");
  absl::btree_set<std::string> listed;
  if (!ListTests(std::move(argv), absl::StrCat(Short(tip_), "-variants"),
                 &listed)) {
    return false;
  }
  std::vector<std::string> skipped;
  for (std::string &label : wanted) {
    if (listed.contains(label)) {
      variants_.push_back(std::move(label));
    } else {
      skipped.push_back(std::move(label));
    }
  }
  if (!skipped.empty()) {
    Say(
        absl::StrCat("history gate: kernel variants: left out, incompatible "
                     "with the platform: ",
                     absl::StrJoin(skipped, ", ")));
  }
  if (variants_.empty()) {
    Say("history gate: kernel variants: ran nothing: every variant found is "
        "left out above");
  } else {
    Say(absl::StrCat("history gate: kernel variants: run with AFTER: ",
                     absl::StrJoin(variants_, ", ")));
  }
  return true;
}

// Whether `graph` has a node for each variant. A graph without one is no whole
// graph, and a file it does not show would read as a file no variant depends
// on: that is no verdict.
bool Gate::GraphIsWhole(const dcfs::DependencyGraph &graph,
                        const absl::btree_set<std::string> &variants) {
  std::vector<std::string> missing = dcfs::MissingNodes(graph, variants);
  if (missing.empty()) return true;
  constexpr size_t kNamed = 3;
  std::string names;
  for (size_t n = 0; n < std::min(missing.size(), kNamed); ++n) {
    absl::StrAppend(&names, n > 0 ? ", " : "", missing[n]);
  }
  if (missing.size() > kNamed) {
    absl::StrAppend(&names, " and ", missing.size() - kNamed, " more");
  }
  return Die(absl::StrCat(
      "the dependencies of the kernel variants are incomplete at TIP (no node "
      "for ",
      names, "); fix: run the gate again"));
}

// The variants that depend on the changed `files` (the header), with the lines
// that say what runs and what does not. False once a failure ended the gate.
bool Gate::FindVariants(const std::vector<std::string> &files) {
  absl::btree_set<std::string> changed;
  if (!NamedLabels(files, "", &changed)) return false;
  if (changed.empty()) {
    Say("history gate: kernel variants: ran nothing: no changed test file is "
        "named by a Bazel target");
    return true;
  }
  absl::btree_set<std::string> variants;
  if (!ListLabels(VariantSelector(), "the kernel variants", &variants)) {
    return false;
  }
  if (variants.empty()) {
    Say("history gate: kernel variants: ran nothing: Bazel lists no kernel "
        "variant at TIP (tags dcfs-kernel-6-12, dcfs-kernel-7-3)");
    return true;
  }
  GitResult rows = Git({"show", absl::StrCat(tip_, ":", kNotOnFile)});
  if (rows.code != 0) {
    return Die(absl::StrCat("`git show ", Short(tip_), ":", kNotOnFile,
                            "` failed (exit ", rows.code,
                            "); fix: run the gate again"));
  }
  std::vector<dcfs::NotOnRow> not_on = dcfs::ParseNotOn(rows.out);
  dcfs::DependencyGraph graph;
  if (!ReadVariantGraph(not_on, &graph)) return false;
  if (!GraphIsWhole(graph, variants)) return false;
  absl::btree_set<std::string> targets = variants;
  for (const dcfs::NotOnRow &row : not_on) targets.insert(row.label);
  absl::btree_map<std::string, absl::btree_set<std::string>> reach =
      dcfs::TargetsReaching(graph, changed, targets);
  dcfs::VariantChoice choice =
      dcfs::ChooseVariants(reach, variants, dcfs::kVariantLimit);
  std::vector<std::string> sourced =
      dcfs::SourcedScripts(graph, reach, variants);
  SayVariantChoice(choice, not_on, sourced, reach);
  if (choice.run.empty()) {
    Say(choice.over.empty() && sourced.empty()
            ? "history gate: kernel variants: ran nothing: no kernel variant "
              "depends on a changed file; AFTER runs the others"
            : "history gate: kernel variants: ran nothing: the changed files "
              "are named above");
    return true;
  }
  if (!LeaveOutNightOnly(&choice.run)) return false;
  if (!LeaveOutLocalOnly(&choice.run)) return false;
  if (choice.run.empty()) {
    Say("history gate: kernel variants: ran nothing: every variant found is "
        "left out above");
    return true;
  }
  return LeaveOutIncompatible(choice.run);
}

// The kernel variants the range affects (the header): those FindVariants
// finds, left in `variants_` for AFTER, whose first invocation runs them. A
// failed one is a refusal there; CI's modes run none of it, as they run no
// AFTER.
bool Gate::KernelVariants() {
  variants_.clear();
  variants_failed_.clear();
  not_run_.clear();
  variants_seconds_ = -1;
  if (!mode_.empty()) {
    Say("history gate: kernel variants: not run in CI's modes");
    return true;
  }
  std::vector<std::string> files;
  if (!VariantFiles(&files)) return false;
  if (files.empty()) {
    Say("history gate: kernel variants: ran nothing: no test source or data "
        "file under test/ or a testonly/ changed (BUILD files, .bzl and "
        ".md files do not count)");
    return true;
  }
  std::int64_t started = Monotonic();
  if (!FindVariants(files)) return false;
  variants_seconds_ = Monotonic() - started;
  StageTime("kernel variants", variants_seconds_);
  return true;
}

// Keeps one line of what the stage did in each repository a gate records in:
// when, the range, how many variants ran, the seconds the stage took (its
// queries and listing; the variants themselves run inside AFTER) and the
// variants that failed. A pass is recorded elsewhere (Record), and a refused
// gate nowhere, so that this is the one record of both. A line that cannot be
// written is only said: it measures, and judges nothing.
void Gate::KeepVariantsLine() {
  if (variants_seconds_ < 0) return;
  std::string line = absl::StrCat(
      absl::FormatTime("%Y-%m-%dT%H:%M:%SZ", absl::FromUnixSeconds(Realtime()),
                       absl::UTCTimeZone()),
      " ", base_, "..", tip_, " variants=", variants_.size(),
      " seconds=", variants_seconds_, " failed=",
      variants_failed_.empty() ? "none" : absl::StrJoin(variants_failed_, ","),
      "\n");
  for (const std::string &repo : RecordRepos()) {
    std::string dir = absl::StrCat(repo, "/dcfs-history-gate");
    MakeDirectories(dir);
    std::string path = absl::StrCat(dir, "/kernel_variants.log");
    absl::StatusOr<std::string> kept = ReadFile(path);
    if (!WriteFile(path, absl::StrCat(kept.ok() ? *kept : "", line), kFileMode)
             .ok()) {
      Warn(
          absl::StrCat("history gate: cannot keep the line of the kernel "
                       "variants in ",
                       path));
    }
  }
}

// The untagged targets that depend on the static analyzer's library (the
// header): a refusal with the names, as CI's test driver gives it; its search
// is tools/analyzer_dependents.h's. The CI driver refuses them in every one of
// its jobs, which the gate's pass did not foresee on 2026-12-22: it ran only
// there. A query that fails is no verdict.
bool Gate::AnalyzerDependents() {
  std::int64_t started = Monotonic();
  auto query = [this](std::span<const std::string> arguments) {
    return BazelOutput(
        std::vector<std::string>(arguments.begin(), arguments.end()));
  };
  absl::StatusOr<std::vector<std::string>> named =
      dcfs::FindUntaggedDependents(query);
  if (!named.ok()) {
    if (SignalPending()) return Interrupted();
    return Die(
        absl::StrCat("the untagged targets that depend on the static "
                     "analyzer cannot be listed at TIP (",
                     named.status().ToString(), "); fix: run the gate again"));
  }
  StageTime("analyzer dependents", Monotonic() - started);
  if (named->empty()) return true;
  refusals_.push_back(absl::StrCat(dcfs::UntaggedDependentsProblem(*named),
                                   " at ", Short(tip_),
                                   "; fix: ", dcfs::UntaggedDependentsFix()));
  return true;
}

// The analysis of the tree under coverage (the header): `bazel coverage
// --nobuild` of the tree's tests with CI's flags, on every range: no list of
// the files that can change the analysis is complete (a patch of a repository,
// a lock file, a build file named in MODULE.bazel). Analysis fails for a label
// put in a list twice, or a select() no configuration of the coverage build
// can resolve, which no build of the tests of a changed file reads (F1609).
// Bazel exits 1 for an analysis that failed, and the stage ends the run with
// its refusal; any other failure is no verdict. It runs in CI's modes and with
// --local as diff coverage does.
bool Gate::CoverageAnalysis() {
  std::int64_t started = Monotonic();
  if (!mode_.empty()) {
    // A runner's toolchain is restored into its default base, and it runs one
    // configuration: a second base would unpack every repository again.
    std::string base;
    if (!DefaultOutputBase("the coverage analysis gave no verdict", &base)) {
      return false;
    }
    coverage_base_ = absl::StrCat("--output_base=", base);
  }
  std::string output;
  int code = 0;
  if (!RunCoverage(TreeTargets(),
                   {"--nobuild", "--ui_event_filters=+info,+error,+warning"},
                   &output, &code)) {
    return false;
  }
  StageTime("coverage analysis", Monotonic() - started);
  // After an analysis that succeeded Bazel still exits 1, with `ERROR:
  // Couldn't start the build. Unable to run tests`, since --nobuild leaves
  // nothing to run (Bazel 8 on 2026-12-19); every other error line is a
  // failure of the analysis.
  std::vector<std::string> failed = dcfs::FailedBuilds(output);
  std::erase(failed, kNothingToRun);
  if (ListingSucceeded(code, output)) return true;
  for (const std::string &line : SplitLines(output)) {
    if (dcfs::IsShownLine(line)) Warn(line);
  }
  if (!NoKey(output)) return false;
  if (code != kBazelBuildFailed || failed.empty()) {
    return Die(absl::StrCat("the coverage analysis gave no verdict at ",
                            Short(tip_), " (", ExitReason(code, output), ")"));
  }
  std::string link = dcfs::InvocationLink(output);
  refusals_.push_back(absl::StrCat(
      "the analysis of the tree under coverage fails at ", Short(tip_),
      link.empty() ? "" : absl::StrCat(" (", link, ")"), ": ",
      absl::StrJoin(dcfs::FirstErrors(output, kErrorsShown), " | "),
      "; fix: make `bazel coverage --config=presubmit --nobuild //...` "
      "analyse cleanly at TIP, which CI's coverage job needs too; see "
      "docs/coverage.md"));
  return true;
}

// The options of the coverage build in .bazelrc at `rev`, none if it has no
// such file. False once a failure ended the gate.
bool Gate::CoverageOptionsAt(const std::string &rev,
                             std::vector<std::string> *absl_nonnull options) {
  GitResult names = Git({"ls-tree", "--name-only", rev, "--", ".bazelrc"});
  GitResult text = {.code = 0, .out = ""};
  if (names.code == 0 && !names.out.empty()) {
    text = Git({"show", absl::StrCat(rev, ":.bazelrc")});
  }
  if (names.code != 0 || text.code != 0) {
    return Die(absl::StrCat("git cannot read .bazelrc at ", Short(rev),
                            " (exit ", std::max(names.code, text.code),
                            "); fix: run the gate again"));
  }
  *options = dcfs::CoverageOptions(text.out);
  return true;
}

// Whether the range changes an option that only the coverage build has. False
// once a failure ended the gate.
bool Gate::CoverageOptionsChanged(bool *absl_nonnull changed) {
  std::vector<std::string> before;
  std::vector<std::string> after;
  if (!CoverageOptionsAt(base_, &before) || !CoverageOptionsAt(tip_, &after)) {
    return false;
  }
  *changed = before != after;
  return true;
}

// CI's coverage set (the header): the tests of .github/ci/coverage.sh, all of
// them, for a range that changes the options they are built with. A test that
// fails and a target that does not build there refuse the range; any other
// exit is no verdict. CI's modes leave it to the coverage job.
bool Gate::CoverageSet() {
  if (!mode_.empty()) return true;
  bool changed = false;
  if (!CoverageOptionsChanged(&changed)) return false;
  if (!changed) return true;
  std::int64_t started = Monotonic();
  std::vector<std::string> flags = CoverageTestFlags();
  flags.insert(flags.begin(), "--build_tests_only");
  std::string output;
  int code = 0;
  if (!RunCoverage({"//..."}, flags, &output, &code)) return false;
  StageTime("coverage set", Monotonic() - started);
  return code == 0 || TakeCoverageSet(code, output);
}

// What a coverage set that ended with `code` and printed `output` says: the
// targets that did not build and the tests that failed refuse the range. False
// once there is no verdict: Bazel names none.
bool Gate::TakeCoverageSet(int code, const std::string &output) {
  for (const std::string &line : SplitLines(output)) {
    if (dcfs::IsShownLine(line)) Warn(line);
  }
  if (!NoKey(output)) return false;
  std::vector<std::string> failed;
  if (code == kBazelBuildFailed) failed = dcfs::FailedBuilds(output);
  if (code == kBazelBuildFailed || code == kBazelTestsFailed) {
    absl::c_move(dcfs::FailedTargets(output), std::back_inserter(failed));
  }
  if (failed.empty()) {
    return Die(
        absl::StrCat(kCoverageNoVerdict, " (", ExitReason(code, output), ")"));
  }
  std::string link = dcfs::InvocationLink(output);
  refusals_.push_back(absl::StrCat(
      "the range changes the options of the coverage build (.bazelrc), and "
      "CI's coverage set fails at ",
      Short(tip_), ": ", absl::StrJoin(failed, ", "),
      link.empty() ? "" : absl::StrCat(" (", link, ")"),
      "; fix: run `bazel coverage --config=presubmit --build_tests_only ",
      absl::StrJoin(failed, " "),
      "` and fix the change; if it fails under coverage on main too, that is "
      "a red test on main, and is fixed first (AGENTS.md)"));
  return true;
}

// Group 2 (the header): the analyzer's dependents, the tree checks and the run
// set. A refusal is said whole when it is found and the group goes on, so
// that the session has every refusal of it.
bool Gate::Group2() {
  // The quickest first: the analyzer's dependents are a query or three, the
  // tree checks and the run set a minute or so each, and the tree checks
  // refuse more ranges.
  if (!AtTip() || !AnalyzerDependents()) return false;
  ReportNew();
  if (!TreeChecks()) return false;
  ReportNew();
  if (!RunSetStage()) return false;
  ReportNew();
  // Every stage from here reads the tree at TIP, and none leaves another
  // commit checked out: BuildAtBase puts TIP back, and the stages that run
  // tests only run them.
  return AtTip();
}

// The analysis of the tree under coverage, CI's coverage set and diff coverage.
// A tree that cannot be analysed cannot be measured either: diff coverage would
// fail on the same analysis, and nothing it says is a verdict. Nor is it run
// after a set that failed, whose tests hold its own. False once there is no
// verdict; a
// refusal is in refusals_.
bool Gate::CoverageStages() {
  size_t before = refusals_.size();
  if (!CoverageAnalysis()) return false;
  ReportNew();
  if (refusals_.size() != before) return true;
  if (!CoverageSet()) return false;
  ReportNew();
  if (refusals_.size() != before) return true;
  // Beside the tests the queries of diff coverage go to coverage's own Bazel
  // server: the checkout's other one serves one command at a time, and AFTER
  // holds it to its end.
  query_base_ = coverage_server_;
  if (!DiffCoverage()) return false;
  ReportNew();
  return true;
}

// The coverage stages with no AFTER beside them: in CI's modes and with
// --before-tests, which say the refusals of group 2 and these together. A tree
// that does not build has no coverage to read, and nothing else would say so
// here: the build goes first. The refusals so far end the gate.
bool Gate::CoverageAlone() {
  size_t before = refusals_.size();
  if (!TreeBuild()) return false;
  ReportNew();
  if (refusals_.size() == before && !CoverageStages()) return false;
  if (refusals_.empty()) return true;
  FlushRefusals();
  return false;
}

// The tests of //tools at TIP, ahead of the others (the header). False if one
// refused the range, which ends the gate, or once there is no verdict.
bool Gate::ToolTests() {
  if (!mode_.empty()) return true;
  if (!AfterRun("tools", {kToolTests})) return false;
  StageTime("tool tests", secs_tools_);
  if (failures_.empty()) return true;
  RefuseFailures();
  return EndEarly();
}

// Group 3: the tests of //tools, the models, the kernel variants and the tests.
// False once there is no verdict or a test of //tools refused; any other
// refusal is in refusals_.
bool Gate::TestStages() {
  if (!ToolTests()) return false;
  if (!FormalModels() || !KernelVariants()) return false;
  bool done = After();
  KeepVariantsLine();
  return done;
}

// The tools diff coverage runs, built at BASE like the others, for a range that
// changes a file it judges; before the stages that read TIP, since the build
// checks BASE out.
bool Gate::BuildCoverageTools() {
  // CI's modes run no diff coverage.
  if (!mode_.empty()) return true;
  std::vector<std::string> changed;
  if (!ChangedFiles(&changed)) return false;
  if (absl::c_none_of(changed, dcfs::IsDiffCoverageFile)) return true;
  return BuildAtBase(kUnchangedTool) && BuildAtBase(kDiffCoverageTool);
}

// The output base Bazel gives the checkout. False once it cannot say, which
// is no verdict (`no_verdict` says of what).
bool Gate::DefaultOutputBase(std::string_view no_verdict,
                             std::string *absl_nonnull base) {
  absl::StatusOr<std::string> named = BazelOutput({"info", "output_base"});
  if (named.ok()) {
    *base = Trimmed(*named);
    return true;
  }
  if (SignalPending()) return Interrupted();
  return Die(absl::StrCat(no_verdict, " (", named.status().ToString(), ")"));
}

// The coverage stages and the tests, side by side: each has a Bazel server of
// its own, and the longer one is what they take. The range passes only if both
// do. A refusal of one lets the other go on, so that the session has the red
// tests and the uncovered lines of one gate; a half with no verdict ends the
// gate when the tests are it, and is waited for when the coverage is. A test of
// //tools that fails ends both.
bool Gate::BothHalves() {
  // The name bazel_gate.py gives the base (apart). It is not read from the link
  // to the base: an analysis alone makes none.
  std::string base;
  if (!DefaultOutputBase(kCoverageNoVerdict, &base)) return false;
  coverage_server_ = absl::StrCat("--output_base=", base, "-coverage");
  pid_t gate = syscalls::getpid();
  absl::StatusOr<CoverageChild> child = StartCoverage();
  if (!child.ok()) return Die(child.status().ToString());
  if (child->pid == 0) return RunAsCoverageChild(gate);
  if (!TestStages()) {
    // ESRCH: it ended by itself.
    dcfs::LogIfFailed(
        dcfs::OkIfErrno(dcfs::SignalChildOf(child->pid, gate, SIGTERM), ESRCH),
        "the coverage stages run to their end");
    dcfs::LogIfFailed(syscalls::waitpid(child->pid, nullptr, 0),
                      "the coverage stages are not waited for");
    return false;
  }
  if (!JoinCoverage(*child)) return false;
  if (refusals_.empty()) return true;
  FlushRefusals();
  return false;
}

// Where the process of the coverage stages leaves its refusals.
std::string Gate::CoverageRefusals() const {
  return absl::StrCat(scratch_, "/coverage_refusals");
}

// Starts the process of the coverage stages, a fork: it knows all that the
// stages before have found. Returns in both, with pid 0 in the new one.
absl::StatusOr<Gate::CoverageChild> Gate::StartCoverage() {
  ASSIGN_OR_RETURN(pid_t pid, syscalls::fork());
  if (pid == 0) return CoverageChild{};
  ASSIGN_OR_RETURN(dcfs::FileDescriptor ended, syscalls::pidfd_open(pid));
  return CoverageChild{.pid = pid, .ended = std::move(ended)};
}

// The process of the coverage stages. A verdict is a file with its refusals and
// kJudgedEnd last; with none it writes nothing, and has said why. It ends with
// `gate`, by whose SIGTERM the Bazel it waits for ends too (RunWatched). It
// unwinds (false) as every end of the gate does, but what that puts back and
// removes (the checkout, the CPU group, the scratch directory) is the gate's.
bool Gate::RunAsCoverageChild(pid_t gate) {
  head_.clear();
  scope_.clear();
  mark_.clear();
  dcfs::LogIfFailed(syscalls::prctl<PR_SET_PDEATHSIG>(SIGTERM),
                    "the coverage stages outlive a gate that is killed");
  // The gate may have ended before the call above.
  bool judged = syscalls::getppid() == gate && CoverageStages();
  if (judged) {
    std::string verdict;
    for (const std::string &refusal : refusals_) {
      absl::StrAppend(&verdict, refusal, std::string_view(&kRefusalEnd, 1));
    }
    dcfs::LogIfFailed(WriteFile(CoverageRefusals(),
                                absl::StrCat(verdict, kJudgedEnd), kFileMode),
                      "the coverage stages have no verdict");
  }
  scratch_.clear();
  return false;
}

// Waits for the process of the coverage stages, or for a signal, which ends it
// too.
bool Gate::JoinCoverage(const CoverageChild &child) {
  syscalls::PollEntry entries[] = {{.fd = child.ended, .events = POLLIN},
                                   {.fd = signals_, .events = POLLIN}};
  absl::StatusOr<int> ready = syscalls::poll(entries, absl::InfiniteDuration());
  dcfs::LogIfFailed(ready, "a signal does not end the wait");
  bool interrupted = SignalPending();
  if (interrupted) {
    // ESRCH: it ended by itself.
    dcfs::LogIfFailed(
        dcfs::OkIfErrno(
            dcfs::SignalChildOf(child.pid, syscalls::getpid(), SIGTERM), ESRCH),
        "the coverage stages run to their end");
  }
  dcfs::LogIfFailed(syscalls::waitpid(child.pid, nullptr, 0),
                    "the coverage stages are not waited for");
  return interrupted ? Interrupted() : TakeCoverage();
}

// What the process of the coverage stages found: its refusals, which it has
// said, join the gate's. Only its whole file is a verdict: one that is missing
// or cut (it was killed, a stage had no verdict) never passes for a verdict
// without a refusal.
bool Gate::TakeCoverage() {
  absl::StatusOr<std::string> file = ReadFile(CoverageRefusals());
  std::string_view found;
  if (file.ok()) found = *file;
  if (!absl::ConsumeSuffix(&found, kJudgedEnd)) {
    return Die(
        "the coverage stages gave no verdict (their reason, if they had time "
        "to say one, is above)");
  }
  for (std::string_view refusal :
       absl::StrSplit(found, kRefusalEnd, absl::SkipEmpty())) {
    refusals_.emplace_back(refusal);
  }
  reported_ = refusals_.size();
  return true;
}

// Says the refusals found since the last call, whole (text and fix), the
// moment they are known: a session starts mending at the first it sees. The
// group goes on, and FlushRefusals repeats them at its end.
void Gate::ReportNew() {
  for (; reported_ < refusals_.size(); ++reported_) {
    Warn(absl::StrCat("history gate: REFUSED so far: ", refusals_[reported_]));
  }
}

// The tests of the events in `text` (a file that could not be read is its
// error): those Bazel runs under its filters, or all it configured.
absl::StatusOr<absl::btree_set<std::string>> ReadListing(
    const absl::StatusOr<std::string> &text, bool filtered) {
  if (!text.ok()) return text.status();
  return filtered ? dcfs::TestsRunInEvents(*text) : dcfs::TestsInEvents(*text);
}

// The tests Bazel lists for `argv`, a `bazel test` or `bazel coverage` command
// through BASE's wrapper (BazelTestArguments, RunCoverage's own), with
// `--nobuild` and a build event file added before its `--`: Bazel's own
// analysis decides what is a test and what it skips as incompatible with the
// platform (TestsInEvents). `where` names the checkout in a refusal. An
// analysis, or an event file, that fails is no verdict.
bool Gate::ListTests(std::vector<std::string> argv, const std::string &where,
                     absl::btree_set<std::string> *tests, bool filtered) {
  // A name no earlier listing used: a file an earlier listing of the same
  // checkout left would be read as this one's if Bazel wrote none.
  std::string events =
      absl::StrCat(scratch_, "/events_", where, "_", ++listings_, ".jsonl");
  argv.insert(std::ranges::find(argv, "--"),
              {"--nobuild", absl::StrCat("--build_event_json_file=", events)});
  absl::StatusOr<std::string> python = dcfs::ResolveProgram("python3", path_);
  Pairs environment = {{"BAZELISK_SKIP_WRAPPER", "1"}};
  std::string output;
  absl::StatusOr<dcfs::ChildResult> run =
      python.ok()
          ? dcfs::RunWatched(
                *python, argv, {.environment = environment, .path = path_},
                signals_, [&](std::string_view chunk) { output.append(chunk); })
          : absl::StatusOr<dcfs::ChildResult>(python.status());
  std::string cannot = absl::StrCat("cannot list the tests at ", where);
  if (!run.ok()) {
    return Die(absl::StrCat(cannot, " (", run.status().ToString(), ")"));
  }
  if (run->interrupted) return Interrupted();
  if (!ListingSucceeded(run->exit_code, output)) {
    for (const std::string &line : SplitLines(output)) {
      if (dcfs::IsShownLine(line)) Warn(line);
    }
    if (!NoKey(output)) return false;
    return Die(
        absl::StrCat(cannot, " (", ExitReason(run->exit_code, output), ")"));
  }
  absl::StatusOr<std::string> text = ReadFile(events);
  absl::StatusOr<absl::btree_set<std::string>> listed =
      ReadListing(text, filtered);
  if (!listed.ok()) {
    return Die(absl::StrCat("cannot read the tests Bazel listed at ", where,
                            ": ", listed.status()));
  }
  *tests = *std::move(listed);
  return true;
}

// Every `Weakens:` line of the range's commits that says something on its own
// line, each with its commit and the commit's own date (the author's), read as
// the weakens check reads them (weakens_lines.h). A message or a date git
// cannot read is no verdict.
bool Gate::WeakensLines(
    std::vector<std::pair<std::string, dcfs::WeakensEntry>> *lines) {
  for (const std::string &commit : commits_) {
    GitResult message = Git({"log", "-1", "--format=%B", commit});
    if (message.code != 0) {
      return Die(absl::StrCat("cannot read the message of ", Short(commit),
                              " (git exit ", message.code, ")"));
    }
    GitResult date = Git({"log", "-1", "--format=%as", commit});
    if (date.code != 0) {
      return Die(absl::StrCat("cannot read the date of ", Short(commit),
                              " (git exit ", date.code, ")"));
    }
    for (const dcfs::WeakensLine &line : dcfs::WeakensLinesOf(message.out)) {
      if (!line.first.empty()) {
        lines->emplace_back(
            commit,
            dcfs::WeakensEntry{.text = line.text, .date = Trimmed(date.out)});
      }
    }
  }
  return true;
}

// Whether AFTER runs the tests in two parts: the remote one, and the local one
// for the tests tagged no-remote-exec. Not with --local (one run).
bool Gate::SplitRun() const { return !local_; }

// The tests AFTER would run at the checkout, as this gate run would run
// them: each of its parts listed with its own arguments (the same functions
// that build them, BazelTestArguments over TreeTargets and the roots) and its
// own filters, whose effect the events do not tell (TestsRunInEvents). The
// self-check compares the arguments.
bool Gate::ListRun(const std::string &commit,
                   absl::btree_set<std::string> *run) {
  std::string first_mode = local_ ? "whole" : "remote";
  absl::btree_set<std::string> part;
  if (!ListTests(BazelTestArguments(first_mode, TreeTargets()), Short(commit),
                 &part, true)) {
    return false;
  }
  run->insert(part.begin(), part.end());
  if (!SplitRun()) return true;
  part.clear();
  if (!ListTests(BazelTestArguments("local", roots_),
                 absl::StrCat(Short(commit), "-local"), &part, true)) {
    return false;
  }
  run->insert(part.begin(), part.end());
  return true;
}

// The sources whose blobs at the judging commit (BASE's) tell which gate made
// a list: what builds the listing's arguments and reads its events. An
// untracked rc file or the machine is not in the key; TIP's list is kept only
// after it was compared with BASE's, so a checkout whose rc drops a test is
// refused at that gate.
constexpr std::array<std::string_view, 12> kKeptSources = {
    "tools/history_gate_main.cc", "tools/history_gate.cc",
    "tools/history_gate.h",       "tools/test_roots.bzl",
    "tools/agents/bazel_gate.py", ".bazelrc",
    "tools/test_label.cc",        "tools/test_label.h",
    "tools/verdict_lines.cc",     "tools/verdict_lines.h",
    "tools/command_runner.cc",    "tools/command_runner.h"};

// The lines of the key of the list of `commit`, which `roots` are the test
// roots of: the commit, the blobs of the gate's sources at BASE, how the run is
// split and filtered, and the exact arguments of the listings.
std::vector<std::string> Gate::ListKey(const std::string &commit,
                                       const std::vector<std::string> &roots) {
  std::vector<std::string> key = {absl::StrCat("commit ", commit)};
  for (std::string_view path : kKeptSources) {
    GitResult blob =
        Git({"rev-parse", "--verify", "-q", absl::StrCat(base_, ":", path)});
    key.push_back(absl::StrCat("source ", path, " ",
                               blob.code == 0 ? Trimmed(blob.out) : "-"));
  }
  key.push_back(absl::StrCat("split ", SplitRun() ? 1 : 0));
  std::vector<std::string> targets = roots;
  targets.emplace_back("//...");
  auto words = [&](const std::vector<std::string> &argv) {
    return absl::StrReplaceAll(absl::StrJoin(argv, " "),
                               {{scratch_, "SCRATCH"}});
  };
  key.push_back(absl::StrCat(
      "remote ",
      words(BazelTestArguments(local_ ? "whole" : "remote", targets))));
  if (SplitRun()) {
    key.push_back(
        absl::StrCat("local ", words(BazelTestArguments("local", roots))));
  }
  return key;
}

// Why the kept list in `repo` does not count, or empty and `tests` set when
// it does: the file is whole and its key is `key`.
std::string Gate::TryKeptList(
    const std::string &repo, const std::vector<std::string> &key,
    absl::btree_set<std::string> *absl_nonnull tests) {
  absl::StatusOr<std::string> text =
      ReadFile(absl::StrCat(repo, "/dcfs-history-gate/lists/", base_));
  if (!text.ok()) return absl::StrCat("none (", text.status().ToString(), ")");
  std::optional<dcfs::ParsedKept> parsed = dcfs::ParseKeptListAnyKey(*text);
  if (!parsed.has_value()) return "damaged";
  if (parsed->key != key) {
    return "another one's (its commit, the listing's arguments or the gate's "
           "sources differ)";
  }
  *tests = std::move(parsed->list.tests);
  return "";
}

// BASE's list as the gate of an earlier pass kept it: in the repository of
// --record-in first (BASE was as a rule gated in another lane, and that is
// where its pass was recorded), then in this one's. A list that is missing,
// damaged or another gate's falls through to the next, and then BASE is listed
// as it always was: one line says where a list was found or why none counted,
// and no refusal and no verdict comes from a part of a list.
bool Gate::UseKeptList(absl::btree_set<std::string> *absl_nonnull tests) {
  GitResult source =
      Git({"show", absl::StrCat(base_, ":tools/test_roots.bzl")});
  // The roots are part of the key (the listings' arguments name them).
  std::vector<std::string> key = ListKey(base_, dcfs::ReadRoots(source.out));
  std::vector<std::string> repos = {common_};
  if (!record_dir_.empty()) repos.insert(repos.begin(), record_dir_);
  std::string why;
  for (const std::string &repo : repos) {
    std::string reason = TryKeptList(repo, key, tests);
    if (reason.empty()) {
      Say(absl::StrCat("history gate: run set: kept list of ", base_,
                       " used from ", repo, "; BASE is not analysed"));
      return true;
    }
    absl::StrAppend(&why, why.empty() ? "" : "; ", repo, ": ", reason);
  }
  Say(absl::StrCat("history gate: run set: no kept list of ", base_,
                   " counted (", why, "); listing BASE"));
  return false;
}

// The next records of the directory `dir`, in `buffer`: their size in bytes.
absl::StatusOr<ssize_t> Records(const dcfs::FileDescriptor &dir,
                                absl::FixedArray<char> &buffer) {
  return dcfs::BackingGetdents64(dir, buffer.data(), buffer.size());
}

// The names in the directory `path`.
absl::StatusOr<std::vector<std::string>> NamesIn(std::string_view path) {
  std::vector<std::string> names;
  ASSIGN_OR_RETURN(
      dcfs::FileDescriptor dir,
      dcfs::BackingOpenat(dcfs::DirFd::kCwd, path, O_RDONLY | O_DIRECTORY));
  // chosen: 32 KiB, room for many entries per call; the loop reads to the end.
  constexpr size_t kBufferBytes = 32768;
  absl::FixedArray<char> buffer(kBufferBytes);
  while (true) {
    ASSIGN_OR_RETURN(auto count, Records(dir, buffer));
    if (count == 0) return names;
    RETURN_IF_ERROR(dcfs::ForEachDirentName(
        std::span<const char>(buffer).first(static_cast<size_t>(count)),
        [&](std::string_view name) { names.emplace_back(name); }));
  }
}

// The text of `path`, opened without following a link.
absl::StatusOr<std::string> ReadUnlinkedFile(const std::string &path) {
  ASSIGN_OR_RETURN(
      dcfs::FileDescriptor file,
      dcfs::BackingOpenat(dcfs::DirFd::kCwd, path, O_RDONLY | O_NOFOLLOW));
  return dcfs::ReadAll(file);
}

// The text of /proc/PID/stat.
absl::StatusOr<std::string> ProcessStat(pid_t pid) {
  return ReadFile(absl::StrCat("/proc/", pid, "/stat"));
}

// The gate's pid and its start time, written into its scratch directory for
// the gates that come after it (RemoveStaleScratch). Without them the
// directory is never taken for a stopped gate's.
void Gate::WriteScratchOwner() const {
  pid_t pid = syscalls::getpid();
  absl::StatusOr<std::string> stat = ProcessStat(pid);
  dcfs::LogIfFailed(stat,
                    "the scratch directory has no start time of its owner");
  dcfs::LogIfFailed(
      WriteFile(absl::StrCat(scratch_, "/", dcfs::kScratchOwnerFile),
                dcfs::ScratchOwnerText(pid, stat.value_or("")), kFileMode),
      "the scratch directory stays for ever if this gate is killed");
}

// Says in the checkout's git directory that a gate runs here, for anybody who
// enters the checkout: work in it would void the verdict (StillTip). A gate
// that is killed leaves the file, so one whose process is gone says nothing.
void Gate::MarkRunning() {
  GitResult found = Git({"rev-parse", "--absolute-git-dir"});
  std::string mark = absl::StrCat(Trimmed(found.out), "/", kRunningMark);
  absl::Status written =
      WriteFile(mark,
                absl::StrCat("pid ", syscalls::getpid(), "\nrange ", base_,
                             "..", tip_, "\n"),
                kFileMode);
  dcfs::LogIfFailed(written, "nothing says that a gate runs in this checkout");
  if (written.ok()) mark_ = std::move(mark);
}

// A gate that is killed leaves its scratch directory behind (88 of them had
// piled up in /tmp on 2026-12-24): at its start a gate removes the directories
// of that name that ScratchIsStale names, with `rm -rf`, which never follows a
// link out of one. Its own is never among them.
void Gate::RemoveStaleScratch() const {
  absl::StatusOr<std::vector<std::string>> names = NamesIn(kScratchRoot);
  dcfs::LogIfFailed(names, "stale scratch directories are not looked for");
  absl::StatusOr<std::string> rm = dcfs::ResolveProgram("rm", path_);
  // With no rm in PATH the run below fails, and says so for each directory.
  dcfs::LogIfFailed(rm, "stale scratch directories stay");
  for (const std::string &name : names.value_or(std::vector<std::string>())) {
    std::string directory = absl::StrCat(kScratchRoot, "/", name);
    if (!absl::StartsWith(name, dcfs::kScratchPrefix) ||
        directory == scratch_) {
      continue;
    }
    absl::StatusOr<bool> stale = dcfs::ScratchIsStale(
        dcfs::BackingFstatat(dcfs::DirFd::kCwd, directory, AT_SYMLINK_NOFOLLOW),
        syscalls::getuid(),
        [&] {
          return ReadUnlinkedFile(
              absl::StrCat(directory, "/", dcfs::kScratchOwnerFile));
        },
        ProcessStat);
    if (!stale.ok()) {
      // No owner file is the common case, and no failure.
      if (!absl::IsNotFound(stale.status())) {
        Warn(absl::StrCat("history gate: scratch directory ", directory,
                          " left alone: ", stale.status()));
      }
      continue;
    }
    if (!*stale) continue;
    std::vector<std::string> argv = {"rm", "-rf", directory};
    dcfs::LogIfFailed(
        dcfs::RunProgram(rm.value_or("rm"), argv, dcfs::Capture::kNothing),
        "a stale scratch directory stays");
  }
}

// Writes TIP's list beside the passed record in `repo`, whole or not at all (a
// temporary file, then a rename), and prunes the oldest beyond kKeptLists. A
// failure is one line: the pass stands without it.
void Gate::KeepList(const std::string &repo) {
  if (tip_list_.empty()) return;
  std::string dir = absl::StrCat(repo, "/dcfs-history-gate/lists");
  MakeDirectories(dir);
  std::string path = absl::StrCat(dir, "/", tip_);
  std::string temporary = absl::StrCat(path, ".tmp.", syscalls::getpid());
  if (!WriteFile(temporary,
                 dcfs::FormatKeptList(tip_key_, tip_roots_, tip_list_),
                 kFileMode)
           .ok() ||
      !syscalls::rename(temporary, path).ok()) {
    // ENOENT: the write failed before the file was there.
    dcfs::LogIfFailed(dcfs::OkIfErrno(syscalls::unlink(temporary), ENOENT),
                      "the temporary list stays");
    Warn(absl::StrCat("history gate: cannot keep the list of ", tip_, " in ",
                      dir));
    return;
  }
  absl::StatusOr<std::vector<std::string>> names = NamesIn(dir);
  if (!names.ok()) {
    Warn(absl::StrCat("history gate: cannot prune the kept lists in ", dir,
                      ": ", names.status().ToString()));
    return;
  }
  std::vector<std::pair<std::string, int64_t>> lists;
  struct stat empty = {};
  for (const std::string &name : *names) {
    absl::StatusOr<struct stat> listed =
        syscalls::stat(absl::StrCat(dir, "/", name));
    dcfs::LogIfFailed(listed, "a kept list is taken for the oldest there is");
    lists.emplace_back(name, listed.value_or(empty).st_mtime);
  }
  for (const std::string &old : dcfs::ListsToPrune(lists, dcfs::kKeptLists)) {
    dcfs::LogIfFailed(syscalls::unlink(absl::StrCat(dir, "/", old)),
                      "an old list stays");
  }
}

// BASE's tests: from its kept list, or by analysing BASE.
bool Gate::ListBase(absl::btree_set<std::string> *absl_nonnull tests) {
  return UseKeptList(tests) ||
         (Checkout(base_) && ReadRoots(base_) && ListRun(base_, tests));
}

// TIP's list is kept as soon as it has been compared with BASE's and no test
// is lost (a waived loss is no refusal), also if the gate refuses later: the
// list says what Bazel lists at TIP, which no stage after the run set changes,
// and a list of a tip that never passes hurts nobody: the next gate reads only
// the list of its own BASE, and nothing lands on a tip that has not passed
// (the guard of main's checkout reads the passed record, which only Record
// writes). A gate that records only: not --before-tests, not CI's modes, not
// one run with HISTORY_GATE_TOOLS. A pass confirms it and writes nothing more.
// The pruning to the newest kKeptLists covers these lists too.
void Gate::KeepTipList() {
  if (before_tests_ || !mode_.empty() || !Env(kToolsVariable).empty()) return;
  for (const std::string &repo : RecordRepos()) KeepList(repo);
}

// The tests the gate runs: a test of what AFTER would run at BASE that it does
// not run at TIP stopped running, whatever replaced it (a deletion, a rename,
// a `manual` tag, an incompatibility, a filter), and is refused unless a
// `Weakens:` entry of the range names its label and gives one of the three
// reasons that hold (history_gate.h, WaiverProblem). A test BASE skipped as
// incompatible was never run, and a test added is no loss. BASE's listing (a
// kept one, if BASE's gate passed with one) is made where BASE is checked out,
// after the tools are built, and TIP's where TIP is, which AFTER and the
// coverage analysis then find loaded.
bool Gate::RunSetStage() {
  if (commits_.empty()) return true;
  std::int64_t started = Monotonic();
  absl::btree_set<std::string> base_tests;
  absl::btree_set<std::string> tip_tests;
  if (!ListBase(&base_tests)) return false;
  if (!AtTip() || !ListRun(tip_, &tip_tests)) return false;
  tip_list_ = tip_tests;
  tip_roots_ = roots_;
  tip_key_ = ListKey(tip_, roots_);
  StageTime("run set", Monotonic() - started);
  // A tree whose every test is skipped is no real tree: a loss would be
  // judged against nothing.
  if (base_tests.empty() || tip_tests.empty()) {
    return Die(absl::StrCat("Bazel lists no test to run at ",
                            Short(base_tests.empty() ? base_ : tip_)));
  }
  return JudgeLosses(base_tests, tip_tests);
}

// The files `label` names as its own at BASE: the source files one step from
// it in the graph (its srcs, its guest script, its data), as paths. BASE is
// checked out for the first query; `*at_base` says whether that worked,
// nothing before it.
absl::StatusOr<std::vector<std::string>> Gate::OwnSources(
    std::string_view label, std::optional<bool> *absl_nonnull at_base) {
  if (!at_base->has_value()) *at_base = Checkout(base_);
  if (!**at_base) {
    return dcfs::InternalErrorBuilder() << "BASE cannot be checked out";
  }
  absl::StatusOr<std::string> found =
      BazelOutput({"query", "--output=label",
                   absl::StrCat("kind('source file', deps(", label, ", 1))")});
  if (!found.ok()) return found.status();
  std::vector<std::string> paths;
  for (std::string_view line : SplitLines(*found)) {
    // //pkg:name is the file pkg/name; //:name is name.
    if (!absl::ConsumePrefix(&line, "//")) continue;
    std::string path = absl::StrReplaceAll(line, {{":", "/"}});
    paths.emplace_back(absl::StripPrefix(path, "/"));
  }
  return paths;
}

// The tests BASE ran that TIP does not, each judged against the `Weakens:`
// entries of the range (history_gate.h, JudgeLostTest); the refusal names the
// ones no entry waives, and why each entry that names one does not.
bool Gate::JudgeLosses(const absl::btree_set<std::string> &base_tests,
                       const absl::btree_set<std::string> &tip_tests) {
  std::vector<std::pair<std::string, dcfs::WeakensEntry>> weakens;
  if (!WeakensLines(&weakens)) return false;
  std::vector<dcfs::WeakensEntry> entries;
  entries.reserve(weakens.size());
  for (const auto &[commit, entry] : weakens) entries.push_back(entry);
  auto exists_at = [this](const std::string &commit, std::string_view path) {
    return Git({"cat-file", "-e", absl::StrCat(commit, ":", path)}).code == 0;
  };
  // The files a lost test names as its own, read where it still exists: BASE,
  // checked out the first time one is asked for, and TIP again after.
  std::optional<bool> at_base;
  dcfs::WaiverFacts facts = {
      .tip_run = tip_tests,
      .exists_at_base =
          [&](std::string_view path) { return exists_at(base_, path); },
      .exists_at_tip =
          [&](std::string_view path) { return exists_at(tip_, path); },
      .own_sources =
          [&](std::string_view label) { return OwnSources(label, &at_base); }};
  std::vector<std::string> unwaived;
  std::vector<std::string> problems;
  for (const std::string &lost : dcfs::LostTests(base_tests, tip_tests)) {
    dcfs::WaiverJudgement judged = dcfs::JudgeLostTest(lost, entries, facts);
    if (!judged.waived_by.has_value()) {
      unwaived.push_back(lost);
      for (const std::string &problem : judged.problems) {
        problems.push_back(absl::StrCat(lost, ": ", problem));
      }
      continue;
    }
    Say(absl::StrCat("history gate: run set: ", lost, " waived by ",
                     Short(weakens[*judged.waived_by].first),
                     ": Weakens: ", weakens[*judged.waived_by].second.text));
  }
  // A BASE or a TIP that cannot be checked out is no verdict on the range.
  if (at_base.has_value() && !(*at_base && AtTip())) return false;
  if (unwaived.empty()) KeepTipList();
  if (!unwaived.empty()) {
    refusals_.push_back(
        absl::StrCat(base_, "..", tip_, ": ",
                     dcfs::FormatWaiverRefusal(unwaived, problems)));
  }
  return true;
}

// Group 1: the tools built at BASE and the range checks (commit_subjects,
// gated_files, weakens, grows), which
// all run; every refusal is said and the gate ends there. False once the gate
// has ended.
bool Gate::CheckTheRange() {
  std::int64_t tools_start = Monotonic();
  if (Env(kToolsVariable).empty()) {
    for (std::string_view name : kBuiltTools) {
      if (!BuildTool(name)) return false;
    }
  }
  StageTime("tools built", Monotonic() - tools_start);
  std::int64_t range_start = Monotonic();
  if (!RunRangeTools()) return false;
  StageTime("range checks", Monotonic() - range_start);
  // Group 1 is cheap and every refusal of it is found: they are all said, and
  // the gate ends here, before the run set.
  if (!refusals_.empty()) {
    FlushRefusals();
    return false;
  }
  return true;
}

// The stages that come before those of the coverage, and what these need.
bool Gate::BeforeCoverage() {
  return CheckRange() && Prepare() && CheckTheRange() && Group2() &&
         BuildCoverageTools();
}

// Ends a landing that group 2 or a test of //tools has refused: the refusals
// once more, and what
// was not judged, so that nobody takes them for all there is.
bool Gate::EndEarly() {
  Warn(absl::StrCat(
      "history gate: NOT judged, since the checks above refuse the range: its "
      "build, its coverage and its tests; for the build and the coverage run "
      "`bazel run //tools:history_gate -- ",
      kBeforeTestsFlag, " ", base_, " ", tip_, "`"));
  FlushRefusals();
  return false;
}

// Judges BASE..TIP: this process is BASE's own gate.
bool Gate::Judge() {
  if (!BeforeCoverage()) return false;
  bool alone = !mode_.empty();
  if (!alone && !refusals_.empty()) return EndEarly();
  if (alone && !CoverageAlone()) return false;
  if (alone ? !TestStages() : !BothHalves()) return false;
  StageTime("total", SinceStart());
  if (!mode_.empty()) {
    // Without AFTER the range is not passed for a landing: no record.
    Say(absl::StrCat("history gate: PASSED ", base_, "..", tip_,
                     " (CI's mode: not recorded)"));
    return true;
  }
  return Record();
}

// This gate is BASE's: it judges the range, or only what precedes its tests.
bool Gate::JudgeHere() { return before_tests_ ? JudgeBeforeTests() : Judge(); }

// The gate's groups 1 and 2 as a tool (--before-tests): this process is BASE's
// own gate. Group 1 (the range checks), which ends it on a refusal, and group 2
// (the run set, the tree checks, the analyzer's dependents, the analysis of
// the tree and diff coverage), whose refusals come together; the formal
// models and AFTER are left out, and nothing is recorded.
bool Gate::JudgeBeforeTests() {
  if (!BeforeCoverage() || !CoverageAlone()) return false;
  StageTime("total", SinceStart());
  Say(absl::StrCat(
      "history gate: before tests: ", base_, "..", tip_,
      ": judged the range checks, the run set, the tree checks, the "
      "analysis of the tree and diff coverage; not judged the formal models "
      "and AFTER; no refusal; no pass of the range, nothing recorded"));
  return true;
}

// Whether BASE's gate knows --before-tests: it would otherwise run the whole
// gate. Said when it does not, and then nothing has run.
bool Gate::BaseKnowsBeforeTests() {
  GitResult source =
      Git({"show", absl::StrCat(base_, ":tools/history_gate_main.cc")});
  if (source.code == 0 && absl::StrContains(source.out, kBeforeTestsFlag)) {
    return true;
  }
  return Die(absl::StrCat("the gate of ", base_, " has no ", kBeforeTestsFlag,
                          " and would run a whole gate; fix: rebase the lane "
                          "on main, then run it again"));
}

// Runs another gate (BASE's) on the same range and ends as it does. `head` is
// where this checkout was.
bool Gate::Delegate(std::vector<std::string> command,
                    const std::vector<std::string> &args,
                    const std::string &head) {
  Pairs environment = {{kJudgeVariable, base_},
                       {kStartVariable, absl::StrCat(start_)}};
  if (!head.empty()) environment.emplace_back(kHeadVariable, head);
  // ToolCommand runs the gate from the runfiles of its binary.
  environment.emplace_back(kCheckoutVariable, wt_);
  if (!scope_.empty()) environment.emplace_back(kScopeVariable, scope_);
  std::string program = command.back();
  command.insert(command.end(), args.begin(), args.end());
  absl::StatusOr<dcfs::ChildResult> run = dcfs::RunWatched(
      command.front(), command,
      {.environment = environment,
       .streams = dcfs::ChildStreams::kStderr,
       .path = path_},
      signals_,
      [](std::string_view chunk) { absl::FPrintF(stderr, "%s", chunk); });
  if (!run.ok()) {
    return Die(
        absl::StrCat("cannot run ", program, ": ", run.status().ToString()));
  }
  if (run->interrupted) return Interrupted();
  exit_ = run->exit_code;
  return false;
}

// A BASE that predates this gate is judged by its own tools/history_gate.sh,
// which does the rest as it always did.
bool Gate::RunLegacy() {
  GitResult script =
      Git({"show", absl::StrCat(base_, ":tools/history_gate.sh")});
  if (script.code != 0) {
    return Die(absl::StrCat(base_,
                            " has no tools/history_gate.cc nor "
                            "tools/history_gate.sh to judge with"));
  }
  std::string pattern = "/tmp/history_gate_legacy.XXXXXX";
  absl::StatusOr<dcfs::FileDescriptor> file = syscalls::mkstemp(pattern);
  absl::StatusOr<std::string> bash = dcfs::ResolveProgram("bash", path_);
  if (!file.ok() || !bash.ok() ||
      !WriteFile(pattern, script.out, kFileMode).ok()) {
    return Die("cannot run BASE's tools/history_gate.sh");
  }
  std::vector<std::string> args = {"bash", pattern};
  if (local_) args.emplace_back("--local");
  if (!record_arg_.empty()) {
    args.emplace_back("--record-in");
    args.push_back(record_arg_);
  }
  args.push_back(base_);
  args.push_back(tip_);
  bool done = Delegate({*bash}, {args.begin() + 1, args.end()}, "");
  dcfs::LogIfFailed(syscalls::unlink(pattern), "the temporary script stays");
  return done;
}

// The gate that judges is BASE's, not the one started, which may be TIP's own.
bool Gate::Handover() {
  if (Env(kJudgeVariable) == base_) return JudgeHere();
  std::vector<std::string> args;
  if (local_) args.emplace_back("--local");
  if (before_tests_) args.emplace_back(kBeforeTestsFlag);
  if (!record_arg_.empty()) {
    args.emplace_back("--record-in");
    args.push_back(record_arg_);
  }
  // The mode goes on: BASE's gate runs no AFTER in CI's modes either. BASE
  // is then the resolved range's, which each mode resolves to itself.
  if (!mode_.empty()) args.push_back(mode_);
  args.push_back(base_);
  args.push_back(tip_);
  std::string tools = Env(kToolsVariable);
  if (!tools.empty()) {
    // The self-check's own gate of BASE, if it brings one.
    std::string judge = absl::StrCat(tools, "/history_gate");
    return IsExecutable(judge) ? Delegate({judge}, args, "") : JudgeHere();
  }
  if (before_tests_ && !BaseKnowsBeforeTests()) return false;
  if (Git({"cat-file", "-e", absl::StrCat(base_, ":tools/history_gate.cc")})
          .code != 0) {
    return RunLegacy();
  }
  if (!Prepare() || !BuildTool("history_gate")) return false;
  return Delegate(ToolCommand("history_gate"), args, head_);
}

// One `busctl` call: the user's systemd makes the transient scope `name` of
// `pids` (history_gate_main.cc's header, "CPU group"). The reply comes before
// the move is done, which is no matter. A signal that arrives meanwhile ends
// the call (RunWatched); the caller looks for it.
absl::Status Gate::StartScope(std::string_view name,
                              std::span<const pid_t> pids, int cpu_weight,
                              std::string_view slice) {
  // With HISTORY_GATE_TOOLS the self-check's own busctl, never the real one.
  ASSIGN_OR_RETURN(
      std::string busctl,
      dcfs::ResolveProgram(
          "busctl", Env(kToolsVariable).empty() ? path_ : Env(kToolsVariable)));
  // The user's bus is where a session's login put it, which a shell of an
  // agent may not say.
  std::string runtime = absl::StrCat("/run/user/", syscalls::getuid());
  Pairs environment = {
      {"XDG_RUNTIME_DIR", OrDefault(Env("XDG_RUNTIME_DIR"), runtime)},
      {"DBUS_SESSION_BUS_ADDRESS",
       OrDefault(Env("DBUS_SESSION_BUS_ADDRESS"),
                 absl::StrCat("unix:path=", runtime, "/bus"))}};
  std::vector<std::string> argv =
      dcfs::TransientScopeArguments(name, pids, cpu_weight, slice);
  argv.insert(argv.begin(), "busctl");
  Said said;
  ASSIGN_OR_RETURN(dcfs::ChildResult run,
                   dcfs::RunWatched(busctl, argv,
                                    {.environment = environment,
                                     .streams = dcfs::ChildStreams::kStderr,
                                     .path = path_},
                                    signals_, said));
  if (run.exit_code == 0) return absl::OkStatus();
  return dcfs::InternalErrorBuilder()
         << "busctl exited " << run.exit_code << ": "
         << Trimmed(said.text.substr(0, said.text.find('\n')));
}

// Only in the gate's default mode, which CI's runners have no use for, and
// only in the gate that is started: the one it hands over to is born inside.
// False when a signal ended the call.
bool Gate::EnterCpuGroup() {
  if (!mode_.empty() || before_tests_ || !Env(kScopeVariable).empty()) {
    return true;
  }
  scope_ = absl::StrCat("dcfs-landing-", syscalls::getpid(), ".scope");
  lane_ = Trimmed(Git({"rev-parse", "--show-toplevel"}).out);
  std::vector<pid_t> pids = {syscalls::getpid()};
  std::vector<pid_t> servers = LaneServers(lane_);
  pids.insert(pids.end(), servers.begin(), servers.end());
  absl::Status moved = StartScope(scope_, pids, kLandingCpuWeight, "");
  if (SignalPending()) return Interrupted();
  Say(moved.ok()
          ? absl::StrCat("history gate: CPU group ", scope_,
                         ": itself, Bazel servers: ", servers.size())
          : absl::StrCat("history gate: no CPU group of its own: ", moved));
  return true;
}

// However the gate ends, the servers that live on (the coverage one may have
// started meanwhile) leave for a group of the default weight, so that the
// lane's later work does not keep the share. The landing's group ends with its
// last process.
void Gate::LeaveCpuGroup() {
  if (scope_.empty()) return;
  std::vector<pid_t> servers = LaneServers(lane_);
  if (servers.empty()) return;
  std::string after = absl::StrCat("dcfs-after-", syscalls::getpid(), ".scope");
  absl::Status moved = StartScope(after, servers, kAfterCpuWeight, kLanesSlice);
  // Silent when it went well: the verdict is the last word of the log.
  if (moved.ok()) return;
  Say(absl::StrCat("history gate: no CPU group of its own: ", moved));
}

int Gate::Run(const std::vector<std::string> &args) {
  if (!absl::SimpleAtoi(Env(kStartVariable), &start_)) start_ = Realtime();
  std::string checkout = Env(kCheckoutVariable);
  if (!checkout.empty() && !syscalls::chdir(checkout).ok()) {
    Die(absl::StrCat("cannot enter ", checkout));
  } else if (Parse(args) && Resolve()) {
    if (EnterCpuGroup()) Handover();
    LeaveCpuGroup();
  }
  return exit_;
}

}  // namespace

// The standard library throws only on allocation failure, which this tool does
// not handle (no catch: style 1.2).
// NOLINTNEXTLINE(bugprone-exception-escape): only std::bad_alloc can escape.
int main(int argc, char **argv) {
  absl::StatusOr<absl::flat_hash_map<std::string, std::string>> environment =
      dcfs::ReadEnvironment();
  if (!environment.ok()) {
    absl::FPrintF(stderr, "history_gate: %s\n",
                  environment.status().ToString());
    return 2;
  }
  // `bazel run` starts the gate in its own runfiles and names the invoking
  // checkout here: the gate judges that checkout. The variable is inherited,
  // so it counts only when the gate is in its runfiles; else it was set for
  // an outer run, and the gate judges where it was started.
  auto invoked = environment->find("BUILD_WORKING_DIRECTORY");
  absl::StatusOr<std::string> self = syscalls::readlink("/proc/self/exe");
  absl::StatusOr<std::string> here = syscalls::getcwd();
  if (invoked != environment->end() && !invoked->second.empty() && self.ok() &&
      here.ok() && *here == absl::StrCat(*self, ".runfiles/_main") &&
      !syscalls::chdir(invoked->second).ok()) {
    absl::FPrintF(stderr, "history_gate: cannot enter %s\n", invoked->second);
    return 2;
  }
  // SIGTERM, SIGINT and SIGHUP are read from a descriptor, never handled
  // asynchronously: the gate looks at it while a program runs, so that its
  // processes are ended before the checkout is put back, and the destructor
  // that puts it back runs on the way out of main.
  sigset_t mask;
  sigemptyset(&mask);
  sigaddset(&mask, SIGTERM);
  sigaddset(&mask, SIGINT);
  sigaddset(&mask, SIGHUP);
  absl::StatusOr<dcfs::FileDescriptor> signals = syscalls::signalfd(mask);
  if (!signals.ok() || !syscalls::pthread_sigmask(SIG_BLOCK, mask).ok()) {
    absl::FPrintF(stderr, "history_gate: cannot watch for signals\n");
    return 2;
  }
  Gate gate(*std::move(environment), *std::move(signals));
  // The one place argv gets a length (bedrock/span_of.h).
  std::span<char *> argv_span = dcfs::SpanOf(argv, static_cast<size_t>(argc));
  return gate.Run(
      std::vector<std::string>(argv_span.begin() + 1, argv_span.end()));
}
