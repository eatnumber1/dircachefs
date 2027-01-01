// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// A mutation tester for the C++ and the TLA+ of this repository. It changes one
// thing in the code and runs the tests: a mutant that every test passes is a
// missing test. See README.md, and --help. Run it with
//
//   bazel run //tools/mutation:mutate -- COMMAND --flag=value...
// include-cleaner attributes sigset_t and CLOCK_MONOTONIC to these headers.
#include <bits/time.h>
#include <bits/types/sigset_t.h>
// NOLINTNEXTLINE(modernize-deprecated-headers): the signal names are here.
#include <signal.h>
#include <sys/statfs.h>

#include <cstdint>
#include <ctime>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/container/flat_hash_map.h"
#include "absl/flags/flag.h"
#include "absl/flags/parse.h"
#include "absl/flags/usage.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/time/time.h"
#include "bedrock/environment.h"
#include "bedrock/fd.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "tools/mutation/mutate_commands.h"
#include "tools/mutation/program_host.h"
#include "tools/mutation/run_limits.h"
#include "weakens/process_runner.h"

namespace {

constexpr std::string_view kUsage =
    "mutate COMMAND --flag=value...\n"
    "  generate --out=MUTANTS.json    finds what to change\n"
    "  run --mutants=M --result=R     judges the mutants\n"
    "  changed --range=A..B --result=R    both, for what the commits touch\n"
    "  report RESULT.json...          the table and the survivors\n"
    "  rotation --group=K/N ...       the report of one night's group\n"
    "  reach --testlogs=D --bep=F --out=R    the input of run --reach\n"
    "The exit code is 0, or 1 for a survivor with --fail_on_survivor and for "
    "a report whose run is incomplete, or 2 for an error of the tools.";

using Environment = absl::flat_hash_map<std::string, std::string>;

}  // namespace

// NOLINTBEGIN(misc-use-internal-linkage): the flag objects ABSL_FLAG defines
// are looked up by name from other translation units
// (absl::FindCommandLineFlag).
ABSL_FLAG(std::string, lang, "cpp", "What to mutate: cpp or tla.");
ABSL_FLAG(std::vector<std::string>, modules, {},
          "With --lang=tla: these modules instead of those of the scope.");
ABSL_FLAG(std::string, scope, "",
          "The files to mutate; scope.txt or tla_scope.txt if not given.");
ABSL_FLAG(std::string, arid, "",
          "Where a mutant says nothing; arid.txt or tla_arid.txt without.");
ABSL_FLAG(std::string, sets, "",
          "The TLA+ constants that stand for each other; tla_sets.txt if not "
          "given.");
ABSL_FLAG(std::string, equivalent, "",
          "The known equivalent mutants; equivalent.txt if not given.");
ABSL_FLAG(std::vector<std::string>, operators, {},
          "Only these operators of the README's table. Without it, all but "
          "drop-branch.");
ABSL_FLAG(bool, from_graph, false,
          "Take the files from the build graph, every one that is shipped, "
          "instead of the scope.");
ABSL_FLAG(std::string, files, "",
          "With --from_graph: only the files whose paths begin so.");
ABSL_FLAG(std::string, range, "",
          "Only the functions whose lines these commits touch, A..B.");
ABSL_FLAG(std::string, group, "",
          "K/N: every mutant that falls in this group of the rotation.");
ABSL_FLAG(bool, all, false, "Generate every mutant, not a sample.");
ABSL_FLAG(std::optional<int>, seed, std::nullopt, "Of a sample; 1.");
ABSL_FLAG(std::optional<int>, per_function, std::nullopt,
          "The most mutants of one function in a sample; 2. 0 is no bound.");
ABSL_FLAG(std::optional<int>, max_mutants, std::nullopt,
          "The most mutants; 30 for changed. 0 is no bound, and then changed "
          "takes no sample.");
ABSL_FLAG(std::string, only, "", "Run only the mutants with these ids.");
ABSL_FLAG(std::string, shard, "", "K/N: run only this part of the mutants.");
ABSL_FLAG(int, sample, 0, "Run only so many of the mutants. 0 is all.");
ABSL_FLAG(std::string, bazel, "",
          "The Bazel to run; the workspace's tools/bazel if not given.");
ABSL_FLAG(std::string, bazelrc, "", "One more rc file for every Bazel.");
// chosen: for a machine that does other work too.
ABSL_FLAG(int, jobs, 2, "Bazel's --jobs and --local_test_jobs.");
ABSL_FLAG(std::string, killers, "",
          "The tests: arguments of `bazel test`, with `;` between two runs.");
ABSL_FLAG(std::string, tier, "medium",
          "With TLA+: small, for the small tests of //formal only, or medium.");
// chosen: well over the longest run of the small tests on one mutant.
ABSL_FLAG(int, timeout, 1800, "Seconds for one run of the tests.");
// chosen: a build of the kernels, which the caches lack, and all tests.
ABSL_FLAG(int, baseline_timeout, 7200,
          "Seconds for the tests on the tree without a mutant.");
ABSL_FLAG(bool, baseline, true, "First run the tests without a mutant.");
ABSL_FLAG(std::optional<int>, time_budget, std::nullopt,
          "Minutes after which no mutant starts; 120 for changed. 0 is no "
          "limit.");
ABSL_FLAG(int, disk_floor_gib, dcfs::kDiskFloorGib,
          "GiB of free disk below which no mutant starts.");
ABSL_FLAG(bool, outside_tests, false,
          "For drop-branch: first run the small tests of the finished daemon, "
          "to tell who notices.");
ABSL_FLAG(bool, count_killers, false,
          "For drop-branch: count the tests that link the library and fail. "
          "Slow.");
ABSL_FLAG(std::string, reach, "",
          "What reach wrote: run the tests that saw a mutant's side first, "
          "then confirm the others in batches.");
// chosen: the size that the request for --reach named (2026-12-25).
ABSL_FLAG(int, batch, 20, "With --reach: the mutants of one batch.");
ABSL_FLAG(std::string, trim_disk_cache, "",
          "A Bazel disk cache that nothing else uses, from which what each "
          "mutant adds is deleted.");
ABSL_FLAG(bool, show_output, false,
          "Show the failing lines of the test that kills a mutant.");
ABSL_FLAG(bool, fail_on_survivor, false, "Exit 1 if a mutant survives.");
ABSL_FLAG(std::string, mutants, "", "What generate wrote.");
ABSL_FLAG(std::string, testlogs, "", "The testlogs of a coverage run.");
ABSL_FLAG(std::string, bep, "", "Its --build_event_json_file.");
ABSL_FLAG(std::string, shards_dir, "",
          "The rotation-LANG-KofN[.manifest].json files of one run.");
ABSL_FLAG(std::string, groups_dir, "",
          "K/group.json, the latest results of each group. With run and "
          "--group: the test that killed a mutant in them runs first.");
ABSL_FLAG(std::string, previous_label, "", "Which run the last one was.");
ABSL_FLAG(std::string, plan_problems, "", "What --problems_out wrote.");
ABSL_FLAG(std::string, plan_skipped, "", "What --skipped_out wrote.");
ABSL_FLAG(std::string, out, "", "What generate and reach write.");
ABSL_FLAG(std::string, result, "", "The results of the run.");
ABSL_FLAG(std::string, manifest_out, "",
          "Which mutants this run is to judge, for rotation and report.");
ABSL_FLAG(std::string, survivors_out, "", "The survivors.");
ABSL_FLAG(std::string, summary_out, "", "The table.");
ABSL_FLAG(std::string, merged_out, "", "The results of every shard.");
ABSL_FLAG(std::string, badge_out, "", "The C++ table of every group.");
ABSL_FLAG(std::string, problems_out, "",
          "With --from_graph: the files that have no mutants, with why.");
ABSL_FLAG(std::string, skipped_out, "",
          "The branches that have no mutant, counted by the reason.");
// NOLINTEND(misc-use-internal-linkage)
namespace {
std::string VariableOr(const Environment &environment, std::string_view name,
                       std::string_view otherwise) {
  auto found = environment.find(name);
  return found == environment.end() ? std::string(otherwise) : found->second;
}

// A path that the caller gave: `bazel run` starts the program elsewhere.
class CallerPaths {
 public:
  explicit CallerPaths(const Environment &environment)
      : directory_(VariableOr(environment, "BUILD_WORKING_DIRECTORY", ".")) {}

  std::string Of(const absl::Flag<std::string> &flag) const {
    return Of(absl::GetFlag(flag));
  }
  std::string Of(const std::string &path) const {
    if (path.empty() || path.front() == '/') return path;
    return absl::StrCat(directory_, "/", path);
  }

 private:
  std::string directory_;
};

std::vector<std::string> BazelArgv(const CallerPaths &paths,
                                   std::string_view workspace) {
  std::string bazel = paths.Of(FLAGS_bazel);
  if (bazel.empty()) bazel = absl::StrCat(workspace, "/tools/bazel");
  std::vector<std::string> argv = {bazel};
  std::string rc = paths.Of(FLAGS_bazelrc);
  if (!rc.empty()) argv.push_back(absl::StrCat("--bazelrc=", rc));
  return argv;
}

dcfs::MutateFlags Flags(const Environment &environment) {
  CallerPaths paths(environment);
  std::string workspace =
      VariableOr(environment, "BUILD_WORKSPACE_DIRECTORY", ".");
  return {.workspace = workspace,
          .lang = absl::GetFlag(FLAGS_lang),
          .modules = absl::GetFlag(FLAGS_modules),
          .scope = paths.Of(FLAGS_scope),
          .arid = paths.Of(FLAGS_arid),
          .sets = paths.Of(FLAGS_sets),
          .equivalent = paths.Of(FLAGS_equivalent),
          .operators = absl::GetFlag(FLAGS_operators),
          .from_graph = absl::GetFlag(FLAGS_from_graph),
          .files = absl::GetFlag(FLAGS_files),
          .range = absl::GetFlag(FLAGS_range),
          .group = absl::GetFlag(FLAGS_group),
          .all = absl::GetFlag(FLAGS_all),
          .seed = absl::GetFlag(FLAGS_seed),
          .per_function = absl::GetFlag(FLAGS_per_function),
          .max_mutants = absl::GetFlag(FLAGS_max_mutants),
          .only = absl::GetFlag(FLAGS_only),
          .shard = absl::GetFlag(FLAGS_shard),
          .sample = absl::GetFlag(FLAGS_sample),
          .bazel = BazelArgv(paths, workspace),
          .jobs = absl::GetFlag(FLAGS_jobs),
          .scratch = VariableOr(environment, "TMPDIR", "/tmp"),
          .killers = absl::GetFlag(FLAGS_killers),
          .tier = absl::GetFlag(FLAGS_tier),
          .timeout = absl::GetFlag(FLAGS_timeout),
          .baseline_timeout = absl::GetFlag(FLAGS_baseline_timeout),
          .baseline = absl::GetFlag(FLAGS_baseline),
          .time_budget = absl::GetFlag(FLAGS_time_budget),
          .outside_tests = absl::GetFlag(FLAGS_outside_tests),
          .count_killers = absl::GetFlag(FLAGS_count_killers),
          .reach = paths.Of(FLAGS_reach),
          .batch = absl::GetFlag(FLAGS_batch),
          .trim_disk_cache = paths.Of(FLAGS_trim_disk_cache),
          .show_output = absl::GetFlag(FLAGS_show_output),
          .fail_on_survivor = absl::GetFlag(FLAGS_fail_on_survivor),
          .mutants = paths.Of(FLAGS_mutants),
          .testlogs = paths.Of(FLAGS_testlogs),
          .bep = paths.Of(FLAGS_bep),
          .shards_dir = paths.Of(FLAGS_shards_dir),
          .groups_dir = paths.Of(FLAGS_groups_dir),
          .previous_label = absl::GetFlag(FLAGS_previous_label),
          .plan_problems = paths.Of(FLAGS_plan_problems),
          .plan_skipped = paths.Of(FLAGS_plan_skipped),
          .out = paths.Of(FLAGS_out),
          .result = paths.Of(FLAGS_result),
          .manifest_out = paths.Of(FLAGS_manifest_out),
          .survivors_out = paths.Of(FLAGS_survivors_out),
          .summary_out = paths.Of(FLAGS_summary_out),
          .merged_out = paths.Of(FLAGS_merged_out),
          .badge_out = paths.Of(FLAGS_badge_out),
          .problems_out = paths.Of(FLAGS_problems_out),
          .skipped_out = paths.Of(FLAGS_skipped_out)};
}

// The signals that end the program, as a descriptor: a program that it runs is
// then ended, and the copy of the tree deleted.
absl::StatusOr<dcfs::FileDescriptor> BlockedSignals() {
  sigset_t mask;
  sigemptyset(&mask);
  for (int signal : {SIGTERM, SIGINT, SIGHUP}) sigaddset(&mask, signal);
  ASSIGN_OR_RETURN(dcfs::FileDescriptor signals,
                   bedrock::syscalls::signalfd(mask));
  RETURN_IF_ERROR(bedrock::syscalls::pthread_sigmask(SIG_BLOCK, mask));
  return signals;
}

absl::StatusOr<int> Run(const std::vector<std::string> &arguments) {
  if (arguments.empty()) {
    return dcfs::InvalidArgumentErrorBuilder()
           << "needs a command: generate, run, changed, report, rotation or "
              "reach";
  }
  Environment environment = dcfs::ReadEnvironment();
  ASSIGN_OR_RETURN(dcfs::FileDescriptor signals, BlockedSignals());
  dcfs::MutateFlags flags = Flags(environment);
  std::string path = VariableOr(environment, "PATH", "/usr/bin:/bin");
  dcfs::ChildProgramHost host(path, signals);
  dcfs::ProcessRunner git(path);
  auto clock = []() -> absl::StatusOr<absl::Time> {
    ASSIGN_OR_RETURN(timespec now,
                     bedrock::syscalls::clock_gettime(CLOCK_MONOTONIC));
    return absl::TimeFromTimespec(now);
  };
  auto free_disk = [&]() -> absl::StatusOr<int64_t> {
    ASSIGN_OR_RETURN(struct statfs disk,
                     bedrock::syscalls::statfs(flags.scratch));
    return static_cast<int64_t>(disk.f_bavail) * disk.f_bsize;
  };
  auto log = [](std::string_view line) { absl::FPrintF(stderr, "%s\n", line); };
  return dcfs::RunMutateCommand(
      arguments.front(), {arguments.begin() + 1, arguments.end()}, flags,
      {.host = host,
       .git = git,
       .run = {
           .clock = clock,
           .free_disk = free_disk,
           .disk_floor_gib = absl::GetFlag(FLAGS_disk_floor_gib),
           .log = log,
           .print = [](std::string_view text) { absl::PrintF("%s", text); }}});
}

}  // namespace

// NOLINTNEXTLINE(bugprone-exception-escape): only std::bad_alloc can escape.
int main(int argc, char *absl_nonnull *absl_nonnull argv) {
  absl::SetProgramUsageMessage(kUsage);
  std::vector<std::string> words;
  for (std::string_view word : absl::ParseCommandLine(argc, argv)) {
    words.emplace_back(word);
  }
  absl::StatusOr<int> code = Run({words.begin() + 1, words.end()});
  if (code.ok()) return *code;
  absl::FPrintF(stderr, "mutate: %s\n", code.status().ToString());
  return dcfs::kMutateError;
}
