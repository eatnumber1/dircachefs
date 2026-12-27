// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Self-check of the history gate (tools/history_gate_main.cc) and the hook
// that guards main (tools/githooks/reference-transaction), in scratch git
// repositories: each tool refuses its own bad range, a clean range passes, the
// tree-wide checks run at TIP, and the hook moves main only over a range the
// gate passed. The Bazel the gate runs is a fake (history_gate_fixtures.h).

#include <algorithm>
#include <cstddef>
#include <initializer_list>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/functional/function_ref.h"
#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_replace.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/command_runner.h"
#include "tools/history_gate_fixtures.h"
#include "tools/process_runner.h"
#include "tools/script_test.h"

namespace dcfs {
namespace {

// Lines in a log longer than the tail the gate shows of a failure, and more
// verdict lines than the thirty it shows (kVerdictLines of history_gate.cc).
constexpr int kLongLog = 40;
constexpr int kManyVerdicts = 35;
// bash(1), "Exit Status": 128 plus the signal that ended the gate.
constexpr int kSighupExit = 129;
constexpr int kSigintExit = 130;
constexpr int kSigtermExit = 143;
// Of a git that GitFailingWhen has fail.
constexpr int kGitFailed = 128;
// Of a program that SIGKILL ended (128 + 9).
constexpr int kSigkillExit = 137;

using ::absl_testing::IsOk;
using ::testing::Eq;
using ::testing::HasSubstr;
using ::testing::Not;
using ::testing::UnorderedElementsAre;

using Vars = std::vector<std::pair<std::string, std::string>>;

struct Result {
  int code = 0;
  std::string out;
};

// The exit code of a program that could not be run, as a shell reports it.
constexpr int kNotRun = 127;
constexpr std::string_view kNoCoAuthor = "Co-Authored-By: N/A";
constexpr std::string_view kRemoteFilter = "--test_tag_filters=-no-remote-exec";
constexpr std::string_view kLocalFilter = "--test_tag_filters=no-remote-exec";
constexpr std::string_view kRemoteDownload =
    "--remote_download_outputs=minimal --jobs=100";

std::string Trim(std::string_view text) {
  return std::string(absl::StripAsciiWhitespace(text));
}

size_t Count(std::string_view text, std::string_view needle) {
  size_t count = 0;
  for (size_t at = text.find(needle); at != std::string_view::npos;
       at = text.find(needle, at + needle.size())) {
    ++count;
  }
  return count;
}

// How many lines of `text` contain `needle`.
size_t CountLines(std::string_view text, std::string_view needle) {
  size_t count = 0;
  for (std::string_view line : absl::StrSplit(text, '\n')) {
    if (absl::StrContains(line, needle)) ++count;
  }
  return count;
}

std::string ReadOrEmpty(const std::string &path) {
  absl::StatusOr<std::string> text = ScriptReadFile(path);
  return text.ok() ? *text : "";
}

class HistoryGateTest : public ::testing::Test {
 protected:
  // A `git` first on PATH that fails when `condition` (Python, over argv)
  // holds and is git otherwise.
  Vars GitFailingWhen(std::string_view condition) {
    absl::StatusOr<std::string> git = ResolveProgram("git", ScriptEnv("PATH"));
    absl::StatusOr<std::string> python =
        ResolveProgram("python3", ScriptEnv("PATH"));
    EXPECT_THAT(git, IsOk());
    EXPECT_THAT(python, IsOk());
    std::string directory = absl::StrCat(root_, "/failing_git");
    Run("mkdir", {"-p", directory});
    EXPECT_THAT(ScriptWriteFile(absl::StrCat(directory, "/git"),
                                absl::StrCat("#!", *python, R"py(
import os, sys
if )py",
                                             condition, R"py(:
    sys.exit(128)
os.execv(")py",
                                             *git, R"py(", [")py", *git,
                                             R"py("] + sys.argv[1:])
)py")),
                IsOk());
    Run("chmod", {"+x", absl::StrCat(directory, "/git")});
    return {{"PATH", absl::StrCat(directory, ":", ScriptEnv("PATH"))}};
  }

  void SetUp() override {
    ASSERT_OK_AND_ASSIGN(root_, ScriptNewDirectory("gate"));
    repo_ = absl::StrCat(root_, "/repo");
    tools_ = absl::StrCat(root_, "/tools");
    stub_ = absl::StrCat(root_, "/stub");
    log_ = absl::StrCat(root_, "/tree_log");
    cheap_ = absl::StrCat(root_, "/cheap_env");
    gate_ = ScriptPathFromEnv("HISTORY_GATE");
    Exec("mkdir", {repo_, tools_, stub_}, {}, root_);
    for (std::string_view tool :
         {"weakens_tool", "gated_files_tool", "grows_tool", "commit_subjects",
          "unchanged_lines"}) {
      Run("ln", {"-s", ScriptPathFromEnv(absl::AsciiStrToUpper(tool)),
                 absl::StrCat(tools_, "/", tool)});
      Run("ln",
          {"-s", ScriptPathFromEnv("FIXTURE"), absl::StrCat(stub_, "/", tool)});
    }
    // The busctl the gate asks for a CPU group of its own, and the program
    // that runs the gate with servers.
    for (std::string_view name : {"busctl", "history_gate_run"}) {
      Run("ln",
          {"-s", ScriptPathFromEnv("FIXTURE"), absl::StrCat(stub_, "/", name)});
    }
    Run("git", {"init", "-q", "-b", "main", repo_});
    // The links of Bazel's output bases, which a lane has and git ignores.
    Put(".git/info/exclude", "bazel-out\nbazel-coverage-out\n");
    Put("dcfs/coverage_baseline.txt", "lines 90.00\nbranches 80.00\n");
    Put("lib.py", "def value():\n    return 1\n");
    Put("lib_test.py",
        "def test_value(self):\n    self.assertLessEqual(value(), 1)\n");
    Put("README.md", "docs\n");
    // A followups row with russ's words, there at BASE for the russ lists.
    Put("docs/plan/followups/F900.tsv",
        "F900\t2026-12-16\tMechanization\tany time\tshell: russ, 2026-10-17: "
        "\"no new shell\"\topen\n");
    // The QEMU suite's guest scripts: a test's own (atime.sh), the library it
    // sources, and the data its tests read.
    Put("test/qemu/guest/lib.sh", "log() { :; }\n. \"${DIR}/shared.sh\"\n");
    Put("test/qemu/guest/atime.sh",
        ". \"${DIR}/lib.sh\"\n. \"${DIR}/shared.sh\"\nrun 1\n");
    Put("test/qemu/guest/shared.sh", "shared() { :; }\n");
    // idle.sh is the body of two tests: only their scripts source it.
    Put("test/qemu/guest/idle.sh", "idle() { :; }\n");
    Put("test/qemu/guest/idle_long.sh", ". \"${DIR}/idle.sh\"\nidle long\n");
    Put("test/qemu/guest/idle_short.sh", ". \"${DIR}/idle.sh\"\nidle short\n");
    Put("test/qemu/guest/xfstests.ext4.notrun", "generic/001\n");
    Put("test/qemu/guest/xfstests.ext4.expected_failures",
        "# header\ngeneric/001 a reason\n");
    Put("test/qemu/guest/io_budgets.txt", "write 100\n");
    Put("test/qemu/scripts/run-qemu.sh", "echo run\n");
    // The tests that run the scripts (a script is a test's own if a test names
    // it).
    std::string build;
    for (std::string_view script : {"atime", "idle_long", "idle_short"}) {
      absl::StrAppend(&build, "qemu_test(\n    name = \"", script,
                      "_test\",\n    guest_script = \"guest/", script,
                      ".sh\",\n)\n");
    }
    Put("test/qemu/BUILD.bazel", build);
    Put("dcfs/testonly/invariant_checker.cc", "// checker\n");
    Put("dcfs/dir_cache_fs_test.cc", "TEST(Dir, Old) {}\n");
    // The marker of a BASE that has the C++ gate (RunLegacy otherwise).
    Put("tools/history_gate.cc", "// the gate\n");
    // BASE's Bazel gate, through which the gate runs the tree-wide checks at
    // TIP.
    Put("tools/test_roots.bzl", "TEST_ROOT_PACKAGES = [\n    \"x\",\n]\n");
    // tools/ is a Bazel package (a file elsewhere in it names none).
    Put("tools/BUILD.bazel", "# a package\n");
    Put("tools/agents/bazel_gate.py", kBazelGateOfTests);
    Put("tools/githooks/reference-transaction",
        ReadOrEmpty(ScriptPathFromEnv("HOOK")));
    Run("chmod", {"+x", Path("tools/githooks/reference-transaction")});
    Commit("base", "");
    Git({"config", "core.hooksPath", "tools/githooks"});
    base_ = Rev("HEAD");
  }

  // A MODULE.bazel with the calls that fetch the model checker's jar and its
  // community modules, and one that does not, each with the hash given.
  static std::string ModuleBazel(std::string_view jar,
                                 std::string_view community,
                                 std::string_view other) {
    std::string text = "module(name = \"x\")\n\n";
    using Call = std::pair<std::string_view, std::string_view>;
    for (const auto &[name, hash] :
         {Call{"tla2tools", jar}, Call{"tla_community_modules", community},
          Call{"other", other}}) {
      absl::StrAppend(&text, "http_file(\n    name = \"", name,
                      "\",\n    sha256 = \"", hash, "\",\n)\n\n");
    }
    return text;
  }

  std::string Path(std::string_view relative) const {
    return absl::StrCat(repo_, "/", relative);
  }

  std::string BusctlLog() const { return absl::StrCat(root_, "/busctl_log"); }

  void Put(std::string_view relative, std::string_view text) {
    ASSERT_THAT(ScriptWriteFile(Path(relative), text), IsOk());
  }

  void Append(std::string_view relative, std::string_view text) {
    Put(relative, absl::StrCat(ReadOrEmpty(Path(relative)), text));
  }

  void Replace(std::string_view relative, std::string_view from,
               std::string_view to) {
    Put(relative,
        absl::StrReplaceAll(ReadOrEmpty(Path(relative)), {{from, to}}));
  }

  Vars BaseVars() const {
    return {{"GIT_CONFIG_NOSYSTEM", "1"},
            {"GIT_CONFIG_GLOBAL", "/dev/null"},
            {"GIT_AUTHOR_NAME", "Test"},
            {"GIT_AUTHOR_EMAIL", "t@example.com"},
            {"GIT_COMMITTER_NAME", "Test"},
            {"GIT_COMMITTER_EMAIL", "t@example.com"},
            // No background maintenance or gc in the scratch repos.
            {"GIT_CONFIG_COUNT", "2"},
            {"GIT_CONFIG_KEY_0", "maintenance.auto"},
            {"GIT_CONFIG_VALUE_0", "false"},
            {"GIT_CONFIG_KEY_1", "gc.auto"},
            {"GIT_CONFIG_VALUE_1", "0"},
            {"TREE_LOG", log_},
            {"FIXTURE_DIR", tools_},
            {"FIXTURE_LOG", cheap_},
            {"FIXTURE_BUSCTL_LOG", BusctlLog()},
            // No user bus to reach, whatever busctl a test finds.
            {"XDG_RUNTIME_DIR", root_},
            {"DBUS_SESSION_BUS_ADDRESS",
             absl::StrCat("unix:path=", root_, "/no_bus")},
            {"HISTORY_GATE_TOOLS", stub_}};
  }

  // Runs `program` (found on PATH unless it has a '/'), by default in the
  // scratch repository, with the environment of BaseVars and then `extra`.
  Result Exec(std::string_view program, const std::vector<std::string> &args,
              const Vars &extra = {}, std::string_view directory = "") {
    absl::StatusOr<std::string> path =
        ResolveProgram(program, ScriptEnv("PATH"));
    if (!path.ok()) {
      ADD_FAILURE() << program << ": " << path.status();
      return {.code = kNotRun, .out = ""};
    }
    Vars vars = BaseVars();
    for (const auto &entry : extra) vars.push_back(entry);
    absl::StatusOr<ScriptOutcome> run =
        RunScript(*path, args,
                  {.directory = directory.empty() ? repo_ : directory,
                   .environment = vars});
    if (!run.ok()) {
      ADD_FAILURE() << program << ": " << run.status();
      return {.code = kNotRun, .out = ""};
    }
    return {.code = run->exit_code, .out = run->output};
  }

  // Runs a command that must succeed, and returns what it printed.
  std::string Run(std::string_view program,
                  const std::vector<std::string> &args,
                  const Vars &extra = {}) {
    Result run = Exec(program, args, extra);
    EXPECT_EQ(run.code, 0) << program << " " << absl::StrJoin(args, " ") << "\n"
                           << run.out;
    return run.out;
  }

  std::string Git(const std::vector<std::string> &args) {
    return Run("git", args);
  }

  std::string Rev(std::string_view what) {
    return Trim(Git({"rev-parse", std::string(what)}));
  }

  std::string Head() {
    Result symbolic = Exec("git", {"symbolic-ref", "-q", "HEAD"});
    return symbolic.code == 0 ? Trim(symbolic.out) : Rev("HEAD");
  }

  void Commit(std::string_view subject, std::string_view trailers) {
    Git({"add", "-A"});
    std::vector<std::string> args = {"commit", "-q", "-m",
                                     std::string(subject)};
    if (!trailers.empty()) {
      args.emplace_back("-m");
      args.emplace_back(trailers);
    }
    Git(args);
  }

  // Commits MESSAGE after running `edit`, with the co-author trailer.
  void Change(std::string_view subject, absl::FunctionRef<void()> edit) {
    edit();
    Commit(subject, kNoCoAuthor);
  }

  void Branch(std::string_view name, std::string_view from) {
    Git({"checkout", "-q", "-b", std::string(name), std::string(from)});
  }

  void Checkout(std::string_view name) {
    Git({"checkout", "-q", std::string(name)});
  }

  void Remove(std::initializer_list<std::string> paths) {
    for (const std::string &path : paths) Run("rm", {"-rf", path});
  }

  void ForgetLogs() {
    for (std::string_view suffix :
         {"", ".order", ".env", ".analysis", ".argv", ".listing", ".runset",
          ".analyzer", ".ownsources"}) {
      Remove({absl::StrCat(log_, suffix)});
    }
    Remove({cheap_});
  }

  std::string Log(std::string_view suffix = "") {
    return ReadOrEmpty(absl::StrCat(log_, suffix));
  }

  // The test runs of Log() other than the named tree checks and the tests of
  // //tools, which come before the others: the runs of AFTER itself.
  std::string AfterLog() {
    std::string kept;
    for (std::string_view line :
         absl::StrSplit(Log(), '\n', absl::SkipEmpty())) {
      if (!absl::StrContains(line, "//tools:repo_shape_test") &&
          !absl::StrContains(line, "//tools/...")) {
        absl::StrAppend(&kept, line, "\n");
      }
    }
    return kept;
  }

  // Expects every Bazel invocation since ForgetLogs (queries, `info`, tool
  // builds, tests, coverage) to carry --config=local and none --config=remote:
  // a machine whose own rc makes remote the default would otherwise expand
  // it, and upload, on the ones that do not.
  void ExpectEveryBazelLocal() {
    std::string log = Log(".argv");
    std::vector<std::string_view> lines =
        absl::StrSplit(log, '\n', absl::SkipEmpty());
    EXPECT_FALSE(lines.empty()) << "the fake Bazel saw no invocation";
    for (std::string_view line : lines) {
      EXPECT_THAT(line, HasSubstr("--config=local")) << line;
      EXPECT_THAT(line, Not(HasSubstr("--config=remote"))) << line;
    }
  }

  // Expects the listing of the coverage run (its last command in .listing)
  // and that run (its last in .coverage) to differ in nothing before `--`
  // but the listing's `--nobuild` and event file: the flags of a listing are
  // the run's own.
  void ExpectListingFlagsAreTheRuns() {
    auto flags = [](const std::string &log, bool run) {
      std::vector<std::string> lines =
          absl::StrSplit(log, '\n', absl::SkipEmpty());
      std::vector<std::string> kept;
      if (lines.empty()) return kept;
      std::string line = lines.back();
      line = line.substr(0, line.find(" -- "));
      for (std::string_view word : absl::StrSplit(line, ' ')) {
        if (word == "--nobuild" ||
            absl::StartsWith(word, "--build_event_json_file=")) {
          continue;
        }
        kept.emplace_back(word);
      }
      // The coverage log starts with the commit it ran at.
      if (run && !kept.empty()) kept.erase(kept.begin());
      return kept;
    };
    std::vector<std::string> listing = flags(Log(".listing"), false);
    EXPECT_FALSE(listing.empty()) << "no listing was made";
    EXPECT_EQ(listing, flags(Log(".coverage"), true));
  }

  // The gate, started with the arguments, and what it printed.
  Result Gate(const std::vector<std::string> &args, const Vars &extra = {}) {
    return Exec(gate_, args, extra);
  }

  // Expects the gate, run with `args`, to exit `status` with a message that
  // contains `want`, and to leave HEAD where it was.
  Result Expect(int status, std::string_view want,
                const std::vector<std::string> &args, const Vars &extra = {}) {
    std::string head = Head();
    Result run = Gate(args, extra);
    EXPECT_EQ(run.code, status) << absl::StrJoin(args, " ") << "\n" << run.out;
    EXPECT_THAT(run.out, HasSubstr(want)) << absl::StrJoin(args, " ");
    EXPECT_EQ(Head(), head) << "HEAD was not put back";
    return run;
  }

  // Starts the gate with `args`, sends it `signal` (TERM, INT or HUP) once
  // the program `extra` makes hang has written its pid, and expects the gate
  // to end with `status` (128 plus the signal), the hanging program to be
  // gone, and the checkout to be on its branch and clean, as a normal end
  // leaves it.
  void ExpectSignalEnds(std::string_view signal, int status,
                        const std::vector<std::string> &args,
                        const Vars &extra) {
    std::string branch = Head();
    std::string fifo = absl::StrCat(root_, "/signal_fifo");
    Run("mkfifo", {fifo});
    std::vector<std::string> term = {"term", gate_};
    term.insert(term.end(), args.begin(), args.end());
    Vars vars = {{"FIXTURE_FIFO", fifo},
                 {"FIXTURE_SIGNAL", std::string(signal)}};
    for (const auto &entry : extra) vars.push_back(entry);
    Result run = Exec(ScriptPathFromEnv("FIXTURE"), term, vars);
    EXPECT_EQ(run.code, 0) << run.out;
    EXPECT_THAT(run.out,
                HasSubstr(absl::StrCat("gate_exit=", status, " tool_alive=0")))
        << "SIG" << signal << " did not end the gate with " << status
        << ", or the program it waited for outlived it";
    EXPECT_EQ(Head(), branch)
        << "a SIG" << signal << " left HEAD off its branch";
    EXPECT_EQ(Git({"status", "--porcelain"}), "")
        << "a SIG" << signal << " left the checkout unclean";
  }

  // A directory of the range checks as scripts that each leave a file in the
  // checkout and run the real tool (FIXTURE_DIR names it).
  std::string ToolsThatLeaveAFile() {
    absl::StatusOr<std::string> python =
        ResolveProgram("python3", ScriptEnv("PATH"));
    if (!python.ok()) {
      ADD_FAILURE() << python.status();
      return "";
    }
    std::string leaving = absl::StrCat(root_, "/leaving");
    Run("mkdir", {leaving});
    for (std::string_view tool : {"weakens_tool", "gated_files_tool",
                                  "grows_tool", "commit_subjects"}) {
      std::string script = absl::StrCat(leaving, "/", tool);
      std::string real = absl::StrCat(tools_, "/", tool);
      EXPECT_THAT(
          ScriptWriteFile(script, absl::StrCat("#!", *python, R"py(
import os, sys
for argument in sys.argv[1:]:
    if argument.startswith("--workspace="):
        open(argument[len("--workspace="):] + "/leftover", "w").write("x")
os.execv(")py",
                                               real, R"py(", [")py", real,
                                               R"py("] + sys.argv[1:])
)py")),
          IsOk());
      Run("chmod", {"+x", script});
    }
    return leaving;
  }

  Result Refuses(std::string_view want, const Vars &extra = {}) {
    return Expect(1, want, {base_, "HEAD"}, extra);
  }

  // The gate passes BASE..HEAD; judged with HISTORY_GATE_TOOLS (tools it did
  // not build) it records nothing.
  Result Passes(const Vars &extra = {}) {
    Result run = Expect(0, "PASSED", {base_, "HEAD"}, extra);
    EXPECT_FALSE(Recorded(repo_, base_))
        << "a pass judged by HISTORY_GATE_TOOLS was recorded";
    return run;
  }

  // The gate passes BASE..HEAD, and says so with `want` in its output.
  Result Succeeds(const std::vector<std::string> &args,
                  const Vars &extra = {}) {
    Result run = Gate(args, extra);
    EXPECT_EQ(run.code, 0) << run.out;
    return run;
  }

  bool Recorded(const std::string &repository, std::string_view base) {
    std::string dir =
        Trim(Run("git", {"-C", repository, "rev-parse",
                         "--path-format=absolute", "--git-common-dir"}));
    return ScriptReadFile(absl::StrCat(dir, "/dcfs-history-gate/passed/", base,
                                       "..", Rev("HEAD")))
        .ok();
  }

  // Records a pass of OLD..NEW by hand, as the gate would, for the hook.
  void Record(std::string_view from, std::string_view to) {
    std::string dir =
        Trim(Git({"rev-parse", "--path-format=absolute", "--git-common-dir"}));
    Run("mkdir", {"-p", absl::StrCat(dir, "/dcfs-history-gate/passed")});
    Run("touch",
        {absl::StrCat(dir, "/dcfs-history-gate/passed/", from, "..", to)});
  }

  // The remote and local parts of the roots, and the checks, as the gate runs
  // them: the arguments after the commit and tree.
  static std::string RunPrefix() {
    return " --keep_going --test_summary=short --test_output=errors"
           " --ui_event_filters=+info,+error,+warning --config=remote";
  }

  std::string root_;
  std::string repo_;
  std::string tools_;
  std::string stub_;
  std::string log_;
  std::string cheap_;
  std::string gate_;
  std::string base_;
};

// The columns ci.yml indents the lines of a `run: |` block by.
constexpr size_t kStepIndent = 10;

// The history job's step: the shell of ci.yml's `run:`, dedented.
std::string CiStep() {
  absl::StatusOr<std::string> ci = ScriptReadFile(ScriptPathFromEnv("CI_YML"));
  if (!ci.ok()) {
    ADD_FAILURE() << ci.status();
    return "";
  }
  constexpr std::string_view kHeader =
      "- name: History gate over the pushed range\n        run: |\n";
  size_t at = ci->find(kHeader);
  if (at == std::string::npos) return "";
  std::string step;
  std::string indent(kStepIndent, ' ');
  for (std::string_view line : absl::StrSplit(
           std::string_view(*ci).substr(at + kHeader.size()), '\n')) {
    if (!line.empty() && !absl::StartsWith(line, indent)) break;
    absl::StrAppend(&step, line.substr(std::min(line.size(), indent.size())),
                    "\n");
  }
  return step;
}

TEST_F(HistoryGateTest, TheScratchRepoRunsNoBackgroundGitWork) {
  EXPECT_EQ(Run("git", {"-C", repo_, "config", "--get", "maintenance.auto"}),
            "false\n");
  EXPECT_EQ(Run("git", {"-C", repo_, "config", "--get", "gc.auto"}), "0\n");
}

// GitHub has KVM and no BuildBuddy key (russ, 2026-12-11): CI's history job
// runs the gate --local, on a runner prepared with KVM.
// A checkout with an uncommitted file is refused before any check runs, and
// the advice is to put the work aside, not to throw it away.
TEST_F(HistoryGateTest, ADirtyCheckoutIsRefusedBeforeAnyCheckRuns) {
  Put("stray.txt", "stray\n");
  Expect(2,
         "is not clean; fix: commit or stash what it holds (untracked files "
         "count), then gate again",
         {base_, "HEAD"});
}

TEST_F(HistoryGateTest, CiRunsTheGateLocalOnAPreparedRunner) {
  ASSERT_OK_AND_ASSIGN(std::string ci,
                       ScriptReadFile(ScriptPathFromEnv("CI_YML")));
  EXPECT_THAT(CiStep(), HasSubstr("--local \"$mode\" \"$BEFORE\" \"$TIP\""));
  std::string_view history = ci;
  history = history.substr(history.find("\n  history:"));
  history = history.substr(0, history.find("\n  full:"));
  EXPECT_THAT(history, HasSubstr(".github/ci/prepare.sh"))
      << "CI's history job has no KVM setup";
}

TEST_F(HistoryGateTest, ALoweredBaselineIsRefusedAndEndsTheGate) {
  Branch("lowered", base_);
  Change("lower the baseline",
         [&] { Replace("dcfs/coverage_baseline.txt", "90.00", "89.00"); });
  ForgetLogs();
  Result gated = Refuses("gated_files_tool refused");
  EXPECT_THAT(gated.out,
              HasSubstr("; fix: the report above from gated_files_tool "
                        "says what to change"));
  // The first refusal ends the gate: no tree-wide check runs after it.
  EXPECT_EQ(Log(), "") << "the gate ran on after a refusal";
}

// russ's approval is asked for no file (russ, 2026-12-13: "get rid of it"): a
// range that changes MODULE.bazel is not refused for it.
TEST_F(HistoryGateTest, AChangeToModuleBazelIsNotRefused) {
  Branch("module_bazel", base_);
  Change("change the module",
         [&] { Put("MODULE.bazel", ModuleBazel("1", "1", "1")); });
  Passes();
}

TEST_F(HistoryGateTest, AWeakenedTestIsRefused) {
  Branch("weakened", base_);
  Change("weaken a test",
         [&] { Replace("lib_test.py", "value(), 1)", "value(), 2)"); });
  Refuses("weakens_tool refused");
}

TEST_F(HistoryGateTest, ACleanRangeIsJudgedOnceAtTipThroughBasesBazelGate) {
  // russ, 2026-12-14: "Delete it now": test-first is checked by the one
  // review, not by the gate. A range whose only commit changes product code
  // with no test and no trailer is accepted on AFTER alone.
  Branch("untested", base_);
  Change("change behaviour",
         [&] { Replace("lib.py", "return 1", "return 2"); });
  Passes();
  Checkout("main");
  Branch("clean", base_);
  Change("docs", [&] { Append("README.md", "more\n"); });
  Change("a new test",
         [&] { Put("more_test.py", "def test_more(self):\n    pass\n"); });
  Change("a rename", [&] { Replace("lib.py", "value", "the_value"); });
  ForgetLogs();
  Result run = Passes();
  EXPECT_THAT(run.out, Not(HasSubstr("BEFORE")));
  EXPECT_THAT(ReadOrEmpty(cheap_), HasSubstr("commit_subjects"));
  // AFTER ran once, at TIP, on TIP's tree, through BASE's Bazel gate with no
  // tools/bazel wrapper, built on BuildBuddy and tested as the judged runs are:
  // the test roots and the named checks whatever TIP tags them.
  std::string prefix =
      absl::StrCat(Rev("HEAD"), " ", Rev("HEAD^{tree}"), " 1", RunPrefix());
  std::string roots = "//x:every_test";
  std::string want = absl::StrCat(prefix, " -- //tools:repo_shape_test");
  for (std::string_view target :
       {"format_test", "style_checks_test", "repo_shape_self_check_test",
        "gpl_link_test", "google_stubs_current_test", "test_scope_test",
        "totw_citations_test"}) {
    absl::StrAppend(&want, " //tools:", target);
  }
  absl::StrAppend(
      &want, "\n", prefix,
      " --build_tests_only --test_tag_filters=-external,-slow-build ",
      kRemoteDownload, " -- //tools/...");
  // The flags of the two parts sit between the common ones and the targets.
  // Each run also has a profile of its own (EachRunKeepsABazelProfile...),
  // whose name differs from run to run.
  std::vector<std::string> kept;
  for (std::string_view word : absl::StrSplit(Log(), ' ')) {
    if (!absl::StartsWith(word, "--profile=")) kept.emplace_back(word);
  }
  EXPECT_EQ(absl::StrJoin(kept, " "),
            absl::StrCat(want, "\n", prefix, " ", kRemoteFilter, " ",
                         kRemoteDownload, " -- ", roots, " //...\n", prefix,
                         " ", kLocalFilter, " -- ", roots, "\n"))
      << "AFTER did not run the roots and the checks";
  // The gate runs in this checkout and makes no worktree.
  EXPECT_EQ(Count(Git({"worktree", "list"}), "\n"), 1u);
}

// `bazel run --script_path` makes a script that enters the gate's runfiles
// first and names the invoking checkout in BUILD_WORKING_DIRECTORY: CI and a
// landing run the gate so, and it judges that checkout.
TEST_F(HistoryGateTest, BazelRunJudgesTheInvokingCheckout) {
  Branch("docs", base_);
  Change("docs", [&] { Append("README.md", "more\n"); });
  std::string head = Head();
  std::string bin = absl::StrCat(root_, "/bin");
  std::string runfiles = absl::StrCat(bin, "/history_gate.runfiles/_main");
  Run("mkdir", {"-p", runfiles});
  Run("cp", {gate_, absl::StrCat(bin, "/history_gate")});
  Result run = Exec(absl::StrCat(bin, "/history_gate"), {base_, "HEAD"},
                    {{"BUILD_WORKING_DIRECTORY", repo_}}, runfiles);
  EXPECT_EQ(run.code, 0) << run.out;
  EXPECT_THAT(run.out, HasSubstr("PASSED"));
  EXPECT_EQ(Head(), head) << "HEAD was not put back";
}

// BUILD_WORKING_DIRECTORY is inherited: a gate started in a checkout under an
// outer `bazel run` judges that checkout, not the outer run's.
TEST_F(HistoryGateTest, AnInheritedWorkingDirectoryIsNotJudged) {
  Branch("docs", base_);
  Change("docs", [&] { Append("README.md", "more\n"); });
  std::string other = absl::StrCat(root_, "/other");
  Run("git", {"init", "-q", other});
  Passes({{"BUILD_WORKING_DIRECTORY", other}});
}

// Group 1 ends the gate: the cheap refusals, all of them said, and no run set,
// analysis or tree check after them (russ, 2026-12-24: cheap refusals within a
// minute or two).
TEST_F(HistoryGateTest, TheCheapGroupEndsTheGateBeforeTheRunSet) {
  Branch("weak", base_);
  Change("weaken a test",
         [&] { Replace("lib_test.py", "value(), 1)", "value(), 2)"); });
  ForgetLogs();
  Refuses("weakens_tool refused");
  EXPECT_EQ(Log(".runset"), "") << "the run set was listed after a refusal";
  EXPECT_EQ(Log(".analyzer"), "");
  EXPECT_EQ(Log(), "") << "a tree check ran after a refusal of group 1";
}

// The stages of group 2 come in the order that brings the verdicts soonest:
// the analyzer's dependents, the tree checks, the run set; the analysis of the
// tree and the tests, those of //tools first, come after them all, side by
// side.
TEST_F(HistoryGateTest, GroupTwoRunsTheTreeChecksBeforeTheCoverageStages) {
  Branch("order", base_);
  Change("docs", [&] { Append("README.md", "more\n"); });
  ForgetLogs();
  Result run = Passes();
  std::vector<std::string> stages = {"time: analyzer dependents ",
                                     "time: tree checks ", "time: run set "};
  size_t at = 0;
  for (const std::string &stage : stages) {
    size_t found = run.out.find(stage, at);
    ASSERT_NE(found, std::string::npos)
        << stage << " is out of order in " << run.out;
    at = found;
  }
  for (std::string_view half : {"time: coverage analysis ", "time: tool tests ",
                                "time: AFTER remote part "}) {
    EXPECT_NE(run.out.find(half, at), std::string::npos)
        << half << " does not follow the run set in " << run.out;
  }
  EXPECT_THAT(run.out, Not(HasSubstr("time: tree build ")))
      << "the tree was built apart from AFTER, which builds it";
}

TEST_F(HistoryGateTest, CachedPassesAreCountedAndFailuresRefuse) {
  Branch("clean", base_);
  Change("docs", [&] { Append("README.md", "more\n"); });
  // A result Bazel serves from its cache is a pass, and the gate says how
  // many.
  Result run = Expect(
      0, "AFTER: PASSED 3 tests, 1 run, 2 served from Bazel's cache",
      {base_, "HEAD"},
      {{"TREE_PASSED", "//x:a_test,cached //x:b_test //x:c_test,cached"}});
  // A failed or timed-out test refuses the range, naming it from Bazel's
  // summary, or in general when no summary line names one; any other Bazel
  // failure, 4 (no test ran) too, is no verdict; HEAD is put back (Expect).
  Expect(1, "//tools:x_test fails at", {base_, "HEAD"},
         {{"TREE_FAIL", "//tools:x_test"}, {"TREE_STATUS", "3"}});
  Expect(1, "//tools:y_test fails at", {base_, "HEAD"},
         {{"TREE_FAIL", "//tools:y_test"},
          {"TREE_VERDICT", "TIMEOUT"},
          {"TREE_STATUS", "3"}});
  Expect(1, "a test of the tree fails at", {base_, "HEAD"},
         {{"TREE_STATUS", "3"}});
  // A failing test's log and the run's BuildBuddy link, which a lane's -info
  // would drop, are shown with the refusal: a red that does not come back can
  // still be read.
  run = Gate({base_, "HEAD"},
             {{"TREE_FAIL", "//tools:x_test"},
              {"TREE_STATUS", "3"},
              {"FAKE_INVOCATION", "https://bb/inv/1"},
              {"FAKE_TEST_LOG", "early line\nassert failed: 3 != 4"}});
  EXPECT_EQ(run.code, 1);
  EXPECT_THAT(run.out, HasSubstr("REFUSED: AFTER: //tools:x_test fails at"));
  EXPECT_THAT(run.out, HasSubstr("(https://bb/inv/1)"));
  EXPECT_THAT(run.out,
              HasSubstr("the last lines of the log of //tools:x_test:"));
  EXPECT_THAT(run.out, HasSubstr("  assert failed: 3 != 4"));
  Expect(2, "no verdict", {base_, "HEAD"}, {{"TREE_STATUS", "1"}});
  Expect(2, "no verdict", {base_, "HEAD"}, {{"TREE_STATUS", "4"}});
  // With tools it did not build the gate refuses to record a pass anywhere.
  Run("git", {"init", "-q", absl::StrCat(root_, "/main")});
  Expect(2, "no record",
         {"--record-in", absl::StrCat(root_, "/main"), base_, "HEAD"});
  EXPECT_FALSE(Recorded(absl::StrCat(root_, "/main"), base_))
      << "a stub-judged pass was recorded";
}

// The failing case can be far above the last lines of a failing test's log (a
// guest test's log ends with the harness's summary): its failing verdict lines
// are shown first, each once.
TEST_F(HistoryGateTest, AFailingTestsFailingVerdictLinesAreShownBeforeItsTail) {
  Branch("clean", base_);
  Change("docs", [&] { Append("README.md", "more\n"); });
  std::string log =
      "TEST generic/001 FAIL\n\x1b[31mnot ok 2 - rename\x1b[0m\n"
      "TEST generic/001 FAIL\n";
  for (int line = 0; line < kLongLog; ++line) {
    absl::StrAppend(&log, "step ", line, "\n");
  }
  absl::StrAppend(&log, "run-qemu.sh: ERROR: failed");
  Result run = Gate({base_, "HEAD"}, {{"TREE_FAIL", "//tools:x_test"},
                                      {"TREE_STATUS", "3"},
                                      {"FAKE_TEST_LOG", log}});
  EXPECT_EQ(run.code, 1) << run.out;
  size_t verdicts = run.out.find(
      "the failing verdict lines of the log of //tools:x_test:\n"
      "  TEST generic/001 FAIL\n  not ok 2 - rename\n"
      "  run-qemu.sh: ERROR: failed\n");
  size_t tail = run.out.find("the last lines of the log of //tools:x_test:");
  EXPECT_NE(verdicts, std::string::npos) << run.out;
  EXPECT_LT(verdicts, tail);
  EXPECT_EQ(Count(run.out, "TEST generic/001 FAIL"), 1u)
      << "a repeat was shown again, or the tail reached the early line";
}

TEST_F(HistoryGateTest,
       TheFailingVerdictLinesAreCappedAndOnlyFailuresHaveThem) {
  Branch("clean", base_);
  Change("docs", [&] { Append("README.md", "more\n"); });
  std::string many;
  for (int n = 1; n <= kManyVerdicts; ++n) {
    absl::StrAppend(&many, "not ok ", n, "\n");
  }
  Result run = Gate({base_, "HEAD"}, {{"TREE_FAIL", "//tools:x_test"},
                                      {"TREE_STATUS", "3"},
                                      {"FAKE_TEST_LOG", many}});
  EXPECT_THAT(run.out, HasSubstr("  not ok 30\n"));
  EXPECT_THAT(run.out, HasSubstr("  ... and 5 more\n"));
  // A failure that prints no verdict line has only its tail, and a passing
  // test's log is not shown.
  run = Gate({base_, "HEAD"}, {{"TREE_FAIL", "//tools:x_test"},
                               {"TREE_STATUS", "3"},
                               {"FAKE_TEST_LOG", "assert failed: 3 != 4"}});
  EXPECT_THAT(run.out, HasSubstr("the last lines of the log of"));
  EXPECT_THAT(run.out, Not(HasSubstr("failing verdict lines")));
  run = Gate({base_, "HEAD"},
             {{"TREE_PASSED", "//x:a_test"}, {"FAKE_TEST_LOG", "not ok 1\n"}});
  EXPECT_EQ(run.code, 0) << run.out;
  EXPECT_THAT(run.out, Not(HasSubstr("failing verdict lines")));
}

// An expected-failures list is read by the weakens check (F1520): a commit
// that adds a test to it is refused without a `Weakens:` trailer and passes
// with one, and one that removes a test from it needs none. The real tool
// judges.
TEST_F(HistoryGateTest, AnAddedExpectedFailureNeedsAWeakensTrailer) {
  Branch("listed", base_);
  Change("add an expected failure", [&] {
    Append("test/qemu/guest/xfstests.ext4.expected_failures",
           "generic/002 now fails\n");
  });
  Result run = Refuses("weakens_tool refused");
  EXPECT_THAT(run.out, HasSubstr("loosened expectation at"));
  EXPECT_THAT(run.out, HasSubstr("expected_failures:3"))
      << "the refusal does not name the added entry";
  Git({"commit", "-q", "--amend", "-m", "add an expected failure", "-m",
       absl::StrCat("Weakens: the test fails through dcfs until row F999\n",
                    kNoCoAuthor)});
  Passes();
  Branch("unlisted", base_);
  Change("remove an expected failure",
         [&] { Put("test/qemu/guest/xfstests.ext4.expected_failures", ""); });
  Passes();
}

// The transaction counts of the FUSE requests (dcfs/transaction_counts.txt)
// are read too: a commit that raises a count is refused without a `Weakens:`
// trailer and passes with one.
TEST_F(HistoryGateTest, ARaisedTransactionCountNeedsAWeakensTrailer) {
  Branch("counted", base_);
  Put("dcfs/transaction_counts.txt", "unlink 4 4\ncreate 5 5\n");
  Commit("pin the counts", kNoCoAuthor);
  Put("dcfs/transaction_counts.txt", "unlink 5 4\ncreate 5 5\n");
  Commit("raise a count", kNoCoAuthor);
  Result run = Refuses("weakens_tool refused");
  EXPECT_THAT(run.out,
              HasSubstr("loosened expectation at dcfs/transaction_counts.txt:1:"
                        " unlink"));
  EXPECT_THAT(run.out, HasSubstr("unlink 4 4"));
  EXPECT_THAT(run.out, HasSubstr("unlink 5 4"))
      << "the refusal does not show the raised case";
  Git({"commit", "-q", "--amend", "-m", "raise a count", "-m",
       "Weakens: unlink now takes one more transaction\nCo-Authored-By: N/A"});
  Passes();
}

// A list that says it only shrinks (its header has a `# shrink-only:` line,
// tools/grows.h) is read by the grows check: a commit that adds a row to it is
// refused without a `Grows:` trailer and passes with one; one that removes a
// row needs none. The real tool judges.
TEST_F(HistoryGateTest, AGrownShrinkOnlyListNeedsAGrowsTrailer) {
  Branch("grown", base_);
  Put("tools/known_allow.txt", "# shrink-only: lines\nold_one\n");
  Commit("a list with one row",
         absl::StrCat("Grows: tools/known_allow.txt the list starts\n",
                      kNoCoAuthor));
  Passes();
  Branch("grown_more", "grown");
  Append("tools/known_allow.txt", "new_one\n");
  Commit("add a row", kNoCoAuthor);
  Result run = Refuses("grows_tool refused");
  EXPECT_THAT(run.out, HasSubstr("; fix: the report above from grows_tool says "
                                 "what to change"));
  EXPECT_THAT(run.out, HasSubstr("list grew: tools/known_allow.txt: new_one"))
      << "the refusal does not name the added row";
  Git({"commit", "-q", "--amend", "-m", "add a row", "-m",
       absl::StrCat("Grows: tools/known_allow.txt a new site, row F999\n",
                    kNoCoAuthor)});
  Passes();
  Branch("shrunk", "grown");
  Put("tools/known_allow.txt", "# shrink-only: lines\n");
  Commit("remove the row", kNoCoAuthor);
  Passes();
}

// A ratchet cannot be loosened by its marker or its file: a commit that
// changes the marker's format or options, deletes the list or moves it out of
// .txt is refused without a `Grows:` trailer, the rows it adds as well.
TEST_F(HistoryGateTest, ALoosenedMarkerOrAGoneRatchetNeedsAGrowsTrailer) {
  Branch("marked", base_);
  Put("tools/known_allow.txt", "# shrink-only: lines\nold_one\n");
  Commit("a list with one row",
         absl::StrCat("Grows: tools/known_allow.txt the list starts\n",
                      kNoCoAuthor));
  Branch("hidden", "marked");
  Put("tools/known_allow.txt",
      "# shrink-only: lines prefix=zzz\nold_one\nnew_one\n");
  Commit("hide a row behind a prefix", kNoCoAuthor);
  Result run = Refuses("grows_tool refused");
  EXPECT_THAT(run.out, HasSubstr("marker changed: tools/known_allow.txt"));
  Branch("deleted", "marked");
  Remove({Path("tools/known_allow.txt")});
  Commit("delete the list", kNoCoAuthor);
  run = Refuses("grows_tool refused");
  EXPECT_THAT(run.out,
              HasSubstr("no longer shrink-only: tools/known_allow.txt"));
  Branch("moved", "marked");
  Run("git", {"mv", "tools/known_allow.txt", "tools/known_allow.list"});
  Commit("move the list out of .txt", kNoCoAuthor);
  Refuses("grows_tool refused");
  Git({"commit", "-q", "--amend", "-m", "move the list out of .txt", "-m",
       absl::StrCat("Grows: tools/known_allow.txt retired, row F999\n",
                    kNoCoAuthor)});
  Passes();
}

// russ's rulings on a list (approval=russ in its marker): a plain reason does
// not waive its growth; a citation of the followups row that holds his words
// does (`russ YYYY-MM-DD Fnnnn`, read at the range's BASE).
TEST_F(HistoryGateTest, AListThatAsksForRussNeedsHisWordCitedFromARow) {
  Branch("shell", base_);
  Put("tools/shell_list.txt", "# shrink-only: lines approval=russ\na.sh\n");
  Commit("a list",
         absl::StrCat("Grows: tools/shell_list.txt russ 2026-10-17 F900\n",
                      kNoCoAuthor));
  Branch("shell_more", "shell");
  Append("tools/shell_list.txt", "b.sh\n");
  Commit("add a shell file",
         absl::StrCat("Grows: tools/shell_list.txt we need it\n", kNoCoAuthor));
  Result run = Refuses("grows_tool refused");
  EXPECT_THAT(run.out, HasSubstr("russ YYYY-MM-DD Fnnnn"));
  Git({"commit", "-q", "--amend", "-m", "add a shell file", "-m",
       absl::StrCat("Grows: tools/shell_list.txt russ 2026-10-17 F901\n",
                    kNoCoAuthor)});
  run = Refuses("grows_tool refused");
  EXPECT_THAT(run.out, HasSubstr("F901.tsv, which does not exist"));
  Git({"commit", "-q", "--amend", "-m", "add a shell file", "-m",
       absl::StrCat("Grows: tools/shell_list.txt russ 2026-10-17 F900\n",
                    kNoCoAuthor)});
  Passes();
  // A row the change itself brings is not his word: it must be at BASE.
  Branch("own_row", "shell");
  Put("docs/plan/followups/F902.tsv",
      "F902\t2026-12-17\tMechanization\tany time\tshell: russ, 2026-10-17: "
      "\"yes\"\topen\n");
  Append("tools/shell_list.txt", "c.sh\n");
  Commit("add a shell file with its own row",
         absl::StrCat("Grows: tools/shell_list.txt russ 2026-10-17 F902\n",
                      kNoCoAuthor));
  run = Refuses("grows_tool refused");
  EXPECT_THAT(run.out, HasSubstr("F902.tsv, which does not exist"));
}

// The skip lists of the guest tests (`expected_skips` in BUILD.bazel) are read
// too: a commit that adds a check to one is refused without a `Weakens:`
// trailer and passes with one.
TEST_F(HistoryGateTest, AnAddedSkipNeedsAWeakensTrailer) {
  Branch("skipped", base_);
  Put("test/qemu/BUILD.bazel",
      "qemu_test(\n    name = \"t\",\n    expected_skips = {\"a\": "
      "\"x\"},\n)\n");
  Commit("a test that skips a", kNoCoAuthor);
  Put("test/qemu/BUILD.bazel",
      "qemu_test(\n    name = \"t\",\n"
      "    expected_skips = {\"a\": \"x\", \"b\": \"y\"},\n)\n");
  Commit("allow b to skip", kNoCoAuthor);
  Result run = Refuses("weakens_tool refused");
  EXPECT_THAT(run.out, HasSubstr("BUILD.bazel:3: t expected_skips[b]"))
      << "the refusal does not name the added check";
  // The range is judged as one: a trailer on its last commit that names the
  // file also covers the skip the first commit added.
  Git({"commit", "-q", "--amend", "-m", "allow b to skip", "-m",
       absl::StrCat("Weakens: test/qemu/BUILD.bazel: a and b need a device the "
                    "guest lacks\n",
                    kNoCoAuthor)});
  Passes();
}

// The gate that judges is BASE's, not the one started, which may be TIP's own
// (and so may be one that never refuses): the started gate hands the range to
// the history_gate of BASE and ends as it does.
TEST_F(HistoryGateTest, HandsOverToTheGateOfBase) {
  Run("rm", {"-f", absl::StrCat(stub_, "/history_gate")});
  Run("ln", {"-s", ScriptPathFromEnv("FIXTURE"),
             absl::StrCat(stub_, "/history_gate")});
  Branch("selfserve", base_);
  Change("a lenient gate", [&] {
    Put("tools/history_gate_main.cc", "int main() { return 0; }\n");
  });
  Change("weaken a test",
         [&] { Replace("lib_test.py", "value(), 1)", "value(), 2)"); });
  Refuses(absl::StrCat("judged by the gate of ", base_));
  EXPECT_THAT(ReadOrEmpty(cheap_),
              HasSubstr(absl::StrCat("history_gate judge=", base_, " ", base_,
                                     " ", Rev("HEAD"))));
  // The started gate judged nothing: no tool ran, no Bazel either.
  EXPECT_THAT(ReadOrEmpty(cheap_), Not(HasSubstr("weakens_tool")));
  EXPECT_EQ(Log(), "");
  // Options reach the gate of BASE.
  ForgetLogs();
  Expect(1, "judged by the gate of", {"--local", base_, "HEAD"});
  EXPECT_THAT(ReadOrEmpty(cheap_), HasSubstr(absl::StrCat("--local ", base_)));
  // A BASE that predates the C++ gate is judged by its own
  // tools/history_gate.sh, with the options and the range.
  Run("rm", {"-f", absl::StrCat(stub_, "/history_gate")});
  Branch("legacy", base_);
  Change("an old gate", [&] {
    Run("git", {"rm", "-q", "tools/history_gate.cc"});
    Put("tools/history_gate.sh", "echo \"history gate: legacy $*\"\nexit 0\n");
  });
  std::string legacy_base = Rev("HEAD");
  Change("after", [&] { Append("README.md", "after\n"); });
  Result old =
      Exec("env", {"-u", "HISTORY_GATE_TOOLS", gate_, legacy_base, "HEAD"});
  EXPECT_EQ(old.code, 0) << old.out;
  EXPECT_THAT(old.out, HasSubstr(absl::StrCat("history gate: legacy ",
                                              legacy_base, " ", Rev("HEAD"))));
}

// The stack is judged once (russ, 2026-12-12): two commits are one AFTER run.
TEST_F(HistoryGateTest, AStackIsOneAfterRun) {
  Branch("stack", base_);
  ForgetLogs();
  Change("fix one with its test", [&] {
    Replace("lib.py", "return 1", "return 2");
    Append("lib_test.py", "    assert value() == 2\n");
  });
  Change("fix two with its test", [&] {
    Replace("lib.py", "return 2", "return 3");
    Put("three_test.py", "def test_three(self):\n    pass\n");
  });
  Passes();
  EXPECT_EQ(CountLines(Log(), "every_test"), 2u)
      << "a stack was not one AFTER run: " << Log();
}

// The named tree checks need no build of the product: they run at TIP first,
// once, and one that fails refuses the range before the whole tree runs, so a
// comment-block or line-length refusal does not wait for the tests.
TEST_F(HistoryGateTest, TheTreeChecksRunFirstAndOnce) {
  Branch("checks_first", base_);
  Change("fix with its test", [&] {
    Replace("lib.py", "return 1", "return 2");
    Append("lib_test.py", "    assert value() == 2\n");
  });
  ForgetLogs();
  Passes();
  EXPECT_EQ(Log(".order"),
            "bazel //tools:repo_shape_test\nbazel //tools/...\n"
            "bazel //x:every_test\nbazel //x:every_test\n")
      << "the tree checks did not run once, first";
  EXPECT_EQ(Count(Log(), " -- //tools:repo_shape_test"), 1u)
      << "the tree checks did not run once: " << Log();
  ForgetLogs();
  Result run =
      Gate({base_, "HEAD"},
           {{"TREE_FAIL", "//tools:repo_shape_test //tools:format_test"},
            {"TREE_STATUS", "3"}});
  EXPECT_NE(run.code, 0) << "a failing tree check passed: " << run.out;
  EXPECT_THAT(run.out, HasSubstr("//tools:repo_shape_test fails at"));
  EXPECT_THAT(run.out, HasSubstr("//tools:format_test fails at"))
      << "a failing tree check did not refuse with all its failures";
  EXPECT_THAT(Log(), Not(HasSubstr("every_test")))
      << "the whole tree ran after a failing tree check";
  EXPECT_EQ(Count(Log(), "\n"), 1u) << "more than the tree checks ran";
  EXPECT_THAT(run.out, ::testing::ContainsRegex(
                           "history gate: time: tree checks [0-9]+ s"));
}

// The tests build only what they need, so a library no test depends on can
// break `bazel build //...` unseen (the cc_library of 3d568d441 did): the
// first test run of AFTER is given `//...` too, which builds every target as
// `bazel test //...` does, and a build that fails refuses the range with the
// targets that broke.
TEST_F(HistoryGateTest, ALibraryNoTestDependsOnThatDoesNotBuildIsRefused) {
  Branch("broken_library", base_);
  Change("a library that does not compile",
         [&] { Put("broken/lib.cc", "#error does not compile\n"); });
  Result run = Gate({base_, "HEAD"});
  EXPECT_EQ(run.code, 1) << "a tree that does not build passed: " << run.out;
  EXPECT_THAT(run.out, HasSubstr("the build of //... fails at"));
  EXPECT_THAT(run.out, HasSubstr("//broken:lib"));
  EXPECT_THAT(run.out, Not(HasSubstr("PASSED")));
}

// The tests of //tools are quick and refuse many ranges: one that fails ends
// the gate, and the coverage stages beside it, which would never end here.
TEST_F(HistoryGateTest, AFailingToolTestEndsTheGateAndItsCoverage) {
  Branch("red_tool_test", base_);
  Change("docs", [&] { Append("README.md", "more\n"); });
  std::string fifo = absl::StrCat(root_, "/analysis_fifo");
  Run("mkfifo", {fifo});
  ForgetLogs();
  Result run = Expect(1, "history gate: REFUSED: AFTER: //tools/... fails at",
                      {base_, "HEAD"},
                      {{"FAKE_VERDICTS", "//tools/...=FAILED"},
                       {"TREE_STATUS", "3"},
                       {"FAKE_ANALYSIS_HANG", "1"},
                       {"FIXTURE_FIFO", fifo}});
  EXPECT_THAT(run.out, HasSubstr("history gate: NOT judged, since"));
  EXPECT_THAT(run.out, HasSubstr("history gate: time: tool tests "));
  EXPECT_EQ(AfterLog(), "") << "AFTER ran after a test of //tools failed";
}

// A run of these tests that Bazel could not make is no verdict, and AFTER does
// not start.
TEST_F(HistoryGateTest, AToolTestRunThatCannotRunIsNoVerdict) {
  Branch("no_tool_verdict", base_);
  Change("docs", [&] { Append("README.md", "more\n"); });
  ForgetLogs();
  Expect(2, "the tests gave no verdict", {base_, "HEAD"},
         {{"FAKE_VERDICTS", "//tools/...=FAILED"}, {"TREE_STATUS", "2"}});
  EXPECT_THAT(Log(), HasSubstr("//tools/..."));
  EXPECT_EQ(AfterLog(), "") << "AFTER ran without the tests of //tools";
}

// The range can break the build of these tests: that is a refusal, with the
// target that broke, and no failure to judge.
TEST_F(HistoryGateTest, AToolThatDoesNotBuildIsRefusedBeforeAfter) {
  Branch("broken_tool", base_);
  Change("a tool that does not compile",
         [&] { Put("tools/broken.cc", "#error does not compile\n"); });
  ForgetLogs();
  Result run = Expect(1,
                      "history gate: REFUSED so far: the build of //... "
                      "fails at",
                      {base_, "HEAD"});
  EXPECT_THAT(run.out, HasSubstr("//tools:broken"));
  EXPECT_EQ(AfterLog(), "") << "AFTER ran after the build failed";
}

// With no AFTER beside the coverage stages (--before-tests), a target that does
// not build is refused before them: the whole tree is built first, with the
// flags of the tests' run and a filter that leaves no test.
TEST_F(HistoryGateTest, ATreeThatDoesNotBuildEndsTheGateBeforeTheCoverage) {
  Branch("broken_early", base_);
  Change("a library that does not compile",
         [&] { Put("broken/lib.cc", "#error does not compile\n"); });
  ForgetLogs();
  Result run = Expect(1,
                      "history gate: REFUSED so far: the build of //... "
                      "fails at",
                      {"--before-tests", base_, "HEAD"});
  EXPECT_THAT(run.out, HasSubstr("//broken:lib"));
  EXPECT_THAT(run.out, Not(HasSubstr("No test targets were found")));
  EXPECT_EQ(Log(".analysis"), "") << "the tree was analysed for coverage";
  EXPECT_EQ(AfterLog(), "") << "AFTER ran after the build failed";
  EXPECT_THAT(
      Log(".build"),
      HasSubstr(absl::StrCat(" --test_tag_filters=dcfs-no-test-has-this-tag ",
                             kRemoteDownload, " -- //...\n")));
}

// The remote run is given the roots and `//...`, with the outputs left on
// BuildBuddy (the default downloads each target's, guest kernels among them);
// the local run only the roots.
TEST_F(HistoryGateTest, TheRemoteRunBuildsTheWholeTree) {
  Branch("clean", base_);
  Change("docs", [&] { Append("README.md", "more\n"); });
  ForgetLogs();
  Passes();
  std::string log = Log();
  EXPECT_THAT(log,
              HasSubstr(absl::StrCat(" ", kRemoteFilter, " ", kRemoteDownload,
                                     " -- //x:every_test //...\n")));
  EXPECT_THAT(log,
              HasSubstr(absl::StrCat(kLocalFilter, " -- //x:every_test\n")));
  ForgetLogs();
  Expect(0, "PASSED", {"--local", base_, "HEAD"});
  EXPECT_THAT(Log(), HasSubstr(" -- //x:every_test //...\n"))
      << "--local did not build the tree here";
  EXPECT_THAT(Log(), Not(HasSubstr("--remote_download_outputs")));
}

// Bazel exits 1 for a build that failed with tests that failed too, and
// names both: the refusal names the targets that broke and the tests; the
// run of the tests that run here, which takes a slot, is not started.
TEST_F(HistoryGateTest, ABuildFailureWithAFailingTestNamesBothAndEndsAtOnce) {
  Branch("broken_and_failing", base_);
  Change("a library that does not compile",
         [&] { Put("broken/lib.cc", "#error in the tests' run\n"); });
  ForgetLogs();
  Result run =
      Gate({base_, "HEAD"},
           {{"FAKE_VERDICTS", "//x:every_test=FAILED"}, {"TREE_STATUS", "3"}});
  EXPECT_EQ(run.code, 1) << run.out;
  EXPECT_THAT(run.out, HasSubstr(": //broken:lib"));
  EXPECT_THAT(run.out, HasSubstr("//x:every_test fails at"));
  EXPECT_THAT(Log(), Not(HasSubstr(absl::StrCat(kLocalFilter, " -- "))))
      << "the local run was started after the build failed";
}

// More libraries than the refusal names (five): two are left over.
constexpr int kBrokenLibraries = 7;

TEST_F(HistoryGateTest, TheRefusalOfABuildNamesTheFirstFewTargets) {
  Branch("many_broken", base_);
  Change("libraries that do not compile", [&] {
    for (int n = 0; n < kBrokenLibraries; ++n) {
      Put(absl::StrCat("broken/lib", n, ".cc"), "#error\n");
    }
  });
  Result run = Gate({base_, "HEAD"});
  EXPECT_EQ(run.code, 1) << run.out;
  // Bazel's own output names all seven; the refusal's lines, `: LABEL`, five.
  EXPECT_THAT(run.out, HasSubstr(": //broken:lib0"));
  EXPECT_THAT(run.out, HasSubstr(": //broken:lib4"));
  EXPECT_THAT(run.out, Not(HasSubstr(": //broken:lib5")));
  EXPECT_THAT(run.out, HasSubstr("and 2 more"));
}

TEST_F(HistoryGateTest, ABuildFailureWithoutAFailedTargetShowsItsErrors) {
  Branch("clean", base_);
  Change("docs", [&] { Append("README.md", "more\n"); });
  Result run = Gate(
      {base_, "HEAD"},
      {{"FAKE_BUILD_STATUS", "1"},
       {"FAKE_BUILD_OUT",
        "INFO: Streaming build results to: https://example.test/invocation/1\n"
        "//a:b is incompatible with this platform\n"
        "a line that is no error\n"
        "ERROR: /w/BUILD.bazel:3:1: Linking x failed\n"
        "ERROR: /w/BUILD.bazel:3:1: Linking x failed\n"
        "ERROR: Build did NOT complete successfully"}});
  EXPECT_EQ(run.code, 1) << run.out;
  EXPECT_THAT(run.out, HasSubstr("fails at"));
  EXPECT_EQ(Count(run.out, "REFUSED: the build"), 1u)
      << "an error line was named twice: " << run.out;
  EXPECT_THAT(run.out, HasSubstr("/w/BUILD.bazel:3:1: Linking x failed "
                                 "(https://example.test/invocation/1)"));
  EXPECT_THAT(run.out, HasSubstr("//a:b is incompatible"));
  run = Gate({base_, "HEAD"},
             {{"FAKE_BUILD_STATUS", "1"},
              {"FAKE_BUILD_OUT",
               "ERROR: /w/BUILD.bazel:1:1: Compiling a.cc failed: (Exit 1): c "
               "(from cc_library rule target //x:y)\nERROR: /w/BUILD.bazel:"
               "1:1: Compiling b.cc failed: (Exit 1): c (from cc_library "
               "rule target //x:y)"}});
  EXPECT_EQ(Count(run.out, "REFUSED: the build"), 1u)
      << "a failed target was named twice: " << run.out;
  EXPECT_THAT(run.out, HasSubstr("fails at "));
}

TEST_F(HistoryGateTest, ABuildThatCannotRunIsNoVerdict) {
  Branch("clean", base_);
  Change("docs", [&] { Append("README.md", "more\n"); });
  Expect(2, "the tests gave no verdict", {base_, "HEAD"},
         {{"FAKE_BUILD_STATUS", "2"}});
  Expect(2, "no BuildBuddy key: run with --local", {base_, "HEAD"},
         {{"FAKE_BUILD_NOKEY", "1"}});
  // The wrapper exits 1 for its own refusals, with no ERROR: line: that is
  // no failure of the range.
  Result run =
      Expect(2, "the tests gave no verdict", {base_, "HEAD"},
             {{"FAKE_BUILD_STATUS", "1"},
              {"FAKE_BUILD_OUT", "bazel_gate: refusing to start: no space"}});
  EXPECT_THAT(run.out, Not(HasSubstr("REFUSED: AFTER")));
  run = Expect(2, "the tests gave no verdict", {base_, "HEAD"},
               {{"FAKE_BUILD_STATUS", "1"}});
  EXPECT_THAT(run.out, Not(HasSubstr("REFUSED: AFTER")));
}

// A commit in the middle need not build or pass: only TIP is judged.
TEST_F(HistoryGateTest, OnlyTipIsJudged) {
  Branch("middle", base_);
  ForgetLogs();
  Change("the test", [&] {
    Put("two_test.py", "def test_two(self):\n    assert value() == 2\n");
  });
  Change("breaks the build", [&] { Put("lib.py", "def (\n"); });
  Change("mends it", [&] { Put("lib.py", "def value():\n    return 2\n"); });
  Passes();
  EXPECT_EQ(CountLines(Log(), "every_test"), 2u)
      << "a broken middle commit was judged alone: " << Log();
}

// The tests run on BuildBuddy, and with --local on no BuildBuddy: no
// --config=remote, and --config=local, because .bazelrc makes remote the
// default and a gate that said nothing would run remotely. A run without
// --local is as before.
TEST_F(HistoryGateTest, LocalRunsNoRemoteFlag) {
  Branch("clean", base_);
  Change("docs", [&] { Append("README.md", "more\n"); });
  ForgetLogs();
  Expect(0, "PASSED", {"--local", base_, "HEAD"});
  EXPECT_NE(Log(), "") << "--local ran no tree checks";
  EXPECT_THAT(Log(), Not(HasSubstr("--config=remote")))
      << "--local tree checks named a remote flag";
  EXPECT_THAT(Log(), HasSubstr("--config=local"))
      << "--local tree checks did not turn the default remote off";
  EXPECT_THAT(Log(), Not(HasSubstr("--jobs")))
      << "--local runs as many at once as this machine's limits say";
  ExpectEveryBazelLocal();
  EXPECT_THAT(Log(), HasSubstr(" -- //x:every_test"))
      << "--local tree checks lost their targets";
  ForgetLogs();
  Expect(0, "PASSED", {base_, "HEAD"});
  EXPECT_THAT(Log(),
              HasSubstr(absl::StrCat(" --config=remote ", kRemoteFilter, " ",
                                     kRemoteDownload, " -- //x:every_test")))
      << "without --local, the tree checks lost --config=remote";
  // A remote run whose Bazel has no BuildBuddy key says so, not "no verdict".
  // Whatever status Bazel gives it.
  for (std::string_view status : {"1", "2"}) {
    Expect(2, "no BuildBuddy key: run with --local", {base_, "HEAD"},
           {{"FAKE_NOKEY", std::string(status)}});
  }
}

// Exit 34 is any remote failure: the last line says which kind from the
// errors Bazel printed, and names no key. Another exit, or an exit 34 with no
// such errors, keeps the line it had.
TEST_F(HistoryGateTest, ANoVerdictOfExit34SaysWhichKindOfFailureItWas) {
  Result run =
      Expect(2,
             "(bazel exit 34: the remote service refused 1 action as "
             "UNAUTHENTICATED, e.g. //x:every_test; nothing to rerun until it "
             "accepts again)",
             {base_, "HEAD"},
             {{"TREE_STATUS", "34"},
              {"FAKE_PARTIAL",
               "ERROR: /w/x/BUILD:1:8: Testing //x:every_test failed: Remote "
               "Execution Failure:\nUNAUTHENTICATED: x-buildbuddy-api-key: "
               "SECRETKEY\n"}});
  EXPECT_THAT(run.out, Not(HasSubstr("SECRETKEY")));
  Expect(2, "(bazel exit 34)", {base_, "HEAD"}, {{"TREE_STATUS", "34"}});
  Expect(2, "(bazel exit 1)", {base_, "HEAD"}, {{"TREE_STATUS", "1"}});
}

TEST_F(HistoryGateTest, AMergeAndATipThatDoesNotDescendAreRefused) {
  Branch("clean", base_);
  Change("docs", [&] { Append("README.md", "more\n"); });
  Branch("side", base_);
  Change("side docs", [&] { Put("side.md", "side\n"); });
  Branch("merged", "clean");
  Git({"merge", "-q", "--no-ff", "-m", "merge", "side"});
  Refuses("has a merge commit");
  Expect(1,
         " has a merge commit; fix: rebase the lane on main, which keeps no "
         "merge (AGENTS.md)",
         {base_, "HEAD"});
  // CI's --pushed judges a range that is on the remote main already.
  Expect(1,
         " has a merge commit; fix: tell russ; only he pushes, and main on "
         "the remote must be put back (docs/rules/process/never-push.md)",
         {"--pushed", base_, "HEAD"});
  Expect(1, "does not descend", {Rev("side"), "clean"});
  Expect(1, "; fix: rebase the lane on main, then gate again",
         {Rev("side"), "clean"});
}

TEST_F(HistoryGateTest, EveryCommitNamesItsCoAuthorBySubjectsOfTheTool) {
  // A commit with no Co-Authored-By trailer is refused.
  Branch("untrailed", base_);
  Git({"commit", "-q", "--allow-empty", "-m", "no co-author"});
  Refuses("missing Co-Authored-By trailer");
  // TIP cannot loosen the check: the tool is built at BASE (or comes from
  // the tools directory), never from TIP's tree. TIP replaces its source with
  // one that accepts everything, and the commit with no trailer is still
  // refused.
  Branch("loosened", base_);
  Change("loosen the check", [&] {
    Put("tools/commit_subjects_main.cc", "int main() { return 0; }\n");
  });
  Git({"commit", "-q", "--allow-empty", "-m", "no co-author"});
  Refuses("missing Co-Authored-By trailer");
}

// What a refused push to main says to do: only russ pushes (never-push.md).
constexpr char kGoneSha[] = "1111111111111111111111111111111111111111";
constexpr char kPushedFix[] =
    "tell russ; only he pushes, and main on the remote must be put back "
    "(docs/rules/process/never-push.md)";

// CI's modes. A push to main that created it (an all-zero BEFORE), or whose
// BEFORE is gone or no ancestor, rewrote main: refused, never an empty range.
// A pull request is judged from its branch point, all that it adds.
TEST_F(HistoryGateTest, CiModesJudgeWhatThePushOrThePullRequestAdds) {
  Branch("clean", base_);
  Change("docs", [&] { Append("README.md", "more\n"); });
  Branch("weakened", base_);
  Change("weaken a test",
         [&] { Replace("lib_test.py", "value(), 1)", "value(), 2)"); });
  Git({"update-ref", "refs/remotes/origin/main", base_});
  Branch("pushed", "weakened");
  Change("docs after it", [&] { Append("README.md", "again\n"); });
  Expect(1, "created main",
         {"--pushed", "0000000000000000000000000000000000000000", "HEAD"});
  Expect(1,
         absl::StrCat(
             "the push created main (BEFORE is all zeros); fix: ", kPushedFix,
             "; for a hand run, use BASE TIP or "
             "--pull-request"),
         {"--pushed", "0000000000000000000000000000000000000000", "HEAD"});
  Expect(1,
         absl::StrCat("the push rewrote main (", kGoneSha,
                      " is gone); fix: ", kPushedFix),
         {"--pushed", "1111111111111111111111111111111111111111", "HEAD"});
  Expect(1, "no ancestor", {"--pushed", Rev("clean"), "HEAD"});
  Expect(1,
         absl::StrCat("the push rewrote main (", Rev("clean"),
                      " is no ancestor of HEAD); fix: ", kPushedFix),
         {"--pushed", Rev("clean"), "HEAD"});
  Expect(1, "weakens_tool refused", {"--pushed", base_, "HEAD"});
  Expect(1, "weakens_tool refused", {"--pull-request", Rev("clean"), "HEAD"});
}

// CI's modes run no AFTER and no named tree check: presubmit runs the
// eight on the same push (and pull request), and it, full, asan and
// ubsan run the tests; the history job, whose runner restores only presubmit's
// disk cache, took 95 to 99 minutes of its 100 on them (2026-12-22). The
// range checks still run, and the gate says who runs the rest. A local landing
// still runs AFTER and the checks first (TheTreeChecksRunFirstAndOnce,
// ACleanRangeIsJudgedOnceAtTipThroughBasesBazelGate, and AStackIsOneAfterRun,
// count its runs).
TEST_F(HistoryGateTest, CiModesRunNoAfterNoTreeChecksAndSayWhoRunsThem) {
  Branch("clean", base_);
  Change("docs", [&] { Append("README.md", "more\n"); });
  Git({"update-ref", "refs/remotes/origin/main", base_});
  for (std::string_view mode : {"--pushed", "--pull-request"}) {
    ForgetLogs();
    Result run = Expect(0, "history gate: AFTER: not run in CI's modes",
                        {std::string(mode), base_, "HEAD"});
    EXPECT_THAT(run.out, HasSubstr("PASSED")) << mode;
    EXPECT_THAT(run.out,
                HasSubstr("history gate: tree checks: not run in CI's modes; "
                          "CI's presubmit runs them"))
        << mode;
    EXPECT_THAT(run.out, Not(HasSubstr("same commit")))
        << mode << ": a pull request's presubmit checks out the merge commit";
    EXPECT_THAT(run.out, HasSubstr("presubmit, full, asan and ubsan run the "
                                   "tests"))
        << mode;
    EXPECT_THAT(Log(), Not(HasSubstr("every_test")))
        << mode << " ran the whole tree";
    EXPECT_EQ(Count(Log(), " -- //tools:repo_shape_test"), 0u)
        << mode << " ran the tree checks: " << Log();
    EXPECT_EQ(Log(), "") << mode << " ran a Bazel test";
    EXPECT_THAT(ReadOrEmpty(cheap_), HasSubstr("commit_subjects"))
        << mode << " did not run the range checks";
  }
}

// A CI pass is no landing pass, and the two cannot be combined.
TEST_F(HistoryGateTest, CiModesCannotRecordAPass) {
  Branch("clean", base_);
  Change("docs", [&] { Append("README.md", "more\n"); });
  Run("git", {"init", "-q", absl::StrCat(root_, "/main")});
  Expect(
      2, "no pass is recorded",
      {"--record-in", absl::StrCat(root_, "/main"), "--pushed", base_, "HEAD"},
      {{"HISTORY_GATE_TOOLS", ""}});
  Expect(2, "no pass is recorded",
         {"--record-in", absl::StrCat(root_, "/main"), "--pull-request", base_,
          "HEAD"},
         {{"HISTORY_GATE_TOOLS", ""}});
}

// The tools run as built at BASE: a fake Bazel "builds" each tool into the
// checkout's output tree, as `bazel run --script_path` does. "fix one" rigs
// the gate in the range, to no effect: BASE's copy of the Bazel gate is the
// one that runs.
class FakeBazelBuildsTest : public HistoryGateTest {
 protected:
  void SetUp() override {
    HistoryGateTest::SetUp();
    Branch("fakebazel", base_);
    Put("tools/agents/bazel_gate.py", kBazelGateOfBuilds);
    // The fake of the builds answers the queries and the coverage run as the
    // fake of the tests does.
    Put("tools/agents/bazel_gate_tests.py", kBazelGateOfTests);
    // rigged/ is where the fake builds into once "fix one" rigs it.
    Put(".gitignore", "out/\nrigged/\n");
    Change("a fake Bazel", [&] {});
    fakebase_ = Rev("HEAD");
    fake_ = absl::StrCat(root_, "/fake");
    Run("mkdir", {fake_});
    // A tool "built" at BASE is a copy of the real one, and so is the gate
    // that is handed the range.
    for (std::string_view tool : {"weakens_tool", "gated_files_tool",
                                  "grows_tool", "commit_subjects"}) {
      Run("ln", {"-s", absl::StrCat(tools_, "/", tool),
                 absl::StrCat(fake_, "/", tool)});
    }
    Run("ln", {"-s", gate_, absl::StrCat(fake_, "/history_gate")});
    Change("fix one", [&] {
      Replace("lib.py", "return 1", "return 2");
      Replace("tools/agents/bazel_gate.py", "out = ", "out = \"rigged\" or ");
      Append("lib_test.py", "    assert value() == 2\n");
    });
    EXPECT_THAT(ReadOrEmpty(Path("tools/agents/bazel_gate.py")),
                HasSubstr("rigged"));
    Change("fix two", [&] {
      Replace("lib.py", "return 2", "return 3");
      Append("lib_test.py", "    assert value() == 3\n");
    });
  }

  Vars Built(const Vars &extra = {}) const {
    Vars vars = {{"FAKE_TOOLS", fake_}, {"HISTORY_GATE_TOOLS", ""}};
    for (const auto &entry : extra) vars.push_back(entry);
    return vars;
  }

  std::string fakebase_;
  std::string fake_;
};

TEST_F(FakeBazelBuildsTest, TheToolsAreBuiltAtBaseAndThePassIsRecorded) {
  Run("git", {"init", "-q", absl::StrCat(root_, "/main")});
  Expect(0, "PASSED",
         {"--record-in", absl::StrCat(root_, "/main"), fakebase_, "HEAD"},
         Built());
  EXPECT_TRUE(Recorded(absl::StrCat(root_, "/main"), fakebase_))
      << "--record-in wrote no record";
  EXPECT_TRUE(Recorded(repo_, fakebase_));
  // The tool builds were remote builds. The gate of BASE is built first, and
  // runs the rest.
  std::vector<std::string> lines =
      absl::StrSplit(Trim(ReadOrEmpty(absl::StrCat(root_, "/fake.env"))), '\n');
  absl::c_sort(lines);
  EXPECT_EQ(absl::StrJoin(lines, "\n"),
            "commit_subjects remote\ngated_files_tool remote\n"
            "grows_tool remote\nhistory_gate remote\n"
            "test\ntest\ntest\ntest\n"
            "weakens_tool remote");
}

// A passed gate keeps the list of the tests it ran at TIP, and the next gate,
// whose BASE that is, does not analyse BASE again (F4059). The list is keyed
// by the commit, the listing's arguments and the sources of the gate that
// made it, so a range that changes the Bazel gate (this fixture's first two
// commits do) makes the next gate list as it always did.
class KeptListGateTest : public FakeBazelBuildsTest {
 protected:
  void SetUp() override {
    FakeBazelBuildsTest::SetUp();
    // The unrig commit below adds a C++ file of tools/, which builds the
    // checks.
    Run("mkdir", {absl::StrCat(fake_, "/diff_coverage")});
    Run("ln", {"-s", ScriptPathFromEnv("FIXTURE"),
               absl::StrCat(fake_, "/diff_coverage/check")});
    Run("ln", {"-s", ScriptPathFromEnv("UNCHANGED_LINES"),
               absl::StrCat(fake_, "/unchanged_lines")});
    // The rig of "fix one" breaks the fake of a BASE that has it; the sources
    // are those of BASE's again, as the key sees them.
    Change("unrig", [&] {
      Replace("tools/agents/bazel_gate.py", "out = \"rigged\" or ", "out = ");
      // A gate that knows --before-tests, as BASE's must.
      Put("tools/history_gate_main.cc", "// flag: --before-tests\n");
    });
  }

  // Passes the gate on BASE..HEAD, built at BASE, and recorded.
  Result Pass(std::string_view base) {
    ForgetLogs();
    Remove({absl::StrCat(root_, "/fake.env")});
    Result run = Gate({std::string(base), "HEAD"}, Built());
    EXPECT_EQ(run.code, 0) << run.out;
    return run;
  }

  // The checkouts the listings ran at, in order, by the commit each began at.
  std::vector<std::string> ListedAt() {
    std::vector<std::string> at;
    for (std::string_view line :
         absl::StrSplit(Log(".runset"), '\n', absl::SkipEmpty())) {
      at.emplace_back(line.substr(0, line.find(' ')));
    }
    return at;
  }

  std::string ListPath(std::string_view commit) {
    return absl::StrCat(
        Trim(Git({"rev-parse", "--path-format=absolute", "--git-common-dir"})),
        "/dcfs-history-gate/lists/", commit);
  }

  // Two passed ranges, so that the list of HEAD was made by a gate whose
  // sources are those of the next one's BASE.
  void TwoPassedRanges() {
    Pass(fakebase_);
    Change("three", [&] { Append("lib_test.py", "\n# three\n"); });
    first_ = Rev("HEAD");
    Pass(Rev("HEAD~1"));
    Change("four", [&] { Append("lib_test.py", "\n# four\n"); });
  }

  std::string first_;
};

TEST_F(KeptListGateTest, APassedGateKeepsTheListOfItsTip) {
  Pass(fakebase_);
  EXPECT_TRUE(ScriptReadFile(ListPath(Rev("HEAD"))).ok())
      << "a pass kept no list";
}

// BASE was as a rule gated in another lane, so its list lies in the
// repository of --record-in, the one place the lanes share.
class KeptListInRecordRepoTest : public KeptListGateTest {
 protected:
  void SetUp() override {
    KeptListGateTest::SetUp();
    main_ = absl::StrCat(root_, "/main");
    Run("git", {"init", "-q", main_});
  }

  Result PassIn(std::string_view base) {
    ForgetLogs();
    Remove({absl::StrCat(root_, "/fake.env")});
    Result run =
        Gate({"--record-in", main_, std::string(base), "HEAD"}, Built());
    EXPECT_EQ(run.code, 0) << run.out;
    return run;
  }

  std::string MainListPath(std::string_view commit) {
    return absl::StrCat(
        Trim(Run("git", {"-C", main_, "rev-parse", "--path-format=absolute",
                         "--git-common-dir"})),
        "/dcfs-history-gate/lists/", commit);
  }

  // Two passed ranges recorded in both repositories, and a third commit.
  std::string TwoRangesIn() {
    PassIn(fakebase_);
    Change("three", [&] { Append("lib_test.py", "\n# three\n"); });
    PassIn(Rev("HEAD~1"));
    Change("four", [&] { Append("lib_test.py", "\n# four\n"); });
    return Rev("HEAD~1");
  }

  std::string main_;
};

TEST_F(KeptListInRecordRepoTest, AListOnlyInTheRecordRepositoryIsUsed) {
  std::string base = TwoRangesIn();
  ASSERT_TRUE(ScriptReadFile(MainListPath(base)).ok());
  Remove({ListPath(base)});
  Result run = PassIn(base);
  EXPECT_THAT(run.out,
              HasSubstr(absl::StrCat("kept list of ", base, " used from ")));
  EXPECT_EQ(ListedAt().size(), 2u) << Log(".runset");
}

TEST_F(KeptListInRecordRepoTest, ADamagedFirstListFallsThroughToTheGoodOne) {
  std::string base = TwoRangesIn();
  std::string text = ReadOrEmpty(MainListPath(base));
  ASSERT_FALSE(text.empty());
  ASSERT_TRUE(
      ScriptWriteFile(MainListPath(base), text.substr(0, text.size() / 2))
          .ok());
  Result run = PassIn(base);
  EXPECT_THAT(run.out,
              HasSubstr(absl::StrCat("kept list of ", base, " used from ")));
  EXPECT_THAT(run.out, Not(HasSubstr("damaged")));
  EXPECT_EQ(ListedAt().size(), 2u) << Log(".runset");
}

TEST_F(KeptListInRecordRepoTest, NoListCountingSaysWhyOfBothAndListsBase) {
  std::string base = TwoRangesIn();
  Remove({ListPath(base)});
  ASSERT_TRUE(
      ScriptWriteFile(MainListPath(base), "dcfs-history-gate-list 1\n").ok());
  Result run = PassIn(base);
  EXPECT_THAT(run.out, HasSubstr("damaged"));
  EXPECT_THAT(run.out, HasSubstr("none ("));
  EXPECT_EQ(ListedAt().size(), 4u) << Log(".runset");
}

TEST_F(KeptListInRecordRepoTest, BeforeTestsReadsThereAndKeepsNothing) {
  std::string base = TwoRangesIn();
  Remove({ListPath(base)});
  std::string before_main =
      Run("ls", {"-R", absl::StrCat(main_, "/.git/dcfs-history-gate")});
  std::string before_repo =
      Run("ls", {"-R", absl::StrCat(repo_, "/.git/dcfs-history-gate")});
  ForgetLogs();
  Result run =
      Gate({"--before-tests", "--record-in", main_, base, "HEAD"}, Built());
  EXPECT_EQ(run.code, 0) << run.out;
  EXPECT_THAT(run.out,
              HasSubstr(absl::StrCat("kept list of ", base, " used from ")));
  EXPECT_EQ(Run("ls", {"-R", absl::StrCat(main_, "/.git/dcfs-history-gate")}),
            before_main);
  EXPECT_EQ(Run("ls", {"-R", absl::StrCat(repo_, "/.git/dcfs-history-gate")}),
            before_repo);
}

TEST_F(KeptListGateTest, TheLastFiftyListsStay) {
  constexpr int kOld = 60;
  constexpr int kEpoch = 1000;
  constexpr size_t kStay = 50;
  std::string dir = ListPath("");
  Run("mkdir", {"-p", dir});
  // Sixty old lists, the oldest first.
  for (int n = 1; n <= kOld; ++n) {
    Run("touch",
        {"-d", absl::StrCat("@", kEpoch + n), absl::StrCat(dir, "old", n)});
  }
  Pass(fakebase_);
  std::vector<std::string> kept =
      absl::StrSplit(Trim(Run("ls", {dir})), '\n', absl::SkipEmpty());
  EXPECT_EQ(kept.size(), kStay);
  EXPECT_TRUE(absl::c_linear_search(kept, Rev("HEAD"))) << "TIP's list went";
  EXPECT_TRUE(absl::c_linear_search(kept, "old60"));
  EXPECT_FALSE(absl::c_linear_search(kept, "old11"));
}

// TIP's list is kept as soon as the run set found nothing lost, also if the
// gate refuses later (the next gate reads only the list of its own BASE, and
// nothing lands on a tip that has not passed).
TEST_F(KeptListGateTest, AGateThatRefusesInGroupTwoKeepsTheListAllTheSame) {
  Result run =
      Gate({fakebase_, "HEAD"},
           Built({{"FAKE_ANALYZER",
                   "cc_library rule //x:lib;cc_test rule //x:lib_t"}}));
  EXPECT_EQ(run.code, 1) << run.out;
  EXPECT_THAT(run.out, HasSubstr("untagged targets depend on a "));
  EXPECT_TRUE(ScriptReadFile(ListPath(Rev("HEAD"))).ok())
      << "a refused gate kept no list";
  EXPECT_FALSE(Recorded(repo_, fakebase_)) << "a refusal was recorded";
}

// A range the cheap group refuses never reaches the run set: no list.
TEST_F(KeptListGateTest, AGateThatRefusesInGroupOneKeepsNoList) {
  Append("README.md", "more\n");
  Commit("no co-author", "");
  Result run = Gate({fakebase_, "HEAD"}, Built());
  EXPECT_EQ(run.code, 1) << run.out;
  EXPECT_FALSE(ScriptReadFile(ListPath(Rev("HEAD"))).ok());
}

// The pruning to the newest fifty covers the lists of refused tips too.
TEST_F(KeptListGateTest, TheLastFiftyListsStayAlsoWhenTheGateRefuses) {
  constexpr int kOld = 60;
  constexpr int kEpoch = 1000;
  constexpr size_t kStay = 50;
  std::string dir = ListPath("");
  Run("mkdir", {"-p", dir});
  for (int n = 1; n <= kOld; ++n) {
    Run("touch",
        {"-d", absl::StrCat("@", kEpoch + n), absl::StrCat(dir, "old", n)});
  }
  Result run =
      Gate({fakebase_, "HEAD"},
           Built({{"FAKE_ANALYZER",
                   "cc_library rule //x:lib;cc_test rule //x:lib_t"}}));
  EXPECT_EQ(run.code, 1) << run.out;
  std::vector<std::string> kept =
      absl::StrSplit(Trim(Run("ls", {dir})), '\n', absl::SkipEmpty());
  EXPECT_EQ(kept.size(), kStay);
  EXPECT_TRUE(absl::c_linear_search(kept, Rev("HEAD")));
  EXPECT_FALSE(absl::c_linear_search(kept, "old11"));
}

TEST_F(KeptListGateTest, ACannotKeepListIsOneLineAndThePassStands) {
  // `lists` is a file: no list can be written there.
  std::string lists = ListPath("");
  lists.pop_back();
  Run("mkdir", {"-p", std::string(absl::StripSuffix(lists, "/lists"))});
  Run("touch", {lists});
  Result run = Pass(fakebase_);
  EXPECT_THAT(run.out, HasSubstr("cannot keep the list of "));
  EXPECT_TRUE(Recorded(repo_, fakebase_));
}

TEST_F(KeptListGateTest, AListThatCannotBeRenamedIntoPlaceIsOneLine) {
  // The place of TIP's list is a directory: the rename fails after the write.
  Run("mkdir", {"-p", ListPath(Rev("HEAD"))});
  Result run = Pass(fakebase_);
  EXPECT_THAT(run.out, HasSubstr("cannot keep the list of "));
  EXPECT_TRUE(Recorded(repo_, fakebase_));
}

TEST_F(KeptListGateTest, AnEmptyRangeKeepsNoList) {
  Result run = Pass(Rev("HEAD"));
  EXPECT_THAT(run.out, HasSubstr("PASSED"));
  EXPECT_FALSE(ScriptReadFile(ListPath(Rev("HEAD"))).ok());
}

TEST_F(KeptListGateTest, ListsThatCannotBeReadAreNotPruned) {
  // Write and search, no read: the list is written, the directory is not
  // listed (a user that is not root).
  std::string dir = ListPath("");
  Run("mkdir", {"-p", dir});
  Run("chmod", {"300", dir});
  Result run = Pass(fakebase_);
  Run("chmod", {"700", dir});
  EXPECT_TRUE(ScriptReadFile(ListPath(Rev("HEAD"))).ok());
  EXPECT_TRUE(Recorded(repo_, fakebase_));
}

TEST_F(KeptListGateTest, ARangeThatChangesTheBazelGateListsBaseAsItDid) {
  Pass(fakebase_);
  Change("three", [&] { Append("tools/agents/bazel_gate.py", "\n# three\n"); });
  Pass(Rev("HEAD~1"));
  Change("four", [&] { Append("lib_test.py", "\n# four\n"); });
  // BASE's gate is another one than the one that made BASE's list.
  Result run = Pass(Rev("HEAD~1"));
  EXPECT_THAT(run.out, HasSubstr("kept list of "));
  EXPECT_THAT(run.out, HasSubstr("another one's"));
  EXPECT_EQ(ListedAt().size(), 4u) << Log(".runset");
}

TEST_F(KeptListGateTest, AKeptListIsUsedAndBaseIsNotListed) {
  TwoPassedRanges();
  std::string base = Rev("HEAD~1");
  Result run = Pass(base);
  EXPECT_THAT(run.out, HasSubstr(absl::StrCat("kept list of ", base)));
  std::vector<std::string> at = ListedAt();
  // TIP's listing alone, in its two parts.
  ASSERT_EQ(at.size(), 2u) << Log(".runset");
  for (const std::string &listed : at) EXPECT_EQ(listed, Rev("HEAD"));
}

TEST_F(KeptListGateTest, ADamagedListIsListedAsToday) {
  TwoPassedRanges();
  std::string base = Rev("HEAD~1");
  std::string text = ReadOrEmpty(ListPath(base));
  ASSERT_FALSE(text.empty());
  ASSERT_TRUE(
      ScriptWriteFile(ListPath(base), text.substr(0, text.size() / 2)).ok());
  Result run = Pass(base);
  EXPECT_THAT(run.out, HasSubstr("damaged"));
  EXPECT_EQ(ListedAt().size(), 4u) << Log(".runset");
}

TEST_F(KeptListGateTest, NoListIsListedAsToday) {
  TwoPassedRanges();
  std::string base = Rev("HEAD~1");
  Remove({ListPath(base)});
  Result run = Pass(base);
  EXPECT_THAT(run.out, HasSubstr("none ("));
  EXPECT_EQ(ListedAt().size(), 4u) << Log(".runset");
}

TEST_F(KeptListGateTest, ARangeThatLosesATestIsRefusedWithAKeptListToo) {
  TwoPassedRanges();
  std::string base = Rev("HEAD~1");
  Change("drop u", [&] { Put("run_set.txt", "//a:t\n"); });
  ForgetLogs();
  Result run = Gate({base, "HEAD"}, Built());
  EXPECT_EQ(run.code, 1) << run.out;
  EXPECT_THAT(run.out, HasSubstr("//a:u"));
  EXPECT_THAT(run.out, HasSubstr(absl::StrCat("kept list of ", base)));
  EXPECT_EQ(ListedAt().size(), 2u) << Log(".runset");
  EXPECT_FALSE(ScriptReadFile(ListPath(Rev("HEAD"))).ok())
      << "a gate that failed kept a list";
}

TEST_F(KeptListGateTest, BeforeTestsReadsAKeptListAndWritesNone) {
  TwoPassedRanges();
  std::string base = Rev("HEAD~1");
  ForgetLogs();
  Result run = Gate({"--before-tests", base, "HEAD"}, Built());
  EXPECT_EQ(run.code, 0) << run.out;
  EXPECT_THAT(run.out, HasSubstr(absl::StrCat("kept list of ", base)));
  EXPECT_FALSE(ScriptReadFile(ListPath(Rev("HEAD"))).ok());
}

// The gate built at BASE judges a CI mode too, and its pass is recorded in
// neither the repository nor anywhere else.
TEST_F(FakeBazelBuildsTest, ACiModePassIsNotRecordedAndRunsNoAfter) {
  Remove({absl::StrCat(root_, "/fake.env")});
  Result run = Expect(0, "AFTER: not run in CI's modes",
                      {"--pushed", fakebase_, "HEAD"}, Built());
  // The gate built at BASE is the one that judged, and it knew the mode.
  EXPECT_THAT(run.out, HasSubstr("(CI's mode: not recorded)"));
  EXPECT_FALSE(Recorded(repo_, fakebase_)) << "a CI pass was recorded";
  // No test run at all: presubmit runs the named tree checks.
  EXPECT_EQ(Count(ReadOrEmpty(absl::StrCat(root_, "/fake.env")), "test\n"), 0u);
}

// A pass that is recorded is a landing pass: it always ran the named tree
// checks (CI's modes, which skip them, take no --record-in:
// CiModesCannotRecordAPass).
TEST_F(FakeBazelBuildsTest, ARecordedPassRanTheNamedTreeChecks) {
  Run("git", {"init", "-q", absl::StrCat(root_, "/main")});
  Remove({absl::StrCat(root_, "/fake.env")});
  Expect(0, "PASSED",
         {"--record-in", absl::StrCat(root_, "/main"), fakebase_, "HEAD"},
         Built());
  ASSERT_TRUE(Recorded(absl::StrCat(root_, "/main"), fakebase_));
  // Four test runs: the named tree checks, the tests of //tools, then AFTER's
  // remote and local parts
  // (TheToolsAreBuiltAtBaseAndThePassIsRecorded lists them).
  EXPECT_EQ(Count(ReadOrEmpty(absl::StrCat(root_, "/fake.env")), "test\n"), 4u);
}

TEST_F(FakeBazelBuildsTest, WithLocalTheToolsAreBuiltHere) {
  Remove({absl::StrCat(root_, "/fake.env")});
  ForgetLogs();
  Expect(0, "PASSED", {"--local", fakebase_, "HEAD"}, Built());
  std::string env = ReadOrEmpty(absl::StrCat(root_, "/fake.env"));
  EXPECT_EQ(Count(env, " local\n"), 5u)
      << "--local built a tool remotely: " << env;
  ExpectEveryBazelLocal();
}

// The gate started hands the range to the history_gate built at BASE, and
// ends as it does: a built gate that refuses is the verdict.
TEST_F(FakeBazelBuildsTest, TheRangeIsJudgedByTheGateBuiltAtBase) {
  Run("rm", {"-f", absl::StrCat(fake_, "/history_gate")});
  Run("ln", {"-s", ScriptPathFromEnv("FIXTURE"),
             absl::StrCat(fake_, "/history_gate")});
  Expect(1, "judged by the gate of", {fakebase_, "HEAD"}, Built());
  EXPECT_THAT(ReadOrEmpty(cheap_),
              HasSubstr(absl::StrCat("judge=", fakebase_, " ", fakebase_, " ",
                                     Rev("HEAD"))));
}

// `--before-tests` is judged by the gate of BASE, as the whole gate is
// (F4051), and goes on to it: BASE's own diff coverage is the verdict.
TEST_F(FakeBazelBuildsTest, BeforeTestsIsJudgedByTheGateOfBase) {
  Run("rm", {"-f", absl::StrCat(fake_, "/history_gate")});
  Run("ln", {"-s", ScriptPathFromEnv("FIXTURE"),
             absl::StrCat(fake_, "/history_gate")});
  Branch("knowing", fakebase_);
  Change("a gate that has the mode", [&] {
    Put("tools/history_gate_main.cc", "// flag: --before-tests\n");
  });
  std::string knowing = Rev("HEAD");
  Change("docs", [&] { Append("README.md", "more\n"); });
  Expect(1, "judged by the gate of", {"--before-tests", knowing, "HEAD"},
         Built());
  EXPECT_THAT(ReadOrEmpty(cheap_),
              HasSubstr(absl::StrCat("judge=", knowing, " --before-tests ",
                                     knowing, " ", Rev("HEAD"))));
  EXPECT_FALSE(Recorded(repo_, knowing)) << "--before-tests was recorded";
}

// A BASE from before the mode would run a whole gate for the flag it does not
// know: it is said not to know it, and nothing runs.
TEST_F(FakeBazelBuildsTest, ABaseThatPredatesBeforeTestsIsSaidSo) {
  Remove({absl::StrCat(root_, "/fake.env")});
  Expect(2, "has no --before-tests", {"--before-tests", fakebase_, "HEAD"},
         Built());
  // A gate with a source of its own that does not mention the flag.
  Branch("older", fakebase_);
  Change("a gate of before the mode", [&] {
    Put("tools/history_gate_main.cc", "// the gate, with no such flag\n");
  });
  std::string older = Rev("HEAD");
  Change("docs", [&] { Append("README.md", "more\n"); });
  Expect(2, "has no --before-tests", {"--before-tests", older, "HEAD"},
         Built());
  EXPECT_EQ(ReadOrEmpty(cheap_), "") << "a gate of BASE ran";
  EXPECT_EQ(ReadOrEmpty(absl::StrCat(root_, "/fake.env")), "")
      << "something was built for it";
}

// A history_gate that cannot be built at BASE is no verdict, not a gate that
// judges for itself.
TEST_F(FakeBazelBuildsTest, AGateThatCannotBeBuiltAtBaseIsNoVerdict) {
  Run("rm", {absl::StrCat(fake_, "/history_gate")});
  Expect(2, "cannot build //tools:history_gate at", {fakebase_, "HEAD"},
         Built());
}

// CI's history step (ci.yml), run as it is: the gate is built at the start
// commit, not at the tip, and the tip is checked out again before it runs.
TEST_F(FakeBazelBuildsTest, TheCiStepBuildsTheGateAtTheStart) {
  Run("rm", {"-f", absl::StrCat(fake_, "/history_gate")});
  Run("ln", {"-s", ScriptPathFromEnv("FIXTURE"),
             absl::StrCat(fake_, "/history_gate")});
  std::string step = absl::StrCat(root_, "/ci_step");
  ASSERT_THAT(ScriptWriteFile(step, CiStep()), IsOk());
  std::string runner = absl::StrCat(root_, "/runner");
  Run("mkdir", {runner});
  std::string tip = Rev("HEAD");
  Result run = Exec("bash", {"-e", step},
                    Built({{"BEFORE", fakebase_},
                           {"TIP", tip},
                           {"PULL_REQUEST", "false"},
                           {"RUNNER_TEMP", runner},
                           {"FAKE_NO_LAUNCHER", "1"}}));
  EXPECT_EQ(run.code, 1) << run.out;
  EXPECT_THAT(run.out, HasSubstr("judged by the gate of")) << run.out;
  EXPECT_EQ(ReadOrEmpty(absl::StrCat(root_, "/fake.head")),
            absl::StrCat(fakebase_, "\n"))
      << "the gate was not built at the start commit";
  EXPECT_THAT(
      ReadOrEmpty(cheap_),
      HasSubstr(absl::StrCat("--local --pushed ", fakebase_, " ", tip)));
  EXPECT_EQ(Rev("HEAD"), tip) << "the tip was not checked out again";
}

// A start that predates the C++ gate runs its own script.
TEST_F(FakeBazelBuildsTest, TheCiStepRunsTheScriptOfAnOldStart) {
  Change("an old gate", [&] {
    Run("git", {"rm", "-q", "tools/history_gate.cc"});
    Put("tools/history_gate.sh", "echo \"legacy $*\"\n");
  });
  std::string start = Rev("HEAD");
  Change("after", [&] { Append("README.md", "after\n"); });
  std::string step = absl::StrCat(root_, "/ci_step");
  ASSERT_THAT(ScriptWriteFile(step, CiStep()), IsOk());
  std::string runner = absl::StrCat(root_, "/runner");
  Run("mkdir", {runner});
  std::string tip = Rev("HEAD");
  Result run = Exec("bash", {"-e", step},
                    Built({{"BEFORE", start},
                           {"TIP", tip},
                           {"PULL_REQUEST", "false"},
                           {"RUNNER_TEMP", runner}}));
  EXPECT_EQ(run.code, 0) << run.out;
  EXPECT_THAT(run.out, HasSubstr(absl::StrCat("legacy --local --pushed ", start,
                                              " ", tip)));
  EXPECT_EQ(Rev("HEAD"), tip) << "the tip was not checked out again";
}

// A refusal records nothing: the tools pass and AFTER fails, over a range no
// gate has passed before, and neither the repository's own record directory
// nor the one --record-in names holds it.
TEST_F(FakeBazelBuildsTest, ARefusedRangeRecordsNothing) {
  Change("docs after the passed range", [&] { Append("README.md", "more\n"); });
  Run("git", {"init", "-q", absl::StrCat(root_, "/main2")});
  Expect(1, "//x:t fails at",
         {"--record-in", absl::StrCat(root_, "/main2"), fakebase_, "HEAD"},
         Built({{"FAKE_TEST_STATUS", "3"}}));
  EXPECT_FALSE(Recorded(absl::StrCat(root_, "/main2"), fakebase_))
      << "a refused range was recorded in the record directory";
  EXPECT_FALSE(Recorded(repo_, fakebase_))
      << "a refused range was recorded in the repository's own directory";
}

// A BASE whose tool cannot be built gives the gate nothing to judge with: no
// verdict (2), not a pass.
TEST_F(FakeBazelBuildsTest, AToolThatCannotBeBuiltIsNoVerdict) {
  Run("rm", {absl::StrCat(fake_, "/commit_subjects")});
  Expect(2, "cannot build //tools:commit_subjects at", {fakebase_, "HEAD"},
         Built());
}

// A range that changes a C++ file of tools/ also builds the diff-coverage
// check, a tool with a directory (//tools/diff_coverage:check), at BASE.
class BuiltCheckTest : public FakeBazelBuildsTest {
 protected:
  void SetUp() override {
    FakeBazelBuildsTest::SetUp();
    Run("mkdir", {absl::StrCat(fake_, "/diff_coverage")});
    Run("ln", {"-s", ScriptPathFromEnv("FIXTURE"),
               absl::StrCat(fake_, "/diff_coverage/check")});
    Run("ln", {"-s", ScriptPathFromEnv("UNCHANGED_LINES"),
               absl::StrCat(fake_, "/unchanged_lines")});
    Change("a widget", [&] {
      Put("tools/widget.cc", "int Widget() { return 1; }\n");
      Run("git", {"rm", "-q", "README.md"});
    });
    tip_ = Rev("HEAD");
  }

  Vars Judged(const Vars &extra = {}) const {
    Vars vars =
        Built({{"FAKE_RDEPS", "//tools:widget.cc=//tools:widget_test"}});
    for (const auto &entry : extra) vars.push_back(entry);
    return vars;
  }

  std::string tip_;
};

TEST_F(BuiltCheckTest, TheCheckIsBuiltAtBaseAndRunOverTheTipsReport) {
  Remove({absl::StrCat(root_, "/fake.env"), absl::StrCat(root_, "/fake.head")});
  Result run = Expect(0, "judged tools/widget.cc", {fakebase_, "HEAD"},
                      Judged({{"DIFF_COVERAGE_EXIT", "0"}}));
  EXPECT_THAT(ReadOrEmpty(absl::StrCat(root_, "/fake.env")),
              HasSubstr("diff_coverage/check remote\n"));
  // The four tools, the tool of the unchanged lines and the check were all
  // built with BASE checked out.
  EXPECT_EQ(Count(ReadOrEmpty(absl::StrCat(root_, "/fake.head")), fakebase_),
            7u);
  // The coverage run and the check ran at TIP again, over its changed file.
  EXPECT_THAT(Log(".coverage"), HasSubstr(tip_));
  EXPECT_TRUE(Recorded(repo_, fakebase_));
  EXPECT_THAT(Log(".diffcov"), HasSubstr(absl::StrCat("--base=", fakebase_)));
  EXPECT_THAT(Log(".diffcov"), HasSubstr("--prefix=tools/widget.cc"));
  // With the `env` of its target, which only Bazel's script names.
  EXPECT_EQ(Log(".diffenv"), "diff_coverage/check");
}

// The tests pass beside a coverage half that refuses, or has no verdict: no
// pass is recorded.
TEST_F(BuiltCheckTest, APassOfTheTestsAloneIsNotRecorded) {
  Expect(1, "diff_coverage/check refused", {fakebase_, "HEAD"},
         Judged({{"DIFF_COVERAGE_EXIT", "1"}}));
  EXPECT_FALSE(Recorded(repo_, fakebase_));
  Expect(2, "the coverage stages gave no verdict", {fakebase_, "HEAD"},
         Judged({{"DIFF_COVERAGE_EXIT", "2"}}));
  EXPECT_FALSE(Recorded(repo_, fakebase_));
}

// The build of the check has BASE checked out: no test runs until TIP is back,
// or a pass of BASE's tests would count for TIP's.
TEST_F(BuiltCheckTest, EveryTestRunIsAtTheTipOnceTheCheckIsBuilt) {
  Expect(0, "PASSED", {fakebase_, "HEAD"}, Judged());
  std::vector<std::string> heads =
      absl::StrSplit(ReadOrEmpty(absl::StrCat(root_, "/fake.testhead")), '\n',
                     absl::SkipEmpty());
  EXPECT_THAT(heads, ::testing::SizeIs(4));
  EXPECT_THAT(heads, ::testing::Each(Eq(tip_)));
}

TEST_F(BuiltCheckTest, ACheckThatCannotBeBuiltIsNoVerdict) {
  Run("rm", {absl::StrCat(fake_, "/diff_coverage/check")});
  Expect(2, "cannot build //tools/diff_coverage:check at", {fakebase_, "HEAD"},
         Judged());
}

TEST_F(BuiltCheckTest, AnUnchangedLinesToolThatCannotBeBuiltIsNoVerdict) {
  Run("rm", {absl::StrCat(fake_, "/unchanged_lines")});
  Expect(2, "cannot build //tools:unchanged_lines at", {fakebase_, "HEAD"},
         Judged());
}

TEST_F(BuiltCheckTest, AScriptOfAnotherShapeIsNoVerdict) {
  Expect(2,
         "cannot read the script bazel wrote for //tools/diff_coverage:check",
         {fakebase_, "HEAD"},
         Judged({{"FAKE_BAD_SCRIPT", "diff_coverage/check"}}));
  Expect(2,
         "cannot read the script bazel wrote for //tools/diff_coverage:check",
         {fakebase_, "HEAD"},
         Judged({{"FAKE_QUOTED_ENV", "diff_coverage/check"}}));
}

// Building the check leaves a file at BASE that TIP also has: TIP cannot be
// checked out again, which ends the gate, and with it the checkout is left on
// the commit the gate was at.
TEST_F(BuiltCheckTest, ATipThatCannotBeCheckedOutAgainIsNoVerdict) {
  Result run = Gate(
      {fakebase_, "HEAD"},
      Judged({{"FAKE_STRAY_BUILD", "diff_coverage/check=tools/widget.cc"}}));
  EXPECT_EQ(run.code, 2) << run.out;
  EXPECT_THAT(run.out, HasSubstr(absl::StrCat("cannot check out ", tip_)));
}

// A query leaves a file in the checkout: what is measured there may not be TIP.
TEST_F(BuiltCheckTest, AFileThatAQueryLeavesInTheCheckoutIsNoVerdict) {
  Expect(2, "the tree changed under the gate", {fakebase_, "HEAD"},
         Judged({{"FAKE_QUERY_STRAY", "README.md"}}));
}

// A git that fails has no output, which would read as a clean checkout or as a
// range of no commits: whichever of them fails, there is no verdict.
class FailingGitTest : public HistoryGateTest {
 protected:
  // The gate of a good range, whose git fails when `condition` holds, ends
  // with no verdict and names `command` (BASE and TIP in it are the range's)
  // and `exit`.
  void ExpectNoVerdict(std::string_view condition, std::string_view command,
                       int exit = kGitFailed) {
    Branch("good", base_);
    Change("docs", [&] { Append("README.md", "more\n"); });
    ForgetLogs();
    std::string named =
        absl::StrReplaceAll(command, {{"BASE", base_}, {"TIP", Rev("HEAD")}});
    Expect(2,
           absl::StrCat("history gate: `git ", named, "` failed (exit ", exit,
                        "); fix: run the gate again"),
           {base_, "HEAD"}, GitFailingWhen(condition));
  }
};

TEST_F(FailingGitTest, OfTheStatusAtTheStart) {
  ExpectNoVerdict("'status' in sys.argv", "status --porcelain");
}

TEST_F(FailingGitTest, OfTheStatusAfterTheTests) {
  ExpectNoVerdict(
      absl::StrCat("'status' in sys.argv and os.path.exists('", log_, "')"),
      "status --porcelain");
}

TEST_F(FailingGitTest, OfTheHeadAfterTheTests) {
  ExpectNoVerdict(absl::StrCat("sys.argv[1:] == ['rev-parse', 'HEAD'] and "
                               "os.path.exists('",
                               log_, "')"),
                  "rev-parse HEAD");
}

TEST_F(FailingGitTest, OfTheSearchForMergeCommits) {
  ExpectNoVerdict("'--min-parents=2' in sys.argv",
                  "rev-list --min-parents=2 BASE..TIP");
}

TEST_F(FailingGitTest, OfTheListOfCommits) {
  ExpectNoVerdict("'--reverse' in sys.argv", "rev-list --reverse BASE..TIP");
}

// The first look at TIP's checkout, before anything runs there.
TEST_F(FailingGitTest, OfTheStatusOfTheCheckoutAtTip) {
  std::string head =
      absl::StrCat(Trim(Git({"rev-parse", "--absolute-git-dir"})), "/HEAD");
  Branch("good", base_);
  Change("docs", [&] { Append("README.md", "more\n"); });
  ForgetLogs();
  Expect(
      2, "history gate: `git status --porcelain` failed (exit 128)",
      {base_, "HEAD"},
      GitFailingWhen(absl::StrCat("'status' in sys.argv and open('", head,
                                  "').read().strip() == '", Rev("HEAD"), "'")));
  EXPECT_EQ(Log(), "") << "a tree that nobody looked at was tested";
}

TEST_F(FailingGitTest, ThatIsNotThereIsNoVerdict) {
  std::string empty = absl::StrCat(root_, "/empty");
  Run("mkdir", {empty});
  Expect(2, "no commit HEAD", {base_, "HEAD"}, {{"PATH", empty}});
}

TEST_F(FailingGitTest, OfADetachedHeadAtTheStart) {
  Git({"checkout", "-q", "--detach", base_});
  Change("docs", [&] { Append("README.md", "more\n"); });
  Expect(2, "history gate: `git rev-parse HEAD` failed (exit 128)",
         {base_, Rev("HEAD")},
         GitFailingWhen("sys.argv[1:] == ['rev-parse', 'HEAD']"));
}

// The signal that ends the gate may end its git too: that is the signal's end
// and not a git to run again.
TEST_F(FailingGitTest, WithASignalToTheGateIsTheSignalsEnd) {
  Branch("good", base_);
  Change("docs", [&] { Append("README.md", "more\n"); });
  ForgetLogs();
  Result run = Gate({base_, "HEAD"},
                    GitFailingWhen(absl::StrCat(
                        "'status' in sys.argv and os.path.exists('", log_,
                        "') and os.kill(os.getppid(), 15) is None")));
  EXPECT_EQ(run.code, kSigtermExit) << run.out;
  EXPECT_THAT(run.out, Not(HasSubstr("run the gate again")));
}

// One that a signal kills has no exit status, which is not exit 0.
TEST_F(FailingGitTest, KilledByASignal) {
  ExpectNoVerdict("'status' in sys.argv and os.kill(os.getpid(), 9) is None",
                  "status --porcelain", kSigkillExit);
}

// While a gate runs, a file in its checkout's git directory says so, with the
// gate's process and its range; a gate that ends takes it away.
class RunningMarkTest : public HistoryGateTest {
 protected:
  std::string Mark() {
    return absl::StrCat(Trim(Git({"rev-parse", "--absolute-git-dir"})),
                        "/dcfs-gate-running");
  }
  std::string Seen() const { return absl::StrCat(root_, "/seen"); }
  // A git that copies the mark, and the gate's process beside it, once the
  // tests have run.
  Vars GitThatLooks() {
    return GitFailingWhen(
        absl::StrCat("'status' in sys.argv and os.path.exists('", log_,
                     "') and open('", Seen(),
                     "', 'w').write('%d\\n' % os.getppid() + "
                     "open('",
                     Mark(), "').read()) < 0"));
  }
};

TEST_F(RunningMarkTest, NamesTheProcessAndTheRangeWhileTheGateRuns) {
  Branch("good", base_);
  Change("docs", [&] { Append("README.md", "more\n"); });
  ForgetLogs();
  Expect(0, "PASSED", {base_, "HEAD"}, GitThatLooks());
  std::vector<std::string> seen =
      absl::StrSplit(ReadOrEmpty(Seen()), absl::MaxSplits('\n', 1));
  ASSERT_EQ(seen.size(), 2) << "no look at the mark";
  EXPECT_EQ(seen[1], absl::StrCat("pid ", seen[0], "\nrange ", base_, "..",
                                  Rev("HEAD"), "\n"));
  EXPECT_EQ(ReadOrEmpty(Mark()), "") << "the mark outlives the gate";
}

TEST_F(RunningMarkTest, GoesWithARefusedGateToo) {
  Branch("refused", base_);
  Change("docs", [&] { Append("README.md", "more\n"); });
  ForgetLogs();
  Vars looks = GitThatLooks();
  looks.emplace_back("TREE_FAIL", "//tools:x_test");
  looks.emplace_back("TREE_STATUS", "3");
  EXPECT_EQ(Gate({base_, "HEAD"}, looks).code, 1);
  EXPECT_THAT(ReadOrEmpty(Seen()), HasSubstr("\nrange "));
  EXPECT_EQ(ReadOrEmpty(Mark()), "");
}

// A mark that cannot be written costs the gate nothing but the mark.
TEST_F(RunningMarkTest, ThatCannotBeWrittenStopsNoGate) {
  Branch("good", base_);
  Change("docs", [&] { Append("README.md", "more\n"); });
  Run("mkdir", {Mark()});
  Expect(0, "PASSED", {base_, "HEAD"});
}

// The hook: nothing is guarded until the checkout opts in.
TEST_F(HistoryGateTest, TheHookMovesMainOnlyOverAPassedRange) {
  Branch("untested", base_);
  Change("change behaviour",
         [&] { Replace("lib.py", "return 1", "return 2"); });
  Branch("clean", base_);
  Change("docs", [&] { Append("README.md", "more\n"); });
  Git({"checkout", "-q", "--detach"});
  Git({"update-ref", "refs/heads/main", Rev("untested")});
  Git({"update-ref", "refs/heads/main", base_});
  Checkout("main");
  Run(ScriptPathFromEnv("INSTALL_HOOKS"), {"--guard-main"});
  std::string hooks = absl::StrCat(
      Trim(Git({"rev-parse", "--path-format=absolute", "--git-common-dir"})),
      "/hooks");
  EXPECT_EQ(ReadOrEmpty(absl::StrCat(hooks, "/history_gate")),
            ReadOrEmpty(gate_))
      << "--guard-main installed no copy of the gate";
  Git({"checkout", "-q", "--detach"});
  Result moved =
      Exec("git", {"update-ref", "refs/heads/main", Rev("untested")});
  EXPECT_NE(moved.code, 0) << "main moved over a range the gate did not pass";
  EXPECT_THAT(moved.out,
              HasSubstr(absl::StrCat(hooks, "/history_gate --record-in")))
      << "the refusal does not name the installed gate";
  // Other refs pass.
  Git({"update-ref", "refs/heads/elsewhere", Rev("untested")});
  Checkout("main");
  Record(base_, Rev("clean"));
  Git({"merge", "-q", "--ff-only", "clean"});
  EXPECT_EQ(Rev("main"), Rev("clean"))
      << "main did not move over a passed range";
  EXPECT_NE(Exec("git", {"update-ref", "refs/heads/main", base_}).code, 0)
      << "main moved backwards";
  EXPECT_NE(Exec("git", {"update-ref", "-d", "refs/heads/main"}).code, 0)
      << "main was deleted";
  // A tip cannot switch the guard off: the hook git runs is the guard's copy,
  // not the one the tip's work tree holds, and it refreshes from main only
  // after main has moved.
  Branch("evil", "main");
  Change("switch the guard off", [&] {
    Put("tools/githooks/reference-transaction", "cat >/dev/null\nexit 0\n");
  });
  Checkout("main");
  EXPECT_NE(Exec("git", {"merge", "-q", "--ff-only", "evil"}).code, 0)
      << "a tip's own hook let main move";
  Git({"reset", "-q", "--hard"});
  std::string copy = absl::StrCat(hooks, "/reference-transaction");
  EXPECT_EQ(ReadOrEmpty(copy),
            ReadOrEmpty(Path("tools/githooks/reference-transaction")))
      << "the guard's copy changed";
  // A passed range that changes the hook refreshes the guard's copy once main
  // has moved.
  Branch("newhook", "main");
  Change("a harmless hook change", [&] {
    Append("tools/githooks/reference-transaction", "# harmless\n");
  });
  Checkout("main");
  Record(Rev("main"), Rev("newhook"));
  Git({"merge", "-q", "--ff-only", "newhook"});
  EXPECT_EQ(ReadOrEmpty(copy),
            ReadOrEmpty(Path("tools/githooks/reference-transaction")))
      << "the guard's copy was not refreshed";
}

// The trailer `Local-tests-deferred:` is retired (russ, 2026-12-25: "Yes, you
// may remove the local tests deferred option"): a range in which every commit
// still carries it runs its local tests, and the gate does not ask which tests
// are tagged no-remote-exec.
TEST_F(HistoryGateTest, ARetiredTrailerSkipsNoLocalTests) {
  Branch("retired_trailer", base_);
  Put("test/qemu/run-qemu.sh", "# runner\n");
  Commit("a runner", "Local-tests-deferred: smp: x\nCo-Authored-By: N/A");
  Append("test/qemu/run-qemu.sh", "# one cpu\n");
  Append("more_test.py", "def test_more(self):\n    pass\n");
  Append("lib.py", "# one cpu\n");
  Commit("the runner moves to one cpu",
         "Local-tests-deferred: smp: one cpu\nCo-Authored-By: N/A");
  ForgetLogs();
  Result run = Gate({base_, "HEAD"});
  EXPECT_EQ(run.code, 0) << run.out;
  EXPECT_THAT(Log(),
              HasSubstr(absl::StrCat(kLocalFilter, " -- //x:every_test")))
      << "the local tests were left out";
  EXPECT_THAT(run.out, Not(HasSubstr("not run for this range")));
}

// A TIP without tools/test_roots.bzl has no test roots to run: no verdict, not
// a pass of nothing.
TEST_F(HistoryGateTest, ATipWithoutTheRootsFileIsNoVerdict) {
  Branch("no_roots", base_);
  Change("drops the roots", [&] { Remove({Path("tools/test_roots.bzl")}); });
  ForgetLogs();
  Result run =
      Expect(2, "has no test roots (tools/test_roots.bzl)", {base_, "HEAD"});
  EXPECT_THAT(run.out, Not(HasSubstr("PASSED")));
}

// install_hooks finds git on its PATH: with none it fails (1) naming git and
// leaves the checkout's configuration alone.
TEST_F(HistoryGateTest, InstallHooksWithNoGitOnPathFailsNamingIt) {
  std::string no_bin = absl::StrCat(root_, "/no-bin");
  Run("mkdir", {no_bin});
  Result run = Exec(ScriptPathFromEnv("INSTALL_HOOKS"), {"--guard-main"},
                    {{"PATH", no_bin}});
  EXPECT_EQ(run.code, 1) << run.out;
  EXPECT_THAT(run.out, HasSubstr("install_hooks: "));
  EXPECT_THAT(run.out, HasSubstr("git"));
  EXPECT_EQ(Trim(Run("git", {"-C", repo_, "config", "--local", "--default",
                             "unset", "dcfs.guardMain"})),
            "unset");
}

// install_hooks takes `--guard-main` or nothing: another option, or a second
// argument, is a usage error (2) that changes nothing.
TEST_F(HistoryGateTest, InstallHooksWithAnotherOptionOrTwoIsAUsageError) {
  for (const std::vector<std::string> &args :
       {std::vector<std::string>{"--unknown"},
        std::vector<std::string>{"--guard-main", "--guard-main"}}) {
    Result run = Exec(ScriptPathFromEnv("INSTALL_HOOKS"), args);
    EXPECT_EQ(run.code, 2) << run.out;
    EXPECT_THAT(run.out, HasSubstr("usage: install_hooks"));
  }
  EXPECT_EQ(Trim(Run("git", {"-C", repo_, "config", "--local", "--default",
                             "unset", "dcfs.guardMain"})),
            "unset");
}

// install_hooks copies the tools that sit beside it: with one missing it
// fails (1) naming what it could not copy, and sets nothing in the checkout.
TEST_F(HistoryGateTest, InstallHooksWithNothingBesideItFailsNamingTheCopy) {
  std::string lonely = absl::StrCat(root_, "/lonely");
  Run("mkdir", {lonely});
  Run("cp", {"-L", ScriptPathFromEnv("INSTALL_HOOKS"),
             absl::StrCat(lonely, "/install_hooks")});
  Result run = Exec(absl::StrCat(lonely, "/install_hooks"), {"--guard-main"});
  EXPECT_EQ(run.code, 1) << run.out;
  EXPECT_THAT(run.out, HasSubstr("install_hooks: "));
  EXPECT_THAT(run.out, HasSubstr("cp failed"));
  EXPECT_EQ(Trim(Run("git", {"-C", repo_, "config", "--local", "--default",
                             "unset", "dcfs.guardMain"})),
            "unset");
}

// The gated-files tool given an argument that is no flag prints its usage and
// exits 2 before it reads any commit.
TEST_F(HistoryGateTest, TheGatedFilesToolRefusesAPositionalArgument) {
  Result run = Exec(ScriptPathFromEnv("GATED_FILES_TOOL"),
                    {"--first=A", "--last=B", "stray"});
  EXPECT_EQ(run.code, 2) << run.out;
  EXPECT_THAT(run.out, HasSubstr("usage: gated_files_tool --first=REV"));
  EXPECT_THAT(run.out, Not(HasSubstr("gated-files:")));
}

// The roots are read as test_scope_test reads them: whitespace stripped.
TEST_F(HistoryGateTest, TheRootsAreReadWithWhitespaceStripped) {
  Branch("roots_spaced", base_);
  Change("spaced roots", [&] {
    Put("tools/test_roots.bzl",
        "TEST_ROOT_PACKAGES = [\n\t\"x\", \n  \"y\",\n]\n");
  });
  ForgetLogs();
  Passes();
  EXPECT_THAT(Log(), HasSubstr("-- //x:every_test //y:every_test"))
      << "a spaced root was dropped";
}

// AFTER's whole-tree run is two Bazel invocations: the remote part (the tests
// that run on BuildBuddy) and the local part (the no-remote-exec tests
// alone). Each target is in one of them: FAKE_NRE tags b_test.
class SplitAfterTest : public HistoryGateTest {
 protected:
  void SetUp() override {
    HistoryGateTest::SetUp();
    Branch("split_after", base_);
    Change("fix with its test", [&] {
      Replace("lib.py", "return 1", "return 2");
      Append("lib_test.py", "    assert value() == 2\n");
    });
  }

  static Vars Split(const Vars &extra = {}) {
    Vars vars = {{"TREE_PASSED", "//x:a_test //x:b_test"},
                 {"FAKE_NRE", "//x:b_test //x:l_test"}};
    for (const auto &entry : extra) vars.push_back(entry);
    return vars;
  }

  // The lines of the env log that name `filter`.
  std::string Part(std::string_view filter) {
    std::string part;
    for (std::string_view line : absl::StrSplit(Log(".env"), '\n')) {
      if (absl::StrContains(line, filter) &&
          !(filter == kLocalFilter && absl::StrContains(line, kRemoteFilter))) {
        absl::StrAppend(&part, line, "\n");
      }
    }
    return part;
  }
};

TEST_F(SplitAfterTest, TheTreeRunsAsARemoteAndALocalPart) {
  ForgetLogs();
  Result run = Gate({base_, "HEAD"}, Split());
  ASSERT_EQ(run.code, 0) << "a range with a tagged and an untagged test was "
                            "refused: "
                         << run.out;
  std::string env = Log(".env");
  // One invocation per part, and all naming
  // --test_summary=short (a lane's own rc may say terse, which prints no line
  // for a passing test); the tagged b_test is reported by the local part and
  // not the remote one, the untagged a_test the reverse.
  EXPECT_EQ(Count(env, kRemoteFilter), 1u);
  EXPECT_EQ(Count(Part(kLocalFilter), kLocalFilter), 1u);
  for (std::string_view line : absl::StrSplit(env, '\n', absl::SkipEmpty())) {
    EXPECT_THAT(line, HasSubstr("--test_summary=short")) << env;
    // The whole output keeps INFO lines, so no run may name --announce_rc: it
    // would print ~/.bazelrc's BuildBuddy key header there.
    EXPECT_THAT(line, Not(HasSubstr("--announce_rc")));
  }
  EXPECT_THAT(Part(kRemoteFilter), HasSubstr("//x:a_test"))
      << "the remote part did not run a_test";
  EXPECT_THAT(Part(kRemoteFilter), Not(HasSubstr("//x:b_test")))
      << "the remote part ran the tagged b_test";
  EXPECT_THAT(Part(kLocalFilter), HasSubstr("//x:b_test"))
      << "the local part did not run b_test";
  EXPECT_THAT(Part(kLocalFilter), Not(HasSubstr("//x:a_test")))
      << "the local part ran the untagged a_test";
}

// Each run of AFTER (the named tree checks, the remote part, the local part)
// writes a profile of Bazel's own, a file of its own beside the log, which the
// gate names and does not read: over days they show where a slow run's time
// went (a fetch, a setup, a test).
TEST_F(SplitAfterTest, EachRunKeepsABazelProfileBesideTheLogAndNamesIt) {
  // The log and the profiles beside it need a directory to be made in: with
  // none, the gate says so and runs no Bazel.
  Expect(2, "cannot make the log of Bazel's output", {base_, "HEAD"},
         {{"TMPDIR", "/nonexistent-directory"}});
  ForgetLogs();
  Result run = Gate({base_, "HEAD"}, Split());
  ASSERT_EQ(run.code, 0) << run.out;
  std::string log;
  std::string named;
  for (std::string_view line : absl::StrSplit(run.out, '\n')) {
    if (absl::ConsumePrefix(&line,
                            "history gate: Bazel's whole output is in ")) {
      log = std::string(line);
    }
    if (absl::ConsumePrefix(&line, "history gate: Bazel's profiles are in ")) {
      named = std::string(line);
    }
  }
  ASSERT_FALSE(log.empty()) << run.out;
  std::vector<std::string> profiles;
  for (std::string_view line : absl::StrSplit(Log(".env"), '\n')) {
    size_t at = line.find("--profile=");
    if (at == std::string_view::npos) continue;
    std::string_view rest =
        line.substr(at + std::string_view("--profile=").size());
    profiles.emplace_back(rest.substr(0, rest.find(' ')));
  }
  // The tree checks, the tests of //tools, the remote part and the local part:
  // four runs, four files, each beside the log and each named.
  EXPECT_THAT(profiles,
              UnorderedElementsAre(absl::StrCat(log, ".checks.profile.gz"),
                                   absl::StrCat(log, ".tools.profile.gz"),
                                   absl::StrCat(log, ".remote.profile.gz"),
                                   absl::StrCat(log, ".local.profile.gz")))
      << Log(".env");
  for (const std::string &profile : profiles) {
    EXPECT_THAT(named, HasSubstr(profile));
  }
  Remove({log});
}

// A last line of Bazel's output with no newline (Bazel killed mid-line) is
// shown when it is one the gate shows, and not otherwise.
TEST_F(SplitAfterTest, AnUnfinishedLastLineIsShownOnlyIfItIsAShownLine) {
  Result run = Expect(0, "ERROR: cut off here", {base_, "HEAD"},
                      Split({{"FAKE_PARTIAL", "ERROR: cut off here"}}));
  EXPECT_THAT(run.out, Not(HasSubstr("noise cut off")));
  run = Expect(0, "PASSED", {base_, "HEAD"},
               Split({{"FAKE_PARTIAL", "noise cut off here"}}));
  EXPECT_THAT(run.out, Not(HasSubstr("noise cut off here")));
}

// A python3 that goes away once the remote part has run: the local part finds
// none, which is no verdict that names why.
TEST_F(SplitAfterTest, APartThatFindsNoPython3IsNoVerdict) {
  std::string directory = absl::StrCat(root_, "/vanishing");
  Run("mkdir", {directory});
  for (std::string_view program : {"git", "rm", "cp", "ps", "sh", "bash", "env",
                                   "mkdir", "cat", "dirname"}) {
    ASSERT_OK_AND_ASSIGN(std::string found,
                         ResolveProgram(program, ScriptEnv("PATH")));
    Run("ln", {"-s", found, absl::StrCat(directory, "/", program)});
  }
  ASSERT_OK_AND_ASSIGN(std::string python,
                       ResolveProgram("python3", ScriptEnv("PATH")));
  ASSERT_THAT(ScriptWriteFile(absl::StrCat(directory, "/python3"),
                              absl::StrCat("#!", python, R"py(
import os, sys
if ("--test_tag_filters=-no-remote-exec" in sys.argv
        and "--nobuild" not in sys.argv):
    os.remove(sys.argv[0])
os.execv(")py",
                                           python, R"py(", [")py", python,
                                           R"py("] + sys.argv[1:])
)py")),
              IsOk());
  Run("chmod", {"+x", absl::StrCat(directory, "/python3")});
  Result run = Expect(2, "the tests gave no verdict", {base_, "HEAD"},
                      Split({{"PATH", directory}}));
  EXPECT_THAT(run.out, HasSubstr("NOT_FOUND"));
  EXPECT_THAT(run.out, Not(HasSubstr("PASSED")));
}

// Only the run given `//...` can fail the build of the range: an exit 1 of
// the run of the tests that run here, with an ERROR: line, is a fetch or a
// sandbox that failed, no verdict.
TEST_F(SplitAfterTest, AnErrorOfTheLocalRunIsNoVerdictNotAFailedBuild) {
  Result run = Gate({base_, "HEAD"},
                    Split({{"TREE_STATUS_LOCAL", "1"},
                           {"FAKE_LOCAL_OUT", "ERROR: no such package"}}));
  EXPECT_EQ(run.code, 2) << run.out;
  EXPECT_THAT(run.out, HasSubstr("the tests gave no verdict"));
  EXPECT_THAT(run.out, Not(HasSubstr("the build of //...")));
}

TEST_F(SplitAfterTest, AFailureInEitherPartRefusesAndTheOtherPartStillRuns) {
  ForgetLogs();
  Expect(1, "//x:r_fail fails at", {base_, "HEAD"},
         {{"FAKE_NRE", "//x:l_fail"},
          {"TREE_FAIL", "//x:r_fail"},
          {"TREE_STATUS_REMOTE", "3"}});
  EXPECT_EQ(Count(Log(".env"), kLocalFilter), 1u)
      << "a failed remote part stopped the local part";
  Expect(1, "//x:l_fail fails at", {base_, "HEAD"},
         {{"FAKE_NRE", "//x:l_fail"},
          {"TREE_FAIL", "//x:l_fail"},
          {"TREE_STATUS_LOCAL", "3"}});
  // Both parts' failures are named in one refusal.
  Result run = Gate({base_, "HEAD"}, {{"FAKE_NRE", "//x:l_fail"},
                                      {"TREE_FAIL", "//x:r_fail"},
                                      {"TREE_STATUS_REMOTE", "3"},
                                      {"TREE_STATUS_LOCAL", "3"}});
  EXPECT_THAT(run.out, HasSubstr("//x:r_fail fails at"))
      << "a failure of the remote part was not named";
  // The remote part with nothing left is no verdict; the local part's is not.
  Expect(2, "no verdict", {base_, "HEAD"}, {{"TREE_STATUS_REMOTE", "4"}});
  Expect(0, "PASSED", {base_, "HEAD"}, {{"TREE_STATUS_LOCAL", "4"}});
  // Any other exit 1 is no verdict.
  Expect(2, "no verdict", {base_, "HEAD"}, {{"TREE_STATUS", "1"}});
}

// With --local there is one invocation of the tree, with no filter: nothing is
// split.
TEST_F(SplitAfterTest, ALocalRunIsNotSplit) {
  ForgetLogs();
  Expect(0, "PASSED", {"--local", base_, "HEAD"});
  std::string env = Log(".env");
  EXPECT_EQ(CountLines(env, "every_test"), 1u);
  EXPECT_THAT(env, Not(HasSubstr("no-remote-exec")));
}

// The gate shows what a reader needs, not a line per test: all of Bazel's
// output is in the log file it names.
TEST_F(SplitAfterTest, ThePassedTestsAreInTheLogAndNotInTheOutput) {
  Result run = Gate({base_, "HEAD"});
  ASSERT_EQ(run.code, 0) << run.out;
  std::string log;
  for (std::string_view line : absl::StrSplit(run.out, '\n')) {
    if (absl::ConsumePrefix(&line,
                            "history gate: Bazel's whole output is in ")) {
      log = std::string(line);
    }
  }
  EXPECT_THAT(ReadOrEmpty(log), HasSubstr("PASSED in"))
      << "the log is missing or short";
  EXPECT_THAT(run.out, Not(HasSubstr("PASSED in")))
      << "the output is not short";
  Remove({log});
}

// Bazel restarts a run by itself when the remote cache has lost an input
// ("Lost inputs no longer available remotely"), and prints a summary line for
// each attempt: the gate adds the attempts up, and says how often Bazel
// restarted and how many inputs the cache lost, so that a cache that loses
// results is seen (F4046).
TEST_F(SplitAfterTest, ARunBazelRestartedItselfIsSummedAndSaysSo) {
  std::string lost =
      "ERROR: /w/x/BUILD:1:8: Testing //x:a_test failed: Lost "
      "inputs no longer available remotely: x/a (aa/1)";
  std::string attempts =
      absl::StrJoin({lost, "Executed 1 out of 3 tests: 3 tests pass.", lost,
                     lost, "Executed 0 out of 3 tests: 3 tests pass."},
                    "\n");
  Result run = Gate({base_, "HEAD"}, {{"TREE_PASSED",
                                       "//x:a_test //x:b_test,cached "
                                       "//x:c_test,cached"},
                                      {"FAKE_NRE", "//x:c_test"},
                                      {"FAKE_LINES", attempts}});
  ASSERT_EQ(run.code, 0) << run.out;
  EXPECT_THAT(run.out,
              HasSubstr("history gate: tests: AFTER remote part: 2 run, 0 "
                        "served from Bazel's cache; Bazel restarted 2 times "
                        "(1, 0, 1 run in its attempts), 3 inputs lost from "
                        "the remote cache"));
  EXPECT_THAT(run.out, HasSubstr("; Bazel restarted 4 times"))
      << "the last line adds the parts up";
}

// One restart and one lost input read in the singular, and an input lost with
// no restart is said too.
TEST_F(SplitAfterTest,
       TheRestartNoteIsSingularForOneAndSaysALossWithNoRestart) {
  std::string lost =
      "ERROR: /w/x/BUILD:1:8: Testing //x:a_test failed: Lost "
      "inputs no longer available remotely: x/a (aa/1)";
  Result once = Gate({base_, "HEAD"},
                     {{"TREE_PASSED", "//x:a_test //x:b_test"},
                      {"FAKE_LINES", absl::StrCat(lost, "\nExecuted 1 out of ",
                                                  "2 tests: 2 tests pass.")}});
  ASSERT_EQ(once.code, 0) << once.out;
  EXPECT_THAT(once.out, HasSubstr("; Bazel restarted 1 time (1, 2 run in its "
                                  "attempts), 1 input lost from the remote "
                                  "cache"));
  Result none = Gate({base_, "HEAD"}, {{"TREE_PASSED", "//x:a_test //x:b_test"},
                                       {"FAKE_LINES", lost}});
  ASSERT_EQ(none.code, 0) << none.out;
  EXPECT_THAT(none.out, HasSubstr("; Bazel restarted 0 times (2 run in its "
                                  "attempts), 1 input lost from the remote "
                                  "cache"));
}

// A checkout somebody changed while Bazel ran in it gives no verdict, neither
// a pass nor a refusal: what ran may not be TIP. A worker edited files in a
// lane whose gate then judged them (2026-12-23).
TEST_F(SplitAfterTest, ATreeThatChangedUnderTheGateIsNoVerdict) {
  std::string tip = Rev("HEAD");
  for (const Vars &intruder : {Vars{{"FAKE_INTRUDER_FILE", "lib.py"}},
                               Vars{{"FAKE_INTRUDER_FILE", "lib.py"},
                                    {"TREE_FAIL", "//tools:x_test"},
                                    {"TREE_STATUS", "3"}},
                               Vars{{"FAKE_INTRUDER_COMMIT", "1"}}}) {
    Result run = Gate({base_, tip}, Split(intruder));
    EXPECT_EQ(run.code, 2) << run.out;
    EXPECT_THAT(run.out, HasSubstr("the tree changed under the gate"));
    EXPECT_THAT(run.out, Not(HasSubstr("history gate: PASSED")));
    EXPECT_THAT(run.out, Not(HasSubstr("REFUSED")));
    Git({"reset", "-q", "--hard", tip});
  }
}

// One line per stage, `history gate: time: STAGE SECONDS s`, and the count of
// the tests run against served from Bazel's cache for each part of AFTER; the
// tests that ran (not cached) for over 300 s, slowest first.
TEST_F(SplitAfterTest, StagesAreTimedAndTheSlowTestsListedSlowestFirst) {
  std::string summary = absl::StrJoin(
      {"//x:slow_a   PASSED in 412.3s",
       "//x:cached_c   (cached) PASSED in 800.0s",
       "//x:slow_b   PASSED in 900.5s", "//x:fast_d   PASSED in 299.9s"},
      "\n");
  Result run = Gate(
      {base_, "HEAD"},
      {{"TREE_PASSED", "//x:r_test //x:r2_test //x:c_test,cached //x:b_test"},
       {"FAKE_NRE", "//x:b_test"},
       {"FAKE_LINES", summary}});
  ASSERT_EQ(run.code, 0) << "a range with slow tests was refused: " << run.out;
  for (std::string_view stage :
       {"tools built", "range checks", "AFTER remote part", "AFTER local part",
        "tree checks", "total"}) {
    EXPECT_THAT(run.out, ::testing::ContainsRegex(absl::StrCat(
                             "history gate: time: ", stage, " [0-9]+ s")))
        << "no time line for " << stage;
  }
  for (std::string_view want :
       {"tests: AFTER remote part: 2 run, 1 served from Bazel's cache",
        "tests: AFTER local part: 1 run, 0 served from Bazel's cache",
        "AFTER: PASSED 4 tests, 3 run, 1 served"}) {
    EXPECT_THAT(run.out, HasSubstr(absl::StrCat("history gate: ", want)));
  }
  std::string slow;
  for (std::string_view line : absl::StrSplit(run.out, '\n')) {
    if (absl::StartsWith(line, "history gate: slow in this run: ") ||
        absl::StartsWith(line, "history gate: slow note: ")) {
      absl::StrAppend(&slow, line, "\n");
    }
  }
  EXPECT_EQ(slow,
            "history gate: slow in this run: //x:slow_b 900.5 s\n"
            "history gate: slow in this run: //x:slow_a 412.3 s\n"
            "history gate: slow note: wall seconds of one run on one "
            "executor; the same test on another executor takes 0.5 to 6 "
            "times as long, so this is no finding about the test\n")
      << "the slow tests were not listed slowest first, executed only, "
         "named as one run's figure";
  // The report is no verdict: a range with no slow test prints no such line.
  run = Gate({base_, "HEAD"});
  EXPECT_EQ(run.code, 0) << run.out;
  EXPECT_THAT(run.out, Not(HasSubstr("history gate: slow")))
      << "a slow line with no slow test";
}

// Every refusal that needs no test run is printed in one run, before AFTER
// starts: a bad subject, a lowered baseline and a weakened test.
// Diff coverage over the changed C++ files of tools/ (history_gate_main.cc):
// the Bazel is the fake of history_gate_fixtures.cc, and the check is the
// fixture's (history_gate_fixture.cc).
class DiffCoverageTest : public HistoryGateTest {
 protected:
  static constexpr size_t kShortId = 12;

  void SetUp() override {
    HistoryGateTest::SetUp();
    Run("mkdir", {absl::StrCat(stub_, "/diff_coverage")});
    Run("ln", {"-s", ScriptPathFromEnv("FIXTURE"),
               absl::StrCat(stub_, "/diff_coverage/check")});
    Branch("diff_coverage", base_);
  }

  // The tests that depend on tools/widget.cc, and then the vars of `extra`.
  static Vars Dependents(std::string_view tests, const Vars &extra = {}) {
    Vars vars = {{"FAKE_RDEPS", absl::StrCat("//tools:widget.cc=", tests)}};
    for (const auto &entry : extra) vars.push_back(entry);
    return vars;
  }

  void ChangeWidget() {
    Change("a widget",
           [&] { Put("tools/widget.cc", "int Widget() { return 1; }\n"); });
    ForgetLogs();
    Remove({absl::StrCat(log_, ".diffcov"), absl::StrCat(log_, ".rdeps"),
            absl::StrCat(log_, ".coverage")});
  }
};

TEST_F(DiffCoverageTest, AnUntakenBranchRefusesTheRangeWithTheChecksMessage) {
  ChangeWidget();
  Result run =
      Refuses("branch 0.1 was never taken",
              Dependents("//tools:widget_test", {{"DIFF_COVERAGE_EXIT", "1"}}));
  EXPECT_THAT(run.out, HasSubstr("diff_coverage/check refused"));
  EXPECT_THAT(run.out,
              HasSubstr("; fix: the report above from diff_coverage/check "
                        "says what to change"));
  // One run of the tests that depend on the file, then the check over the
  // report that run wrote, for that file alone.
  std::string coverage = Log(".coverage");
  EXPECT_THAT(coverage, HasSubstr("--combined_report=lcov"));
  EXPECT_THAT(coverage, HasSubstr("--config=remote"));
  EXPECT_THAT(coverage, HasSubstr("-- //tools:widget_test"));
  std::string checked = Log(".diffcov");
  EXPECT_THAT(checked, HasSubstr(absl::StrCat("--workspace=", repo_)));
  EXPECT_THAT(checked, HasSubstr(absl::StrCat("--base=", base_)));
  EXPECT_THAT(checked, HasSubstr(absl::StrCat("--head=", Rev("HEAD"))));
  EXPECT_THAT(checked, HasSubstr(absl::StrCat("--lcov=", repo_,
                                              "/bazel-coverage-out/_coverage/"
                                              "_coverage_report.dat")));
  EXPECT_THAT(checked, HasSubstr("--prefix=tools/widget.cc"));
}

// The coverage stages and the tests run side by side: one gate says both an
// uncovered line and a red test, whichever is found first.
TEST_F(DiffCoverageTest, ARedTestAndAnUncoveredLineAreRefusedByOneGate) {
  ChangeWidget();
  Result run = Refuses(
      "REFUSED: AFTER: //tools:x_test fails at",
      Dependents("//tools:widget_test", {{"DIFF_COVERAGE_EXIT", "1"},
                                         {"TREE_FAIL", "//tools:x_test"},
                                         {"TREE_STATUS_REMOTE", "3"}}));
  EXPECT_THAT(run.out, HasSubstr("REFUSED: diff_coverage/check refused"));
  EXPECT_THAT(run.out, HasSubstr("REFUSED so far: diff_coverage/check refused"))
      << "the refusal was not said when it was found";
  EXPECT_THAT(run.out, Not(HasSubstr("history gate: PASSED")));
}

// Coverage's server answers the queries of diff coverage, since the checkout's
// other one is AFTER's. In a checkout that never ran coverage too, as here: the
// analysis leaves no link to its output base.
TEST_F(DiffCoverageTest, TheQueriesBesideTheTestsGoToCoveragesServer) {
  ChangeWidget();
  Passes(Dependents("//tools:widget_test"));
  int queries = 0;
  for (std::string_view line : absl::StrSplit(Log(".argv"), '\n')) {
    if (!absl::StrContains(line, "rdeps(//..., set(//tools:widget.cc))")) {
      continue;
    }
    ++queries;
    EXPECT_THAT(line,
                HasSubstr("--output_base=/the/default/base-coverage query "));
  }
  EXPECT_EQ(queries, 1) << Log(".argv");
}

// Without the name of that server's output base there is no verdict, and
// neither half starts.
TEST_F(DiffCoverageTest, ADefaultBaseBazelCannotNameIsNoVerdict) {
  ChangeWidget();
  Expect(2, "the coverage run gave no verdict (INTERNAL: bazel exit 1",
         {base_, "HEAD"},
         Dependents("//tools:widget_test", {{"FAKE_INFO_STATUS", "1"}}));
  EXPECT_EQ(Log(".analysis"), "");
  EXPECT_EQ(AfterLog(), "");
}

// Either half with no verdict is no verdict of the gate. The coverage stages
// are ended when the tests have none (here they would never end), and a red
// test is named when the coverage has none.
TEST_F(DiffCoverageTest, AHalfWithNoVerdictIsNoVerdictOfTheGate) {
  ChangeWidget();
  Result run = Expect(2, "the tests gave no verdict", {base_, "HEAD"},
                      Dependents("//tools:widget_test",
                                 {{"TREE_STATUS_REMOTE", "4"},
                                  {"FIXTURE_FIFO", absl::StrCat(root_, "/pid")},
                                  {"FAKE_COVERAGE_HANG", "1"}}));
  EXPECT_THAT(run.out, Not(HasSubstr("REFUSED")));
  run = Expect(
      2, "the coverage run gave no verdict (bazel exit 36)", {base_, "HEAD"},
      Dependents("//tools:widget_test", {{"FAKE_COVERAGE_STATUS", "36"},
                                         {"TREE_FAIL", "//tools:x_test"},
                                         {"TREE_STATUS_REMOTE", "3"}}));
  EXPECT_THAT(run.out, HasSubstr("the coverage stages gave no verdict"));
  EXPECT_THAT(run.out, HasSubstr("also refused: AFTER: //tools:x_test fails"));
}

// The coverage half passes by its word alone: one that is killed has said
// nothing, no refusal either, and that is no pass.
TEST_F(DiffCoverageTest, ACoverageHalfThatIsKilledIsNoVerdict) {
  ChangeWidget();
  Result run =
      Expect(2, "the coverage stages gave no verdict", {base_, "HEAD"},
             Dependents("//tools:widget_test", {{"FAKE_COVERAGE_KILL", "1"}}));
  EXPECT_THAT(run.out, HasSubstr("AFTER: PASSED"));
  EXPECT_THAT(run.out, Not(HasSubstr("history gate: PASSED")));
}

// CI's coverage job judges the same files on the same push: here the stage was
// 4551 of the 4649 s of run 51236694270, and the job has a limit. The check
// would refuse this change (DIFF_COVERAGE_EXIT), and is not asked.
TEST_F(DiffCoverageTest, CiModesLeaveItToTheCoverageJobAndSaySo) {
  Change("a widget nothing covers",
         [&] { Put("tools/widget.cc", "int Widget() { return 1; }\n"); });
  Git({"update-ref", "refs/remotes/origin/main", base_});
  for (std::string_view mode : {"--pushed", "--pull-request"}) {
    ForgetLogs();
    Result run = Expect(
        0,
        "history gate: diff coverage: not run in CI's modes; CI's "
        "coverage job judges the changed files",
        {std::string(mode), base_, "HEAD"},
        Dependents("//tools:widget_test", {{"DIFF_COVERAGE_EXIT", "1"}}));
    EXPECT_THAT(run.out, HasSubstr("PASSED")) << mode;
    EXPECT_EQ(Log(".coverage"), "") << mode;
    EXPECT_EQ(Log(".diffcov"), "") << mode;
  }
}

TEST_F(DiffCoverageTest, ACoveredChangePassesAndSaysWhatItJudged) {
  Change("a widget and a file nothing tests", [&] {
    Put("tools/widget.cc", "int Widget() { return 1; }\n");
    Put("tools/lonely.h", "int Lonely();\n");
  });
  ForgetLogs();
  Result run = Passes(Dependents("//tools:widget_test"));
  EXPECT_THAT(run.out, HasSubstr("judged tools/widget.cc"));
  EXPECT_THAT(run.out,
              HasSubstr("skipped tools/lonely.h (no test of CI's coverage "
                        "run depends on it)"));
  EXPECT_THAT(run.out, HasSubstr("history gate: time: diff coverage "));
  EXPECT_THAT(Log(".diffcov"), Not(HasSubstr("lonely")));
  EXPECT_THAT(Log(), Not(Eq(""))) << "AFTER did not run";
}

// CI's coverage run executes the guest (QEMU) tests too, so the gate measures
// them with the rest.
TEST_F(DiffCoverageTest, AGuestTestAmongTheDependentsIsRunWithTheRest) {
  ChangeWidget();
  Result run = Refuses("branch 0.1 was never taken",
                       Dependents("//tools:widget_test,//test/qemu:widget_e2e",
                                  {{"DIFF_COVERAGE_EXIT", "1"}}));
  EXPECT_THAT(run.out, HasSubstr("judged tools/widget.cc"));
  EXPECT_THAT(Log(".coverage"),
              HasSubstr("-- //test/qemu:widget_e2e //tools:widget_test\n"));
  EXPECT_THAT(Log(".coverage"), HasSubstr("--keep_going"));
}

// Under `bazel coverage` a test that is incompatible with a coverage build
// (HOST_ONLY_COMPATIBLE) is skipped, in CI as here: it makes no hit.
// The changed files of dcfs/ (docs/coverage.md, "Diff coverage"): their tests
// are asked for in one query, dcfs's own run first, and the others only if
// those leave a changed line uncovered.
class ProductCoverageTest : public DiffCoverageTest {
 protected:
  void SetUp() override {
    DiffCoverageTest::SetUp();
    Put("dcfs/BUILD.bazel", "");
    Put("dcfs/a.cc", "int A() { return 1; }\n");
    Put("dcfs/b.h", "int B();\n");
    Change("two files of the product", [] {});
    ForgetLogs();
    Remove({absl::StrCat(log_, ".diffcov"), absl::StrCat(log_, ".rdeps"),
            absl::StrCat(log_, ".coverage"), absl::StrCat(log_, ".lcov"),
            absl::StrCat(log_, ".outputs")});
  }

  static Vars Tests(const Vars &extra = {}) {
    Vars vars = {{"FAKE_RDEPS",
                  "//dcfs:a.cc=//dcfs:a_test,//test/qemu:a_e2e "
                  "//dcfs:b.h=//dcfs:b_test,//test/qemu:a_e2e"},
                 {"FAKE_COVERAGE_REPORT", "1"}};
    for (const auto &entry : extra) vars.push_back(entry);
    return vars;
  }
};

TEST_F(ProductCoverageTest, WhatItsOwnTestsCoverRunsNoOther) {
  Result run = Passes(Tests());
  EXPECT_THAT(run.out, HasSubstr("judged dcfs/a.cc, dcfs/b.h"));
  EXPECT_EQ(Count(Log(".rdeps"), "\n"), 1u) << Log(".rdeps");
  EXPECT_EQ(Count(Log(".coverage"), "\n"), 1u) << Log(".coverage");
  EXPECT_THAT(Log(".coverage"), HasSubstr("-- //dcfs:a_test //dcfs:b_test\n"));
  EXPECT_THAT(Log(".diffcov"),
              HasSubstr("--prefix=dcfs/a.cc --prefix=dcfs/b.h"));
  EXPECT_THAT(run.out, Not(HasSubstr("measuring the")));
}

TEST_F(ProductCoverageTest, WhatTheyLeaveIsJudgedOnBothRoundsReports) {
  Result run = Passes(Tests({{"DIFF_COVERAGE_EXIT", "1,0"}}));
  EXPECT_THAT(run.out, HasSubstr("dcfs's own tests leave a changed line "
                                 "uncovered: measuring the 1 others"));
  EXPECT_THAT(run.out, Not(HasSubstr("was never taken")))
      << "the first round's findings are no verdict";
  EXPECT_THAT(Log(".coverage"), HasSubstr("-- //test/qemu:a_e2e\n"));
  EXPECT_EQ(Count(Log(".coverage"), "\n"), 2u);
  EXPECT_EQ(Log(".lcov"), "SF:run-1\n--\nSF:run-1\nSF:run-2\n--\n");
}

TEST_F(ProductCoverageTest, WhatNeitherRoundCoversRefusesTheRangeOnce) {
  Result run = Refuses("branch 0.1 was never taken",
                       Tests({{"DIFF_COVERAGE_EXIT", "1"}}));
  EXPECT_EQ(Count(run.out, "was never taken"), 1u) << run.out;
  EXPECT_THAT(run.out, HasSubstr("diff_coverage/check refused"));
}

// The others cover lines of dcfs/ alone (a tool's own tests are all in the
// first round), so an uncovered line of a tool does not start them.
TEST_F(ProductCoverageTest, AnUncoveredLineOfAToolAloneRunsNoOther) {
  ChangeWidget();
  Vars tests = Tests({{"DIFF_COVERAGE_EXIT", "1,0"}});
  tests[0].second += " //tools:widget.cc=//tools:widget_test";
  Result run = Refuses("branch 0.1 was never taken", tests);
  EXPECT_THAT(run.out, HasSubstr("judged tools/widget.cc, dcfs/a.cc"));
  EXPECT_EQ(Count(run.out, "was never taken"), 1u) << run.out;
  EXPECT_EQ(Count(Log(".coverage"), "\n"), 1u) << Log(".coverage");
  EXPECT_THAT(Log(".diffcov"), HasSubstr("_coverage_report.dat "
                                         "--prefix=dcfs/a.cc "
                                         "--prefix=dcfs/b.h\n"));
}

TEST_F(ProductCoverageTest, AnUncoveredLineOfBothRunsTheOthers) {
  ChangeWidget();
  Vars tests = Tests({{"DIFF_COVERAGE_EXIT", "1"}});
  tests[0].second += " //tools:widget.cc=//tools:widget_test";
  Result run = Refuses("branch 0.1 was never taken", tests);
  EXPECT_EQ(Count(run.out, "was never taken"), 1u) << run.out;
  EXPECT_EQ(Count(Log(".coverage"), "\n"), 2u) << Log(".coverage");
}

TEST_F(ProductCoverageTest, NoAnswerWhoseTheUncoveredLinesAreIsNoVerdict) {
  ChangeWidget();
  Vars tests = Tests({{"DIFF_COVERAGE_EXIT", "1,2"}});
  tests[0].second += " //tools:widget.cc=//tools:widget_test";
  Expect(2, "gave no verdict (exit 2)", {base_, "HEAD"}, tests);
  EXPECT_EQ(Count(Log(".coverage"), "\n"), 1u) << Log(".coverage");
}

TEST_F(ProductCoverageTest, WithNoOtherTestTheFirstRoundIsTheVerdict) {
  Refuses("branch 0.1 was never taken",
          {{"FAKE_RDEPS", "//dcfs:a.cc=//dcfs:a_test"},
           {"FAKE_COVERAGE_REPORT", "1"},
           {"DIFF_COVERAGE_EXIT", "1"}});
  EXPECT_EQ(Count(Log(".coverage"), "\n"), 1u);
}

TEST_F(ProductCoverageTest, OthersThatCiDoesNotRunAreNotMeasured) {
  Result run = Refuses("branch 0.1 was never taken",
                       Tests({{"DIFF_COVERAGE_EXIT", "1"},
                              {"FAKE_COVERAGE_DROPPED", "//test/qemu:a_e2e"}}));
  EXPECT_THAT(run.out, HasSubstr("measuring the 0 others"));
  EXPECT_EQ(Count(Log(".coverage"), "\n"), 1u);
}

// With no other guest left in CI's coverage run, the second round has nothing
// to measure: what the first round left is the verdict, as it is, or none.
TEST_F(ProductCoverageTest,
       WithNoOtherGuestInTheRunTheFirstRoundsReportIsJudged) {
  Vars tests = Tests({{"DIFF_COVERAGE_EXIT", "1,2"},
                      {"FAKE_COVERAGE_DROPPED", "//test/qemu:a_e2e"}});
  // What the check said of that report stands: it is not asked a second time.
  Refuses("branch 0.1 was never taken", tests);
  EXPECT_EQ(Count(Log(".diffcov"), "\n"), 1u) << Log(".diffcov");
  EXPECT_EQ(Count(Log(".coverage"), "\n"), 1u) << Log(".coverage");
}

TEST_F(ProductCoverageTest, AFileOnlyOtherTestsReachWithNoneLeftHasNoReport) {
  Result run = Passes({{"FAKE_RDEPS", "//dcfs:a.cc=//test/qemu:a_e2e"},
                       {"FAKE_COVERAGE_REPORT", "1"},
                       {"FAKE_COVERAGE_DROPPED", "//test/qemu:a_e2e"}});
  EXPECT_THAT(run.out, HasSubstr("measuring the 0 others"));
  EXPECT_EQ(Log(".coverage"), "");
}

TEST_F(ProductCoverageTest, AFileThatOnlyOtherTestsReachIsJudgedOnThem) {
  Passes({{"FAKE_RDEPS", "//dcfs:a.cc=//test/qemu:a_e2e"},
          {"FAKE_COVERAGE_REPORT", "1"}});
  EXPECT_THAT(Log(".coverage"), HasSubstr("-- //test/qemu:a_e2e\n"));
  EXPECT_EQ(Log(".lcov"), "SF:run-1\n--\n");
}

TEST_F(ProductCoverageTest, AFileNoTestDependsOnIsJudgedWithNone) {
  Refuses("branch 0.1 was never taken", {{"DIFF_COVERAGE_EXIT", "1"}});
  EXPECT_EQ(Log(".coverage"), "");
}

TEST_F(ProductCoverageTest, ATestThatFailsInEitherRoundRefusesTheRange) {
  Refuses("fail under coverage", Tests({{"FAKE_COVERAGE_STATUS", "3"}}));
  EXPECT_EQ(Count(Log(".coverage"), "\n"), 1u);
  Remove({absl::StrCat(log_, ".coverage"), absl::StrCat(log_, ".diffcov")});
  Refuses("fail under coverage", Tests({{"DIFF_COVERAGE_EXIT", "1"},
                                        {"FAKE_COVERAGE_STATUS_2", "3"}}));
  EXPECT_EQ(Count(Log(".coverage"), "\n"), 2u);
}

TEST_F(ProductCoverageTest, AnyOtherFailureOfEitherRoundIsNoVerdict) {
  Expect(
      2, "diff coverage", {base_, "HEAD"},
      Tests({{"DIFF_COVERAGE_EXIT", "1"}, {"FAKE_COVERAGE_STATUS_2", "36"}}));
  Remove({absl::StrCat(log_, ".coverage"), absl::StrCat(log_, ".diffcov")});
  // The second round leaves no test: what the first says stands.
  Refuses(
      "branch 0.1 was never taken",
      Tests({{"DIFF_COVERAGE_EXIT", "1"}, {"FAKE_COVERAGE_STATUS_2", "4"}}));
}

// A guest that depends on no file with an open line cannot close one: facts_e2e
// holds b.h and not a.cc.
class OpenFilesTest : public ProductCoverageTest {
 protected:
  static Vars Open(std::string_view files, std::string_view exits) {
    return {{"FAKE_RDEPS",
             "//dcfs:a.cc=//dcfs:a_test,//test/qemu:a_e2e "
             "//dcfs:b.h=//dcfs:b_test,//test/qemu:a_e2e,"
             "//test/qemu:facts_e2e"},
            {"FAKE_COVERAGE_REPORT", "1"},
            {"DIFF_COVERAGE_OPEN", std::string(files)},
            {"DIFF_COVERAGE_EXIT", std::string(exits)}};
  }
};

TEST_F(OpenFilesTest, OnlyGuestsThatDependOnAnOpenFileAreMeasured) {
  Result run = Passes(Open("dcfs/a.cc", "1,0"));
  EXPECT_THAT(run.out, HasSubstr("a changed line is open in dcfs/a.cc: 1 of "
                                 "the 2 other tests can cover it"));
  EXPECT_THAT(run.out, HasSubstr("measuring the 1 others"));
  EXPECT_EQ(Count(Log(".coverage"), "\n"), 2u) << Log(".coverage");
  EXPECT_THAT(Log(".coverage"), HasSubstr("-- //test/qemu:a_e2e\n"));
}

TEST_F(OpenFilesTest, WhatNoneOfThemCoversIsRefusedWithoutTheOthers) {
  Result run = Refuses("dcfs/a.cc:3: branch 0.1 was never taken",
                       Open("dcfs/a.cc", "1"));
  EXPECT_EQ(Count(run.out, "was never taken"), 1u) << run.out;
  EXPECT_THAT(Log(".coverage"), HasSubstr("-- //test/qemu:a_e2e\n"));
  EXPECT_THAT(Log(".coverage"), Not(HasSubstr("facts_e2e")));
}

// A guest's record can show a line of a header that no earlier one had: the
// guests of that file are measured then, and none twice.
TEST_F(OpenFilesTest, AFileThatOpensLaterBringsItsGuests) {
  Passes(Open("dcfs/a.cc,dcfs/b.h", "1,1,0"));
  EXPECT_EQ(Count(Log(".coverage"), "\n"), 3u) << Log(".coverage");
  EXPECT_THAT(Log(".coverage"), HasSubstr("-- //test/qemu:a_e2e\n"));
  EXPECT_THAT(Log(".coverage"), HasSubstr("-- //test/qemu:facts_e2e\n"));
  EXPECT_EQ(Log(".lcov"),
            "SF:run-1\n--\nSF:run-1\nSF:run-2\n--\n"
            "SF:run-1\nSF:run-2\nSF:run-3\n--\n");
}

// A line of a file that no target names is in no guest's program.
TEST_F(OpenFilesTest, AFileNoTargetNamesBringsNone) {
  Vars vars = Open("dcfs/b.h", "1");
  vars.emplace_back("FAKE_UNDECLARED", "//dcfs:b.h");
  Result run = Refuses("dcfs/b.h:3: branch 0.1 was never taken", vars);
  EXPECT_THAT(run.out, HasSubstr("0 of the 1 other tests can cover it"));
  EXPECT_EQ(Count(Log(".coverage"), "\n"), 1u) << Log(".coverage");
}

TEST_F(OpenFilesTest, GuestsThatCannotBeAskedForAreNoVerdict) {
  Vars vars = Open("dcfs/a.cc", "1,0");
  vars.emplace_back("FAKE_QUERY_STATUS_2", "7");
  Expect(2, "the tests of the files with an open line cannot be queried",
         {base_, "HEAD"}, vars);
}

TEST_F(OpenFilesTest, ASigtermWhileTheyAreAskedForEndsTheGate) {
  Vars vars = Open("dcfs/a.cc", "1,0");
  vars.emplace_back("FAKE_QUERY_HANG_2", "1");
  ExpectSignalEnds("TERM", kSigtermExit, {base_, "HEAD"}, vars);
}

TEST_F(ProductCoverageTest, AReportThatCannotBeReadIsNoVerdict) {
  // The first round's, and then the second's: what the first left behind is
  // not taken for it.
  Vars tests = Tests({{"DIFF_COVERAGE_EXIT", "1"}});
  tests[1] = {"FAKE_COVERAGE_REPORT", ""};
  Expect(2, "the coverage run gave no verdict", {base_, "HEAD"}, tests);
  Remove({absl::StrCat(log_, ".coverage"), absl::StrCat(log_, ".diffcov")});
  tests[1] = {"FAKE_COVERAGE_REPORT", "once"};
  Expect(2, "the reports of the two rounds could not be put together",
         {base_, "HEAD"}, tests);
}

TEST_F(ProductCoverageTest, TheChecksExitTwoOnBothRoundsIsNoVerdict) {
  Expect(2, "gave no verdict (exit 2)", {base_, "HEAD"},
         Tests({{"DIFF_COVERAGE_EXIT", "1,2"}}));
}

TEST_F(ProductCoverageTest, TestsThatCannotBeAskedForAreNoVerdict) {
  Expect(2, "the tests of the changed files of dcfs/ cannot be queried",
         {base_, "HEAD"}, Tests({{"FAKE_QUERY_STATUS", "7"}}));
  Expect(2, "dcfs/a.cc: its tests cannot be queried", {base_, "HEAD"},
         Tests({{"FAKE_TARGETS_STATUS", "7"}}));
  EXPECT_EQ(Log(".coverage"), "");
}

TEST_F(ProductCoverageTest, ARunSetThatCannotBeListedIsNoVerdict) {
  Vars listing = {{"FAKE_LISTING_STATUS", "1"},
                  {"FAKE_LISTING_OUT", "ERROR: cannot analyse"}};
  Expect(2, "history gate:", {base_, "HEAD"}, Tests(listing));
  // The second round's.
  listing.emplace_back("FAKE_RDEPS", "//dcfs:a.cc=//test/qemu:a_e2e");
  Expect(2, "history gate:", {base_, "HEAD"}, listing);
  EXPECT_EQ(Log(".coverage"), "");
}

TEST_F(ProductCoverageTest, ASigtermWhileTheTestsAreAskedForEndsTheGate) {
  ExpectSignalEnds("TERM", kSigtermExit, {base_, "HEAD"},
                   Tests({{"FAKE_QUERY_HANG", "1"}}));
}

TEST_F(ProductCoverageTest, ASigtermWhileTheTargetsAreListedEndsTheGate) {
  ExpectSignalEnds("TERM", kSigtermExit, {base_, "HEAD"},
                   Tests({{"FAKE_TARGETS_HANG", "1"}}));
}

TEST_F(ProductCoverageTest, AFileNoTargetNamesIsJudgedWithNoTests) {
  Result run = Passes(Tests({{"FAKE_UNDECLARED", "//dcfs:b.h"}}));
  EXPECT_THAT(run.out, HasSubstr("judged with no tests (no Bazel package or "
                                 "target names it) dcfs/b.h"));
  EXPECT_THAT(Log(".coverage"), HasSubstr("-- //dcfs:a_test\n"));
}

// A range that changes dcfs/ and also a guest of its own (F4051's neighbour):
// the guests that depend on a file the range itself changes outside dcfs/,
// tools/ and the headers go to the first round, with dcfs's own tests, so
// that what the range's own tests cover needs no measuring of every guest.
class OwnGuestsTest : public ProductCoverageTest {
 protected:
  void SetUp() override {
    ProductCoverageTest::SetUp();
    Change("a guest of its own", [&] {
      Put("test/qemu/guest/new_guest.cc", "int NewGuest() { return 1; }\n");
    });
    ForgetLogs();
    Remove({absl::StrCat(log_, ".diffcov"), absl::StrCat(log_, ".rdeps"),
            absl::StrCat(log_, ".coverage"), absl::StrCat(log_, ".lcov"),
            absl::StrCat(log_, ".outputs"), absl::StrCat(log_, ".targets")});
  }

  // Every guest depends on dcfs/a.cc; the new file's own guest is new_e2e.
  static Vars Guests(const Vars &extra = {}) {
    Vars vars = {{"FAKE_RDEPS",
                  "//dcfs:a.cc=//dcfs:a_test,//test/qemu:a_e2e,"
                  "//test/qemu:new_e2e "
                  "//dcfs:b.h=//dcfs:b_test,//test/qemu:a_e2e,"
                  "//test/qemu:new_e2e "
                  "//test/qemu:guest/new_guest.cc=//test/qemu:new_e2e,"
                  "//test/qemu:unrelated_e2e"},
                 {"FAKE_COVERAGE_REPORT", "1"}};
    for (const auto &entry : extra) vars.push_back(entry);
    return vars;
  }
};

TEST_F(OwnGuestsTest, TheGuestsOfTheRangeRunInRoundOneAndNoRoundTwoIsNeeded) {
  Result run = Passes(Guests());
  EXPECT_THAT(run.out, HasSubstr("the range's own guests in round one: 1"));
  EXPECT_EQ(Count(Log(".coverage"), "\n"), 1u) << Log(".coverage");
  EXPECT_THAT(
      Log(".coverage"),
      HasSubstr("-- //dcfs:a_test //dcfs:b_test //test/qemu:new_e2e\n"));
  EXPECT_THAT(run.out, Not(HasSubstr("measuring the")));
  // The dcfs/ files and the guest's file: two queries, not one per file.
  EXPECT_EQ(Count(Log(".rdeps"), "\n"), 2u) << Log(".rdeps");
}

TEST_F(OwnGuestsTest, WhatIsStillOpenRunsTheRestWithoutThoseMeasured) {
  Result run = Passes(Guests({{"DIFF_COVERAGE_EXIT", "1,0"}}));
  EXPECT_THAT(run.out, HasSubstr("measuring the 1 others"));
  // Round two is a_e2e alone: new_e2e was measured in round one.
  EXPECT_EQ(Count(Log(".coverage"), "\n"), 2u) << Log(".coverage");
  EXPECT_THAT(Log(".coverage"), HasSubstr("-- //test/qemu:a_e2e\n"));
  // The verdict is on both rounds' reports.
  EXPECT_EQ(Log(".lcov"), "SF:run-1\n--\nSF:run-1\nSF:run-2\n--\n");
}

TEST_F(OwnGuestsTest, WhatNeitherRoundCoversRefusesTheRangeOnce) {
  Result run = Refuses("branch 0.1 was never taken",
                       Guests({{"DIFF_COVERAGE_EXIT", "1"}}));
  EXPECT_EQ(Count(run.out, "was never taken"), 1u) << run.out;
}

// The bound decides cost, never the verdict: more tests than it brings are
// the first batches of round two, which ends once nothing is open.
TEST_F(OwnGuestsTest, MoreGuestsThanTheBoundAreTheFirstBatchesOfRoundTwo) {
  constexpr int kMany = 41;
  std::vector<std::string> many;
  many.reserve(kMany);
  for (int n = 0; n < kMany; ++n) {
    many.push_back(absl::StrCat("//test/qemu:g", n, "_e2e"));
  }
  std::string all = absl::StrJoin(many, ",");
  Vars vars = {
      {"FAKE_RDEPS", absl::StrCat("//dcfs:a.cc=//dcfs:a_test,", all,
                                  " //test/qemu:guest/new_guest.cc=", all)},
      {"FAKE_COVERAGE_REPORT", "1"},
      {"DIFF_COVERAGE_EXIT", "1,0"}};
  Result run = Passes(vars);
  EXPECT_THAT(run.out,
              HasSubstr("more than 40: the first batches of round two"));
  EXPECT_THAT(Log(".coverage"), HasSubstr("-- //dcfs:a_test\n"));
  EXPECT_THAT(Log(".coverage"), HasSubstr(absl::StrCat("-- ", many[0], " ")));
  EXPECT_THAT(run.out, HasSubstr(absl::StrCat("measuring the ", kMany)));
  // The first batch of 40 leaves nothing open: the 41st is not run.
  EXPECT_THAT(run.out, HasSubstr("batch 1 of 2: 40 guests"));
  EXPECT_THAT(run.out, HasSubstr("after batch 1: the other 1 guests are not "
                                 "run"));
  EXPECT_EQ(Count(Log(".coverage"), "\n"), 2u) << Log(".coverage");
}

// The measured seconds of test/qemu/guest_limits.bzl order the batches: a
// guest with a row comes before those with none, whatever its label.
TEST_F(OwnGuestsTest,
       AGuestWithARowInGuestLimitsIsMeasuredBeforeThoseWithNone) {
  Put("test/qemu/guest_limits.bzl",
      "GUEST_LIMITS = {\n"
      "    \"//test/qemu:g9_e2e\": (\"short\", 1, 3, 4, \"2026-12-25\", "
      "\"plain\"),\n"
      "}\n");
  Commit("a row for g9", kNoCoAuthor);
  ForgetLogs();
  Remove({absl::StrCat(log_, ".diffcov"), absl::StrCat(log_, ".rdeps"),
          absl::StrCat(log_, ".coverage"), absl::StrCat(log_, ".lcov"),
          absl::StrCat(log_, ".outputs"), absl::StrCat(log_, ".targets")});
  std::string all = "//test/qemu:g0_e2e,//test/qemu:g9_e2e";
  Passes({{"FAKE_RDEPS", absl::StrCat("//dcfs:a.cc=//dcfs:a_test,", all)},
          {"FAKE_COVERAGE_REPORT", "1"},
          {"DIFF_COVERAGE_EXIT", "1,0"}});
  EXPECT_THAT(Log(".coverage"),
              HasSubstr("-- //test/qemu:g9_e2e //test/qemu:g0_e2e\n"));
}

// A batch that leaves a line open is followed by the next, and a range still
// refused after the last has seen every guest.
TEST_F(OwnGuestsTest, ABatchThatLeavesALineOpenIsFollowedByTheNext) {
  constexpr int kMany = 41;
  std::vector<std::string> many;
  many.reserve(kMany);
  for (int n = 0; n < kMany; ++n) {
    many.push_back(absl::StrCat("//test/qemu:g", n, "_e2e"));
  }
  std::string all = absl::StrJoin(many, ",");
  Vars vars = {
      {"FAKE_RDEPS", absl::StrCat("//dcfs:a.cc=//dcfs:a_test,", all,
                                  " //test/qemu:guest/new_guest.cc=", all)},
      {"FAKE_COVERAGE_REPORT", "1"},
      {"DIFF_COVERAGE_EXIT", "1,1,0"}};
  Result run = Passes(vars);
  EXPECT_THAT(run.out, HasSubstr("batch 2 of 2: 1 guests"));
  EXPECT_THAT(run.out, Not(HasSubstr("guests are not run")));
  EXPECT_EQ(Count(Log(".coverage"), "\n"), 3u) << Log(".coverage");
  // The order is by label here (no measured seconds): g9_e2e is the last.
  EXPECT_THAT(Log(".coverage"), HasSubstr("-- //test/qemu:g9_e2e\n"));
}

// The guests of the batches cover lines of dcfs/ alone: once only a line of a
// tool is open, no later batch can close it, and the range is refused at once.
// (The check is asked: all files after round one, dcfs/'s; all after the
// batch, dcfs/'s.) No answer to the last question is no verdict.
TEST_F(OwnGuestsTest, OnlyALineOfAToolOpenAfterABatchRunsNoNext) {
  ChangeWidget();
  constexpr int kMany = 41;
  std::vector<std::string> many;
  many.reserve(kMany);
  for (int n = 0; n < kMany; ++n) {
    many.push_back(absl::StrCat("//test/qemu:g", n, "_e2e"));
  }
  std::string all = absl::StrJoin(many, ",");
  auto answers = [&all](std::string_view exits) -> Vars {
    return {
        {"FAKE_RDEPS", absl::StrCat("//dcfs:a.cc=//dcfs:a_test,", all,
                                    " //test/qemu:guest/new_guest.cc=", all,
                                    " //tools:widget.cc=//tools:widget_test")},
        {"FAKE_COVERAGE_REPORT", "1"},
        {"DIFF_COVERAGE_EXIT", std::string(exits)}};
  };
  Result run = Refuses("branch 0.1 was never taken", answers("1,1,1,0"));
  EXPECT_EQ(Count(run.out, "was never taken"), 1u) << run.out;
  EXPECT_THAT(run.out,
              HasSubstr("no changed line or branch of dcfs/ is open after "
                        "batch 1: the other 1 guests are not run"));
  EXPECT_EQ(Count(Log(".coverage"), "\n"), 2u) << Log(".coverage");
  ForgetLogs();
  Remove({absl::StrCat(log_, ".diffcov"), absl::StrCat(log_, ".rdeps"),
          absl::StrCat(log_, ".coverage"), absl::StrCat(log_, ".lcov"),
          absl::StrCat(log_, ".outputs")});
  Expect(2, "gave no verdict (exit 2)", {base_, "HEAD"}, answers("1,1,1,2"));
}

TEST_F(OwnGuestsTest, WhatNoBatchCoversRefusesTheRangeAfterEveryGuest) {
  constexpr int kMany = 41;
  std::vector<std::string> many;
  many.reserve(kMany);
  for (int n = 0; n < kMany; ++n) {
    many.push_back(absl::StrCat("//test/qemu:g", n, "_e2e"));
  }
  std::string all = absl::StrJoin(many, ",");
  Vars vars = {
      {"FAKE_RDEPS", absl::StrCat("//dcfs:a.cc=//dcfs:a_test,", all,
                                  " //test/qemu:guest/new_guest.cc=", all)},
      {"FAKE_COVERAGE_REPORT", "1"},
      {"DIFF_COVERAGE_EXIT", "1"}};
  Result run = Refuses("branch 0.1 was never taken", vars);
  EXPECT_EQ(Count(run.out, "was never taken"), 1u) << run.out;
  EXPECT_EQ(Count(Log(".coverage"), "\n"), 3u) << Log(".coverage");
}

// A file of a package, a file of none, and a test that depends on the new
// file but not on dcfs/ (it is no round-two test, so round one is not its).
TEST_F(OwnGuestsTest, OnlyTheTestsThatDependOnDcfsAreBrought) {
  Change("a file in no package and a data file", [&] {
    Put("loose/thing.sh", "echo loose\n");
    Append("test/qemu/guest/io_budgets.txt", "read 100\n");
  });
  ForgetLogs();
  Remove({absl::StrCat(log_, ".rdeps"), absl::StrCat(log_, ".coverage")});
  Result run = Passes(Guests());
  EXPECT_THAT(
      Log(".coverage"),
      HasSubstr("-- //dcfs:a_test //dcfs:b_test //test/qemu:new_e2e\n"));
  EXPECT_THAT(Log(".coverage"), Not(HasSubstr("unrelated")));
  // A data file is no source of a test: it is not asked for.
  EXPECT_THAT(Log(".rdeps"), Not(HasSubstr("io_budgets")));
  EXPECT_THAT(run.out, HasSubstr("the range's own guests in round one: 1"));
}

TEST_F(OwnGuestsTest, APackageThatCannotBeListedIsNoVerdict) {
  Expect(2, "test/qemu/guest/new_guest.cc: its tests cannot be queried",
         {"--before-tests", base_, "HEAD"},
         Guests({{"FAKE_TARGETS_FAIL_PACKAGE", "test/qemu"}}));
  EXPECT_EQ(Log(".coverage"), "");
}

TEST_F(OwnGuestsTest, ASigtermWhileThePackageIsListedEndsTheGate) {
  ExpectSignalEnds("TERM", kSigtermExit, {base_, "HEAD"},
                   Guests({{"FAKE_TARGETS_HANG_PACKAGE", "test/qemu"}}));
}

TEST_F(OwnGuestsTest, AChangedFileNoTargetNamesBringsNothing) {
  Result run =
      Passes(Guests({{"FAKE_UNDECLARED", "//test/qemu:guest/new_guest.cc"}}));
  EXPECT_EQ(Count(Log(".rdeps"), "\n"), 1u) << Log(".rdeps");
  EXPECT_THAT(Log(".coverage"), HasSubstr("-- //dcfs:a_test //dcfs:b_test\n"));
  EXPECT_THAT(run.out, Not(HasSubstr("the range's own guests")));
}

TEST_F(OwnGuestsTest, ADeletedFileBringsNothing) {
  Change("a guest gone", [&] { Remove({Path("test/qemu/guest/idle.sh")}); });
  Remove({Path("test/qemu/guest/new_guest.cc")});
  Git({"add", "-A"});
  Git({"commit", "-q", "-m", "no guest of its own", "-m",
       std::string(kNoCoAuthor)});
  ForgetLogs();
  Remove({absl::StrCat(log_, ".rdeps"), absl::StrCat(log_, ".coverage")});
  Result run = Passes(Guests());
  EXPECT_EQ(Count(Log(".rdeps"), "\n"), 1u) << Log(".rdeps");
  EXPECT_THAT(run.out, Not(HasSubstr("the range's own guests")));
}

TEST_F(OwnGuestsTest, AQueryThatFailsIsNoVerdict) {
  Expect(2, "the tests the range's own files bring cannot be queried",
         {base_, "HEAD"}, Guests({{"FAKE_QUERY_STATUS_2", "7"}}));
  EXPECT_EQ(Log(".coverage"), "");
}

TEST_F(OwnGuestsTest, ASigtermWhileTheyAreQueriedEndsTheGate) {
  ExpectSignalEnds("TERM", kSigtermExit, {base_, "HEAD"},
                   Guests({{"FAKE_QUERY_HANG_2", "1"}}));
}

TEST_F(DiffCoverageTest, ATestThatCoverageSkipsIsNotMeasured) {
  ChangeWidget();
  Result run = Passes(Dependents(
      "//tools:only_test", {{"FAKE_COVERAGE_DROPPED", "//tools:only_test"},
                            {"DIFF_COVERAGE_EXIT", "1"}}));
  EXPECT_THAT(run.out, HasSubstr("skipped tools/widget.cc (no test of CI's "
                                 "coverage run depends on it)"));
  EXPECT_EQ(Log(".coverage"), "");
  Refuses("branch 0.1 was never taken",
          Dependents("//tools:only_test,//tools:widget_test",
                     {{"FAKE_COVERAGE_DROPPED", "//tools:only_test"},
                      {"DIFF_COVERAGE_EXIT", "1"}}));
  EXPECT_THAT(Log(".coverage"), HasSubstr("-- //tools:widget_test\n"));
}

// The tests of a file that much depends on are more than execve(2) takes in
// one argument (128 KiB), as the set of a query would be.
TEST_F(DiffCoverageTest, AFileWithThousandsOfTestsIsMeasured) {
  constexpr size_t kLongestArgument = 131072;
  ChangeWidget();
  Passes(Dependents("//tools:widget_test", {{"FAKE_RDEPS_MORE", "4000"}}));
  std::string coverage = Log(".coverage");
  EXPECT_THAT(coverage, HasSubstr("//tools:one_of_very_many_tests_03999_test"));
  EXPECT_GT(coverage.size(), kLongestArgument);
}

// A test that coverage cannot run, which Bazel skips as incompatible (its
// own listing says so), is left out and named; it is never run, and never
// counted as passed.
TEST_F(DiffCoverageTest, ATestIncompatibleUnderCoverageIsDroppedAndNamed) {
  ChangeWidget();
  Result run =
      Refuses("branch 0.1 was never taken",
              Dependents("//tools:host_only_test,//tools:widget_test",
                         {{"FAKE_INCOMPATIBLE", "//tools:host_only_test"},
                          {"DIFF_COVERAGE_EXIT", "1"}}));
  EXPECT_THAT(run.out,
              HasSubstr("history gate: diff coverage: CI's coverage run "
                        "leaves out //tools:host_only_test "
                        "(incompatible with coverage)\n"));
  EXPECT_THAT(Log(".coverage"), HasSubstr("-- //tools:widget_test\n"));
  ExpectListingFlagsAreTheRuns();
  // The listing was made of the run's arguments, plus its own.
  EXPECT_THAT(
      Log(".listing"),
      HasSubstr("--config=remote --keep_going --config=presubmit "
                "--combined_report=lcov --skip_incompatible_explicit_targets "
                "--test_summary=short --test_output=errors "
                "--ui_event_filters=+info,+error,+warning --nobuild "
                "--build_event_json_file="));
  EXPECT_THAT(Log(".listing"),
              HasSubstr(" -- //tools:host_only_test //tools:widget_test\n"));
  // Alone, it leaves the file with no test to run.
  ForgetLogs();
  run = Passes(Dependents("//tools:host_only_test",
                          {{"FAKE_INCOMPATIBLE", "//tools:host_only_test"},
                           {"DIFF_COVERAGE_EXIT", "1"}}));
  EXPECT_THAT(run.out, HasSubstr("skipped tools/widget.cc (no test of CI's "
                                 "coverage run depends on it)"));
  EXPECT_THAT(run.out, HasSubstr("CI's coverage run leaves out "
                                 "//tools:host_only_test (incompatible with "
                                 "coverage)"));
}

// The listing through Bazel is run as the analysis of the tree is: an exit 1
// after a listing that succeeded is no failure; any other failure, events
// that cannot be read, a Bazel with no key and a signal are as elsewhere.
TEST_F(DiffCoverageTest, TheListingOfTheCoverageRunIsJudgedLikeTheAnalysis) {
  ChangeWidget();
  Result run = Refuses(
      "branch 0.1 was never taken",
      Dependents("//tools:widget_test",
                 {{"FAKE_LISTING_STATUS", "1"},
                  {"FAKE_LISTING_OUT",
                   "INFO: Build completed successfully, 0 total actions\n"
                   "ERROR: Couldn't start the build. Unable to run tests"},
                  {"DIFF_COVERAGE_EXIT", "1"}}));
  EXPECT_THAT(Log(".coverage"), HasSubstr("-- //tools:widget_test\n"));
  run = Expect(2, "cannot list the tests at ", {base_, "HEAD"},
               Dependents("//tools:widget_test",
                          {{"FAKE_LISTING_STATUS", "3"},
                           {"FAKE_LISTING_OUT", "ERROR: a macro failed"}}));
  EXPECT_THAT(run.out, HasSubstr("ERROR: a macro failed"));
  EXPECT_THAT(run.out, HasSubstr("(bazel exit 3)"));
  // An exit 1 with no sign that the analysis succeeded is a failure too.
  run =
      Expect(2, "cannot list the tests at ", {base_, "HEAD"},
             Dependents("//tools:widget_test",
                        {{"FAKE_LISTING_STATUS", "1"},
                         {"FAKE_LISTING_OUT", "Loading: 0 packages loaded"}}));
  EXPECT_THAT(run.out, HasSubstr("(bazel exit 1)"));
  Expect(2, "cannot read the tests Bazel listed at ", {base_, "HEAD"},
         Dependents("//tools:widget_test", {{"FAKE_LISTING_NOEVENTS", "1"}}));
  Expect(
      2, "no BuildBuddy key: run with --local", {base_, "HEAD"},
      Dependents("//tools:widget_test", {{"FAKE_LISTING_STATUS", "1"},
                                         {"FAKE_LISTING_OUT",
                                          "ERROR: PERMISSION_DENIED: Missing "
                                          "API key"}}));
  ExpectSignalEnds(
      "TERM", kSigtermExit, {base_, "HEAD"},
      Dependents("//tools:widget_test", {{"FAKE_LISTING_HANG", "1"}}));
}

TEST_F(DiffCoverageTest, ARangeWithNoCppChangeItJudgesPaysNothing) {
  Change("not what is judged", [&] {
    Put("tools/helper.py", "def helper(): pass\n");
    Put("tools/agents/frozen.cc", "int Frozen() { return 1; }\n");
    Put("dcfs/widget.sql", "SELECT 1;\n");
    Replace("lib.py", "return 1", "return 2");
  });
  ForgetLogs();
  Result run = Passes(Dependents("//tools:widget_test"));
  EXPECT_THAT(run.out, Not(HasSubstr("diff coverage")));
  EXPECT_EQ(Log(".rdeps"), "") << "a query was made for nothing";
  EXPECT_EQ(Log(".coverage"), "");
  EXPECT_EQ(Log(".diffcov"), "");
}

// `--before-tests` (F4051): the gate's own diff coverage for a range, and
// nothing else, so that a worker knows the verdict before it takes a slot.
class BeforeTestsTest : public DiffCoverageTest {
 protected:
  // The mode's arguments for BASE..HEAD.
  std::vector<std::string> Only() const {
    return {"--before-tests", base_, "HEAD"};
  }
};

TEST_F(BeforeTestsTest, RunsTheRangeChecksAndTheCoverageAndNothingElse) {
  ChangeWidget();
  Result run = Expect(0, "judged tools/widget.cc", Only(),
                      Dependents("//tools:widget_test"));
  EXPECT_THAT(run.out, HasSubstr("history gate: before tests: "));
  // The run of the tests and the check over its report are the gate's own.
  EXPECT_THAT(Log(".coverage"), HasSubstr("-- //tools:widget_test"));
  EXPECT_THAT(Log(".diffcov"), HasSubstr(absl::StrCat("--base=", base_)));
  // The range checks ran (the tools of the range, the run set), and no
  // analysis of the tree, no AFTER, no busctl.
  for (std::string_view tool :
       {"weakens_tool", "gated_files_tool", "grows_tool", "commit_subjects"}) {
    EXPECT_THAT(ReadOrEmpty(cheap_), HasSubstr(tool));
  }
  EXPECT_THAT(Log(".runset"), Not(Eq(""))) << "the run set was not listed";
  // Groups 1 and 2: the tree checks and the analysis ran; AFTER did not.
  EXPECT_THAT(Log(), HasSubstr("//tools:repo_shape_test"));
  EXPECT_THAT(Log(".analysis"), HasSubstr("--nobuild"));
  EXPECT_EQ(AfterLog(), "") << "AFTER ran";
  // With no AFTER to build the tree, a build of it with no test does.
  EXPECT_THAT(run.out, HasSubstr("time: tree build "));
  EXPECT_THAT(run.out, Not(HasSubstr("No test targets were found")))
      << "the build that holds no test showed that as an error";
  EXPECT_EQ(ReadOrEmpty(BusctlLog()), "") << "a CPU group was asked for";
}

// What it judged and what it did not, in its last line.
constexpr std::string_view kBeforeTestsEnd =
    ": judged the range checks, the run set, the tree checks, the analysis "
    "of the tree and diff coverage; not judged the formal models and AFTER; "
    "no refusal; no pass of the range, nothing recorded";

// It is no pass of the range: neither the closing line nor a record says so,
// which the main checkout's guard reads.
TEST_F(BeforeTestsTest, SaysItIsNoPassAndRecordsNothing) {
  ChangeWidget();
  Result run =
      Expect(0, "before tests", Only(), Dependents("//tools:widget_test"));
  EXPECT_THAT(run.out, Not(HasSubstr("PASSED")));
  EXPECT_THAT(run.out, HasSubstr(absl::StrCat(base_, "..", Rev("HEAD"),
                                              kBeforeTestsEnd)));
  EXPECT_FALSE(Recorded(repo_, base_));
  EXPECT_THAT(Run("ls", {"-A", Trim(Git({"rev-parse", "--path-format=absolute",
                                         "--git-common-dir"}))}),
              Not(HasSubstr("dcfs-history-gate")));
}

// The build of the tree that Bazel gives no answer about is no verdict, and
// nothing is measured after it.
TEST_F(BeforeTestsTest, ATreeBuildWithNoVerdictIsNoVerdict) {
  ChangeWidget();
  Expect(2, "the tests gave no verdict", Only(),
         Dependents("//tools:widget_test", {{"FAKE_BUILD_STATUS", "36"}}));
  EXPECT_EQ(Log(".analysis"), "") << "the tree was analysed for coverage";
}

TEST_F(BeforeTestsTest, ARefusalIsTheGatesOwn) {
  ChangeWidget();
  Result run =
      Expect(1, "branch 0.1 was never taken", Only(),
             Dependents("//tools:widget_test", {{"DIFF_COVERAGE_EXIT", "1"}}));
  EXPECT_THAT(run.out, HasSubstr("diff_coverage/check refused"));
  EXPECT_THAT(run.out, Not(HasSubstr("PASSED")));
  EXPECT_EQ(AfterLog(), "") << "AFTER ran after diff coverage refused";
}

// Group 1 ends the tool too: a cheap refusal is said alone, before the run
// set and the stages that cost.
TEST_F(BeforeTestsTest, ACheapRefusalEndsItBeforeTheRunSet) {
  Change("weaken a test",
         [&] { Replace("lib_test.py", "value(), 1)", "value(), 2)"); });
  ForgetLogs();
  Expect(1, "weakens_tool refused", Only());
  EXPECT_EQ(Log(".runset"), "") << "the run set was listed";
  EXPECT_EQ(Log(".analysis"), "");
  EXPECT_EQ(Log(), "") << "a tree check ran";
}

TEST_F(BeforeTestsTest, NoRangeIsUsage) {
  Expect(2, "usage: history_gate", {"--before-tests"});
  Expect(2, "usage: history_gate", {"--local", "--before-tests"});
}

TEST_F(BeforeTestsTest, ACoverageRunThatGivesNoVerdictIsNoVerdict) {
  ChangeWidget();
  Expect(2, "the coverage run gave no verdict (bazel exit 1)", Only(),
         Dependents("//tools:widget_test",
                    {{"FAKE_COVERAGE_STATUS", "1"},
                     {"FAKE_COVERAGE_OUT", "ERROR: the build failed"}}));
}

// What BASE ignores and TIP does not is unclean at TIP: the gate reads TIP's
// tree, so it says so, as it does before the whole gate's stages.
TEST_F(BeforeTestsTest, ATipThatIsUncleanOnceCheckedOutIsRefused) {
  Change("ignore junk", [&] { Put(".gitignore", "junk/\n"); });
  std::string ignoring = Rev("HEAD");
  Put("junk/file", "x\n");
  // Committed by name: the file the range stops ignoring is not in it.
  Put(".gitignore", "\n");
  Put("tools/widget.cc", "int Widget() { return 1; }\n");
  Git({"add", ".gitignore", "tools/widget.cc"});
  Git({"commit", "-q", "-m", "stop ignoring junk and add a widget", "-m",
       std::string(kNoCoAuthor)});
  std::string tip = Rev("HEAD");
  Git({"checkout", "-q", "--detach", ignoring});
  Expect(2, "is not clean at ", {"--before-tests", ignoring, tip},
         Dependents("//tools:widget_test"));
}

TEST_F(BeforeTestsTest, ARangeThatChangesNoJudgedFileSaysSo) {
  Change("docs", [&] { Append("README.md", "more\n"); });
  ForgetLogs();
  Result run = Expect(0, "changes no file that diff coverage judges", Only(),
                      Dependents("//tools:widget_test"));
  EXPECT_THAT(run.out, Not(HasSubstr("PASSED")));
  EXPECT_EQ(Log(".rdeps"), "") << "a query was made for nothing";
  EXPECT_EQ(Log(".coverage"), "");
  EXPECT_EQ(Log(".diffcov"), "");
}

TEST_F(BeforeTestsTest, ADirtyCheckoutIsRefusedAsTheGateRefusesIt) {
  ChangeWidget();
  Put("untracked.txt", "x\n");
  Expect(2, "is not clean", Only(), Dependents("//tools:widget_test"));
  EXPECT_EQ(Log(".coverage"), "");
}

TEST_F(BeforeTestsTest, ATipThatDoesNotDescendIsRefusedAsTheGateRefusesIt) {
  ChangeWidget();
  Expect(1, "does not descend from", {"--before-tests", Rev("HEAD"), base_},
         Dependents("//tools:widget_test"));
  EXPECT_EQ(Log(".coverage"), "");
}

TEST_F(BeforeTestsTest, ACiModeIsRefused) {
  ChangeWidget();
  for (std::string_view mode : {"--pushed", "--pull-request"}) {
    Expect(2, "--before-tests takes no CI mode",
           {"--before-tests", std::string(mode), base_, "HEAD"},
           {{"HISTORY_GATE_TOOLS", ""}});
  }
  EXPECT_EQ(Log(".coverage"), "");
}

// A range that retires the namespace `testonly`: tools/names.h declares it
// at BASE, and the range's commit removes it and edits tools/widget.cc from
// `before` to `after`.
class DroppedQualifierTest : public DiffCoverageTest {
 protected:
  static constexpr std::string_view kFlat =
      "namespace dcfs {\nint One();\n}  // namespace dcfs\n";
  static constexpr std::string_view kStays =
      "namespace dcfs::testonly {\nint One();\n}  // namespace "
      "dcfs::testonly\n";

  // `names` is tools/names.h of the commit that renames.
  Result Range(std::string_view before, std::string_view after,
               std::string_view names = kFlat, const Vars &extra = {}) {
    Change("the namespace and a widget", [&] {
      Put("tools/names.h",
          "namespace dcfs::testonly {\nint One();\n}  // namespace "
          "dcfs::testonly\n");
      Put("tools/widget.cc", before);
    });
    std::string middle = Rev("HEAD");
    Change("a rename", [&] {
      Put("tools/names.h", names);
      Put("tools/widget.cc", after);
    });
    ForgetLogs();
    Remove({absl::StrCat(log_, ".diffcov"), absl::StrCat(log_, ".rdeps"),
            absl::StrCat(log_, ".coverage")});
    return Expect(0, "PASSED", {middle, "HEAD"},
                  Dependents("//tools:widget_test", extra));
  }

  void ExpectNothingMeasured(const Result &run) {
    EXPECT_THAT(run.out, HasSubstr("tools/widget.cc (no changed line"));
    EXPECT_THAT(run.out, HasSubstr("tools/names.h (no changed line"));
    EXPECT_THAT(run.out, Not(HasSubstr("judged")));
    EXPECT_EQ(Log(".rdeps"), "") << "a query was made for nothing";
    EXPECT_EQ(Log(".coverage"), "");
    EXPECT_EQ(Log(".diffcov"), "");
  }
};

TEST_F(DroppedQualifierTest,
       DroppingTheQualifiersOfARetiredNamespaceRunsNoTests) {
  ExpectNothingMeasured(
      Range("int W() { return testonly::Read(path); }\n"
            "int V() { return dcfs::testonly::Read(path); }\n"
            "int U() { return ::dcfs::testonly::Read(1); }\n",
            "int W() { return Read(path); }\n"
            "int V() { return dcfs::Read(path); }\n"
            "int U() { return ::dcfs::Read(1); }\n"));
}

TEST_F(DroppedQualifierTest, ADroppedDcfsQualifierToo) {
  ExpectNothingMeasured(
      Range("int W() { return dcfs::testonly::Read(\"a::b\", 'c', 1'0); }\n",
            "int W() { return Read(\"a::b\", 'c', 1'0); }\n"));
}

TEST_F(DroppedQualifierTest, AReflowOfTheSameTokensRunsNoTests) {
  ExpectNothingMeasured(Range(
      "int W() {\n  return testonly::Read(path, 1);  // read it\n}\n",
      "int W() {\n  return Read(\n      path, 1);  // read the file\n}\n"));
}

TEST_F(DroppedQualifierTest, ALiteralChangedOnTheLineIsJudged) {
  Result run = Range("int W() { return testonly::Read(path, 1); }\n",
                     "int W() { return Read(path, 2); }\n");
  EXPECT_THAT(run.out, HasSubstr("judged tools/widget.cc"));
  EXPECT_THAT(run.out, HasSubstr("skipped tools/names.h (no changed line"));
  EXPECT_THAT(Log(".coverage"), HasSubstr("-- //tools:widget_test\n"));
  EXPECT_THAT(Log(".diffcov"), HasSubstr("--prefix=tools/widget.cc"));
}

TEST_F(DroppedQualifierTest, ACallChangedOnTheLineIsJudged) {
  Result run = Range("int W() { return testonly::Read(path); }\n",
                     "int W() { return Write(path); }\n");
  EXPECT_THAT(run.out, HasSubstr("judged tools/widget.cc"));
}

TEST_F(DroppedQualifierTest, AQualifierOutsideTheSetIsJudged) {
  Result run = Range("int W() { return other::Read(path); }\n",
                     "int W() { return Read(path); }\n");
  EXPECT_THAT(run.out, HasSubstr("judged tools/widget.cc"));
  // Nor is `testonly` of another namespace: `absl::testonly::Read`.
  Range("int V() { return absl::testonly::Read(path); }\n",
        "int V() { return absl::Read(path); }\n");
}

TEST_F(DroppedQualifierTest, ANamespaceThatStaysIsNoRetiredQualifier) {
  Result run = Range("int W() { return testonly::Read(path); }\n",
                     "int W() { return Read(path); }\n", kStays);
  EXPECT_THAT(run.out, HasSubstr("judged tools/widget.cc"));
}

// A declaration of `testonly` that stays, nested or inline, keeps the
// namespace: `testonly::internal::X()` is no `internal::X()`.
TEST_F(DroppedQualifierTest,
       ANestedOrInlineDeclarationThatStaysKeepsTheNamespace) {
  Result run = Range("int W() { return testonly::internal::Read(path); }\n",
                     "int W() { return internal::Read(path); }\n",
                     "namespace dcfs::testonly::internal {\nint One();\n}\n");
  EXPECT_THAT(run.out, HasSubstr("judged tools/widget.cc"));
  run = Range("int V() { return testonly::detail::Read(path); }\n",
              "int V() { return detail::Read(path); }\n",
              "namespace testonly::detail {\nint One();\n}\n");
  EXPECT_THAT(run.out, HasSubstr("judged tools/widget.cc"));
  run = Range("int U() { return testonly::Read(path); }\n",
              "int U() { return Read(path); }\n",
              "inline namespace testonly {\nint One();\n}\n");
  EXPECT_THAT(run.out, HasSubstr("judged tools/widget.cc"));
}

TEST_F(DroppedQualifierTest, OnlyTheLinesThatChangeBehaviourAreJudged) {
  Result run = Range("int a = testonly::Read(x);\nint b = 1;\nint c = 3;\n",
                     "int a = Read(x);\nint b = 2;\nint c = 3;\n");
  EXPECT_THAT(run.out, HasSubstr("judged tools/widget.cc"));
}

// A move of a header changes an #include line of whoever includes it, and no
// line that a test could cover.
TEST_F(DroppedQualifierTest, AnIncludeOfAMovedHeaderIsNotJudged) {
  Result run = Range("#include \"tools/a.h\"\nint W();\n",
                     "#include \"tools/base/a.h\"\nint W();\n");
  ExpectNothingMeasured(run);
}

// A tool that gives no verdict gives the gate none.
TEST_F(DroppedQualifierTest, AToolThatGivesNoVerdictIsNoVerdict) {
  ChangeWidget();
  Expect(2, "unchanged_lines gave no verdict (exit 5)", {base_, "HEAD"},
         Dependents("//tools:widget_test",
                    {{"FIXTURE_CRASH", "unchanged_lines"}}));
  EXPECT_EQ(Log(".rdeps"), "");
}

// A file the diff shows no hunk of (a mode change) has no row: it is judged.
TEST_F(DroppedQualifierTest, AFileWithNoHunkIsJudged) {
  Change("a widget",
         [&] { Put("tools/widget.cc", "int W() { return 1; }\n"); });
  std::string middle = Rev("HEAD");
  Change("executable", [&] { Run("chmod", {"+x", Path("tools/widget.cc")}); });
  ForgetLogs();
  Result run =
      Expect(0, "PASSED", {middle, "HEAD"}, Dependents("//tools:widget_test"));
  EXPECT_THAT(run.out, HasSubstr("judged tools/widget.cc"));
}

TEST_F(DiffCoverageTest, TheChecksExitTwoIsNoVerdict) {
  ChangeWidget();
  Result run =
      Expect(2, "gave no verdict (exit 2)", {base_, "HEAD"},
             Dependents("//tools:widget_test", {{"DIFF_COVERAGE_EXIT", "2"}}));
  EXPECT_THAT(run.out, Not(HasSubstr("REFUSED")));
}

TEST_F(DiffCoverageTest, WithLocalBazelRunsHere) {
  ChangeWidget();
  Succeeds({"--local", base_, "HEAD"}, Dependents("//tools:widget_test"));
  EXPECT_THAT(Log(".coverage"), Not(HasSubstr("--config=remote")));
  ExpectEveryBazelLocal();
  EXPECT_THAT(Log(".diffcov"), HasSubstr("--prefix=tools/widget.cc"));
}

// A file in a package whose tests cannot be queried is no verdict, not a pass.
TEST_F(DiffCoverageTest, AFileWhoseTestsCannotBeQueriedIsNoVerdict) {
  ChangeWidget();
  for (std::string_view query : {"FAKE_QUERY_STATUS", "FAKE_BACK_STATUS"}) {
    Expect(2,
           "the tests of the changed files of tools/ and bench/ cannot be "
           "queried",
           {base_, "HEAD"},
           Dependents("//tools:widget_test", {{std::string(query), "7"}}));
    EXPECT_EQ(Log(".coverage"), "") << query;
  }
}

// However many files a range changes, their tests are one query and one listing
// of the coverage run: in one gate on 2026-12-26, 137 files with a query and a
// listing each took 16 minutes. Each file is still judged by its own tests: one
// whose every test coverage cannot run is skipped, and so is one without any.
TEST_F(DiffCoverageTest, ManyFilesAreAskedForOnce) {
  Change("four files", [&] {
    Put("tools/widget.cc", "int Widget() { return 1; }\n");
    Put("tools/part.cc", "int Part() { return 1; }\n");
    Put("tools/lonely.cc", "int Lonely() { return 1; }\n");
    Put("tools/host.cc", "int Host() { return 1; }\n");
  });
  ForgetLogs();
  Result run = Passes(
      {{"FAKE_RDEPS",
        "//tools:widget.cc=//tools:both_test,//tools:widget_test "
        "//tools:part.cc=//tools:both_test //tools:host.cc=//tools:host_test"},
       {"FAKE_INCOMPATIBLE", "//tools:host_test"}});
  EXPECT_EQ(Count(Log(".rdeps"), "\n"), 1u) << Log(".rdeps");
  EXPECT_EQ(Count(Log(".listing"), "\n"), 1u) << Log(".listing");
  EXPECT_THAT(run.out, HasSubstr("judged tools/part.cc, tools/widget.cc; "));
  EXPECT_THAT(run.out, HasSubstr("tools/host.cc (no test of CI's coverage"));
  EXPECT_THAT(run.out, HasSubstr("tools/lonely.cc (no test of CI's coverage"));
  EXPECT_THAT(Log(".coverage"),
              HasSubstr(" -- //tools:both_test //tools:widget_test\n"));
  std::string checked = Log(".diffcov");
  EXPECT_THAT(checked, HasSubstr("--prefix=tools/part.cc"));
  EXPECT_THAT(checked, HasSubstr("--prefix=tools/widget.cc"));
  EXPECT_THAT(checked, Not(HasSubstr("--prefix=tools/host.cc")));
}

// A guest that counts for a tool does not count for a file of bench/ changed
// beside it (TestsThatCover): the two are asked for apart.
TEST_F(DiffCoverageTest, AGuestOfAToolIsNoTestOfABenchFile) {
  Change("a tool and a benchmark", [&] {
    Put("tools/widget.cc", "int Widget() { return 1; }\n");
    Put("bench/BUILD.bazel", "# a package\n");
    Put("bench/speed.cc", "int Speed() { return 1; }\n");
  });
  ForgetLogs();
  Result run = Passes({{"FAKE_RDEPS",
                        "//tools:widget.cc=//test/qemu:a_e2e_test "
                        "//bench:speed.cc=//test/qemu:a_e2e_test"}});
  EXPECT_THAT(run.out, HasSubstr("judged tools/widget.cc; skipped "
                                 "bench/speed.cc (no test of CI's coverage"));
}

// A file in no Bazel package (a fixture under a directory with no BUILD file)
// has no test to run: it is judged with the report of the others, or with none.
TEST_F(DiffCoverageTest, AFileInNoPackageIsJudgedWithNoTests) {
  Change("a fixture", [&] {
    Run("git", {"rm", "-q", "tools/BUILD.bazel"});
    Put("tools/inner/fixture.h", "int Inner();\n");
  });
  ForgetLogs();
  Remove({absl::StrCat(log_, ".diffcov"), absl::StrCat(log_, ".rdeps"),
          absl::StrCat(log_, ".coverage")});
  Result run = Passes(Dependents("//tools:widget_test"));
  EXPECT_THAT(run.out, HasSubstr("judged with no tests (no Bazel package or "
                                 "target names it) tools/inner/fixture.h"));
  EXPECT_EQ(Log(".rdeps"), "") << "a query was made for nothing";
  EXPECT_EQ(Log(".coverage"), "");
  EXPECT_THAT(Log(".diffcov"), HasSubstr("--prefix=tools/inner/fixture.h"));
  EXPECT_THAT(Log(".diffcov"), HasSubstr("no_coverage.dat"));
  // With a file that has tests, those are run and the file is judged too.
  Change("a part", [&] {
    Put("tools/pkg/BUILD.bazel", "# a package\n");
    Put("tools/pkg/part.cc", "int Part() { return 1; }\n");
  });
  ForgetLogs();
  run = Passes({{"FAKE_RDEPS", "//tools/pkg:part.cc=//tools/pkg:part_test"}});
  EXPECT_THAT(run.out, HasSubstr("judged tools/pkg/part.cc"));
  EXPECT_THAT(Log(".coverage"), HasSubstr("-- //tools/pkg:part_test\n"));
}

// Nor has a file of another module inside the tree (a directory with a
// MODULE.bazel), whatever packages that module has.
TEST_F(DiffCoverageTest, AFileOfAnotherModuleIsJudgedWithNoTests) {
  Change("a module", [&] {
    Put("tools/other/MODULE.bazel", "# a module\n");
    Put("tools/other/BUILD.bazel", "# its root package\n");
    Put("tools/other/inner/BUILD", "# a package of it\n");
    Put("tools/other/part.cc", "int Part() { return 1; }\n");
    Put("tools/other/inner/part.cc", "int Inner() { return 1; }\n");
  });
  ForgetLogs();
  Result run = Passes();
  EXPECT_THAT(run.out,
              HasSubstr("judged with no tests (no Bazel package or target "
                        "names it) tools/other/inner/part.cc, "
                        "tools/other/part.cc"));
  EXPECT_THAT(Log(".targets"), Not(HasSubstr("//tools/other")));
  EXPECT_THAT(Log(".diffcov"), HasSubstr("--prefix=tools/other/part.cc"));
}

// A directory with no BUILD file belongs to the nearest package above it: its
// files are asked about by their name in that package.
TEST_F(DiffCoverageTest, ABuildLessSubdirectoryBelongsToTheParentPackage) {
  Change("a fixture", [&] { Put("tools/inner/fixture.h", "int Inner();\n"); });
  ForgetLogs();
  Result run =
      Passes({{"FAKE_RDEPS", "//tools:inner/fixture.h=//tools:inner_test"}});
  EXPECT_THAT(run.out, HasSubstr("judged tools/inner/fixture.h"));
  EXPECT_THAT(run.out, Not(HasSubstr("no Bazel package")));
  EXPECT_THAT(Log(".rdeps"), HasSubstr("//tools:inner/fixture.h"));
  EXPECT_THAT(Log(".coverage"), HasSubstr("-- //tools:inner_test\n"));
}

// Under no package but the root one, a file is in the root package.
TEST_F(DiffCoverageTest, AFileUnderOnlyTheRootPackageIsInTheRootPackage) {
  Change("a root package", [&] {
    Run("git", {"rm", "-q", "tools/BUILD.bazel"});
    Put("BUILD.bazel", "# the root package\n");
    Put("tools/inner/fixture.h", "int Inner();\n");
  });
  ForgetLogs();
  Result run =
      Passes({{"FAKE_RDEPS", "//:tools/inner/fixture.h=//:inner_test"}});
  EXPECT_THAT(run.out, HasSubstr("judged tools/inner/fixture.h"));
  EXPECT_THAT(Log(".coverage"), HasSubstr("-- //:inner_test\n"));
}

// A source file that no target names makes Bazel fail a query of it (`no such
// target ... however, a source file of this name exists`): it is told by the
// targets of its package, and judged with no tests.
TEST_F(DiffCoverageTest, AFileNoTargetNamesIsJudgedWithNoTests) {
  Change("a file", [&] { Put("tools/unref.h", "int Unref();\n"); });
  ForgetLogs();
  Result run = Passes(Dependents("//tools:widget_test",
                                 {{"FAKE_UNDECLARED", "//tools:unref.h"}}));
  EXPECT_THAT(run.out, HasSubstr("judged with no tests (no Bazel package or "
                                 "target names it) tools/unref.h"));
  EXPECT_THAT(Log(".targets"), HasSubstr("//tools:*"));
  EXPECT_EQ(Log(".rdeps"), "") << "its tests were asked for";
  EXPECT_EQ(Log(".coverage"), "");
  EXPECT_THAT(Log(".diffcov"), HasSubstr("--prefix=tools/unref.h"));
}

// A package whose targets cannot be listed is no verdict either.
TEST_F(DiffCoverageTest, APackageWhoseTargetsCannotBeListedIsNoVerdict) {
  ChangeWidget();
  Expect(2, "tools/widget.cc: its tests cannot be queried", {base_, "HEAD"},
         Dependents("//tools:widget_test", {{"FAKE_TARGETS_STATUS", "7"}}));
  EXPECT_EQ(Log(".rdeps"), "");
}

// A directory named BUILD is no BUILD file: the package is the one above.
TEST_F(DiffCoverageTest, ADirectoryNamedBuildIsNoBuildFile) {
  Change("a fixture", [&] {
    Put("tools/inner/BUILD/readme", "not a BUILD file\n");
    Put("tools/inner/fixture.h", "int Inner();\n");
  });
  ForgetLogs();
  Result run =
      Passes({{"FAKE_RDEPS", "//tools:inner/fixture.h=//tools:inner_test"}});
  EXPECT_THAT(run.out, HasSubstr("judged tools/inner/fixture.h"));
  EXPECT_THAT(Log(".coverage"), HasSubstr("-- //tools:inner_test\n"));
}

// A directory is a package with a BUILD file as with a BUILD.bazel one.
TEST_F(DiffCoverageTest, ADirectoryWithABuildFileIsAPackage) {
  Change("a legacy package", [&] {
    Put("tools/legacy/BUILD", "# a package\n");
    Put("tools/legacy/part.h", "int Part();\n");
  });
  ForgetLogs();
  Result run =
      Passes({{"FAKE_RDEPS", "//tools/legacy:part.h=//tools:part_test"}});
  EXPECT_THAT(run.out, HasSubstr("judged tools/legacy/part.h"));
  EXPECT_THAT(Log(".coverage"), HasSubstr("-- //tools:part_test\n"));
}

// The check refuses a file in no package that no report knows, as it does one
// in a package that no test runs.
TEST_F(DiffCoverageTest, AFileInNoPackageThatTheCheckRefusesRefusesTheRange) {
  Change("a fixture", [&] {
    Run("git", {"rm", "-q", "tools/BUILD.bazel"});
    Put("tools/inner/fixture.cc", "int Inner() {}\n");
  });
  ForgetLogs();
  Refuses("branch 0.1 was never taken",
          Dependents("//tools:widget_test", {{"DIFF_COVERAGE_EXIT", "1"}}));
}

// A run with no test left (Bazel's exit 4) measured nothing: it does not
// refuse the range, and is not judged.
TEST_F(DiffCoverageTest, ARunWithNoTestLeftLeavesTheRangeToAfter) {
  ChangeWidget();
  Result run =
      Passes(Dependents("//tools:widget_test", {{"FAKE_COVERAGE_STATUS", "4"},
                                                {"DIFF_COVERAGE_EXIT", "1"}}));
  EXPECT_THAT(run.out, HasSubstr("diff coverage: no report (bazel exit 4): "
                                 "left to AFTER and CI"));
  EXPECT_EQ(Log(".diffcov"), "");
}

// A test that fails under coverage (Bazel's exit 3) refuses the range: the
// default build's AFTER never runs it under coverage, so nothing else would
// (the tests of f6524193f failed under `bazel coverage` only).
TEST_F(DiffCoverageTest, ATestThatFailsUnderCoverageRefusesTheRange) {
  ChangeWidget();
  Result run = Refuses(
      absl::StrCat(
          "history gate: REFUSED: the tests that cover tools/widget.cc fail "
          "under coverage at ",
          Rev("HEAD").substr(0, kShortId),
          ": //tools:widget_test (https://x.example/invocation/9); fix: "
          "run `bazel coverage --config=presubmit //tools:widget_test` and "
          "fix the change; if the test fails under coverage on main too, "
          "that is a red test on main, and is fixed first (AGENTS.md)\n"),
      Dependents("//tools:widget_test",
                 {{"FAKE_COVERAGE_STATUS", "3"},
                  {"FAKE_COVERAGE_OUT",
                   "Loading: 0 packages loaded\n"
                   "//tools:widget_test   FAILED in 0.1s\nINFO: Streaming "
                   "build results to: https://x.example/invocation/9"},
                  {"DIFF_COVERAGE_EXIT", "1"}}));
  EXPECT_EQ(Log(".diffcov"), "") << "the report of a failed run was judged";
  // A failure that names no test still refuses, with the set.
  ForgetLogs();
  Refuses("fail under coverage at ",
          Dependents("//tools:widget_test", {{"FAKE_COVERAGE_STATUS", "3"}}));
}

// The lines Bazel shows of a failed coverage run are the gate's to show too,
// the rest of what it printed is not.
TEST_F(DiffCoverageTest, AnyOtherBazelFailureOfTheCoverageRunIsNoVerdict) {
  ChangeWidget();
  Result run = Expect(
      2, "the coverage run gave no verdict (bazel exit 1)", {base_, "HEAD"},
      Dependents("//tools:widget_test",
                 {{"FAKE_COVERAGE_STATUS", "1"},
                  {"FAKE_COVERAGE_OUT",
                   "ERROR: the build failed\nnoise nobody needs"}}));
  EXPECT_THAT(run.out, HasSubstr("ERROR: the build failed"));
  EXPECT_THAT(run.out, Not(HasSubstr("noise nobody needs")));
}

// A machine with no BuildBuddy key says what to do, unless Bazel runs here.
TEST_F(DiffCoverageTest, ACoverageRunWithoutAKeyNamesTheRemedy) {
  ChangeWidget();
  Vars no_key =
      Dependents("//tools:widget_test",
                 {{"FAKE_COVERAGE_STATUS", "1"},
                  {"FAKE_COVERAGE_OUT", "PERMISSION_DENIED: Missing API key"}});
  Expect(2, "no BuildBuddy key: run with --local", {base_, "HEAD"}, no_key);
  Result local = Gate({"--local", base_, "HEAD"}, no_key);
  EXPECT_EQ(local.code, 2) << local.out;
  EXPECT_THAT(local.out,
              HasSubstr("the coverage run gave no verdict (bazel exit 1)"));
}

// The link an earlier coverage run left leads to that run's report, which says
// nothing of this range.
TEST_F(DiffCoverageTest, ARunThatLeavesNoLinkToItsReportIsNoVerdict) {
  ChangeWidget();
  Passes(Dependents("//tools:widget_test"));
  Remove({absl::StrCat(log_, ".diffcov")});
  Expect(2,
         "the coverage run gave no verdict (it left no link "
         "bazel-coverage-out",
         {base_, "HEAD"},
         Dependents("//tools:widget_test", {{"FAKE_COVERAGE_NOLINK", "1"}}));
  EXPECT_EQ(Log(".diffcov"), "") << "an old report was judged";
}

// A link of an earlier run that cannot be removed (a directory stands where it
// goes) might stay, and its report be judged as this run's: no verdict.
TEST_F(DiffCoverageTest, ALinkOfAnEarlierRunThatCannotBeRemovedIsNoVerdict) {
  ChangeWidget();
  Run("mkdir", {Path("bazel-coverage-out")});
  Expect(2, "of an earlier run cannot be removed from", {base_, "HEAD"},
         Dependents("//tools:widget_test"));
  EXPECT_EQ(Log(".diffcov"), "") << "a report was judged";
}

// A PATH whose only python3 is one that removes itself once a query (`label
// kind(`, the first, `label let t`, the second, or ` intersect deps(`, the
// last) has been asked: the gate resolves python3 for each run, so the run
// after it finds none. With --before-tests, since of two halves either could
// find none first.
class VanishingPythonTest : public DiffCoverageTest {
 protected:
  Vars VanishesAfter(std::string_view query) {
    std::string directory = absl::StrCat(root_, "/vanishing");
    Run("mkdir", {directory});
    // The other programs of the gate and of git's hooks, and not python3.
    for (std::string_view program : {"git", "rm", "cp", "ps", "sh", "bash",
                                     "env", "mkdir", "cat", "dirname"}) {
      absl::StatusOr<std::string> found =
          ResolveProgram(program, ScriptEnv("PATH"));
      EXPECT_THAT(found, IsOk()) << program;
      if (found.ok()) {
        Run("ln", {"-s", *found, absl::StrCat(directory, "/", program)});
      }
    }
    absl::StatusOr<std::string> python =
        ResolveProgram("python3", ScriptEnv("PATH"));
    EXPECT_THAT(python, IsOk());
    EXPECT_THAT(ScriptWriteFile(
                    absl::StrCat(directory, "/python3"),
                    absl::StrCat("#!", python.value_or(""), R"py(
import os, sys
option = "--query_file="
said = " ".join(open(a[len(option):]).read() if a.startswith(option) else a
                for a in sys.argv[1:])
if ")py",
                                 query, R"py(" in said:
    os.remove(sys.argv[0])
os.execv(")py",
                                 python.value_or(""), R"py(", [")py",
                                 python.value_or(""), R"py("] + sys.argv[1:])
)py")),
                IsOk());
    Run("chmod", {"+x", absl::StrCat(directory, "/python3")});
    return Dependents("//tools:widget_test", {{"PATH", directory}});
  }
};

TEST_F(VanishingPythonTest, TestsThatCannotBeQueriedTwiceAreNoVerdict) {
  ChangeWidget();
  Expect(2,
         "the tests that CI's coverage run holds cannot be listed at TIP "
         "(NOT_FOUND",
         {"--before-tests", base_, "HEAD"}, VanishesAfter("label kind("));
  EXPECT_EQ(Log(".coverage"), "");
}

TEST_F(VanishingPythonTest, ACoverageListingThatCannotStartIsNoVerdict) {
  ChangeWidget();
  Expect(2, "cannot list the tests at ", {"--before-tests", base_, "HEAD"},
         VanishesAfter("label let t"));
  EXPECT_EQ(Log(".coverage"), "");
}

TEST_F(VanishingPythonTest, ACoverageRunThatCannotStartIsNoVerdict) {
  ChangeWidget();
  Expect(2, "the coverage run gave no verdict (NOT_FOUND",
         {"--before-tests", base_, "HEAD"}, VanishesAfter(" intersect deps("));
  EXPECT_EQ(Log(".coverage"), "");
}

// A SIGTERM during the coverage run ends the run with the gate, as one during
// a tool does.
TEST_F(DiffCoverageTest, ASigtermEndsTheCoverageRunAndPutsTheCheckoutBack) {
  ChangeWidget();
  std::string branch = Head();
  std::string fifo = absl::StrCat(root_, "/coverage_fifo");
  Run("mkfifo", {fifo});
  Result run =
      Exec(ScriptPathFromEnv("FIXTURE"), {"term", gate_, base_, "HEAD"},
           Dependents("//tools:widget_test",
                      {{"FAKE_COVERAGE_HANG", "1"}, {"FIXTURE_FIFO", fifo}}));
  EXPECT_EQ(run.code, 0) << run.out;
  EXPECT_THAT(run.out, HasSubstr("gate_exit=143 tool_alive=0"));
  EXPECT_EQ(Head(), branch) << "a SIGTERM left the checkout off its branch";
}

// A range check that leaves a file in the checkout makes TIP unclean for the
// diff coverage that reads it: each tool is a script that leaves the file and
// runs the real one.
TEST_F(DiffCoverageTest, ALeftoverOfARangeCheckIsRefusedBeforeItIsRead) {
  ChangeWidget();
  std::string leaving = ToolsThatLeaveAFile();
  // The refusal names what was left and says whose it is.
  Result refused = Expect(
      2,
      " (?? leftover); fix: a tool of the gate wrote that into the checkout; "
      "delete it, and fix the tool on main that writes there",
      {base_, "HEAD"},
      Dependents("//tools:widget_test", {{"FIXTURE_DIR", leaving}}));
  EXPECT_THAT(refused.out, HasSubstr(" is not clean at "));
}

// Bazel's output of the stage's command (`bazel coverage --nobuild`, with
// CI's flags and the ui_event_filters of the gate), as it was on 2026-12-19 at
// main 09f7b7ca6 with f563e7e9a's test/qemu/coverage.bzl in place: its first
// lines, then the lines from the last warnings to the end (949 errors and 3300
// lines between them), and the paths of the checkout as /w. The same command
// on the tree as it was gave the end of kRealClean, exit 1.
constexpr std::string_view kRealBroken =
    R"bazel(INFO: Invocation ID: 46045760-3cd0-4e6c-8fcf-2aa650ae39b8
INFO: Streaming build results to: https://app.buildbuddy.io/invocation/46045760-3cd0-4e6c-8fcf-2aa650ae39b8
ERROR: /w/dcfs/BUILD.bazel:1535:21: in _host_sh_test rule //dcfs:umount_helper_test:
Traceback (most recent call last):
	File "/w/test/qemu/host_sh.bzl", line 55, column 34, in _host_sh_test_impl
		name: ctx.expand_location(value, targets, short_paths = True)
Error in expand_location: Label "//test/qemu:host_tools" is found more than once in 'targets' list.
ERROR: /w/tools/BUILD.bazel:3325:13: in _host_sh_test rule //tools:weakens_main_test:
Traceback (most recent call last):
	File "/w/test/qemu/host_sh.bzl", line 55, column 34, in _host_sh_test_impl
		name: ctx.expand_location(value, targets, short_paths = True)
Error in expand_location: Label "//test/qemu:host_tools" is found more than once in 'targets' list.
ERROR: /w/tools/BUILD.bazel:3325:13: Analysis of target '//tools:weakens_main_test' (config: 06e15dc) failed
ERROR: /w/dcfs/BUILD.bazel:1535:21: Analysis of target '//dcfs:umount_helper_test' (config: 06e15dc) failed
WARNING: errors encountered while analyzing target '//test/qemu:enospc_backing_test', it will not be built.
Analysis failed
WARNING: errors encountered while analyzing target '//test/qemu:sibylfs_test', it will not be built.
Analysis failed
WARNING: errors encountered while analyzing target '//test/qemu:xfs_features_test', it will not be built.
WARNING: errors encountered while analyzing target '//test/qemu:power_test', it will not be built.
Analysis failed
WARNING: errors encountered while analyzing target '//test/qemu:names_test_xfs', it will not be built.
WARNING: errors encountered while analyzing target '//test/qemu:fault_ace_a_test', it will not be built.
INFO: Analysis succeeded for only 3341 of 3858 top-level targets
INFO: Analyzed 3858 targets (0 packages loaded, 4680 targets configured, 770 aspect applications).
INFO: Found 2047 targets and 1294 test targets...
ERROR: command succeeded, but not all targets were analyzed
INFO: Elapsed time: 6.661s, Critical Path: 0.00s
INFO: 0 processes.
ERROR: Build did NOT complete successfully
ERROR: Couldn't start the build. Unable to run tests
INFO: Streaming build results to: https://app.buildbuddy.io/invocation/46045760-3cd0-4e6c-8fcf-2aa650ae39b8)bazel";
constexpr std::string_view kRealClean =
    R"bazel(INFO: Invocation ID: 7267a91c-30a8-4968-acf8-b7b24843fb6c
INFO: Streaming build results to: https://app.buildbuddy.io/invocation/7267a91c-30a8-4968-acf8-b7b24843fb6c
INFO: Analyzed 3858 targets (0 packages loaded, 5202 targets configured, 793 aspect applications).
INFO: Found 2153 targets and 1705 test targets...
INFO: Elapsed time: 5.744s, Critical Path: 0.00s
INFO: 0 processes.
INFO: Build completed successfully, 0 total actions
ERROR: Couldn't start the build. Unable to run tests
INFO: Streaming build results to: https://app.buildbuddy.io/invocation/7267a91c-30a8-4968-acf8-b7b24843fb6c)bazel";

// The analysis of the tree under coverage (history_gate_main.cc,
// CoverageAnalysis): `bazel coverage --nobuild` of the tree on every range.
// The Bazel is the fake of history_gate_fixtures.cc, whose `coverage` with
// --nobuild logs to .analysis and is steered by FAKE_ANALYSIS_*.
class CoverageAnalysisTest : public HistoryGateTest {
 protected:
  static constexpr size_t kShortId = 12;

  void SetUp() override {
    HistoryGateTest::SetUp();
    Run("mkdir", {absl::StrCat(stub_, "/diff_coverage")});
    Run("ln", {"-s", ScriptPathFromEnv("FIXTURE"),
               absl::StrCat(stub_, "/diff_coverage/check")});
    Branch("analysis", base_);
  }

  // Commits a docs change, which no list of files would have named, and
  // forgets what the setup ran.
  void ChangeDocs() {
    Change("docs", [&] { Append("README.md", "more\n"); });
    Forget();
  }

  void Forget() {
    ForgetLogs();
    Remove({absl::StrCat(log_, ".diffcov"), absl::StrCat(log_, ".rdeps"),
            absl::StrCat(log_, ".coverage")});
  }

  // The 12 characters of a commit that the gate's lines name.
  std::string Short() { return Rev("HEAD").substr(0, kShortId); }

  // The failing analysis of the real tree, and a clean one (Bazel's exit 1).
  static Vars Broken() {
    return {{"FAKE_ANALYSIS_STATUS", "1"},
            {"FAKE_ANALYSIS_OUT", std::string(kRealBroken)}};
  }
  static Vars Clean() {
    return {{"FAKE_ANALYSIS_STATUS", "1"},
            {"FAKE_ANALYSIS_OUT", std::string(kRealClean)}};
  }

  // The refusal the failing analysis of kRealBroken gets: the first three
  // errors, each with its message.
  std::string BrokenRefusal() {
    constexpr std::string_view kCause =
        "Error in expand_location: Label \"//test/qemu:host_tools\" is found "
        "more than once in 'targets' list.";
    return absl::StrCat(
        "history gate: REFUSED: the analysis of the tree under coverage fails "
        "at ",
        Short(),
        " (https://app.buildbuddy.io/invocation/"
        "46045760-3cd0-4e6c-8fcf-2aa650ae39b8): "
        "/w/dcfs/BUILD.bazel:1535:21: in _host_sh_test rule "
        "//dcfs:umount_helper_test: ",
        kCause,
        " | /w/tools/BUILD.bazel:3325:13: in _host_sh_test rule "
        "//tools:weakens_main_test: ",
        kCause,
        " | /w/tools/BUILD.bazel:3325:13: Analysis of target "
        "'//tools:weakens_main_test' (config: 06e15dc) failed; fix: make "
        "`bazel coverage --config=presubmit --nobuild //...` analyse cleanly "
        "at TIP, which CI's coverage job needs too; see docs/coverage.md\n");
  }
};

// Every range is analysed, whatever it changes: no list of files is complete.
TEST_F(CoverageAnalysisTest, EveryRangeRunsTheAnalysisAndPasses) {
  ChangeDocs();
  Result run = Passes();
  // CI's coverage run over the tests AFTER runs, as one analysis: nothing is
  // built or run.
  EXPECT_EQ(Log(".analysis"),
            absl::StrCat(
                Rev("HEAD"),
                " --config=remote --keep_going --config=presubmit"
                " --combined_report=lcov --skip_incompatible_explicit_targets"
                " --nobuild --ui_event_filters=+info,+error,+warning"
                " -- //x:every_test //...\n"));
  EXPECT_THAT(run.out, HasSubstr("history gate: time: coverage analysis "));
  EXPECT_EQ(Log(".coverage"), "") << "a coverage run of tests was made";
  EXPECT_THAT(Log(), Not(Eq(""))) << "AFTER did not run";
}

// Bazel exits 1 after an analysis that succeeded, since --nobuild leaves
// nothing to run: the end of the real output of 2026-12-19 passes, unless a
// line of its output names a failure.
TEST_F(CoverageAnalysisTest, AnAnalysisThatSucceededExitsOneWithNothingToRun) {
  ChangeDocs();
  Result run = Passes(Clean());
  EXPECT_THAT(run.out, HasSubstr("history gate: time: coverage analysis "));
  EXPECT_THAT(Log(), Not(Eq(""))) << "AFTER did not run";
  Forget();
  Refuses("the analysis of the tree under coverage fails at",
          {{"FAKE_ANALYSIS_STATUS", "1"},
           {"FAKE_ANALYSIS_OUT",
            "INFO: Build completed successfully, 0 total actions\n"
            "ERROR: /w/BUILD:1:1: a macro failed\n"
            "ERROR: Couldn't start the build. Unable to run tests"}});
}

TEST_F(CoverageAnalysisTest,
       AFailingAnalysisRefusesTheRangeWithTheLiteralText) {
  ChangeDocs();
  Result run = Refuses(BrokenRefusal(), Broken());
  // The lines Bazel showed are the gate's to show, the rest of it is not.
  EXPECT_THAT(run.out, HasSubstr("ERROR: Build did NOT complete"));
}

// A tree that cannot be analysed is refused whatever the range changes, and the
// tests beside the analysis run to their end.
TEST_F(CoverageAnalysisTest, ARangeWithNoFileToMeasureHasItBesideTheTests) {
  ChangeDocs();
  Refuses(BrokenRefusal(), Broken());
  EXPECT_THAT(AfterLog(), HasSubstr("//x:every_test"));
}

// With no link in the output the refusal names none, and an error that is
// the last line of the output has no message.
TEST_F(CoverageAnalysisTest, ARefusalWithoutALinkNamesNone) {
  ChangeDocs();
  Refuses(absl::StrCat("history gate: REFUSED: the analysis of the tree under "
                       "coverage fails at ",
                       Short(),
                       ": /w/tools/BUILD.bazel:1:1: in cc_test rule //x:t:; "
                       "fix: make `bazel coverage --config=presubmit "
                       "--nobuild //...` analyse cleanly at TIP, which CI's "
                       "coverage job needs too; see docs/coverage.md\n"),
          {{"FAKE_ANALYSIS_STATUS", "1"},
           {"FAKE_ANALYSIS_OUT",
            "ERROR: /w/tools/BUILD.bazel:1:1: in cc_test rule //x:t:"}});
}

// The analysis comes before the coverage run of the changed C++ files, which
// would only fail on the same error with a longer message.
TEST_F(CoverageAnalysisTest, AFailingAnalysisEndsTheGateBeforeDiffCoverage) {
  Change("a widget",
         [&] { Put("tools/widget.cc", "int Widget() { return 1; }\n"); });
  Forget();
  Vars widget = {{"FAKE_RDEPS", "//tools:widget.cc=//tools:widget_test"}};
  Vars broken = Broken();
  broken.insert(broken.end(), widget.begin(), widget.end());
  Refuses("the analysis of the tree under coverage fails at", broken);
  EXPECT_EQ(Count(Log(".analysis"), "\n"), 1u);
  EXPECT_EQ(Log(".coverage"), "") << "a coverage run followed the analysis";
  EXPECT_EQ(Log(".rdeps"), "") << "diff coverage began";
  // And a passing analysis is followed by it.
  Forget();
  Passes(widget);
  EXPECT_THAT(Log(".analysis"), HasSubstr("--nobuild"));
  EXPECT_THAT(Log(".coverage"), HasSubstr("-- //tools:widget_test\n"));
}

// The range checks come first: a range one of them refuses never reaches the
// analysis.
TEST_F(CoverageAnalysisTest, ARangeTheWeakensCheckRefusesNeverReachesIt) {
  Change("weaken a test",
         [&] { Replace("lib_test.py", "value(), 1)", "value(), 2)"); });
  Forget();
  Refuses("weakens_tool refused", Broken());
  EXPECT_EQ(Log(".analysis"), "") << "the analysis ran after a refusal";
  EXPECT_EQ(Log(), "");
}

// Bazel's own words for a run that gave no verdict: exit 2 (a command line it
// cannot read), and exit 34 (a remote failure, whose kind the line names).
TEST_F(CoverageAnalysisTest, ARunThatGivesNoVerdictIsNoVerdict) {
  ChangeDocs();
  Result run = Expect(2,
                      absl::StrCat("history gate: the coverage analysis gave "
                                   "no verdict at ",
                                   Short(), " (bazel exit 2)"),
                      {base_, "HEAD"}, {{"FAKE_ANALYSIS_STATUS", "2"}});
  EXPECT_THAT(run.out, Not(HasSubstr("REFUSED")));
  Expect(2,
         absl::StrCat("the coverage analysis gave no verdict at ", Short(),
                      " (bazel exit 34: the remote service refused 1 action "
                      "as UNAUTHENTICATED, e.g. //x:t; nothing to rerun until "
                      "it accepts again)"),
         {base_, "HEAD"},
         {{"FAKE_ANALYSIS_STATUS", "34"},
          {"FAKE_ANALYSIS_OUT",
           "ERROR: /w/x/BUILD:1:8: Testing //x:t failed: Remote Execution "
           "Failure:\nUNAUTHENTICATED: x-buildbuddy-api-key: SECRETKEY"}});
}

// A wrapper that exits 1 for its own reasons names no error of Bazel's: that
// is no analysis failure of the tree.
TEST_F(CoverageAnalysisTest, AnExitOneWithNoErrorOfBazelsIsNoVerdict) {
  ChangeDocs();
  Expect(2,
         absl::StrCat("the coverage analysis gave no verdict at ", Short(),
                      " (bazel exit 1)"),
         {base_, "HEAD"},
         {{"FAKE_ANALYSIS_STATUS", "1"},
          {"FAKE_ANALYSIS_OUT", "the wrapper refuses"}});
}

TEST_F(CoverageAnalysisTest, AMachineWithNoKeyNamesTheRemedy) {
  ChangeDocs();
  Expect(2, "no BuildBuddy key: run with --local", {base_, "HEAD"},
         {{"FAKE_ANALYSIS_STATUS", "1"},
          {"FAKE_ANALYSIS_OUT", "ERROR: PERMISSION_DENIED: Missing API key"}});
}

// --local runs Bazel here; a CI mode (a push, a pull request) runs the
// analysis, and neither diff coverage nor AFTER.
TEST_F(CoverageAnalysisTest, LocalAndCiModesRunTheAnalysisToo) {
  ChangeDocs();
  Succeeds({"--local", base_, "HEAD"});
  EXPECT_THAT(Log(".analysis"), HasSubstr("--nobuild"));
  EXPECT_THAT(Log(".analysis"), Not(HasSubstr("--config=remote")));
  // The wrapper gives coverage a base of its own.
  EXPECT_THAT(Log(".argv"), Not(HasSubstr("--output_base=")));
  ExpectEveryBazelLocal();
  Git({"update-ref", "refs/remotes/origin/main", base_});
  for (std::string_view mode : {"--pushed", "--pull-request"}) {
    Forget();
    Result run = Succeeds({std::string(mode), base_, "HEAD"});
    EXPECT_THAT(run.out, HasSubstr("history gate: time: coverage analysis "))
        << mode;
    EXPECT_THAT(Log(".analysis"), HasSubstr("--nobuild")) << mode;
    // A CI runner's toolchain is restored into its default base: another
    // would unpack it, and every repository, a second time.
    EXPECT_THAT(Log(".argv"),
                HasSubstr("--output_base=/the/default/base coverage "))
        << mode;
  }
}

TEST_F(CoverageAnalysisTest, ADefaultBaseBazelCannotNameIsNoVerdict) {
  ChangeDocs();
  Expect(2, "the coverage analysis gave no verdict (INTERNAL: bazel exit 1",
         {"--pushed", base_, "HEAD"}, {{"FAKE_INFO_STATUS", "1"}});
  EXPECT_EQ(Log(".analysis"), "");
}

TEST_F(CoverageAnalysisTest, ASigtermWhileTheDefaultBaseIsAskedEndsTheGate) {
  ChangeDocs();
  ExpectSignalEnds("TERM", kSigtermExit, {"--pushed", base_, "HEAD"},
                   {{"FAKE_INFO_HANG", "1"}});
}

TEST_F(CoverageAnalysisTest, ALeftoverOfARangeCheckIsRefusedBeforeTheRun) {
  ChangeDocs();
  std::string leaving = ToolsThatLeaveAFile();
  Result refused =
      Expect(2,
             " (?? leftover); fix: a tool of the gate wrote that into the "
             "checkout; delete it, and fix the tool on main that writes "
             "there",
             {base_, "HEAD"}, {{"FIXTURE_DIR", leaving}});
  EXPECT_THAT(refused.out, HasSubstr(" is not clean at "));
  EXPECT_EQ(Log(".analysis"), "");
}

TEST_F(CoverageAnalysisTest, ASigtermEndsTheAnalysisAndPutsTheCheckoutBack) {
  ChangeDocs();
  std::string branch = Head();
  std::string fifo = absl::StrCat(root_, "/analysis_fifo");
  Run("mkfifo", {fifo});
  Result run =
      Exec(ScriptPathFromEnv("FIXTURE"), {"term", gate_, base_, "HEAD"},
           {{"FAKE_ANALYSIS_HANG", "1"}, {"FIXTURE_FIFO", fifo}});
  EXPECT_EQ(run.code, 0) << run.out;
  EXPECT_THAT(run.out, HasSubstr("gate_exit=143 tool_alive=0"));
  EXPECT_EQ(Head(), branch) << "a SIGTERM left the checkout off its branch";
}

// A range that changes an option of the coverage build (.bazelrc) runs CI's
// coverage set: the tests beside it are the plain build's, and diff coverage
// runs those of the changed lines alone (F4090).
class CoverageOptionsTest : public CoverageAnalysisTest {
 protected:
  void SetUp() override {
    CoverageAnalysisTest::SetUp();
    Change("options", [&] {
      Put(".bazelrc",
          "build --copt=-O2\ncoverage --config=cov\nbuild:cov --copt=-g\n");
    });
    base_ = Rev("HEAD");
  }

  // Commits `line` at the end of .bazelrc.
  void AddOption(std::string_view line) {
    Change("an option", [&] { Append(".bazelrc", absl::StrCat(line, "\n")); });
    Forget();
  }
};

TEST_F(CoverageOptionsTest, AChangedOneRunsTheSetOfCi) {
  AddOption("build:cov --copt=-O1");
  Result run = Passes();
  EXPECT_EQ(Log(".coverage"),
            absl::StrCat(
                Rev("HEAD"),
                " --config=remote --keep_going --config=presubmit"
                " --combined_report=lcov --skip_incompatible_explicit_targets"
                " --build_tests_only --test_summary=short"
                " --test_output=errors"
                " --ui_event_filters=+info,+error,+warning -- //...\n"));
  EXPECT_THAT(run.out, HasSubstr("history gate: time: coverage set "));
  EXPECT_THAT(AfterLog(), HasSubstr("//x:every_test"));
}

TEST_F(CoverageOptionsTest, ARangeThatChangesNoneDoesNotRunIt) {
  AddOption("# a comment\nbuild:other --copt=-g");
  Result run = Passes();
  EXPECT_EQ(Log(".coverage"), "");
  EXPECT_THAT(run.out, Not(HasSubstr("coverage set")));
}

// The first .bazelrc of a tree is a change of every option, and so is the
// removal of the last.
TEST_F(CoverageOptionsTest, AFileThatComesOrGoesIsAChange) {
  Change("no options", [&] { Remove({Path(".bazelrc")}); });
  Forget();
  Passes();
  EXPECT_THAT(Log(".coverage"), HasSubstr(" -- //...\n"));
  base_ = Rev("HEAD");
  AddOption("coverage --copt=-g");
  Passes();
  EXPECT_THAT(Log(".coverage"), HasSubstr(" -- //...\n"));
}

TEST_F(CoverageOptionsTest, ATestThatFailsThereRefusesTheRange) {
  AddOption("build:cov --copt=-O1");
  Refuses(absl::StrCat(
              "history gate: REFUSED: the range changes the options of the "
              "coverage build (.bazelrc), and CI's coverage set fails at ",
              Short(),
              ": //x:guest_test (https://x.example/invocation/9); fix: run "
              "`bazel coverage --config=presubmit --build_tests_only "
              "//x:guest_test` and fix the change; if it fails under coverage "
              "on main too, that is a red test on main, and is fixed first "
              "(AGENTS.md)\n"),
          {{"FAKE_COVERAGE_STATUS", "3"},
           {"FAKE_COVERAGE_OUT",
            "//x:guest_test   FAILED in 0.1s\nINFO: Streaming build results "
            "to: https://x.example/invocation/9"}});
}

TEST_F(CoverageOptionsTest, ASigtermEndsTheSetAndPutsTheCheckoutBack) {
  AddOption("build:cov --copt=-O1");
  std::string branch = Head();
  std::string fifo = absl::StrCat(root_, "/coverage_fifo");
  Run("mkfifo", {fifo});
  Result run =
      Exec(ScriptPathFromEnv("FIXTURE"), {"term", gate_, base_, "HEAD"},
           {{"FAKE_COVERAGE_HANG", "1"}, {"FIXTURE_FIFO", fifo}});
  EXPECT_EQ(run.code, 0) << run.out;
  EXPECT_THAT(run.out, HasSubstr("gate_exit=143 tool_alive=0"));
  EXPECT_THAT(Log(".coverage"), HasSubstr(" -- //...\n"));
  EXPECT_THAT(run.out, Not(HasSubstr("time: coverage set ")));
  EXPECT_EQ(Head(), branch) << "a SIGTERM left the checkout off its branch";
}

// Options a target does not build with are the range's defect too; the tests
// that failed beside it are named with it. Of Bazel's output only the lines
// that say so are shown.
TEST_F(CoverageOptionsTest, ATargetThatDoesNotBuildThereRefusesTheRange) {
  AddOption("build:cov --copt=-O1");
  Result run =
      Refuses(": //x:lib, //x:guest_test; fix: run ",
              {{"FAKE_COVERAGE_STATUS", "1"},
               {"FAKE_COVERAGE_OUT",
                "ERROR: /w/x/BUILD:1:1: Compiling a.cc failed: (Exit 1): clang "
                "failed (from cc_library rule target //x:lib)\n"
                "a.cc:3:1: note: noise of the compiler\n"
                "//x:guest_test   FAILED in 0.1s\n"
                "ERROR: Build did NOT complete successfully"}});
  EXPECT_THAT(run.out, HasSubstr("\nERROR: Build did NOT complete"));
  EXPECT_THAT(run.out, Not(HasSubstr("noise of the compiler")));
}

TEST_F(CoverageOptionsTest, ARunThatGivesNoVerdictIsNoVerdict) {
  AddOption("build:cov --copt=-O1");
  for (std::string_view code : {"1", "2", "4", "34"}) {
    Result run = Expect(
        2, absl::StrCat("the coverage run gave no verdict (bazel exit ", code),
        {base_, "HEAD"}, {{"FAKE_COVERAGE_STATUS", std::string(code)}});
    EXPECT_THAT(run.out, Not(HasSubstr("REFUSED"))) << code;
  }
  Expect(2, "no BuildBuddy key: run with --local", {base_, "HEAD"},
         {{"FAKE_COVERAGE_STATUS", "1"},
          {"FAKE_COVERAGE_OUT", "ERROR: PERMISSION_DENIED: Missing API key"}});
}

// A set that failed is the verdict: diff coverage would run its tests again.
TEST_F(CoverageOptionsTest, DiffCoverageFollowsASetThatPassed) {
  Change("a widget",
         [&] { Put("tools/widget.cc", "int Widget() { return 1; }\n"); });
  AddOption("build:cov --copt=-O1");
  Vars widget = {{"FAKE_RDEPS", "//tools:widget.cc=//tools:widget_test"}};
  Passes(widget);
  EXPECT_THAT(Log(".coverage"), HasSubstr("-- //...\n"));
  EXPECT_THAT(Log(".coverage"), HasSubstr("-- //tools:widget_test\n"));
  Forget();
  widget.emplace_back("FAKE_COVERAGE_STATUS", "3");
  widget.emplace_back("FAKE_COVERAGE_OUT", "//x:guest_test   FAILED in 0.1s");
  Refuses("CI's coverage set fails at", widget);
  EXPECT_THAT(Log(".coverage"), Not(HasSubstr("//tools:widget_test")));
}

// A .bazelrc that git cannot read, on either side, would read as one with no
// options, and an unchanged one: that is no verdict.
TEST_F(CoverageOptionsTest, AGitThatCannotReadTheOptionsIsNoVerdict) {
  AddOption("build:cov --copt=-O1");
  std::string tip = Rev("HEAD");
  for (const std::string &rev : {base_, tip}) {
    for (const std::string &condition :
         {absl::StrCat("'ls-tree' in sys.argv and '", rev,
                       "' in sys.argv and '.bazelrc' in sys.argv"),
          absl::StrCat("'", rev, ":.bazelrc' in sys.argv")}) {
      Expect(2,
             absl::StrCat("history gate: git cannot read .bazelrc at ",
                          rev.substr(0, kShortId),
                          " (exit 128); fix: run the gate again"),
             {base_, "HEAD"}, GitFailingWhen(condition));
    }
  }
  EXPECT_EQ(Log(".coverage"), "");
}

TEST_F(CoverageOptionsTest, CiModesLeaveItToTheCoverageJob) {
  AddOption("build:cov --copt=-O1");
  Git({"update-ref", "refs/remotes/origin/main", base_});
  Succeeds({"--pushed", base_, "HEAD"});
  EXPECT_EQ(Log(".coverage"), "");
}

// `--before-tests` names the refusal before a landing does.
TEST_F(CoverageOptionsTest, BeforeTestsRunsItToo) {
  AddOption("build:cov --copt=-O1");
  Succeeds({"--before-tests", base_, "HEAD"});
  EXPECT_THAT(Log(".coverage"), HasSubstr(" -- //...\n"));
}

// A git that cannot list the files of the range is no verdict: the range
// would read as changing no C++ file, and pass without diff coverage.
TEST_F(CoverageAnalysisTest, AGitThatCannotListTheChangedFilesIsNoVerdict) {
  Change("a widget",
         [&] { Put("tools/widget.cc", "int Widget() { return 1; }\n"); });
  Forget();
  absl::StatusOr<std::string> git = ResolveProgram("git", ScriptEnv("PATH"));
  absl::StatusOr<std::string> python =
      ResolveProgram("python3", ScriptEnv("PATH"));
  ASSERT_THAT(git, IsOk());
  ASSERT_THAT(python, IsOk());
  std::string directory = absl::StrCat(root_, "/failing_git");
  Run("mkdir", {directory});
  ASSERT_THAT(ScriptWriteFile(absl::StrCat(directory, "/git"),
                              absl::StrCat("#!", *python, R"py(
import os, sys
if "--diff-filter=AM" in sys.argv:
    sys.exit(128)
os.execv(")py",
                                           *git, R"py(", [")py", *git,
                                           R"py("] + sys.argv[1:])
)py")),
              IsOk());
  Run("chmod", {"+x", absl::StrCat(directory, "/git")});
  Result run =
      Expect(2,
             absl::StrCat("history gate: `git diff --name-only ",
                          base_.substr(0, kShortId), " ", Short(),
                          "` failed (exit 128); fix: run the gate again"),
             {base_, "HEAD"},
             {{"PATH", absl::StrCat(directory, ":", ScriptEnv("PATH"))},
              {"FAKE_RDEPS", "//tools:widget.cc=//tools:widget_test"}});
  EXPECT_EQ(Log(".coverage"), "") << "diff coverage ran with no file list";
}

TEST_F(HistoryGateTest, EveryRefusalThatNeedsNoTestRunIsPrintedTogether) {
  Branch("three_problems", base_);
  Git({"commit", "-q", "--allow-empty", "-m", "no co-author"});
  Change("lower the baseline",
         [&] { Replace("dcfs/coverage_baseline.txt", "90.00", "89.00"); });
  Change("weaken a test",
         [&] { Replace("lib_test.py", "value(), 1)", "value(), 2)"); });
  ForgetLogs();
  Result run = Gate({base_, "HEAD"});
  EXPECT_NE(run.code, 0) << "a range with three problems passed: " << run.out;
  for (std::string_view want :
       {"missing Co-Authored-By trailer", "gated_files_tool refused",
        "weakens_tool refused"}) {
    EXPECT_THAT(run.out, HasSubstr(want)) << "in the refusals";
  }
  EXPECT_EQ(Log(), "") << "AFTER ran after the cheap checks refused";
}

// A refusal collected before a step that gives no verdict is not lost: the
// gate exits 2 and says what it had found.
TEST_F(HistoryGateTest, ANoVerdictKeepsTheRefusalsFoundBeforeIt) {
  Branch("crash_after_refusal", base_);
  Git({"commit", "-q", "--allow-empty", "-m", "no co-author"});
  Change("docs", [&] { Append("README.md", "more\n"); });
  Result run = Expect(2, "weakens_tool gave no verdict", {base_, "HEAD"},
                      {{"FIXTURE_CRASH", "weakens_tool"}});
  EXPECT_THAT(run.out, HasSubstr("also refused: "));
  EXPECT_THAT(run.out, HasSubstr("has a commit that fails"))
      << "a no verdict lost the refusals found before it";
  EXPECT_THAT(run.out,
              HasSubstr("; fix: fix the subject, body or trailers that "
                        "commit_subjects names above (docs/rules/style/"
                        "commit-subject.md, commit-body.md)"));
}

// A SIGTERM ends the tool the gate started, by its pid, before the checkout is
// put back: the lane is on its branch after the gate ends, and nothing it
// started keeps running to move it again.
TEST_F(HistoryGateTest, ASigtermEndsTheToolAndPutsTheCheckoutBack) {
  Branch("split_after", base_);
  Change("docs", [&] { Append("README.md", "more\n"); });
  std::string branch = Head();
  std::string fifo = absl::StrCat(root_, "/stub_fifo");
  Run("mkfifo", {fifo});
  Result run =
      Exec(ScriptPathFromEnv("FIXTURE"), {"term", gate_, base_, "HEAD"},
           {{"FIXTURE_HANG", "weakens_tool"}, {"FIXTURE_FIFO", fifo}});
  EXPECT_EQ(run.code, 0) << run.out;
  EXPECT_THAT(run.out, HasSubstr("gate_exit=143 tool_alive=0"))
      << "the tool the gate started outlived its SIGTERM, or the gate did not "
         "end with 143";
  EXPECT_EQ(Head(), branch) << "a SIGTERM left the checkout off its branch";
}

// The checkout is off its branch at BASE while the gate builds a tool there
// (the gate of BASE, the tools of the range checks, the diff-coverage check),
// and at TIP while it queries and runs the tests. A signal at each of those
// puts the branch back and ends the gate with 128 plus the signal, with each
// of SIGTERM, SIGINT and SIGHUP at some site.
TEST_F(BuiltCheckTest, ASigintWhileTheGateOfBaseIsBuiltPutsTheBranchBack) {
  ExpectSignalEnds("INT", kSigintExit, {fakebase_, "HEAD"},
                   Judged({{"FAKE_BUILD_HANG", "history_gate"}}));
}

TEST_F(BuiltCheckTest, ASighupWhileAToolIsBuiltAtBasePutsTheBranchBack) {
  ExpectSignalEnds("HUP", kSighupExit, {fakebase_, "HEAD"},
                   Judged({{"FAKE_BUILD_HANG", "weakens_tool"}}));
}

TEST_F(BuiltCheckTest, ASighupWhileTheCheckIsBuiltAtBasePutsTheBranchBack) {
  ExpectSignalEnds("HUP", kSighupExit, {fakebase_, "HEAD"},
                   Judged({{"FAKE_BUILD_HANG", "diff_coverage/check"}}));
}

TEST_F(DiffCoverageTest, ASigintWhileTheTestsAreQueriedPutsTheBranchBack) {
  ChangeWidget();
  ExpectSignalEnds(
      "INT", kSigintExit, {base_, "HEAD"},
      Dependents("//tools:widget_test", {{"FAKE_QUERY_HANG", "1"}}));
}

TEST_F(DiffCoverageTest, ASigintWhileTheFilesOfTheTestsAreQueriedEndsTheGate) {
  ChangeWidget();
  ExpectSignalEnds(
      "INT", kSigintExit, {base_, "HEAD"},
      Dependents("//tools:widget_test", {{"FAKE_BACK_HANG", "1"}}));
}

TEST_F(HistoryGateTest, ASigtermWhileTheTestsRunPutsTheBranchBack) {
  Branch("signal_tests", base_);
  Change("docs", [&] { Append("README.md", "more\n"); });
  ExpectSignalEnds("TERM", kSigtermExit, {base_, "HEAD"},
                   {{"FAKE_TEST_HANG", "1"}});
}

// The untagged targets that depend on the static analyzer's library
// (history_gate_main.cc, AnalyzerDependents; the search is
// tools/analyzer_dependents.h's, CI's test driver's too). The fake Bazel
// answers them from FAKE_ANALYZER, round by round.
class AnalyzerDependentsTest : public HistoryGateTest {
 protected:
  static constexpr size_t kShortId = 12;

  void SetUp() override {
    HistoryGateTest::SetUp();
    Run("mkdir", {absl::StrCat(stub_, "/diff_coverage")});
    Run("ln", {"-s", ScriptPathFromEnv("FIXTURE"),
               absl::StrCat(stub_, "/diff_coverage/check")});
    Branch("analyzer", base_);
    Change("docs", [&] { Append("README.md", "more\n"); });
    ForgetLogs();
  }

  std::string Short() { return Rev("HEAD").substr(0, kShortId); }
};

TEST_F(AnalyzerDependentsTest, AnUntaggedDependentRefusesTheRangeBeforeAnyRun) {
  Result run = Refuses(
      absl::StrCat("history gate: REFUSED: untagged targets depend on a "
                   "llvm_static_analyzer target "
                   "(//third_party/llvm:static_analyzer): //x:lib //x:lib_test "
                   "at ",
                   Short(),
                   "; fix: tag them llvm_static_analyzer "
                   "(tools/ci_test_driver.cc kStaticAnalyzerTag), or drop "
                   "their dependency on //third_party/llvm:static_analyzer\n"),
      {{"FAKE_ANALYZER",
        "cc_library rule //x:lib|generated file //x:lib.txt;"
        "cc_test rule //x:lib_test"}});
  // Three rounds: the chain is followed to its end, and each layer is named.
  EXPECT_EQ(Count(Log(".analyzer"), "\n"), 3u);
  // Group 2 goes on after a refusal: the tree checks run.
  EXPECT_THAT(Log(), HasSubstr("//tools:repo_shape_test"));
  EXPECT_EQ(AfterLog(), "") << "AFTER ran after the refusal";
  EXPECT_THAT(run.out, HasSubstr("history gate: time: analyzer dependents "));
}

// A refusal of group 2 is said whole, text and fix, the moment it is known, and
// the group goes on; at its end the gate says all of them again.
TEST_F(AnalyzerDependentsTest, ARefusalOfGroupTwoIsSaidAtOnceAndAgainAtTheEnd) {
  Result run = Refuses(
      "history gate: REFUSED so far: untagged targets depend on a "
      "llvm_static_analyzer target",
      {{"FAKE_ANALYZER", "cc_library rule //x:lib;cc_test rule //x:lib_test"}});
  constexpr std::string_view kFix = "; fix: tag them llvm_static_analyzer";
  EXPECT_EQ(Count(run.out, kFix), 2u) << run.out;
  EXPECT_THAT(run.out, HasSubstr("history gate: REFUSED: untagged targets "
                                 "depend on a llvm_static_analyzer target"));
  // At once: before the stages that follow it.
  EXPECT_LT(run.out.find("REFUSED so far: untagged"),
            run.out.find("time: tree checks "));
}

// A tree check that fails is a refusal like the others, said at once and again
// at the end, which it is of a landing; --before-tests goes on to the analysis.
TEST_F(AnalyzerDependentsTest, AFailingTreeCheckIsRefusedAtOnce) {
  constexpr std::string_view kSoFar =
      "history gate: REFUSED so far: AFTER: //tools:repo_shape_test fails at";
  Vars red = {{"TREE_FAIL", "//tools:repo_shape_test"}, {"TREE_STATUS", "3"}};
  Refuses(kSoFar, red);
  EXPECT_EQ(Log(".analysis"), "") << "a refused landing went on";
  Result run = Expect(1, kSoFar, {"--before-tests", base_, "HEAD"}, red);
  EXPECT_THAT(Log(".analysis"), HasSubstr("--nobuild"))
      << "the analysis did not run after a failing tree check";
  EXPECT_LT(run.out.find("REFUSED so far: AFTER"),
            run.out.find("time: coverage analysis "));
  EXPECT_EQ(AfterLog(), "") << "AFTER ran after a refusal of group 2";
}

TEST_F(AnalyzerDependentsTest, NoDependentPassesAndTheAnalysisFollows) {
  Result run = Passes();
  EXPECT_EQ(Count(Log(".analyzer"), "\n"), 1u);
  EXPECT_THAT(Log(".analysis"), HasSubstr("--nobuild"));
  EXPECT_THAT(run.out, HasSubstr("history gate: time: analyzer dependents "));
}

// A generated file is followed and not named: the rule that makes it is
// tagged or named itself.
TEST_F(AnalyzerDependentsTest, AGeneratedFileAloneIsNoRefusal) {
  Passes({{"FAKE_ANALYZER", "generated file //x:lib.txt"}});
  EXPECT_EQ(Count(Log(".analyzer"), "\n"), 2u);
}

// A failed query is no answer, not an empty one: no verdict (exit 2), also
// for a round that follows one that found a target.
TEST_F(AnalyzerDependentsTest, AQueryThatFailsIsNoVerdict) {
  Result run = Expect(2,
                      "the untagged targets that depend on the static "
                      "analyzer cannot be listed at ",
                      {base_, "HEAD"}, {{"FAKE_ANALYZER_STATUS", "7"}});
  EXPECT_THAT(run.out, HasSubstr("bazel exit 7"));
  EXPECT_EQ(Log(".analysis"), "") << "the analysis ran with no verdict";
  ForgetLogs();
  Expect(2, "cannot be listed at ", {base_, "HEAD"},
         {{"FAKE_ANALYZER", "cc_library rule //x:lib"},
          {"FAKE_ANALYZER_STATUS", "7"},
          {"FAKE_ANALYZER_FAILS", "2"}});
}

// A signal while the query runs ends the gate with it, not as no verdict.
TEST_F(AnalyzerDependentsTest, ASighupWhileTheQueryRunsPutsTheBranchBack) {
  ExpectSignalEnds("HUP", kSighupExit, {base_, "HEAD"},
                   {{"FAKE_ANALYZER_HANG", "1"}});
}

// CI's modes ask too: the driver's jobs refuse it there as well.
TEST_F(AnalyzerDependentsTest, CiModesAskToo) {
  Git({"update-ref", "refs/remotes/origin/main", base_});
  Result run = Gate({"--pushed", base_, "HEAD"},
                    {{"FAKE_ANALYZER", "cc_library rule //x:lib"}});
  EXPECT_EQ(run.code, 1) << run.out;
  EXPECT_THAT(run.out, HasSubstr("untagged targets depend on a "));
}

// The tests the gate runs, before and after the range (history_gate_main.cc,
// RunSetStage): the tests Bazel lists for `test --nobuild` over AFTER's own
// patterns and flags at BASE and at TIP, read from its build events. The fake
// Bazel writes them from the checkout's run_set.txt (a label a line, `!` for
// one it skips as incompatible), two tests when there is none.
class RunSetTest : public HistoryGateTest {
 protected:
  void SetUp() override {
    HistoryGateTest::SetUp();
    Branch("run_set", base_);
  }

  // The refusal of a range that stops what `lost` says (FormatLostTests).
  std::string Refusal(std::string_view lost) {
    return absl::StrCat(
        "history gate: REFUSED: ", base_, "..", Rev("HEAD"), ": ", lost,
        "; fix: keep it running, or a `Weakens:` entry in the final paragraph "
        "of a commit of the range waives it, naming its label and giving ONE "
        "reason: ");
  }

  // The listings of a range in two parts: the remote and the local one, at
  // BASE and at TIP.
  static constexpr size_t kListings = 4;

  // //a:u stops running.
  static constexpr std::string_view kLostU =
      "1 test the gate runs at BASE no longer runs at TIP:\n  //a:u";

  // The first digits of a commit, as the gate's lines name it.
  static std::string ShortId(std::string_view id) {
    return std::string(id.substr(0, kShortIdLength));
  }

  // The lines of the Bazel invocations of AFTER's tests of the tree (not the
  // tree checks nor the build without a test), as the fake logged them: its
  // remote run (`//...` last) or its local part (the no-remote-exec tests), as
  // the listing of them
  // (`--nobuild`) or the run.
  std::vector<std::string> Runs(bool listing, bool local_part = false) {
    std::vector<std::string> lines;
    for (std::string_view line :
         absl::StrSplit(Log(".argv"), '\n', absl::SkipEmpty())) {
      bool remote = absl::EndsWith(line, " //...");
      bool local = absl::StrContains(line, "--test_tag_filters=no-remote-exec");
      if (absl::StartsWith(line, "test ") &&
          !absl::StrContains(line, "dcfs-no-test-has-this-tag") &&
          absl::StrContains(line, "--nobuild") == listing &&
          (local_part ? local : remote)) {
        lines.emplace_back(line);
      }
    }
    return lines;
  }

  // `line` without the flags the listing adds, and the profile that only a run
  // of AFTER has (the rest is the same, so the listing sees AFTER's tree).
  static std::string WithoutListingFlags(std::string_view line) {
    std::vector<std::string> kept;
    for (std::string_view word : absl::StrSplit(line, ' ')) {
      if (word == "--nobuild" ||
          absl::StartsWith(word, "--build_event_json_file=") ||
          absl::StartsWith(word, "--profile=")) {
        continue;
      }
      kept.emplace_back(word);
    }
    return absl::StrJoin(kept, " ");
  }

  // A PATH whose git fails, for the gate and not for its tools, a `git log -1
  // FORMAT COMMIT` whose format holds `needle`, and does everything else.
  Vars FailingGitLog(std::string_view needle) {
    std::string directory = absl::StrCat(root_, "/failing_git");
    Run("mkdir", {"-p", directory});
    for (std::string_view program : {"rm", "cp", "ps", "sh", "bash", "env",
                                     "mkdir", "cat", "dirname", "python3"}) {
      absl::StatusOr<std::string> found =
          ResolveProgram(program, ScriptEnv("PATH"));
      EXPECT_THAT(found, IsOk()) << program;
      if (found.ok()) {
        Run("ln", {"-sf", *found, absl::StrCat(directory, "/", program)});
      }
    }
    absl::StatusOr<std::string> python =
        ResolveProgram("python3", ScriptEnv("PATH"));
    absl::StatusOr<std::string> git = ResolveProgram("git", ScriptEnv("PATH"));
    EXPECT_THAT(python, IsOk());
    EXPECT_THAT(git, IsOk());
    EXPECT_THAT(
        ScriptWriteFile(absl::StrCat(directory, "/git"),
                        absl::StrCat("#!", python.value_or(""), R"py(
import os, sys
# Only the gate's own reading fails, not the tools': they run under their
# own names.
parent = open("/proc/%d/comm" % os.getppid()).read().strip()
if sys.argv[1:3] == ["log", "-1"] and parent == "history_gate" and \
        ")py",
                                     needle, R"py(" in sys.argv[3]:
    sys.exit(1)
os.execv(")py",
                                     git.value_or(""), R"py(", [")py",
                                     git.value_or(""), R"py("] + sys.argv[1:])
)py")),
        IsOk());
    Run("chmod", {"+x", absl::StrCat(directory, "/git")});
    return {{"PATH", directory}};
  }
};

TEST_F(RunSetTest, ATestThatStoppedRunningIsRefusedWithTheText) {
  Put("run_set.txt", "//a:t\n");
  Commit("drop u", kNoCoAuthor);
  ForgetLogs();
  Result run = Refuses(Refusal(kLostU));
  EXPECT_THAT(run.out, HasSubstr("history gate: time: run set "));
  // BASE's listing at BASE and TIP's at TIP, each in two parts (the remote
  // part, and the local one).
  std::vector<std::string> listed =
      absl::StrSplit(Log(".runset"), '\n', absl::SkipEmpty());
  ASSERT_EQ(listed.size(), kListings) << Log(".runset");
  std::string tip = Rev("HEAD");
  for (size_t n = 0; n < listed.size(); ++n) {
    EXPECT_TRUE(absl::StartsWith(listed[n], n < kListings / 2 ? base_ : tip))
        << listed[n];
  }
}

TEST_F(RunSetTest, ARenameIsALossToo) {
  Put("run_set.txt", "//a:t\n//a:u_uml\n");
  Commit("rename u", kNoCoAuthor);
  Refuses(Refusal(kLostU));
}

TEST_F(RunSetTest, EveryLostTestIsNamedOnALineOfItsOwn) {
  Put("run_set.txt",
      "//a:t\n//a:x0\n//a:x1\n//a:x2\n//a:x3\n//a:x4\n//a:x5\n//a:x6\n"
      "//a:x7\n//a:x8\n//a:x9\n//a:x10\n//a:x11\n");
  Commit("many tests", kNoCoAuthor);
  std::string base = Rev("HEAD");
  Put("run_set.txt", "//a:t\n");
  Commit("delete them", kNoCoAuthor);
  Result run = Gate({base, "HEAD"});
  EXPECT_EQ(run.code, 1) << run.out;
  EXPECT_THAT(run.out,
              HasSubstr("12 tests the gate runs at BASE no longer run at TIP:\n"
                        "  //a:x0\n  //a:x1\n  //a:x10\n  //a:x11\n  //a:x2\n"
                        "  //a:x3\n  //a:x4\n  //a:x5\n  //a:x6\n  //a:x7\n"
                        "  //a:x8\n  //a:x9; fix:"));
}

// The waivers (history_gate.h, WaiverProblem): a test that stopped running is
// waived by a `Weakens:` entry that names its label and gives one of three
// reasons, each checked against the tree. //a:u is lost in these, and //a:t
// and //a:v run at TIP.
class WaiverTest : public RunSetTest {
 protected:
  // //a:u drops out of the run set, //a:v joins it, in a commit that says
  // `trailer`.
  void DropUForV(std::string_view trailer) {
    Put("run_set.txt", "//a:t\n//a:v\n");
    Commit("drop u", absl::StrCat(trailer, kNoCoAuthor));
  }

  // The refusal that names //a:u and says why this entry did not waive it.
  Result RefusedBecause(std::string_view why) {
    Result run = Refuses(absl::StrCat("history gate: REFUSED: ", base_, "..",
                                      Rev("HEAD"), ": ", kLostU,
                                      "\nwhy:\n  //a:u: `Weakens: "));
    EXPECT_THAT(run.out, HasSubstr(why));
    return run;
  }

  // The refusal of an entry whose words alone show that it waives nothing: it
  // comes with the range checks, before the run set is listed.
  void RefusedByItsForm(std::string_view entry, std::string_view why) {
    DropUForV(absl::StrCat("Weakens: ", entry, "\n"));
    ForgetLogs();
    Refuses(absl::StrCat("history gate: REFUSED: ", ShortId(Rev("HEAD")),
                         ": `Weakens: ", entry, "` waives no test: ", why));
    EXPECT_EQ(Log(".runset"), "") << "the run set was listed after a refusal";
  }
};

TEST_F(WaiverTest, AMovedTestWhoseTargetRunsIsWaivedAndTheGateSaysSo) {
  DropUForV("Weakens: //a:u: moved to //a:v, runs as v now\n");
  Result run = Passes();
  EXPECT_THAT(run.out, HasSubstr(absl::StrCat(
                           "history gate: run set: //a:u waived by ",
                           ShortId(Rev("HEAD")),
                           ": Weakens: //a:u: moved to //a:v, runs as v now")));
}

TEST_F(WaiverTest, ASubsumedTestWhoseCoverRunsIsWaived) {
  DropUForV("Weakens: //a:u: subsumed by //a:t\n");
  Passes();
}

TEST_F(WaiverTest, ANightOnlyReasonInProseIsRefused) {
  DropUForV("Weakens: //a:u: no gate runs it any more, every night does\n");
  RefusedBecause("none of the three");
}

// A waiver whose label does not come first can never hold: it is refused with
// the range checks, minutes before the run set would find the test lost.
TEST_F(WaiverTest, AWaiverWhoseLabelIsNotFirstIsRefusedWithTheRangeChecks) {
  DropUForV("Weakens: run_set.txt //a:u: moved to //a:v\n");
  ForgetLogs();
  Result run = Refuses(absl::StrCat(
      "history gate: REFUSED: ", ShortId(Rev("HEAD")),
      ": `Weakens: run_set.txt //a:u: moved to //a:v` waives no test, since "
      "its label does not come first; fix: "));
  EXPECT_THAT(run.out, HasSubstr("`Weakens: //a:t: moved to //x:t[, WHY]`"));
  EXPECT_EQ(Log(".runset"), "") << "the run set was listed after a refusal";
}

TEST_F(WaiverTest, AFullStopAfterTheLabelIsRefusedWithTheRangeChecks) {
  RefusedByItsForm("//a:u: subsumed by //a:v.", "`subsumed by ` takes one");
}

TEST_F(WaiverTest, ASubsumedByAManualTestIsRefused) {
  // The fake lists the tests of run_set.txt as the run set: //a:manual is in
  // the tree, tagged manual, and so is not in it.
  DropUForV("Weakens: //a:u: subsumed by //a:manual\n");
  RefusedBecause("//a:manual is not in the run set at TIP");
}

TEST_F(WaiverTest, ASubsumedByATestThatDoesNotExistIsRefused) {
  DropUForV("Weakens: //a:u: subsumed by //a:nowhere\n");
  RefusedBecause("//a:nowhere is not in the run set at TIP");
}

TEST_F(WaiverTest, ADeletedSubjectIsWaivedWhenItExistedAtBaseAndNotAtTip) {
  Put("doomed.txt", "the subject\n");
  Commit("add the subject", kNoCoAuthor);
  std::string base = Rev("HEAD");
  Remove({Path("doomed.txt")});
  Put("run_set.txt", "//a:t\n");
  Commit("delete it",
         absl::StrCat("Weakens: //a:u: subject deleted: doomed.txt, "
                      "its only test\n",
                      kNoCoAuthor));
  Result run = Gate({base, "HEAD"});
  EXPECT_EQ(run.code, 0) << run.out;
  EXPECT_THAT(run.out, HasSubstr("run set: //a:u waived by "));
}

// A file BASE has and the range deletes, with the commit that deletes it
// saying `reason` for //a:u; the base is BASE.
class DeletedFileTest : public WaiverTest {
 protected:
  // Returns BASE, the commit that has `path`; HEAD has deleted it, //a:u with
  // it, under `Weakens: //a:u: subject deleted: PATH`.
  std::string DeleteSubject(std::string_view path) {
    Put(path, "the subject\n");
    Commit("add the subject", kNoCoAuthor);
    std::string base = Rev("HEAD");
    Remove({Path(path)});
    Put("run_set.txt", "//a:t\n");
    Commit("delete it", absl::StrCat("Weakens: //a:u: subject deleted: ", path,
                                     "\n", kNoCoAuthor));
    return base;
  }

  // A test file is known by its name: nothing was asked of Bazel, and the run
  // set was not listed.
  void RefusedAsATestByName(const std::string &base) {
    ForgetLogs();
    Result run = Gate({base, "HEAD"});
    EXPECT_EQ(run.code, 1) << run.out;
    EXPECT_THAT(run.out, HasSubstr("` waives no test: "));
    EXPECT_THAT(run.out, HasSubstr("is the test, not what it tests"));
    EXPECT_EQ(Log(".ownsources"), "");
    EXPECT_EQ(Log(".runset"), "");
  }

  Result RefusedAsTheTest(const std::string &base, const Vars &extra = {}) {
    Result run = Gate({base, "HEAD"}, extra);
    EXPECT_EQ(run.code, 1) << run.out;
    EXPECT_THAT(run.out, HasSubstr("is the test, not what it tests"));
    EXPECT_THAT(run.out, HasSubstr("1 test the gate runs at BASE no longer "
                                   "runs at TIP:\n  //a:u"));
    return run;
  }
};

TEST_F(DeletedFileTest, ADeletedTestFileIsTheTestNotWhatItTests) {
  RefusedAsATestByName(DeleteSubject("tools/foo_test.cc"));
}

TEST_F(DeletedFileTest, ADeletedGuestScriptIsTheTestNotWhatItTests) {
  RefusedAsATestByName(DeleteSubject("test/qemu/guest/x.sh"));
}

TEST_F(DeletedFileTest, ASourceOfTheTestThatIsNoTestByNameIsRefusedToo) {
  std::string base = DeleteSubject("dcfs/widget.cc");
  RefusedAsTheTest(base, {{"FAKE_OWN_SOURCES", "//a:u=//dcfs:widget.cc"}});
  // The files were read at BASE, where the test still exists.
  EXPECT_THAT(Log(".ownsources"), HasSubstr(absl::StrCat(base, " //a:u")));
}

TEST_F(DeletedFileTest, ASubjectThatIsNoPartOfTheTestIsWaived) {
  std::string base = DeleteSubject("dcfs/widget.cc");
  Result run = Gate({base, "HEAD"},
                    {{"FAKE_OWN_SOURCES", "//a:u=//a:u_test.cc,//a:data.txt"}});
  EXPECT_EQ(run.code, 0) << run.out;
  EXPECT_THAT(Log(".ownsources"), HasSubstr(absl::StrCat(base, " //a:u")));
}

TEST_F(DeletedFileTest, ASourceOfTheRootPackageIsNamedByItsPath) {
  RefusedAsTheTest(DeleteSubject("widget.cc"),
                   {{"FAKE_OWN_SOURCES", "//a:u=//:widget.cc"}});
}

// Two lost tests: BASE is checked out for the first alone.
TEST_F(DeletedFileTest, OneSubjectWaivesTwoTests) {
  Put("dcfs/widget.cc", "the subject\n");
  Commit("add the subject", kNoCoAuthor);
  std::string base = Rev("HEAD");
  Remove({Path("dcfs/widget.cc")});
  Put("run_set.txt", "//a:v\n");
  Commit(
      "delete it",
      absl::StrCat("Weakens: //a:t, //a:u: subject deleted: dcfs/widget.cc\n",
                   kNoCoAuthor));
  Result run = Gate({base, "HEAD"});
  EXPECT_EQ(run.code, 0) << run.out;
  EXPECT_EQ(Log(".ownsources"),
            absl::StrCat(base, " //a:t\n", base, " //a:u\n"));
}

// BASE that cannot be checked out again for the lost test's files, after the
// run set was listed, is no verdict.
TEST_F(DeletedFileTest, ABaseThatCannotBeCheckedOutIsNoVerdict) {
  std::string base = DeleteSubject("dcfs/widget.cc");
  Result run =
      Gate({base, "HEAD"},
           GitFailingWhen(absl::StrCat(
               "'checkout' in sys.argv and sys.argv[-1] == '", base,
               "' and os.path.exists('", log_, ".runset') and len(open('", log_,
               ".runset').readlines()) >= ", kListings)));
  EXPECT_EQ(run.code, 2) << run.out;
  EXPECT_THAT(run.out, HasSubstr(absl::StrCat("cannot check out ", base)));
}

// Nor is a TIP that cannot be checked out again after them.
TEST_F(DeletedFileTest, ATipThatCannotBeCheckedOutAgainIsNoVerdict) {
  std::string base = DeleteSubject("dcfs/widget.cc");
  std::string tip = Rev("HEAD");
  Result run =
      Gate({base, tip}, GitFailingWhen(absl::StrCat(
                            "'checkout' in sys.argv and sys.argv[-1] == '", tip,
                            "' and os.path.exists('", log_, ".ownsources')")));
  EXPECT_EQ(run.code, 2) << run.out;
  EXPECT_THAT(run.out, HasSubstr(absl::StrCat("cannot check out ", tip)));
}

TEST_F(DeletedFileTest, SourcesThatCannotBeReadAtBaseAreNoWaiver) {
  std::string base = DeleteSubject("dcfs/widget.cc");
  Result run = Gate({base, "HEAD"}, {{"FAKE_OWN_SOURCES_STATUS", "7"}});
  EXPECT_EQ(run.code, 1) << run.out;
  EXPECT_THAT(run.out, HasSubstr("cannot read the files //a:u names at BASE"));
}

TEST_F(WaiverTest, ASubjectThatStillExistsIsRefused) {
  DropUForV("Weakens: //a:u: subject deleted: README.md\n");
  RefusedBecause("README.md still exists at TIP");
}

TEST_F(WaiverTest, ASubjectThatNeverExistedIsRefused) {
  DropUForV("Weakens: //a:u: subject deleted: never/was.txt\n");
  RefusedBecause("never/was.txt does not exist at BASE");
}

TEST_F(WaiverTest, RussWithARealDateAndWordsWaives) {
  DropUForV("Weakens: //a:u: russ 2020-01-02: \"Yes please\"\n");
  Passes();
}

TEST_F(WaiverTest, ADateAfterTheCommitsIsRefused) {
  RefusedByItsForm("//a:u: russ 2999-01-01: \"Yes please\"",
                   "the date 2999-01-01 is after the commit's");
}

TEST_F(WaiverTest, EmptyWordsAreRefused) {
  RefusedByItsForm("//a:u: russ 2020-01-02: \"\"", "russ's words are empty");
}

TEST_F(WaiverTest, TheRefusalSaysTheThreeFormsAndThatTheThirdMeansAskingRuss) {
  Put("run_set.txt", "//a:t\n");
  Commit("drop u", kNoCoAuthor);
  Result run = Refuses(Refusal(kLostU));
  for (std::string_view words :
       {"moved to //x:t[, WHY]", "subsumed by //x:t[, WHY]",
        "subject deleted: PATH[, WHY]", "russ YYYY-MM-DD: \"his words\"",
        "asking russ first, by way of Integration",
        "the labels one to a continuation line"}) {
    EXPECT_THAT(run.out, HasSubstr(words));
  }
}

TEST_F(WaiverTest, ManyLabelsOfOneReasonAreWaivedTogether) {
  Put("run_set.txt", "//a:t\n//a:u\n//a:w\n//a:x\n");
  Commit("four tests", kNoCoAuthor);
  std::string base = Rev("HEAD");
  Put("run_set.txt", "//a:t\n");
  Commit("drop three",
         absl::StrCat("Weakens: //a:u,\n //a:w,\n //a:x: subsumed by //a:t, "
                      "the same cases\n",
                      kNoCoAuthor));
  Result run = Gate({base, "HEAD"});
  EXPECT_EQ(run.code, 0) << run.out;
  for (std::string_view label : {"//a:u", "//a:w", "//a:x"}) {
    EXPECT_THAT(run.out,
                HasSubstr(absl::StrCat("run set: ", label, " waived by ")));
  }
}

TEST_F(WaiverTest, OneLabelAmongSeveralWithoutACoverIsRefusedAlone) {
  Put("run_set.txt", "//a:t\n//a:u\n//a:w\n//a:x\n");
  Commit("four tests", kNoCoAuthor);
  std::string base = Rev("HEAD");
  Put("run_set.txt", "//a:t\n");
  Commit("drop three", absl::StrCat("Weakens: //a:u,\n //a:w: moved to //a:t\n",
                                    kNoCoAuthor));
  Result run = Gate({base, "HEAD"});
  EXPECT_EQ(run.code, 1) << run.out;
  EXPECT_THAT(run.out,
              HasSubstr("1 test the gate runs at BASE no longer runs at TIP:\n"
                        "  //a:x; fix:"));
  EXPECT_THAT(run.out, HasSubstr("run set: //a:u waived by "));
  EXPECT_THAT(run.out, HasSubstr("run set: //a:w waived by "));
}

TEST_F(WaiverTest, ABareTargetNameWaivesNothing) {
  DropUForV("Weakens: u runs as v now\n");
  Refuses(Refusal(kLostU));
}

TEST_F(WaiverTest, AnEntryThatNamesNoLostTestWaivesNothing) {
  DropUForV("Weakens: none: docs\n");
  Refuses(Refusal(kLostU));
}

TEST_F(WaiverTest, TheOldFreeTextFormWaivesNothingAnyMore) {
  DropUForV("Weakens: //a:u runs as //a:v now\n");
  RefusedBecause("not `LABEL[, LABEL...]: REASON`");
}

TEST_F(WaiverTest, ALongerLabelDoesNotWaiveTheTestItBegins) {
  DropUForV("Weakens: //a:u_uml: moved to //a:v\n");
  Refuses(Refusal(kLostU));
}

TEST_F(WaiverTest, TwoTestsOfOneNameAreWaivedOneByOne) {
  Put("run_set.txt", "//a:t\n//a:u\n//b:u\n");
  Commit("two u", kNoCoAuthor);
  std::string base = Rev("HEAD");
  Put("run_set.txt", "//a:t\n");
  Commit("drop both",
         absl::StrCat("Weakens: //a:u: moved to //a:t\n", kNoCoAuthor));
  Result run = Gate({base, "HEAD"});
  EXPECT_EQ(run.code, 1) << run.out;
  EXPECT_THAT(run.out,
              HasSubstr("1 test the gate runs at BASE no longer runs at TIP:\n"
                        "  //b:u; fix:"));
  EXPECT_THAT(run.out, HasSubstr("run set: //a:u waived by "));
}

TEST_F(WaiverTest, EveryWeakensLineOfACommitIsRead) {
  DropUForV("Weakens: none: docs\nWeakens: //a:u: moved to //a:v\n");
  Passes();
}

TEST_F(WaiverTest, AWrappedWeakensLineIsReadWhole) {
  DropUForV("Weakens: //a:u:\n moved to //a:v\n");
  Passes();
}

TEST_F(WaiverTest, AWeakensLineBeforeAProseParagraphWaivesAsTheToolReadsIt) {
  // The weakens tool reads the final paragraph, which here holds the line and
  // the trailer; the stage reads it the same way.
  DropUForV("Some prose about it.\n\nWeakens: //a:u: moved to //a:v\n");
  Passes();
}

TEST_F(WaiverTest, AWeakensLineWithNothingOnItsFirstLineWaivesNothing) {
  // The weakens tool reads what follows `Weakens:` on its own line, and so
  // does the stage: a label on the wrapped line is no waiver.
  DropUForV("Weakens:\n //a:u: moved to //a:v\n");
  Refuses(Refusal(kLostU));
}

TEST_F(WaiverTest, AMessageGitCannotReadIsNoVerdictNotARefusal) {
  DropUForV("Weakens: //a:u: moved to //a:v\n");
  Result run = Gate({base_, "HEAD"}, FailingGitLog("--format=%B"));
  EXPECT_EQ(run.code, 2) << run.out;
  EXPECT_THAT(run.out, HasSubstr("cannot read the message of "));
}

TEST_F(WaiverTest, ADateGitCannotReadIsNoVerdictNotARefusal) {
  DropUForV("Weakens: //a:u: moved to //a:v\n");
  Result run = Gate({base_, "HEAD"}, FailingGitLog("--format=%as"));
  EXPECT_EQ(run.code, 2) << run.out;
  EXPECT_THAT(run.out, HasSubstr("cannot read the date of "));
}

TEST_F(WaiverTest, AWeakensLineOfABodyParagraphWaivesNothing) {
  DropUForV("Weakens: //a:u: moved to //a:v\n\n");
  // The line stands outside the final trailer block: commit_subjects refuses
  // it, in group 1, which ends the gate before the run set, so the lost test
  // is never judged and nothing waives it.
  Result run = Refuses("starts a line outside the final trailer block");
  EXPECT_THAT(run.out, Not(HasSubstr("no longer runs at TIP")));
  EXPECT_EQ(Log(".runset"), "");
}

TEST_F(WaiverTest, AWeakensLineOfACommitAtOrBeforeBaseWaivesNothing) {
  Put("run_set.txt", "//a:t\n//a:u\n//a:v\n");
  Commit("older",
         absl::StrCat("Weakens: //a:u: moved to //a:v\n", kNoCoAuthor));
  std::string base = Rev("HEAD");
  Put("run_set.txt", "//a:t\n//a:v\n");
  Commit("drop u", kNoCoAuthor);
  Result run = Gate({base, "HEAD"});
  EXPECT_EQ(run.code, 1) << run.out;
  EXPECT_THAT(run.out, HasSubstr("//a:u; fix:"));
}

TEST_F(WaiverTest, OnlyTheLossesNoEntryCoversAreRefused) {
  Put("run_set.txt", "//a:v\n");
  Commit("drop t and u",
         absl::StrCat("Weakens: //a:t: moved to //a:v\n", kNoCoAuthor));
  Result run = Refuses(Refusal(kLostU));
  EXPECT_THAT(run.out, HasSubstr("run set: //a:t waived by "));
}

TEST_F(RunSetTest, ChangesThatKeepEveryTestRunningPass) {
  // A new test, nothing lost.
  Put("run_set.txt", "//a:t\n//a:u\n//a:new\n");
  Commit("add a test", kNoCoAuthor);
  Result run = Passes();
  EXPECT_THAT(run.out, Not(HasSubstr("run set: //")));
}

TEST_F(RunSetTest, ATestBaseSkippedAsIncompatibleIsNoLossWhenItIsGone) {
  Put("run_set.txt", "//a:t\n!//a:u\n");
  Commit("u never runs", kNoCoAuthor);
  std::string base = Rev("HEAD");
  Put("run_set.txt", "//a:t\n");
  Commit("delete u", kNoCoAuthor);
  Expect(0, "PASSED", {base, "HEAD"});
}

TEST_F(RunSetTest, ATestMadeIncompatibleStopsRunning) {
  Put("run_set.txt", "//a:t\n!//a:u\n");
  Commit("u incompatible", kNoCoAuthor);
  Refuses(Refusal(kLostU));
}

TEST_F(RunSetTest, ASizeFilterTheTipAddsLosesTheTestsItLeavesOut) {
  Put("run_set.txt", "//a:t small\n//a:u medium\n");
  Commit("sizes", kNoCoAuthor);
  std::string base = Rev("HEAD");
  Put("rc_options.txt", "--test_size_filters=small\n");
  Commit("only small tests", kNoCoAuthor);
  Result run = Gate({base, "HEAD"});
  EXPECT_EQ(run.code, 1) << run.out;
  EXPECT_THAT(run.out, HasSubstr(absl::StrCat(
                           "1 test the gate runs at BASE no longer runs at "
                           "TIP:\n  //a:u; fix:")));
}

TEST_F(RunSetTest, TheSameFilterAtBaseAndTipLosesNothing) {
  Put("run_set.txt", "//a:t small\n//a:u medium\n");
  Put("rc_options.txt", "--test_size_filters=small\n");
  Commit("only small tests", kNoCoAuthor);
  std::string base = Rev("HEAD");
  Put("run_set.txt", "//a:t small\n//a:u medium\n//a:v large\n");
  Commit("another test", kNoCoAuthor);
  Expect(0, "PASSED", {base, "HEAD"});
}

TEST_F(RunSetTest, ATagFilterTheTipAddsLosesTheTestsItLeavesOut) {
  // Under --local AFTER is one run, with no tag filter of its own; in the
  // other modes its own filters come after the rc file's and win.
  Put("run_set.txt", "//a:t small fast\n//a:u small slow\n");
  Commit("tags", kNoCoAuthor);
  std::string base = Rev("HEAD");
  Put("rc_options.txt", "--test_tag_filters=-slow\n");
  Commit("no slow tests", kNoCoAuthor);
  Result run = Gate({"--local", base, "HEAD"});
  EXPECT_EQ(run.code, 1) << run.out;
  EXPECT_THAT(run.out, HasSubstr("TIP:\n  //a:u; fix:"));
  // Not under --local: the remote part's filter is the command's own.
  Expect(0, "PASSED", {base, "HEAD"});
}

TEST_F(RunSetTest, ATestMovedToTheLocalPartStillRuns) {
  // The local part runs the no-remote-exec tests.
  Put("run_set.txt", "//a:t small\n//a:u small\n");
  Commit("tests", kNoCoAuthor);
  std::string base = Rev("HEAD");
  Put("run_set.txt", "//a:t small\n//a:u small no-remote-exec\n");
  Commit("u runs locally", kNoCoAuthor);
  Expect(0, "PASSED", {base, "HEAD"});
}

TEST_F(RunSetTest, TheListingIsAftersRunsWithTwoFlagsAdded) {
  Change("docs", [&] { Append("README.md", "more\n"); });
  ForgetLogs();
  Passes();
  // The remote part at each end, then the local part.
  std::vector<std::string> remote = Runs(true);
  std::vector<std::string> local = Runs(true, true);
  ASSERT_EQ(remote.size(), 2u) << Log(".argv");
  ASSERT_EQ(local.size(), 2u) << Log(".argv");
  ASSERT_THAT(Runs(false), ::testing::Not(::testing::IsEmpty()));
  ASSERT_THAT(Runs(false, true), ::testing::Not(::testing::IsEmpty()));
  for (const std::string &listing : remote) {
    EXPECT_EQ(WithoutListingFlags(listing),
              WithoutListingFlags(Runs(false).front()));
    EXPECT_THAT(listing, HasSubstr("--nobuild"));
    EXPECT_THAT(listing, HasSubstr("--build_event_json_file="));
  }
  for (const std::string &listing : local) {
    EXPECT_EQ(WithoutListingFlags(listing),
              WithoutListingFlags(Runs(false, true).front()));
  }
}

TEST_F(RunSetTest, UnderLocalTheListingIsAftersOneRunAndSaysConfigLocal) {
  Change("docs", [&] { Append("README.md", "more\n"); });
  ForgetLogs();
  Result run = Gate({"--local", base_, "HEAD"});
  EXPECT_EQ(run.code, 0) << run.out;
  std::vector<std::string> listings = Runs(true);
  ASSERT_EQ(listings.size(), 2u) << Log(".argv");
  ASSERT_THAT(Runs(true, true), ::testing::IsEmpty());
  ASSERT_EQ(Runs(false).size(), 1u) << Log(".argv");
  for (const std::string &listing : listings) {
    EXPECT_EQ(WithoutListingFlags(listing),
              WithoutListingFlags(Runs(false).front()));
    EXPECT_THAT(listing, HasSubstr("--config=local"));
  }
  ExpectEveryBazelLocal();
}

TEST_F(RunSetTest, AnAnalysisThatFailsAtBaseIsNoVerdict) {
  Change("docs", [&] { Append("README.md", "more\n"); });
  Expect(2, absl::StrCat("cannot list the tests at ", ShortId(base_)),
         {base_, "HEAD"},
         {{"FAKE_RUNSET_STATUS", "1"},
          {"FAKE_RUNSET_OUT", "ERROR: Analysis failed"}});
}

TEST_F(RunSetTest, AnAnalysisThatFailsAtTipIsNoVerdict) {
  Change("fail", [&] { Put("listing_fails", "x\n"); });
  Expect(2, absl::StrCat("cannot list the tests at ", ShortId(Rev("HEAD"))),
         {base_, "HEAD"});
}

TEST_F(RunSetTest, AnAnalysisThatFailsInTheLocalPartIsNoVerdict) {
  Change("docs", [&] { Append("README.md", "more\n"); });
  Expect(2, absl::StrCat("cannot list the tests at ", ShortId(base_), "-local"),
         {base_, "HEAD"}, {{"FAKE_RUNSET_LOCAL", "1"}});
}

TEST_F(RunSetTest, ATreeWhoseEveryTestIsSkippedIsNoVerdictAtEitherEnd) {
  // Not a real tree: every loss would read as a pass of nothing.
  Put("run_set.txt", "!//a:t\n!//a:u\n");
  Commit("every test skipped", kNoCoAuthor);
  std::string skipped = Rev("HEAD");
  Result tip = Gate({base_, "HEAD"});
  EXPECT_EQ(tip.code, 2) << tip.out;
  EXPECT_THAT(tip.out, HasSubstr("no test"));
  Put("run_set.txt", "//a:t\n");
  Commit("tests again", kNoCoAuthor);
  Result base = Gate({skipped, "HEAD"});
  EXPECT_EQ(base.code, 2) << base.out;
  EXPECT_THAT(base.out, HasSubstr("no test"));
}

TEST_F(RunSetTest, AMissingEventFileIsNoVerdict) {
  Change("docs", [&] { Append("README.md", "more\n"); });
  Expect(2, "cannot read the tests Bazel listed at", {base_, "HEAD"},
         {{"FAKE_RUNSET_NOFILE", "1"}});
}

TEST_F(RunSetTest, EventsCutShortAreNoVerdict) {
  Change("docs", [&] { Append("README.md", "more\n"); });
  Expect(2, "lastMessage", {base_, "HEAD"}, {{"FAKE_RUNSET_CUT", "1"}});
}

TEST_F(RunSetTest, FiltersTheGateCannotJudgeAreNoVerdict) {
  Put("rc_options.txt", "--test_lang_filters=cc\n");
  Commit("a language filter", kNoCoAuthor);
  Result run = Gate({base_, "HEAD"});
  EXPECT_EQ(run.code, 2) << run.out;
  EXPECT_THAT(run.out, HasSubstr("test_lang_filters is set"));
}

TEST_F(RunSetTest, AnyOtherBazelExitIsNoVerdictNamingIt) {
  Change("docs", [&] { Append("README.md", "more\n"); });
  Expect(2, "bazel exit 37", {base_, "HEAD"}, {{"FAKE_RUNSET_STATUS", "37"}});
}

TEST_F(RunSetTest, ARunWithoutAKeyNamesTheRemedy) {
  Change("docs", [&] { Append("README.md", "more\n"); });
  Expect(2, "no BuildBuddy key: run with --local", {base_, "HEAD"},
         {{"FAKE_NOKEY", "34"}});
}

TEST_F(RunSetTest, ABaseWithoutTestRootsNamesItselfNotTip) {
  Run("git", {"rm", "-q", "tools/test_roots.bzl"});
  Commit("no roots", kNoCoAuthor);
  std::string base = Rev("HEAD");
  Put("tools/test_roots.bzl", "TEST_ROOT_PACKAGES = [\n    \"x\",\n]\n");
  Commit("roots again", kNoCoAuthor);
  Result run = Gate({base, "HEAD"});
  EXPECT_EQ(run.code, 2) << run.out;
  EXPECT_THAT(run.out,
              HasSubstr(absl::StrCat(ShortId(base), " has no test roots")));
}

TEST_F(RunSetTest, ATipThatCannotBeCheckedOutAfterBaseIsNoVerdict) {
  Change("docs", [&] { Append("README.md", "more\n"); });
  std::string tip = Rev("HEAD");
  // The stray file keeps the gate from putting HEAD back, so it is run by
  // hand.
  Result run = Gate({base_, "HEAD"}, {{"FAKE_RUNSET_STRAY", "README.md"}});
  EXPECT_EQ(run.code, 2) << run.out;
  EXPECT_THAT(run.out, HasSubstr(absl::StrCat("cannot check out ", tip)));
}

// The tree checks ran at TIP: a BASE that cannot be checked out after them is
// never listed from TIP's tree, which would lose no test.
TEST_F(RunSetTest, ABaseThatCannotBeCheckedOutAfterTheTreeChecksIsNoVerdict) {
  Change("docs", [&] { Append("README.md", "more\n"); });
  Result run =
      Expect(2, absl::StrCat("cannot check out ", base_), {base_, "HEAD"},
             GitFailingWhen(
                 absl::StrCat("'checkout' in sys.argv and sys.argv[-1] == '",
                              base_, "' and os.path.exists('", log_, "')")));
  EXPECT_THAT(run.out, HasSubstr("time: tree checks "));
  EXPECT_EQ(Log(".runset"), "") << "a tree that is not BASE's was listed";
}

// The listing leaves a file at TIP alone: the stages after it would read it in
// place of TIP's tree, so none of them runs.
TEST_F(RunSetTest, AFileTheListingLeavesAtTipIsNoVerdict) {
  Change("stray", [&] { Put("listing_strays", "x\n"); });
  std::string tip = Rev("HEAD");
  Result run = Gate({base_, "HEAD"}, {});
  EXPECT_EQ(run.code, 2) << run.out;
  EXPECT_THAT(run.out, HasSubstr(absl::StrCat("is not clean at ", ShortId(tip),
                                              " (?? left_by_listing); fix: ")));
  EXPECT_THAT(run.out, HasSubstr("history gate: time: range checks "));
  EXPECT_EQ(AfterLog(), "");
  EXPECT_EQ(Log(".analysis"), "");
}

TEST_F(RunSetTest, ASighupWhileTheTestsAreListedPutsTheBranchBack) {
  Change("docs", [&] { Append("README.md", "more\n"); });
  ExpectSignalEnds("HUP", kSighupExit, {base_, "HEAD"},
                   {{"FAKE_RUNSET_HANG", "1"}});
}

// The run set is the gate's stage that weakens_tool cannot do (it has no
// Bazel): a test that no longer runs at TIP. The range's changes are judged
// as the gate judges them, and all refusals come in one go.
class BeforeTestsRunSetTest : public RunSetTest {
 protected:
  void SetUp() override {
    RunSetTest::SetUp();
    Run("mkdir", {absl::StrCat(stub_, "/diff_coverage")});
    Run("ln", {"-s", ScriptPathFromEnv("FIXTURE"),
               absl::StrCat(stub_, "/diff_coverage/check")});
  }

  // A change of tools/widget.cc for diff coverage to judge, in the commit
  // that also drops //a:u from the run set.
  void DropU(std::string_view trailer) {
    Put("run_set.txt", "//a:t\n");
    Put("tools/widget.cc", "int Widget() { return 1; }\n");
    Commit("drop u", absl::StrCat(trailer, kNoCoAuthor));
    ForgetLogs();
  }

  static Vars Widget(const Vars &extra = {}) {
    Vars vars = {{"FAKE_RDEPS", "//tools:widget.cc=//tools:widget_test"}};
    for (const auto &entry : extra) vars.push_back(entry);
    return vars;
  }

  std::vector<std::string> Only() const {
    return {"--before-tests", base_, "HEAD"};
  }
};

TEST_F(BeforeTestsRunSetTest, ADroppedTestWithNoWeakensLineIsRefused) {
  DropU("");
  Result run = Expect(1, Refusal(kLostU), Only(), Widget());
  // Group 2 went on after the refusal, as far as the tool goes: the tree
  // checks and the analysis ran, and none of AFTER.
  EXPECT_EQ(AfterLog(), "");
  EXPECT_THAT(Log(".analysis"), HasSubstr("--nobuild"));
  EXPECT_THAT(run.out, Not(HasSubstr("PASSED")));
}

// Diff coverage goes on after a refusal of the range checks, so that a worker
// gets every refusal at once.
TEST_F(BeforeTestsRunSetTest, ADiffCoverageRefusalComesWithIt) {
  DropU("");
  Result run =
      Expect(1, Refusal(kLostU), Only(), Widget({{"DIFF_COVERAGE_EXIT", "1"}}));
  EXPECT_THAT(run.out, HasSubstr("branch 0.1 was never taken"));
  EXPECT_THAT(run.out, HasSubstr("diff_coverage/check refused"));
  EXPECT_THAT(Log(".coverage"), HasSubstr("-- //tools:widget_test"));
}

// A landing that a cheap check has refused ends there: all of the cheap checks
// say theirs, and no coverage is measured. It says that coverage was not
// judged, and with what command it is.
TEST_F(BeforeTestsRunSetTest, ALandingEndsAtTheRefusalOfACheapCheck) {
  DropU("");
  Vars both = Widget({{"TREE_FAIL", "//tools:repo_shape_test"},
                      {"TREE_STATUS", "3"},
                      {"DIFF_COVERAGE_EXIT", "1"}});
  Result run = Refuses(
      absl::StrCat("history gate: NOT judged, since the checks above refuse "
                   "the range: its build, its coverage and its tests; for the "
                   "build and the coverage run `bazel run //tools:history_gate "
                   "-- --before-tests ",
                   base_, " ", Rev("HEAD"), "`\n"),
      both);
  EXPECT_THAT(run.out, HasSubstr(Refusal(kLostU)));
  EXPECT_THAT(run.out,
              HasSubstr("REFUSED: AFTER: //tools:repo_shape_test fails at"));
  EXPECT_THAT(run.out, Not(HasSubstr("diff_coverage/check refused")));
  EXPECT_THAT(run.out, Not(HasSubstr("PASSED")));
  EXPECT_EQ(Log(".build"), "") << "the tree was built";
  EXPECT_EQ(Log(".analysis"), "") << "the tree was analysed for coverage";
  EXPECT_EQ(Log(".coverage"), "") << "coverage was measured";
  EXPECT_EQ(AfterLog(), "") << "the tests ran";
  EXPECT_FALSE(Recorded(repo_, base_)) << "a refused range was recorded";
}

// With no refusal the same range reaches coverage, and is refused by it.
TEST_F(BeforeTestsRunSetTest, ALandingTheCheapChecksPassReachesTheCoverage) {
  DropU("Weakens: //a:u: moved to //a:t\n");
  Result run = Refuses("diff_coverage/check refused",
                       Widget({{"DIFF_COVERAGE_EXIT", "1"}}));
  EXPECT_THAT(run.out, Not(HasSubstr("NOT judged")));
  EXPECT_THAT(AfterLog(), HasSubstr("//..."));
}

TEST_F(BeforeTestsRunSetTest, AWeakensLineForItIsAcceptedAndSaysSo) {
  DropU("Weakens: //a:u: moved to //a:t\n");
  Result run = Expect(0, "run set: //a:u waived by", Only(), Widget());
  EXPECT_THAT(run.out, HasSubstr(absl::StrCat(base_, "..", Rev("HEAD"),
                                              kBeforeTestsEnd)));
  EXPECT_THAT(Log(".coverage"), HasSubstr("-- //tools:widget_test"));
}

TEST_F(BeforeTestsRunSetTest, ARangeThatChangesNothingInTheRunSetPasses) {
  Put("run_set.txt", "//a:t\n//a:u\n//a:new\n");
  Commit("add a test", kNoCoAuthor);
  ForgetLogs();
  Result run = Expect(0, "no pass of the range", Only(), Widget());
  EXPECT_THAT(run.out, Not(HasSubstr("REFUSED")));
  EXPECT_THAT(Log(".runset"), Not(Eq("")));
}

// The manual formal model checks a range affects (history_gate_main.cc,
// FormalModels): the manual tests that depend on a .tla or .cfg of formal/ the
// range changed, which AFTER (`//...`) leaves out, run as further labels of
// AFTER's first invocation. The fake of history_gate_fixtures.cc answers
// FAKE_FORMAL_TESTS to the query and logs the query and the invocation that
// is given them to .formal.
class FormalModelsTest : public HistoryGateTest {
 protected:
  static constexpr std::string_view kViewA = "//formal:atime_view_a_test";
  static constexpr std::string_view kViewB = "//formal:atime_view_b_test";
  static constexpr size_t kShortId = 12;

  void SetUp() override {
    HistoryGateTest::SetUp();
    Branch("formal", base_);
    Change("the models", [&] {
      Put("formal/BUILD.bazel", "# the models\n");
      Put("formal/m.tla", "---- MODULE m ----\n====\n");
      Put("formal/m.cfg", "SPECIFICATION Spec\n");
      Put("formal/known_bugs/b.tla", "---- MODULE b ----\n====\n");
      Put("formal/README.md", "docs\n");
      Put("formal/sub/BUILD.bazel", "# a subpackage\n");
      Put("formal/sub/s.tla", "---- MODULE s ----\n====\n");
      Put("third_party/tlaplus/tlc.bzl", "# the rule\n");
      Put("formal/old/BUILD", "# a package with a plain BUILD file\n");
      Put("MODULE.bazel", ModuleBazel("1", "1", "1"));
    });
    formal_base_ = Rev("HEAD");
    Forget();
  }

  void Forget() {
    ForgetLogs();
    Remove({absl::StrCat(log_, ".formal")});
  }

  std::string Short() { return Rev("HEAD").substr(0, kShortId); }

  Result RunRange(const Vars &extra = {}) {
    return Succeeds({formal_base_, "HEAD"}, extra);
  }

  Result Expects(int status, std::string_view want, const Vars &extra = {}) {
    return Expect(status, want, {formal_base_, "HEAD"}, extra);
  }

  // The query of the manual tests that depend on `labels`, as asked.
  static std::string Query(std::string_view labels) {
    return absl::StrCat(
        "attr(tags, 'manual', kind(\".*_test rule\", "
        "rdeps(//formal/..., set(",
        labels, "))))\n");
  }

  // The end of the arguments of AFTER's first invocation, given `tests`
  // after `//...`, the targets of the tree.
  static std::string TestRun(std::string_view tests) {
    return absl::StrCat(" ", kRemoteDownload, " -- ", "//x:every_test",
                        " //... ", tests, "\n");
  }

  static Vars Tests(std::string_view table, Vars more = {}) {
    more.emplace_back("FAKE_FORMAL_TESTS", std::string(table));
    return more;
  }

  static Vars Invocation(Vars more = {}) {
    more.emplace_back("FAKE_INVOCATION", "https://x.example/invocation/7");
    return more;
  }

  // The refusal of the failed tests `failed`, whole.
  std::string Failed(std::string_view failed, std::string_view run) {
    return absl::StrCat(
        "history gate: REFUSED: manual formal model checks fail at ", Short(),
        ": ", failed,
        " (https://x.example/invocation/7); fix: run `bazel test ", run,
        "` and fix the change or the model; if it fails on main too, that is a "
        "red test on main, and is fixed first (AGENTS.md)\n");
  }

  // A commit that changes the files named, each with a line appended.
  void Touch(const std::vector<std::string> &files) {
    Change("a change", [&] {
      for (const std::string &file : files) Append(file, "# more\n");
    });
    Forget();
  }

  std::string formal_base_;
};

// A range that changes no model file runs nothing, and says so.
TEST_F(FormalModelsTest, NoFormalChangeRunsNothing) {
  Touch({"README.md", "formal/README.md"});
  Result run = RunRange();
  EXPECT_THAT(run.out,
              HasSubstr("history gate: formal models: ran nothing: no model "
                        "file of formal/ (.tla, .cfg, BUILD.bazel, .bzl), "
                        "file of third_party/tlaplus/ or pin of the model "
                        "checker changed\n"));
  EXPECT_EQ(Log(".formal"), "");
}

// A changed .tla runs exactly the manual tests that depend on it, as labels of
// AFTER's first invocation and in no run of their own; a test that depends on
// another file does not.
TEST_F(FormalModelsTest, AChangedTlaRunsItsManualDependents) {
  Touch({"formal/m.tla"});
  Result run =
      RunRange(Tests(absl::StrCat("//formal:m.tla=", kViewA, ",", kViewB,
                                  " //formal:m.cfg=//formal:other_test")));
  EXPECT_THAT(Log(".formal"), HasSubstr(Query("//formal:m.tla")));
  EXPECT_THAT(Log(".formal"),
              HasSubstr(TestRun(absl::StrCat(kViewA, " ", kViewB))));
  EXPECT_EQ(Count(Log(".formal"), "--keep_going"), 1u);
  EXPECT_THAT(run.out, HasSubstr(absl::StrCat("history gate: formal models: "
                                              "passed: ",
                                              kViewA, ", ", kViewB, "\n")));
  // One invocation holds them: the tests' own log has them once, and no
  // stage of its own is timed.
  EXPECT_EQ(Count(Log(), std::string(kViewA)), 1u);
  EXPECT_THAT(run.out, Not(HasSubstr("history gate: time: formal models")));
  EXPECT_LT(run.out.find("history gate: time: AFTER"),
            run.out.find("history gate: formal models: passed"));
  // The run set and the list kept of it hold no manual test.
  EXPECT_THAT(Log(".runset"), Not(HasSubstr("//formal:")));
}

// Every changed model file is asked about in the one query, a file of a
// subdirectory by its label, in order.
TEST_F(FormalModelsTest, EveryChangedModelFileIsOneQuery) {
  Touch({"formal/m.cfg", "formal/known_bugs/b.tla", "formal/README.md"});
  RunRange(Tests(absl::StrCat("//formal:m.cfg=", kViewB,
                              " //formal:known_bugs/b.tla=", kViewA)));
  EXPECT_THAT(Log(".formal"),
              HasSubstr(Query("//formal:known_bugs/b.tla //formal:m.cfg")));
  EXPECT_THAT(Log(".formal"),
              HasSubstr(TestRun(absl::StrCat(kViewA, " ", kViewB))));
  EXPECT_EQ(Count(Log(".formal"), "attr(tags"), 1u);
}

// A change to the BUILD file or a .bzl of formal/ may change any model's
// targets: every manual formal test runs (chosen over the rdeps of the
// targets the file defines, which Bazel does not tell from the whole
// package).
TEST_F(FormalModelsTest, ABuildFileChangeRunsEveryManualFormalTest) {
  Touch({"formal/BUILD.bazel"});
  RunRange(Tests(absl::StrCat("ALL=", kViewA, ",", kViewB)));
  EXPECT_THAT(Log(".formal"),
              HasSubstr("attr(tags, 'manual', kind(\".*_test rule\", "
                        "//formal/...))\n"));
  EXPECT_THAT(Log(".formal"),
              HasSubstr(TestRun(absl::StrCat(kViewA, " ", kViewB))));
}

TEST_F(FormalModelsTest, ABzlChangeRunsEveryManualFormalTest) {
  Change("a macro", [&] { Put("formal/macros.bzl", "# a macro\n"); });
  Forget();
  RunRange(Tests(absl::StrCat("ALL=", kViewA)));
  EXPECT_THAT(Log(".formal"), HasSubstr("//formal/...))\n"));
  EXPECT_THAT(Log(".formal"), HasSubstr(TestRun(kViewA)));
}

// A model file that no manual test depends on runs nothing, and says so.
TEST_F(FormalModelsTest, NoManualDependentRunsNothingAndSaysSo) {
  Touch({"formal/m.tla"});
  Result run = RunRange(Tests("//formal:m.cfg=//formal:other_test"));
  EXPECT_THAT(run.out, HasSubstr("history gate: formal models: ran nothing: "
                                 "no manual test depends on a changed model "
                                 "file; AFTER runs the others\n"));
  EXPECT_THAT(run.out, Not(HasSubstr("formal models: passed")));
  EXPECT_THAT(Log(), Not(HasSubstr("//formal:")));
}

// A model file that no Bazel target names (Bazel fails its query) has no test.
TEST_F(FormalModelsTest, AModelFileNoTargetNamesRunsNothing) {
  Touch({"formal/m.tla"});
  Result run = RunRange({{"FAKE_UNDECLARED", "//formal:m.tla"}});
  EXPECT_THAT(run.out,
              HasSubstr("history gate: formal models: ran nothing: no changed "
                        "model file is named by a Bazel target\n"));
  EXPECT_EQ(Log(".formal"), "");
}

// A failed test refuses the range with the whole text, by its own name; the
// tests of AFTER ran in the same invocation.
TEST_F(FormalModelsTest, AFailedTestRefusesWithTheWholeText) {
  Touch({"formal/m.tla"});
  Result run = Expects(
      1, Failed(kViewB, kViewB),
      Invocation({{"FAKE_FORMAL_TESTS",
                   absl::StrCat("//formal:m.tla=", kViewA, ",", kViewB)},
                  {"FAKE_FORMAL_FAIL", std::string(kViewB)}}));
  EXPECT_THAT(Log(), HasSubstr("//x:every_test"));
  EXPECT_THAT(run.out, Not(HasSubstr("AFTER: //formal:")));
  EXPECT_THAT(run.out, Not(HasSubstr("formal models: passed")));
}

// Without a BuildBuddy link the refusal is the same but for it.
TEST_F(FormalModelsTest, AFailedModelOfARunWithNoLinkIsRefused) {
  Touch({"formal/m.tla"});
  Expects(1,
          absl::StrCat("history gate: REFUSED: manual formal model checks fail "
                       "at ",
                       Short(), ": ", kViewB, "; fix: run `bazel test "),
          Tests(absl::StrCat("//formal:m.tla=", kViewB),
                {{"FAKE_FORMAL_FAIL", std::string(kViewB)}}));
}

// A model that fails and a test of the tree that fails are both refused, each
// in its own words.
TEST_F(FormalModelsTest, AFailedModelAndAFailedTestAreBothRefused) {
  Touch({"formal/m.tla"});
  Result run = Expects(1, Failed(kViewB, kViewB),
                       Invocation({{"FAKE_FORMAL_TESTS",
                                    absl::StrCat("//formal:m.tla=", kViewB)},
                                   {"FAKE_FORMAL_FAIL", std::string(kViewB)},
                                   {"TREE_FAIL", "//x:every_test"}}));
  EXPECT_THAT(run.out, HasSubstr("history gate: REFUSED: AFTER: "
                                 "//x:every_test fails at "));
}

// A model Bazel reports no verdict for (a filter or a skip left it out) is no
// pass.
TEST_F(FormalModelsTest, AModelWithNoVerdictLineIsNoVerdict) {
  Touch({"formal/m.tla"});
  Expects(2,
          absl::StrCat("the manual formal test ", kViewA,
                       " has no verdict in AFTER's run at "),
          Tests(absl::StrCat("//formal:m.tla=", kViewA),
                {{"FAKE_VERDICTS", absl::StrCat(kViewA, "=none")}}));
}

// A passing model served from Bazel's cache is a pass.
TEST_F(FormalModelsTest, AModelServedFromTheCacheIsAPass) {
  Touch({"formal/m.tla"});
  Result run =
      Succeeds({formal_base_, "HEAD"},
               Tests(absl::StrCat("//formal:m.tla=", kViewA),
                     {{"FAKE_VERDICTS", absl::StrCat(kViewA, "=cached")}}));
  EXPECT_THAT(run.out, HasSubstr(absl::StrCat("history gate: formal models: "
                                              "passed: ",
                                              kViewA, "\n")));
}

TEST_F(FormalModelsTest, EveryFailedTestIsNamed) {
  Touch({"formal/m.tla"});
  Expects(
      1,
      Failed(absl::StrCat(kViewA, ", ", kViewB),
             absl::StrCat(kViewA, " ", kViewB)),
      Invocation({{"FAKE_FORMAL_TESTS",
                   absl::StrCat("//formal:m.tla=", kViewA, ",", kViewB)},
                  {"FAKE_FORMAL_FAIL", absl::StrCat(kViewA, " ", kViewB)}}));
}

// Bazel's exit 3 with no failed test in its summary still refuses: no name
// says which test of the run it was.
TEST_F(FormalModelsTest, AFailureWithNoNamedTestStillRefuses) {
  Touch({"formal/m.tla"});
  Expects(1,
          absl::StrCat("history gate: REFUSED: AFTER: a test of the tree "
                       "fails at ",
                       Short(), "\n"),
          Tests(absl::StrCat("//formal:m.tla=", kViewA),
                {{"FAKE_FORMAL_STATUS", "3"}}));
}

// Any other exit of the run is no verdict, and so is a query that fails.
TEST_F(FormalModelsTest, AnyOtherExitOfTheRunIsNoVerdict) {
  Touch({"formal/m.tla"});
  Expects(2, "the tests gave no verdict at ",
          Tests(absl::StrCat("//formal:m.tla=", kViewA),
                {{"FAKE_FORMAL_STATUS", "1"}}));
}

TEST_F(FormalModelsTest, ARunWithNoKeyNamesTheRemedy) {
  Touch({"formal/m.tla"});
  Expects(2, "no BuildBuddy key: run with --local",
          Tests(absl::StrCat("//formal:m.tla=", kViewA),
                {{"FAKE_FORMAL_STATUS", "1"},
                 {"FAKE_FORMAL_OUT",
                  "ERROR: PERMISSION_DENIED: Missing API "
                  "key"}}));
}

TEST_F(FormalModelsTest, AQueryThatFailsIsNoVerdict) {
  Touch({"formal/m.tla"});
  Expects(2, "the manual formal tests cannot be listed at ",
          {{"FAKE_FORMAL_QUERY_STATUS", "7"}});
}

// CI's modes run no AFTER and none of this: the range is no landing pass.
TEST_F(FormalModelsTest, CiModesSayTheyRunNoneOfIt) {
  Touch({"formal/m.tla"});
  Git({"update-ref", "refs/remotes/origin/main", formal_base_});
  Result run = Succeeds({"--pushed", formal_base_, "HEAD"},
                        Tests(absl::StrCat("//formal:m.tla=", kViewA)));
  EXPECT_THAT(run.out, HasSubstr("history gate: formal models: not run in "
                                 "CI's modes\n"));
  EXPECT_EQ(Log(".formal"), "");
}

// With --local the one whole-tree invocation holds them, in the local
// configuration.
TEST_F(FormalModelsTest, LocalRunsThemInTheWholeRunWithLocalConfig) {
  Touch({"formal/m.tla"});
  Succeeds({"--local", formal_base_, "HEAD"},
           Tests(absl::StrCat("//formal:m.tla=", kViewA)));
  EXPECT_THAT(Log(".formal"), HasSubstr(" --config=local "));
  EXPECT_THAT(Log(".formal"), Not(HasSubstr("--config=remote")));
  EXPECT_THAT(Log(".formal"), HasSubstr(absl::StrCat(
                                  " -- //x:every_test //... ", kViewA, "\n")));
  EXPECT_EQ(Count(Log(".formal"), "--keep_going"), 1u);
  ExpectEveryBazelLocal();
}

// Targets of formal/ that Bazel cannot list, or a git that cannot list the
// files the range changed there, give no verdict.
TEST_F(FormalModelsTest, ATargetListThatFailsIsNoVerdict) {
  Touch({"formal/m.tla"});
  Expects(2, "the targets of formal cannot be listed at TIP ",
          {{"FAKE_TARGETS_STATUS", "7"}});
}

TEST_F(FormalModelsTest, AGitThatFailsToListTheFilesIsNoVerdict) {
  Touch({"formal/m.tla"});
  absl::StatusOr<std::string> git = ResolveProgram("git", ScriptEnv("PATH"));
  absl::StatusOr<std::string> python =
      ResolveProgram("python3", ScriptEnv("PATH"));
  ASSERT_THAT(git, IsOk());
  ASSERT_THAT(python, IsOk());
  std::string directory = absl::StrCat(root_, "/failing_git");
  Run("mkdir", {directory});
  ASSERT_THAT(ScriptWriteFile(absl::StrCat(directory, "/git"),
                              absl::StrCat("#!", *python, R"py(
import os, sys
if "formal/" in sys.argv:
    sys.exit(128)
os.execv(")py",
                                           *git, R"py(", [")py", *git,
                                           R"py("] + sys.argv[1:])
)py")),
              IsOk());
  Run("chmod", {"+x", absl::StrCat(directory, "/git")});
  Expects(2,
          absl::StrCat("history gate: `git diff --name-only ",
                       formal_base_.substr(0, kShortId), " ", Short(),
                       " -- formal/` failed (exit 128); fix: run the gate "
                       "again"),
          {{"PATH", absl::StrCat(directory, ":", ScriptEnv("PATH"))}});
}

TEST_F(FormalModelsTest, ASigtermWhileTheTargetsAreListedEndsTheGate) {
  Touch({"formal/m.tla"});
  ExpectSignalEnds("TERM", kSigtermExit, {formal_base_, "HEAD"},
                   {{"FAKE_TARGETS_HANG", "1"}});
}

// A model in a package below formal/ is found by its own label, in the same
// query as the others.
TEST_F(FormalModelsTest, AModelOfASubpackageRunsItsDependents) {
  Touch({"formal/sub/s.tla", "formal/m.tla"});
  RunRange(Tests(
      absl::StrCat("//formal/sub:s.tla=", kViewB, " //formal:m.tla=", kViewA)));
  EXPECT_THAT(Log(".formal"),
              HasSubstr(Query("//formal/sub:s.tla //formal:m.tla")));
  EXPECT_THAT(Log(".formal"),
              HasSubstr(TestRun(absl::StrCat(kViewA, " ", kViewB))));
}

// The TLC rule and checker are every model's verdict path: a change to
// third_party/tlaplus/ runs every manual formal test.
TEST_F(FormalModelsTest, ACheckerChangeRunsEveryManualFormalTest) {
  Touch({"third_party/tlaplus/tlc.bzl"});
  RunRange(Tests(absl::StrCat("ALL=", kViewA, ",", kViewB)));
  EXPECT_THAT(Log(".formal"), HasSubstr("//formal/...))\n"));
  EXPECT_THAT(Log(".formal"),
              HasSubstr(TestRun(absl::StrCat(kViewA, " ", kViewB))));
}

// So is the pin of the TLC jar or of the community modules in MODULE.bazel,
// by its hash alone; the other calls of the file, and a comment inside the
// call, are not.
TEST_F(FormalModelsTest, AChangedHashOfTheJarRunsEveryManualFormalTest) {
  Change("a new jar", [&] { Put("MODULE.bazel", ModuleBazel("2", "1", "1")); });
  Forget();
  RunRange(Tests(absl::StrCat("ALL=", kViewA)));
  EXPECT_THAT(Log(".formal"), HasSubstr(TestRun(kViewA)));
}

TEST_F(FormalModelsTest, AChangedHashOfTheCommunityModulesRunsEveryTest) {
  Change("new modules",
         [&] { Put("MODULE.bazel", ModuleBazel("1", "2", "1")); });
  Forget();
  RunRange(Tests(absl::StrCat("ALL=", kViewA)));
  EXPECT_THAT(Log(".formal"), HasSubstr(TestRun(kViewA)));
}

TEST_F(FormalModelsTest, AnotherCallOfModuleBazelRunsNothing) {
  Change("another pin",
         [&] { Put("MODULE.bazel", ModuleBazel("1", "1", "2")); });
  Forget();
  Result run = RunRange();
  EXPECT_THAT(run.out, HasSubstr("history gate: formal models: ran nothing: "));
  EXPECT_EQ(Log(".formal"), "");
}

TEST_F(FormalModelsTest, ACommentInsideTheCallOfTheJarRunsNothing) {
  Change("a note", [&] {
    Replace("MODULE.bazel", "    name = \"tla2tools\",",
            "# a note\n    name = \"tla2tools\",");
  });
  Forget();
  RunRange();
  EXPECT_EQ(Log(".formal"), "");
}

// The file added or deleted by the range is a change to the pin as well.
TEST_F(FormalModelsTest, AModuleBazelAddedOrDeletedRunsEveryManualTest) {
  Branch("added", base_);
  Change("add", [&] { Put("MODULE.bazel", ModuleBazel("1", "1", "1")); });
  Forget();
  Succeeds({base_, "HEAD"}, Tests(absl::StrCat("ALL=", kViewA)));
  EXPECT_THAT(Log(".formal"), HasSubstr(TestRun(kViewA)));
  Checkout("formal");
  Change("delete", [&] { Remove({Path("MODULE.bazel")}); });
  Forget();
  RunRange(Tests(absl::StrCat("ALL=", kViewB)));
  EXPECT_THAT(Log(".formal"), HasSubstr(TestRun(kViewB)));
}

// A git that cannot show MODULE.bazel's change, or the file at a commit, is
// no verdict.
TEST_F(FormalModelsTest, AGitThatFailsToDiffModuleBazelIsNoVerdict) {
  Touch({"README.md"});
  Expects(2, "`git diff MODULE.bazel` failed (exit 128)",
          GitFailingWhen("\"MODULE.bazel\" in sys.argv"));
}

TEST_F(FormalModelsTest, AGitThatFailsToShowModuleBazelIsNoVerdict) {
  Change("a new jar", [&] { Put("MODULE.bazel", ModuleBazel("2", "1", "1")); });
  Forget();
  Expects(2, ":MODULE.bazel` failed (exit 128)",
          GitFailingWhen("sys.argv[1] == \"show\" and "
                         "sys.argv[2].endswith(\":MODULE.bazel\")"));
}

TEST_F(FormalModelsTest, AGitThatFailsToShowTheNewModuleBazelIsNoVerdict) {
  Branch("added", base_);
  Change("add", [&] { Put("MODULE.bazel", ModuleBazel("1", "1", "1")); });
  Forget();
  Expect(2, ":MODULE.bazel` failed (exit 128)", {base_, "HEAD"},
         GitFailingWhen("sys.argv[1] == \"show\" and "
                        "sys.argv[2].endswith(\":MODULE.bazel\")"));
}

// A file deleted from formal/ that a rule still names is a change to its
// dependents; one that no rule names changes none.
TEST_F(FormalModelsTest, ADeletedModelFileRunsItsDependents) {
  Change("delete", [&] { Remove({Path("formal/m.tla")}); });
  Forget();
  RunRange(Tests(absl::StrCat("//formal:m.tla=", kViewA),
                 {{"FAKE_TARGETS_EXTRA", "//formal:m.tla"}}));
  EXPECT_THAT(Log(".formal"), HasSubstr(Query("//formal:m.tla")));
  EXPECT_THAT(Log(".formal"), HasSubstr(TestRun(kViewA)));
}

TEST_F(FormalModelsTest, ADeletedModelFileNoRuleNamesRunsNothing) {
  Change("delete", [&] { Remove({Path("formal/m.tla")}); });
  Forget();
  Result run = RunRange(Tests(absl::StrCat("//formal:m.tla=", kViewA)));
  EXPECT_THAT(run.out, HasSubstr("ran nothing: no changed model file is "
                                 "named by a Bazel target"));
}

// A BUILD file of any name, in any package of formal/, changes the targets.
TEST_F(FormalModelsTest, APlainBuildFileRunsEveryManualFormalTest) {
  Touch({"formal/old/BUILD"});
  RunRange(Tests(absl::StrCat("ALL=", kViewA)));
  EXPECT_THAT(Log(".formal"), HasSubstr("//formal/...))\n"));
  EXPECT_THAT(Log(".formal"), HasSubstr(TestRun(kViewA)));
}

// Either quote and any spacing name the call; an indented comment inside it
// is no change.
TEST_F(FormalModelsTest, ARespelledCallIsStillTheCallOfThePin) {
  Change("respell", [&] {
    Replace("MODULE.bazel", "name = \"tla2tools\"", "name='tla2tools'");
  });
  std::string respelled = Rev("HEAD");
  Change("a new jar", [&] { Replace("MODULE.bazel", "\"1\"", "\"2\""); });
  Forget();
  Succeeds({respelled, "HEAD"}, Tests(absl::StrCat("ALL=", kViewA)));
  EXPECT_THAT(Log(".formal"), HasSubstr(TestRun(kViewA)));
}

TEST_F(FormalModelsTest, AnIndentedCommentInsideTheCallRunsNothing) {
  Change("a note", [&] {
    Replace("MODULE.bazel", "    name = \"tla2tools\",",
            "    # a note\n    name = \"tla2tools\",");
  });
  Forget();
  RunRange();
  EXPECT_EQ(Log(".formal"), "");
}

// A file deleted from formal/ that a rule still names makes Bazel fail the
// build, as a refusal that names the file; not as no verdict.
TEST_F(FormalModelsTest, ADeletedFileARuleStillNamesIsRefusedByName) {
  Change("delete", [&] { Remove({Path("formal/m.tla")}); });
  Forget();
  Expects(1,
          "history gate: REFUSED: a manual formal test cannot be built at " +
              Short() +
              ": //formal:m.tla is named by a rule but is not in the tree; "
              "fix: remove it from the rule, or restore the file\n",
          Tests(absl::StrCat("//formal:m.tla=", kViewA),
                {{"FAKE_TARGETS_EXTRA", "//formal:m.tla"},
                 {"FAKE_FORMAL_MISSING", "//formal:m.tla"}}));
}

// Another missing file breaks no model: it is the tree's build that fails.
TEST_F(FormalModelsTest, AMissingFileOfAnotherPackageIsTheBuildsFailure) {
  Touch({"formal/m.tla"});
  Result run = Expects(1,
                       absl::StrCat("history gate: REFUSED: the build "
                                    "of //... fails at ",
                                    Short()),
                       Tests(absl::StrCat("//formal:m.tla=", kViewA),
                             {{"FAKE_FORMAL_MISSING", "//dcfs:gone.cc"}}));
  EXPECT_THAT(run.out, Not(HasSubstr("a manual formal test cannot be built")));
}

TEST_F(FormalModelsTest, ASigtermWhileTheQueryRunsEndsTheGate) {
  Touch({"formal/m.tla"});
  ExpectSignalEnds("TERM", kSigtermExit, {formal_base_, "HEAD"},
                   {{"FAKE_FORMAL_QUERY_HANG", "1"}});
}

TEST_F(FormalModelsTest, ASigintWhileTheTestsRunEndsTheGate) {
  Touch({"formal/m.tla"});
  ExpectSignalEnds("INT", kSigintExit, {formal_base_, "HEAD"},
                   Tests(absl::StrCat("//formal:m.tla=", kViewA),
                         {{"FAKE_FORMAL_HANG", "1"}}));
}

// The kernel variants of the guest tests whose own source the range changed
// (history_gate_main.cc, KernelVariants): found by one query of the graph of
// the variants' dependencies, run as further labels of AFTER's first
// invocation. The fake of history_gate_fixtures.cc answers FAKE_VARIANTS (the
// variants) and FAKE_VARIANT_GRAPH (`FROM>TO` words) and logs the queries to
// .variants, the listing to .variantlisting and the run to .variantrun.
class KernelVariantsTest : public HistoryGateTest {
 protected:
  static constexpr std::string_view kA612 = "//test/qemu:a_test_6_12";
  static constexpr std::string_view kALatest = "//test/qemu:a_test_latest";
  static constexpr std::string_view kB612 = "//test/qemu:b_test_6_12";
  static constexpr std::string_view kASource = "//test/qemu:a_test.cc";
  static constexpr size_t kShortId = 12;
  // The limit, one more, and the number of the variant that two files reach.
  static constexpr size_t kLimit = 40;
  static constexpr size_t kOver = kLimit + 1;
  static constexpr size_t kShared = 7;

  void SetUp() override {
    HistoryGateTest::SetUp();
    Branch("variants", base_);
    Change("the tests", [&] {
      Put("test/qemu/a_test.cc", "// a\n");
      Put("test/qemu/b_test.cc", "// b\n");
      Put("test/qemu/helpers.h", "// helpers\n");
      Put("test/qemu/spinup_ratchet.txt", "1\n");
      Put("test/qemu/qemu_test.bzl", "# macros\n");
      Put("test/qemu/kernel_not_on.txt", "# rows\n");
      Put("test/README.md", "docs\n");
      Put("dcfs/testonly/BUILD.bazel", "# helpers\n");
      Put("bedrock/testonly/BUILD.bazel", "# helpers\n");
      Put("bedrock/testonly/files.h", "// files\n");
      Put("bedrock/testonly/facts.txt", "1\n");
      Put("fusewire/testonly/BUILD.bazel", "# helpers\n");
      Put("fusewire/testonly/shapes.txt", "1\n");
    });
    variants_base_ = Rev("HEAD");
    Forget();
  }

  void Forget() {
    ForgetLogs();
    Remove({absl::StrCat(log_, ".variants"),
            absl::StrCat(log_, ".variantlisting"),
            absl::StrCat(log_, ".variantrun"), absl::StrCat(log_, ".targets")});
  }

  std::string Short() { return Rev("HEAD").substr(0, kShortId); }

  Result RunRange(const Vars &extra = {}) {
    return Succeeds({variants_base_, "HEAD"}, extra);
  }

  Result Expects(int status, std::string_view want, const Vars &extra = {}) {
    return Expect(status, want, {variants_base_, "HEAD"}, extra);
  }

  // A commit that changes the files named, each with a line appended.
  void Touch(const std::vector<std::string> &files) {
    Change("a change", [&] {
      for (const std::string &file : files) Append(file, "# more\n");
    });
    Forget();
  }

  static Vars Fake(std::string_view variants, std::string_view graph,
                   Vars more = {}) {
    more.emplace_back("FAKE_VARIANTS", std::string(variants));
    more.emplace_back("FAKE_VARIANT_GRAPH", std::string(graph));
    return more;
  }

  // The graph of `a_test`: its variants and base depend on the binary, which
  // depends on a_test.cc and helpers.h.
  static std::string Graph() {
    return absl::StrCat(kA612, ">//test/qemu:a_bin ", kALatest,
                        ">//test/qemu:a_bin ", kB612,
                        ">//test/qemu:b_bin //test/qemu:a_bin>", kASource,
                        " //test/qemu:a_bin>//test/qemu:helpers.h "
                        "//test/qemu:b_bin>//test/qemu:b_test.cc "
                        "//test/qemu:b_bin>//test/qemu:helpers.h");
  }

  static std::string All() {
    return absl::StrCat(kA612, " ", kALatest, " ", kB612);
  }

  // The arguments of AFTER's first invocation after `//...`.
  static std::string TestRun(std::string_view variants) {
    return absl::StrCat(" ", kRemoteDownload, " -- ", "//x:every_test //... ",
                        variants, "\n");
  }

  std::string variants_base_;
};

TEST_F(KernelVariantsTest, NoTestSourceChangedRunsNothingAndQueriesNothing) {
  Touch({"test/qemu/BUILD.bazel", "test/qemu/qemu_test.bzl", "test/README.md",
         "dcfs/testonly/BUILD.bazel", "README.md"});
  Result run = RunRange(Fake(All(), Graph()));
  EXPECT_THAT(run.out, HasSubstr("history gate: kernel variants: ran nothing: "
                                 "no test source or data file under test/ or "
                                 "a testonly/ changed (BUILD files, .bzl and "
                                 ".md files do not count)\n"));
  EXPECT_EQ(Log(".variants"), "");
  EXPECT_EQ(Log(".variantrun"), "");
}

TEST_F(KernelVariantsTest, AChangedSourceRunsItsVariantsInAftersFirstRun) {
  Touch({"test/qemu/a_test.cc"});
  Result run = RunRange(Fake(All(), Graph()));
  EXPECT_THAT(Log(".variants"),
              HasSubstr("query --output=label attr(tags, "
                        "'dcfs-kernel-(6-12|7-3)', kind(\".*_test rule\", "
                        "//test/...))\n"));
  EXPECT_THAT(Log(".variants"),
              HasSubstr("query --output=graph --nograph:factored "
                        "--noimplicit_deps "
                        "filter(\"^//(test|bedrock|dcfs|fusewire)[:/]\", "
                        "deps(attr(tags, 'dcfs-kernel-(6-12|7-3)', "
                        "kind(\".*_test rule\", //test/...))))\n"));
  EXPECT_THAT(Log(".variantrun"),
              HasSubstr(TestRun(absl::StrCat(kA612, " ", kALatest))));
  EXPECT_EQ(Count(Log(".variantrun"), "--keep_going"), 1u);
  EXPECT_THAT(run.out, HasSubstr(absl::StrCat("history gate: kernel variants: "
                                              "passed: ",
                                              kA612, ", ", kALatest, "\n")));
  EXPECT_THAT(run.out, HasSubstr("history gate: time: kernel variants "));
  // Not in the run set nor in the list kept of it.
  EXPECT_THAT(Log(".runset"), Not(HasSubstr("//test/qemu:a_test_")));
}

TEST_F(KernelVariantsTest, ADataFileRunsItsVariantsToo) {
  Touch({"test/qemu/spinup_ratchet.txt"});
  RunRange(Fake(All(), absl::StrCat(Graph(), " ", kB612,
                                    ">//test/qemu:spinup_ratchet.txt")));
  EXPECT_THAT(Log(".variantrun"), HasSubstr(TestRun(kB612)));
}

// The helpers of the packages' tests run in guests as those of test/ do.
TEST_F(KernelVariantsTest, AFileInATestonlyDirectoryRunsItsVariantsToo) {
  Touch({"bedrock/testonly/facts.txt", "fusewire/testonly/shapes.txt"});
  RunRange(Fake(
      All(), absl::StrCat(Graph(), " ", kB612, ">//bedrock/testonly:facts.txt ",
                          kALatest, ">//fusewire/testonly:shapes.txt")));
  EXPECT_THAT(Log(".variantrun"),
              HasSubstr(TestRun(absl::StrCat(kALatest, " ", kB612))));
}

TEST_F(KernelVariantsTest, AFileNoTargetNamesRunsNothing) {
  Touch({"test/qemu/a_test.cc"});
  Result run = RunRange(
      Fake(All(), Graph(), {{"FAKE_UNDECLARED", std::string(kASource)}}));
  EXPECT_THAT(run.out,
              HasSubstr("history gate: kernel variants: ran nothing: no "
                        "changed test file is named by a Bazel target\n"));
  EXPECT_EQ(Log(".variants"), "");
}

// A directory with a MODULE.bazel is a module of its own, and Bazel says of its
// packages that they are deleted: no target of the tree names a file there.
TEST_F(KernelVariantsTest, AFileOfAnotherModuleRunsNothing) {
  Touch({"test/other/MODULE.bazel", "test/other/BUILD.bazel",
         "test/other/tool.cc"});
  Result run = RunRange(Fake(All(), Graph(),
                             {{"FAKE_TARGETS_FAIL_PACKAGE", "test/other"},
                              {"FAKE_UNDECLARED",
                               "//:test/other/MODULE.bazel "
                               "//:test/other/BUILD.bazel "
                               "//:test/other/tool.cc"}}));
  EXPECT_THAT(run.out,
              HasSubstr("history gate: kernel variants: ran nothing: no "
                        "changed test file is named by a Bazel target\n"));
}

TEST_F(KernelVariantsTest, AFileNoVariantDependsOnRunsNothingAndSaysSo) {
  Touch({"test/qemu/helpers.h"});
  Result run = RunRange(Fake(All(), absl::StrCat(kA612, ">//test/qemu:a_bin")));
  EXPECT_THAT(run.out, HasSubstr("history gate: kernel variants: ran nothing: "
                                 "no kernel variant depends on a changed "
                                 "file; AFTER runs the others\n"));
  EXPECT_EQ(Log(".variantrun"), "");
}

TEST_F(KernelVariantsTest, NoVariantAtAllIsSaid) {
  Touch({"test/qemu/a_test.cc"});
  Result run = RunRange();
  EXPECT_THAT(run.out, HasSubstr("history gate: kernel variants: ran nothing: "
                                 "Bazel lists no kernel variant at TIP"));
  EXPECT_THAT(Log(".variants"), Not(HasSubstr("--output=graph")));
}

// Only the scripts a test names itself bring its variants: every archive of
// scripts takes all of them as inputs.
TEST_F(KernelVariantsTest, AScriptBringsOnlyTheVariantsThatNameIt) {
  Touch({"test/qemu/guest/atime.sh"});
  std::string archive = "//test/qemu:scripts_atime_cpio";
  RunRange(Fake(
      All(), absl::StrCat(kA612, ">", archive, ".cpio.gz ", kB612, ">", archive,
                          ".cpio.gz ", kA612, ">//test/qemu:guest/atime.sh ",
                          archive, ".cpio.gz>", archive, " ", archive,
                          ">//test/qemu:make_scripts_archive ", archive,
                          ">//test/qemu:guest/atime.sh ", archive,
                          ">//test/qemu:guest/idle.sh")));
  EXPECT_THAT(Log(".variantrun"), HasSubstr(TestRun(kA612)));
}

// A variant list over the limit runs none of them, and the file is printed
// with the count and the command; it is the case too when the archives are
// not recognised (no edge to the tool).
std::string Many(size_t count) {
  std::string names;
  for (size_t n = 0; n < count; ++n) {
    absl::StrAppend(&names, n > 0 ? " " : "", "//test/qemu:v", n, "_6_12");
  }
  return names;
}

TEST_F(KernelVariantsTest, AFileOverTheLimitRunsNoneAndPrintsTheCommand) {
  Touch({"test/qemu/guest/atime.sh"});
  std::string archive = "//test/qemu:scripts_atime_cpio";
  std::string graph = absl::StrCat(archive, ">//test/qemu:guest/atime.sh");
  for (size_t n = 0; n < kOver; ++n) {
    absl::StrAppend(&graph, " //test/qemu:v", n, "_6_12>", archive);
  }
  Result run = RunRange(Fake(Many(kOver), graph));
  EXPECT_THAT(run.out,
              HasSubstr(absl::StrCat(
                  "history gate: kernel variants: NOT run for "
                  "//test/qemu:guest/atime.sh: ",
                  kOver, " variants depend on it (the limit is ", kLimit,
                  "); run them by hand: bazel test --config=remote "
                  "--skip_incompatible_explicit_targets $(bazel query "
                  "--output=label \"attr(tags, 'dcfs-kernel-(6-12|7-3)', "
                  "rdeps(//test/..., //test/qemu:guest/atime.sh))\")\n")));
  EXPECT_EQ(Log(".variantrun"), "");
  EXPECT_THAT(run.out, Not(HasSubstr("kernel variants: passed")));
}

TEST_F(KernelVariantsTest, ExactlyTheLimitRuns) {
  Touch({"test/qemu/a_test.cc"});
  std::string graph;
  for (size_t n = 0; n < kLimit; ++n) {
    absl::StrAppend(&graph, n > 0 ? " " : "", "//test/qemu:v", n, "_6_12>",
                    kASource);
  }
  Result run = RunRange(Fake(Many(kLimit), graph));
  EXPECT_THAT(run.out, Not(HasSubstr("NOT run")));
  EXPECT_THAT(Log(".variantrun"),
              HasSubstr(absl::StrCat("//test/qemu:v", kLimit - 1, "_6_12")));
}

// A variant that another file, under the limit, reaches still runs.
TEST_F(KernelVariantsTest, AVariantAnotherFileReachesStillRuns) {
  Touch({"test/qemu/a_test.cc", "test/qemu/helpers.h"});
  std::string shared = absl::StrCat("//test/qemu:v", kShared, "_6_12");
  std::string graph = absl::StrCat(shared, ">//test/qemu:helpers.h");
  for (size_t n = 0; n < kOver; ++n) {
    absl::StrAppend(&graph, " //test/qemu:v", n, "_6_12>", kASource);
  }
  Result run = RunRange(Fake(Many(kOver), graph));
  EXPECT_THAT(run.out, HasSubstr(absl::StrCat(
                           "NOT run for //test/qemu:a_test.cc: ", kOver, " ")));
  EXPECT_THAT(Log(".variantrun"), HasSubstr(TestRun(shared)));
}

// A variant Bazel would skip as incompatible with the platform is left out of
// AFTER's labels, by name: an explicit label of one would end the run.
TEST_F(KernelVariantsTest, AnIncompatibleVariantIsLeftOutByName) {
  Touch({"test/qemu/a_test.cc"});
  Result run = RunRange(
      Fake(All(), Graph(), {{"FAKE_INCOMPATIBLE", std::string(kALatest)}}));
  EXPECT_THAT(run.out, HasSubstr(absl::StrCat("history gate: kernel variants: "
                                              "left out, incompatible with "
                                              "the platform: ",
                                              kALatest, "\n")));
  EXPECT_THAT(Log(".variantrun"), HasSubstr(TestRun(kA612)));
  EXPECT_THAT(Log(".variantrun"), Not(HasSubstr(kALatest)));
  EXPECT_THAT(Log(".variantlisting"),
              HasSubstr("--skip_incompatible_explicit_targets"));
  EXPECT_THAT(Log(".variantlisting"), HasSubstr(absl::StrCat(" -- ", kA612)));
}

TEST_F(KernelVariantsTest, OnlyIncompatibleVariantsRunNothing) {
  Touch({"test/qemu/a_test.cc"});
  Result run = RunRange(
      Fake(All(), Graph(),
           {{"FAKE_INCOMPATIBLE", absl::StrCat(kA612, " ", kALatest)}}));
  EXPECT_THAT(run.out, HasSubstr("history gate: kernel variants: ran "
                                 "nothing: every variant found is "
                                 "left out above\n"));
  EXPECT_EQ(Log(".variantrun"), "");
}

// A test that would run, with no variant on a kernel, is named; nothing is
// refused.
TEST_F(KernelVariantsTest, ATestWithNoVariantOnAKernelIsNamed) {
  Change("a row", [&] {
    Put("test/qemu/kernel_not_on.txt", "# rows\n//test/qemu:a_test | 6_12\n");
  });
  variants_base_ = Rev("HEAD");
  Touch({"test/qemu/a_test.cc"});
  Result run = RunRange(Fake(
      All(), absl::StrCat(Graph(), " //test/qemu:a_test>//test/qemu:a_bin")));
  EXPECT_THAT(run.out, HasSubstr("history gate: kernel variants: "
                                 "//test/qemu:a_test has no variant on "
                                 "kernel 6_12 (test/qemu/kernel_not_on.txt) "
                                 "and depends on //test/qemu:a_test.cc: it "
                                 "does not run there\n"));
  EXPECT_THAT(Log(".variants"), HasSubstr("+ set(//test/qemu:a_test)"));
  EXPECT_THAT(Log(".variantrun"),
              HasSubstr(TestRun(absl::StrCat(kA612, " ", kALatest))));
}

TEST_F(KernelVariantsTest, ARowWhoseTestDependsOnNoChangedFileIsNotNamed) {
  Change("a row", [&] {
    Put("test/qemu/kernel_not_on.txt", "# rows\n//test/qemu:b_test | 6_12\n");
  });
  variants_base_ = Rev("HEAD");
  Touch({"test/qemu/a_test.cc"});
  Result run = RunRange(Fake(
      All(), absl::StrCat(Graph(), " //test/qemu:b_test>//test/qemu:b_bin")));
  EXPECT_THAT(run.out, Not(HasSubstr("has no variant on kernel")));
}

TEST_F(KernelVariantsTest, AFailedVariantRefusesByItsOwnNameWithTheCommand) {
  Touch({"test/qemu/a_test.cc"});
  Result run = Expects(
      1,
      absl::StrCat(
          "history gate: REFUSED: kernel variants fail at ", Short(), ": ",
          kALatest,
          " (https://x.example/invocation/7); the test fails on that kernel; "
          "fix: run `bazel test --config=remote ",
          kALatest,
          "` and fix the change or the test: it is fixed like any other red "
          "test (AGENTS.md)\n"),
      Fake(All(), Graph(),
           {{"FAKE_VARIANT_FAIL", std::string(kALatest)},
            {"FAKE_INVOCATION", "https://x.example/invocation/7"}}));
  EXPECT_THAT(run.out,
              Not(HasSubstr("AFTER: //test/qemu:a_test_latest fails")));
  EXPECT_THAT(run.out, Not(HasSubstr("kernel variants: passed")));
}

TEST_F(KernelVariantsTest, AVariantWithNoVerdictIsNoVerdict) {
  Touch({"test/qemu/a_test.cc"});
  Expects(
      2,
      absl::StrCat("the kernel variant ", kA612,
                   " has no verdict in AFTER's run at "),
      Fake(All(), Graph(), {{"FAKE_VERDICTS", absl::StrCat(kA612, "=none")}}));
}

TEST_F(KernelVariantsTest, AVariantServedFromTheCacheIsAPass) {
  Touch({"test/qemu/a_test.cc"});
  Result run = RunRange(Fake(
      All(), Graph(), {{"FAKE_VERDICTS", absl::StrCat(kA612, "=cached")}}));
  EXPECT_THAT(run.out, HasSubstr("history gate: kernel variants: passed: "));
}

TEST_F(KernelVariantsTest, AQueryThatFailsIsNoVerdict) {
  Touch({"test/qemu/a_test.cc"});
  Expects(2, "the kernel variants cannot be listed at TIP ",
          Fake(All(), Graph(), {{"FAKE_VARIANT_QUERY_STATUS", "7"}}));
  Expects(2, "the dependencies of the kernel variants cannot be listed at TIP ",
          Fake(All(), Graph(), {{"FAKE_VARIANT_GRAPH_STATUS", "7"}}));
}

TEST_F(KernelVariantsTest, AListingThatFailsIsNoVerdict) {
  Touch({"test/qemu/a_test.cc"});
  Expects(2, "cannot list the tests at ",
          Fake(All(), Graph(), {{"FAKE_VARIANT_LISTING_STATUS", "1"}}));
}

TEST_F(KernelVariantsTest, AGitThatFailsToListTheFilesIsNoVerdict) {
  Touch({"test/qemu/a_test.cc"});
  Expects(2,
          absl::StrCat("history gate: `git diff --name-only ",
                       variants_base_.substr(0, kShortId), " ", Short(),
                       " -- test/ bedrock/testonly/ dcfs/testonly/ "
                       "fusewire/testonly/` failed (exit 128); fix: run the "
                       "gate again"),
          GitFailingWhen("\"dcfs/testonly/\" in sys.argv"));
}

TEST_F(KernelVariantsTest, AGitThatFailsToShowTheNotOnRowsIsNoVerdict) {
  Touch({"test/qemu/a_test.cc"});
  Vars git = GitFailingWhen(
      "sys.argv[1] == \"show\" and "
      "sys.argv[2].endswith(\"kernel_not_on.txt\")");
  Expects(2, "test/qemu/kernel_not_on.txt` failed (exit 128)",
          Fake(All(), Graph(), git));
}

TEST_F(KernelVariantsTest, CiModesSayTheyRunNoneOfIt) {
  Touch({"test/qemu/a_test.cc"});
  Git({"update-ref", "refs/remotes/origin/main", variants_base_});
  Result run =
      Succeeds({"--pushed", variants_base_, "HEAD"}, Fake(All(), Graph()));
  EXPECT_THAT(run.out, HasSubstr("history gate: kernel variants: not run in "
                                 "CI's modes\n"));
  EXPECT_EQ(Log(".variants"), "");
}

TEST_F(KernelVariantsTest, LocalRunsThemInTheWholeRunWithLocalConfig) {
  Touch({"test/qemu/a_test.cc"});
  Succeeds({"--local", variants_base_, "HEAD"}, Fake(All(), Graph()));
  EXPECT_THAT(Log(".variantrun"), HasSubstr(" --config=local "));
  EXPECT_THAT(Log(".variantrun"), Not(HasSubstr("--config=remote")));
  EXPECT_THAT(Log(".variantlisting"), HasSubstr(" --config=local "));
  EXPECT_THAT(Log(".variants"), HasSubstr("query --config=local "));
  ExpectEveryBazelLocal();
}

// The graph of an archive of scripts that takes `lib.sh` and `atime.sh`, with
// a_test's variant naming atime.sh itself.
std::string ArchiveGraph(std::string_view tool = "make_scripts_archive") {
  std::string archive = "//test/qemu:scripts_atime_cpio";
  return absl::StrCat(
      "//test/qemu:a_test_6_12>", archive, ".cpio.gz //test/qemu:b_test_6_12>",
      archive, ".cpio.gz ",
      "//test/qemu:a_test_6_12>//test/qemu:guest/atime.sh ", archive,
      ".cpio.gz>", archive, " ", archive, ">//test/qemu:", tool, " ", archive,
      ">//test/qemu:guest/atime.sh ", archive, ">//test/qemu:guest/lib.sh");
}

// A script that other scripts source has no edge of a test's own: it is said,
// not read as "no variant depends on it".
TEST_F(KernelVariantsTest, ASourcedScriptIsNamedAndTheNightRunsItsVariants) {
  Touch({"test/qemu/guest/lib.sh"});
  Result run = RunRange(Fake(All(), ArchiveGraph()));
  EXPECT_THAT(run.out,
              HasSubstr("history gate: kernel variants: NOT run for "
                        "//test/qemu:guest/lib.sh: a script that other "
                        "scripts source; the night runs its variants\n"));
  EXPECT_THAT(run.out, HasSubstr("history gate: kernel variants: ran nothing: "
                                 "the changed files are named above\n"));
  EXPECT_THAT(run.out, Not(HasSubstr("no kernel variant depends")));
  EXPECT_EQ(Log(".variantrun"), "");
}

TEST_F(KernelVariantsTest, ATestsOwnScriptIsNotSaidToBeSourced) {
  Touch({"test/qemu/guest/atime.sh"});
  Result run = RunRange(Fake(All(), ArchiveGraph()));
  EXPECT_THAT(run.out, Not(HasSubstr("a script that other scripts source")));
  EXPECT_THAT(Log(".variantrun"), HasSubstr(TestRun(kA612)));
}

// A graph in which the archives are not recognised leaves the script over the
// limit or with its tests: it never reads as sourced.
TEST_F(KernelVariantsTest, AScriptInAnUnrecognisedArchiveIsNotSaidSourced) {
  Touch({"test/qemu/guest/lib.sh"});
  Result run = RunRange(Fake(All(), ArchiveGraph("another_tool")));
  EXPECT_THAT(run.out, Not(HasSubstr("a script that other scripts source")));
  EXPECT_THAT(Log(".variantrun"),
              HasSubstr(TestRun(absl::StrCat(kA612, " ", kB612))));
}

// A variant of a test that only the night runs is left to the night, which runs
// it too: the gate runs that test on no kernel.
TEST_F(KernelVariantsTest, AVariantOfANightOnlyTestIsLeftToTheNight) {
  Touch({"test/qemu/a_test.cc"});
  Result run = RunRange(
      Fake(All(), Graph(), {{"FAKE_VARIANT_NIGHT", std::string(kALatest)}}));
  std::string said = absl::StrCat(
      "history gate: kernel variants: left to the night, which alone runs "
      "their test: ",
      kALatest, "\n");
  EXPECT_THAT(run.out, HasSubstr(said));
  EXPECT_THAT(run.out, HasSubstr(absl::StrCat(said, "history gate: PASSED ")))
      << "said again before the pass";
  EXPECT_THAT(Log(".variantrun"), HasSubstr(TestRun(kA612)));
  EXPECT_THAT(Log(".variantrun"), Not(HasSubstr(kALatest)));
  EXPECT_THAT(Log(".variants"),
              HasSubstr("query --output=label attr(tags, 'dcfs-night-only', "
                        "attr(tags, 'dcfs-kernel-(6-12|7-3)', "
                        "kind(\".*_test rule\", //test/...)))\n"));
}

TEST_F(KernelVariantsTest, LocalLeavesThemToTheNightToo) {
  Touch({"test/qemu/a_test.cc"});
  Succeeds(
      {"--local", variants_base_, "HEAD"},
      Fake(All(), Graph(), {{"FAKE_VARIANT_NIGHT", std::string(kALatest)}}));
  EXPECT_THAT(Log(".variantrun"), HasSubstr(kA612));
  EXPECT_THAT(Log(".variantrun"), Not(HasSubstr(kALatest)));
}

TEST_F(KernelVariantsTest, OnlyVariantsOfNightOnlyTestsRunNothing) {
  Touch({"test/qemu/a_test.cc"});
  Result run = RunRange(
      Fake(All(), Graph(),
           {{"FAKE_VARIANT_NIGHT", absl::StrCat(kA612, " ", kALatest)}}));
  EXPECT_THAT(run.out, HasSubstr("history gate: kernel variants: ran nothing: "
                                 "every variant found is left out above\n"));
  EXPECT_EQ(Log(".variantrun"), "");
}

TEST_F(KernelVariantsTest, AQueryForTheNightsVariantsThatFailsIsNoVerdict) {
  Touch({"test/qemu/a_test.cc"});
  Expects(2, "the kernel variants of night-only tests",
          Fake(All(), Graph(), {{"FAKE_VARIANT_NIGHT_STATUS", "7"}}));
}

// A variant tagged no-remote-exec gets no verdict in the remote part, so it is
// left out by name with the command that runs it here.
TEST_F(KernelVariantsTest, AVariantThatRunsOnlyHereIsLeftOutByName) {
  Touch({"test/qemu/a_test.cc"});
  Result run = RunRange(
      Fake(All(), Graph(), {{"FAKE_VARIANT_LOCAL", std::string(kALatest)}}));
  EXPECT_THAT(
      run.out,
      HasSubstr(absl::StrCat(
          "history gate: kernel variants: left out, runs only on this machine "
          "(tagged no-remote-exec): ",
          kALatest, "; run it by hand: bazel test --config=local ", kALatest,
          "\n")));
  EXPECT_THAT(Log(".variantrun"), HasSubstr(TestRun(kA612)));
  EXPECT_THAT(Log(".variantrun"), Not(HasSubstr(kALatest)));
  EXPECT_THAT(Log(".variants"),
              HasSubstr("query --output=label attr(tags, 'no-remote-exec', "
                        "attr(tags, 'dcfs-kernel-(6-12|7-3)', "
                        "kind(\".*_test rule\", //test/...)))\n"));
}

TEST_F(KernelVariantsTest, WithLocalAVariantThatRunsOnlyHereRunsInTheWholeRun) {
  Touch({"test/qemu/a_test.cc"});
  Succeeds(
      {"--local", variants_base_, "HEAD"},
      Fake(All(), Graph(), {{"FAKE_VARIANT_LOCAL", std::string(kALatest)}}));
  EXPECT_THAT(Log(".variants"), Not(HasSubstr("no-remote-exec")));
  EXPECT_THAT(Log(".variantrun"), HasSubstr(kALatest));
}

TEST_F(KernelVariantsTest, EveryVariantThatRunsOnlyHereRunsNothing) {
  Touch({"test/qemu/a_test.cc"});
  Result run = RunRange(
      Fake(All(), Graph(),
           {{"FAKE_VARIANT_LOCAL", absl::StrCat(kA612, " ", kALatest)}}));
  EXPECT_THAT(run.out, HasSubstr("history gate: kernel variants: ran nothing: "
                                 "every variant found is left out above\n"));
  EXPECT_EQ(Log(".variantrun"), "");
}

// A file directly under test/ is in the root package, which holds it as any
// package does.
TEST_F(KernelVariantsTest, AFileOfTheRootPackageIsFoundByItsLabel) {
  Change("data", [&] { Put("test/data.txt", "1\n"); });
  variants_base_ = Rev("HEAD");
  Touch({"test/data.txt"});
  RunRange(Fake(All(), absl::StrCat(kA612, ">//:test/data.txt")));
  EXPECT_THAT(Log(".variantrun"), HasSubstr(TestRun(kA612)));
}

// A graph that is no whole one never reads as "no variant depends on the
// file": it is no verdict.
TEST_F(KernelVariantsTest, AnEmptyGraphIsNoVerdict) {
  Touch({"test/qemu/a_test.cc"});
  Expects(2,
          "the dependencies of the kernel variants are incomplete at TIP "
          "(no node for ",
          Fake(All(), "", {{"FAKE_VARIANT_GRAPH_EMPTY", "1"}}));
}

TEST_F(KernelVariantsTest, AGraphWithoutAVariantIsNoVerdictNamingIt) {
  Touch({"test/qemu/a_test.cc"});
  Expects(
      2,
      absl::StrCat("the dependencies of the kernel variants are "
                   "incomplete at TIP (no node for ",
                   kB612, ");"),
      Fake(All(), Graph(), {{"FAKE_VARIANT_GRAPH_OMIT", std::string(kB612)}}));
}

// The lines that say what did not run stand again just before the pass.
TEST_F(KernelVariantsTest, WhatDidNotRunIsSaidAgainBeforeThePass) {
  Touch({"test/qemu/guest/lib.sh", "test/qemu/guest/atime.sh"});
  std::string graph = ArchiveGraph();
  for (size_t n = 0; n < kOver; ++n) {
    absl::StrAppend(&graph, " //test/qemu:v", n,
                    "_6_12>//test/qemu:guest/atime.sh");
  }
  Result run = RunRange(Fake(absl::StrCat(All(), " ", Many(kOver)), graph));
  std::vector<std::string> lines = absl::StrSplit(run.out, '\n');
  std::vector<std::string> said;
  size_t pass = lines.size();
  for (size_t n = 0; n < lines.size(); ++n) {
    if (absl::StartsWith(lines[n], "history gate: kernel variants: NOT run")) {
      said.push_back(lines[n]);
    }
    if (absl::StartsWith(lines[n], "history gate: PASSED ")) pass = n;
  }
  ASSERT_EQ(said.size(), 4u) << run.out;
  ASSERT_LT(pass, lines.size()) << run.out;
  EXPECT_EQ(said[0], said[2]);
  EXPECT_EQ(said[1], said[3]);
  EXPECT_EQ(lines[pass - 2], said[2]);
  EXPECT_EQ(lines[pass - 1], said[3]);
  EXPECT_THAT(said[2], HasSubstr("bazel test --config=remote"));
}

// Each gate keeps one line of what the stage did: the variants it ran, the
// seconds it took and the ones that failed, in the common directory of the
// repository (and of --record-in), beside the passes.
TEST_F(KernelVariantsTest, TheStageKeepsALineOfWhatItDid) {
  Touch({"test/qemu/a_test.cc"});
  std::string record = absl::StrCat(
      Trim(Git({"rev-parse", "--path-format=absolute", "--git-common-dir"})),
      "/dcfs-history-gate/kernel_variants.log");
  Expects(1, "kernel variants fail at ",
          Fake(All(), Graph(), {{"FAKE_VARIANT_FAIL", std::string(kALatest)}}));
  std::string range = absl::StrCat(variants_base_, "..", Rev("HEAD"));
  std::string failed = ReadOrEmpty(record);
  EXPECT_THAT(failed,
              HasSubstr(absl::StrCat("Z ", range, " variants=2 seconds=")));
  EXPECT_THAT(failed, HasSubstr(absl::StrCat(" failed=", kALatest, "\n")));
  RunRange(Fake(All(), Graph()));
  std::string both = ReadOrEmpty(record);
  EXPECT_THAT(both, HasSubstr(failed));
  EXPECT_EQ(Count(both, " failed=none\n"), 1u);
  EXPECT_EQ(Count(both, "\n"), 2u);
}

TEST_F(KernelVariantsTest, ARangeThatQueriedNothingKeepsNoLine) {
  Touch({"README.md"});
  RunRange(Fake(All(), Graph()));
  EXPECT_EQ(
      ReadOrEmpty(absl::StrCat(Trim(Git({"rev-parse", "--path-format=absolute",
                                         "--git-common-dir"})),
                               "/dcfs-history-gate/kernel_variants.log")),
      "");
}

// With --local the commands are the local configuration's.
TEST_F(KernelVariantsTest, LocalSaysTheLocalCommandForAFailedVariant) {
  Touch({"test/qemu/a_test.cc"});
  Expect(1,
         absl::StrCat("; the test fails on that kernel; fix: run `bazel test "
                      "--config=local ",
                      kALatest, "` and fix the change or the test"),
         {"--local", variants_base_, "HEAD"},
         Fake(All(), Graph(), {{"FAKE_VARIANT_FAIL", std::string(kALatest)}}));
}

TEST_F(KernelVariantsTest, LocalSaysTheLocalCommandForAFileOverTheLimit) {
  Touch({"test/qemu/a_test.cc"});
  std::string graph;
  for (size_t n = 0; n < kOver; ++n) {
    absl::StrAppend(&graph, n > 0 ? " " : "", "//test/qemu:v", n, "_6_12>",
                    kASource);
  }
  Result run =
      Succeeds({"--local", variants_base_, "HEAD"}, Fake(Many(kOver), graph));
  EXPECT_THAT(run.out, HasSubstr(absl::StrCat(
                           "NOT run for //test/qemu:a_test.cc: ", kOver,
                           " variants depend on it (the limit is ", kLimit,
                           "); run them by hand: bazel test --config=local "
                           "--skip_incompatible_explicit_targets $(")));
}

// A query for the variants that run only here that fails is no verdict.
TEST_F(KernelVariantsTest, AQueryForTheVariantsThatRunOnlyHereFailsNoVerdict) {
  Touch({"test/qemu/a_test.cc"});
  Expects(2, "the kernel variants that run only here cannot be listed at TIP (",
          Fake(All(), Graph(), {{"FAKE_VARIANT_LOCAL_STATUS", "7"}}));
}

// More than three missing nodes are three names and the count of the rest.
TEST_F(KernelVariantsTest, ManyMissingNodesAreThreeNamesAndTheCount) {
  constexpr size_t kMissing = 5;
  Touch({"test/qemu/a_test.cc"});
  Expects(
      2,
      "the dependencies of the kernel variants are incomplete at TIP (no "
      "node for //test/qemu:v0_6_12, //test/qemu:v1_6_12, "
      "//test/qemu:v2_6_12 and 2 more);",
      Fake(Many(kMissing), "", {{"FAKE_VARIANT_GRAPH_OMIT", Many(kMissing)}}));
}

// A package whose targets Bazel cannot list is no verdict.
TEST_F(KernelVariantsTest, ATargetListThatFailsIsNoVerdict) {
  Touch({"test/qemu/spinup_ratchet.txt"});
  Expects(2, "the targets of test/qemu cannot be listed at TIP ",
          Fake(All(), Graph(), {{"FAKE_TARGETS_STATUS", "7"}}));
}

// A line that cannot be kept is said, and the gate goes on.
TEST_F(KernelVariantsTest, ALineThatCannotBeKeptIsSaidAndJudgesNothing) {
  Touch({"test/qemu/a_test.cc"});
  std::string log = absl::StrCat(
      Trim(Git({"rev-parse", "--path-format=absolute", "--git-common-dir"})),
      "/dcfs-history-gate/kernel_variants.log");
  Run("mkdir", {"-p", log});
  Result run = RunRange(Fake(All(), Graph()));
  EXPECT_THAT(run.out, HasSubstr(absl::StrCat("history gate: cannot keep the "
                                              "line of the kernel variants "
                                              "in ",
                                              log)));
  EXPECT_THAT(run.out, HasSubstr("history gate: kernel variants: passed: "));
}

TEST_F(KernelVariantsTest, ASigtermWhileTheVariantsAreListedEndsTheGate) {
  Touch({"test/qemu/a_test.cc"});
  ExpectSignalEnds("TERM", kSigtermExit, {variants_base_, "HEAD"},
                   Fake(All(), Graph(), {{"FAKE_VARIANT_QUERY_HANG", "1"}}));
}

TEST_F(KernelVariantsTest, ASigintWhileTheGraphIsReadEndsTheGate) {
  Touch({"test/qemu/a_test.cc"});
  ExpectSignalEnds("INT", kSigintExit, {variants_base_, "HEAD"},
                   Fake(All(), Graph(), {{"FAKE_VARIANT_GRAPH_HANG", "1"}}));
}

TEST_F(KernelVariantsTest, ASighupWhileTheListingRunsEndsTheGate) {
  Touch({"test/qemu/a_test.cc"});
  ExpectSignalEnds("HUP", kSighupExit, {variants_base_, "HEAD"},
                   Fake(All(), Graph(), {{"FAKE_VARIANT_LISTING_HANG", "1"}}));
}

// The scratch directories of stopped gates (history_gate_main.cc,
// RemoveStaleScratch): /tmp holds them, and a gate removes those whose owner is
// gone. The directories the cases plant there have names of their own, and
// any gate that runs removes a stale one, so a case asserts only on the ones
// that must stay, and that a stale one is gone.
class ScratchCleanupTest : public HistoryGateTest {
 protected:
  void SetUp() override {
    HistoryGateTest::SetUp();
    Branch("scratch_cleanup", base_);
    Append("README.md", "more\n");
    Commit("docs", kNoCoAuthor);
  }

  void TearDown() override {
    for (const std::string &path : planted_) Remove({path});
    HistoryGateTest::TearDown();
  }

  // A directory of the name a gate's scratch directory has, with no owner
  // file.
  std::string Plant() {
    std::string directory =
        Trim(Run("mktemp", {"-d", "/tmp/history_gate_scratch.XXXXXX"}));
    planted_.push_back(directory);
    return directory;
  }

  // The same, which holds `owner` in its owner file.
  std::string Plant(const std::string &owner) {
    std::string directory = Plant();
    EXPECT_THAT(ScriptWriteFile(absl::StrCat(directory, "/gate.pid"), owner),
                IsOk());
    return directory;
  }

  // The pid of this process: the first word of /proc/self/stat.
  static int OwnPid() {
    std::string text = ReadOrEmpty("/proc/self/stat");
    int pid = 0;
    EXPECT_TRUE(absl::SimpleAtoi(text.substr(0, text.find(' ')), &pid));
    return pid;
  }

  // The start time (field 22 of /proc/PID/stat) of this process.
  static std::string StartedAt() {
    std::string text = ReadOrEmpty("/proc/self/stat");
    std::vector<std::string> fields = absl::StrSplit(
        absl::StripAsciiWhitespace(text.substr(text.rfind(')') + 1)), ' ');
    return fields.at(kStartedField);
  }

  static std::string Owner(int pid, std::string_view started) {
    return absl::StrCat(pid, " ", started, "\n");
  }

  bool Exists(const std::string &path) {
    return Exec("test", {"-e", path}, {}).code == 0;
  }

  // A pid no process has: above the kernel's largest.
  static constexpr int kNoProcess = 2147483647;
  static constexpr size_t kStartedField = 19;
  std::vector<std::string> planted_;
};

// A scratch directory whose owner is gone is removed, with what it holds.
TEST_F(ScratchCleanupTest, ADirectoryWhoseOwnerIsGoneIsRemoved) {
  std::string stale = Plant(Owner(kNoProcess, "1"));
  Run("mkdir", {absl::StrCat(stale, "/agents")});
  Succeeds({base_, "HEAD"});
  EXPECT_FALSE(Exists(stale));
}

// A process that has the pid but not the start time is another process: the
// pid was reused.
TEST_F(ScratchCleanupTest, ADirectoryWhosePidWasReusedIsRemoved) {
  std::string stale = Plant(Owner(OwnPid(), "1"));
  Succeeds({base_, "HEAD"});
  EXPECT_FALSE(Exists(stale));
}

TEST_F(ScratchCleanupTest, ADirectoryOfARunningGateStays) {
  std::string running = Plant(Owner(OwnPid(), StartedAt()));
  Succeeds({base_, "HEAD"});
  EXPECT_TRUE(Exists(running));
}

TEST_F(ScratchCleanupTest, ADirectoryWithNoOwnerFileStays) {
  std::string unknown = Plant();
  Succeeds({base_, "HEAD"});
  EXPECT_TRUE(Exists(unknown));
}

TEST_F(ScratchCleanupTest, AnOwnerFileThatSaysNothingUsableStays) {
  std::string damaged = Plant("not a pid\n");
  std::string cut = Plant(absl::StrCat(kNoProcess, "\n"));
  Succeeds({base_, "HEAD"});
  EXPECT_TRUE(Exists(damaged));
  EXPECT_TRUE(Exists(cut));
}

// A failure to read the owner file is said, and the directory stays.
TEST_F(ScratchCleanupTest, AnOwnerFileThatCannotBeReadStaysAndIsNamed) {
  std::string odd = Plant();
  Run("mkdir", {absl::StrCat(odd, "/gate.pid")});
  Result run = Succeeds({base_, "HEAD"});
  EXPECT_THAT(run.out, HasSubstr(absl::StrCat("scratch directory ", odd,
                                              " left alone: ")));
  EXPECT_TRUE(Exists(odd));
}

// Another name is none of the gate's to remove, whoever it belonged to.
TEST_F(ScratchCleanupTest, ADirectoryOfAnotherNameStays) {
  std::string other =
      Trim(Run("mktemp", {"-d", "/tmp/history_gate_other.XXXXXX"}));
  planted_.push_back(other);
  ASSERT_THAT(
      ScriptWriteFile(absl::StrCat(other, "/gate.pid"), Owner(kNoProcess, "1")),
      IsOk());
  Succeeds({base_, "HEAD"});
  EXPECT_TRUE(Exists(other));
}

// A link of that name is not followed to the directory it names, and the file
// is not either: nothing outside is removed.
TEST_F(ScratchCleanupTest, ALinkIsNeverFollowed) {
  std::string target = Plant(Owner(kNoProcess, "1"));
  // `outside` holds an owner file of a gone process, and a link names it.
  std::string outside =
      Trim(Run("mktemp", {"-d", absl::StrCat(root_, "/XXXXXX")}));
  ASSERT_THAT(ScriptWriteFile(absl::StrCat(outside, "/gate.pid"),
                              Owner(kNoProcess, "1")),
              IsOk());
  std::string link = absl::StrCat("/tmp/history_gate_scratch.link_", OwnPid());
  Run("ln", {"-s", outside, link});
  planted_.push_back(link);
  // A real directory whose owner file is a link to a file that names a gone
  // owner.
  std::string linked_file = Plant();
  Run("ln", {"-s", absl::StrCat(outside, "/gate.pid"),
             absl::StrCat(linked_file, "/gate.pid")});
  Succeeds({base_, "HEAD"});
  EXPECT_FALSE(Exists(target));
  EXPECT_TRUE(Exists(absl::StrCat(outside, "/gate.pid")));
  EXPECT_TRUE(Exists(link));
  EXPECT_TRUE(Exists(linked_file));
}

// A gate writes its own pid and start time where the next one finds them.
TEST_F(ScratchCleanupTest, AGateNamesItselfInItsOwnDirectory) {
  Succeeds({base_, "HEAD"});
  std::vector<std::string> owners =
      absl::StrSplit(Log(".owner"), '\n', absl::SkipEmpty());
  ASSERT_FALSE(owners.empty());
  for (const std::string &line : owners) {
    std::vector<std::string> sides = absl::StrSplit(line, " | ");
    ASSERT_EQ(sides.size(), 2u) << line;
    EXPECT_EQ(sides[0], sides[1]);
    EXPECT_NE(sides[0], "none");
  }
}

// The CPU group the gate asks systemd for (history_gate_main.cc, "the CPU
// group of a landing"): the fake busctl logs each call and "servers" stand in
// for the lane's Bazel servers.
class CpuGroupTest : public HistoryGateTest {
 protected:
  void SetUp() override {
    HistoryGateTest::SetUp();
    Branch("cpu_group", base_);
    Append("README.md", "more\n");
    Commit("docs", kNoCoAuthor);
    Git({"update-ref", "refs/remotes/origin/main", base_});
  }

  // A server whose output base is reached by the checkout's link `link`
  // (empty: no link), started in `directory` (empty: the checkout), with its
  // pid file where Bazel writes it. Returns the pid file.
  std::string Server(std::string_view name, std::string_view link,
                     std::string_view directory = "") {
    std::string base = absl::StrCat(root_, "/ob_", name);
    Run("mkdir", {"-p", absl::StrCat(base, "/server")});
    if (!link.empty()) {
      Run("ln",
          {"-s", absl::StrCat(base, "/execroot/_main/", link), Path(link)});
    }
    std::string pid_file = absl::StrCat(base, "/server/server.pid.txt");
    servers_.push_back(absl::StrCat(
        directory.empty() ? repo_ : std::string(directory), "|", pid_file));
    return pid_file;
  }

  static std::string Pid(const std::string &pid_file) {
    return Trim(ReadOrEmpty(pid_file));
  }

  Vars ServerVars(const Vars &extra = {}) const {
    Vars vars = {{"FIXTURE_SERVERS", absl::StrJoin(servers_, ";")}};
    for (const auto &entry : extra) vars.push_back(entry);
    return vars;
  }

  // The gate, run with its servers started, and what it printed.
  Result Landing(const std::vector<std::string> &args, const Vars &extra = {},
                 std::string_view directory = "") {
    std::vector<std::string> run = {gate_};
    run.insert(run.end(), args.begin(), args.end());
    Result result = Exec(absl::StrCat(stub_, "/history_gate_run"), run,
                         ServerVars(extra), directory);
    EXPECT_EQ(result.code, 0) << result.out;
    return result;
  }

  // What each call of busctl was given, after its `ppid=` word.
  std::vector<std::string> Calls() {
    std::vector<std::string> calls;
    for (std::string_view line :
         absl::StrSplit(ReadOrEmpty(BusctlLog()), '\n', absl::SkipEmpty())) {
      calls.emplace_back(line);
    }
    return calls;
  }

  // The gate's pid, which the fake busctl logged as its parent.
  static std::string GateOf(const std::string &call) {
    std::string_view rest = call;
    absl::ConsumePrefix(&rest, "ppid=");
    return std::string(rest.substr(0, rest.find(' ')));
  }

  // The call that puts `pids` into the scope `scope` with `weight`: the
  // landing's beside the slice of the lanes, the one after it inside.
  static std::string Call(const std::string &gate, std::string_view scope,
                          const std::vector<std::string> &pids, int weight) {
    bool after = scope == "dcfs-after";
    std::string_view slice = after ? " Slice s app-dcfs_lanes.slice" : "";
    return absl::StrCat(
        "ppid=", gate,
        " --user --quiet --timeout=10 call org.freedesktop.systemd1 "
        "/org/freedesktop/systemd1 org.freedesktop.systemd1.Manager "
        "StartTransientUnit ssa(sv)a(sa(sv)) ",
        scope, "-", gate, ".scope fail ", after ? "3" : "2", " PIDs au ",
        pids.size(), " ", absl::StrJoin(pids, " "), " CPUWeight t ", weight,
        slice, " 0");
  }

  std::vector<std::string> servers_;
};

// --before-tests is no landing: no CPU group, no busctl call.
TEST_F(CpuGroupTest, BeforeTestsMakesNoGroup) {
  Server("a", "bazel-out");
  Result run = Landing({"--before-tests", base_, "HEAD"});
  EXPECT_THAT(run.out, HasSubstr("gate_exit=0"));
  EXPECT_THAT(run.out, Not(HasSubstr("CPU group")));
  EXPECT_THAT(Calls(), ::testing::IsEmpty());
}

TEST_F(CpuGroupTest, TheLandingMovesItselfAndBothServersAndThenThemOut) {
  std::string out = Server("a", "bazel-out");
  std::string coverage = Server("b", "bazel-coverage-out");
  Result run = Landing({base_, "HEAD"});
  EXPECT_THAT(run.out, HasSubstr("gate_exit=0"));
  EXPECT_THAT(run.out, HasSubstr("PASSED"));
  std::vector<std::string> calls = Calls();
  ASSERT_EQ(calls.size(), 2u) << absl::StrJoin(calls, "\n");
  std::string gate = GateOf(calls[0]);
  EXPECT_NE(gate, "");
  EXPECT_EQ(calls[0],
            Call(gate, "dcfs-landing", {gate, Pid(out), Pid(coverage)}, 300));
  EXPECT_EQ(calls[1], Call(gate, "dcfs-after", {Pid(out), Pid(coverage)}, 100));
  EXPECT_THAT(run.out, HasSubstr(absl::StrCat(
                           "history gate: CPU group dcfs-landing-", gate,
                           ".scope: itself, Bazel servers: 2")));
  // The verdict is the last word of the log, whatever the second call moves.
  EXPECT_THAT(run.out, Not(HasSubstr("dcfs-after-")));
}

// CI's modes ask for no group: CI's runners are not this machine.
TEST_F(CpuGroupTest, CiModesMakeNoCall) {
  Server("a", "bazel-out");
  for (std::string_view mode : {"--pushed", "--pull-request"}) {
    Result run = Landing({std::string(mode), base_, "HEAD"});
    EXPECT_THAT(run.out, HasSubstr("gate_exit=0")) << mode;
    EXPECT_THAT(run.out, Not(HasSubstr("CPU group"))) << mode;
  }
  EXPECT_THAT(Calls(), ::testing::IsEmpty());
}

// The gate of BASE, which the gate started hands over to, is born in the
// group: it asks for none, and the one that made it moves the servers out.
TEST_F(FakeBazelBuildsTest, TheGateOfBaseAsksForNoGroupOfItsOwn) {
  Result run =
      Exec(absl::StrCat(stub_, "/history_gate_run"), {gate_, fakebase_, "HEAD"},
           Built({{"PATH", absl::StrCat(stub_, ":", ScriptEnv("PATH"))}}));
  EXPECT_THAT(run.out, HasSubstr("gate_exit=0")) << run.out;
  std::string log = ReadOrEmpty(BusctlLog());
  EXPECT_EQ(CountLines(log, "dcfs-landing-"), 1u) << log;
  EXPECT_EQ(CountLines(log, "dcfs-after-"), 0u) << log;
}

// The links are in the checkout's top directory, wherever the gate is started.
TEST_F(CpuGroupTest, StartedBelowTheTopItMovesTheServersToo) {
  std::string out = Server("a", "bazel-out");
  Landing({base_, "HEAD"}, {}, Path("tools"));
  std::vector<std::string> calls = Calls();
  ASSERT_EQ(calls.size(), 2u) << absl::StrJoin(calls, "\n");
  std::string gate = GateOf(calls[0]);
  EXPECT_EQ(calls[0], Call(gate, "dcfs-landing", {gate, Pid(out)}, 300));
}

TEST_F(CpuGroupTest, AServerOfAnotherCheckoutIsLeftAlone) {
  Server("a", "bazel-out", root_);
  Landing({base_, "HEAD"});
  std::vector<std::string> calls = Calls();
  ASSERT_EQ(calls.size(), 1u) << absl::StrJoin(calls, "\n");
  EXPECT_EQ(calls[0],
            Call(GateOf(calls[0]), "dcfs-landing", {GateOf(calls[0])}, 300));
}

// A lane with no link, a link that names no output base, a base with no pid
// file, one with a pid file that holds no pid, and one whose process is gone:
// there is no server, and no error.
TEST_F(CpuGroupTest, WithNoServerItMovesOnlyItself) {
  Run("ln", {"-s", "/elsewhere", Path("bazel-coverage-out")});
  Landing({base_, "HEAD"});
  Run("rm", {Path("bazel-coverage-out")});
  Run("mkdir", {"-p", absl::StrCat(root_, "/ob_none")});
  Run("ln", {"-s", absl::StrCat(root_, "/ob_none/execroot/_main/bazel-out"),
             Path("bazel-out")});
  Landing({base_, "HEAD"});
  std::string pid_file = absl::StrCat(root_, "/ob_none/server/server.pid.txt");
  EXPECT_THAT(ScriptWriteFile(pid_file, "no pid\n"), IsOk());
  Landing({base_, "HEAD"});
  EXPECT_THAT(ScriptWriteFile(pid_file, "2147483646\n"), IsOk());
  Landing({base_, "HEAD"});
  std::vector<std::string> calls = Calls();
  ASSERT_EQ(calls.size(), 4u) << absl::StrJoin(calls, "\n");
  for (const std::string &call : calls) {
    EXPECT_EQ(call, Call(GateOf(call), "dcfs-landing", {GateOf(call)}, 300));
  }
}

TEST_F(CpuGroupTest, ALandingInsideAGroupAsksForNone) {
  Server("a", "bazel-out");
  Result run =
      Landing({base_, "HEAD"}, {{"HISTORY_GATE_SCOPE", "dcfs-landing-1"}});
  EXPECT_THAT(run.out, HasSubstr("PASSED"));
  EXPECT_THAT(Calls(), ::testing::IsEmpty());
}

// No group is a missed speed-up, never a verdict: the line says why, and the
// gate ends as it does without.
TEST_F(CpuGroupTest, AFailingCallIsOneLineAndChangesNoVerdict) {
  Server("a", "bazel-out");
  Vars fails = {{"FIXTURE_BUSCTL_FAIL", "Failed to connect to bus"}};
  Result run = Landing({base_, "HEAD"}, fails);
  EXPECT_THAT(run.out, HasSubstr("gate_exit=0"));
  EXPECT_EQ(CountLines(run.out, "history gate: no CPU group of its own: "), 2u)
      << run.out;
  EXPECT_EQ(CountLines(run.out, "busctl exited 1: Failed to connect to bus"),
            2u)
      << run.out;
  fails.emplace_back("TREE_STATUS", "3");
  run = Landing({base_, "HEAD"}, fails);
  EXPECT_THAT(run.out, HasSubstr("gate_exit=1"));
  fails.back().second = "1";
  run = Landing({base_, "HEAD"}, fails);
  EXPECT_THAT(run.out, HasSubstr("gate_exit=2"));
}

TEST_F(CpuGroupTest, WithNoBusctlItIsOneLineToo) {
  Run("rm", {absl::StrCat(stub_, "/busctl")});
  Result run = Landing({base_, "HEAD"});
  EXPECT_THAT(run.out, HasSubstr("gate_exit=0"));
  EXPECT_EQ(CountLines(run.out, "history gate: no CPU group of its own: "), 1u)
      << run.out;
}

// The bus is the user's, where the session's login put it, whether or not the
// shell that started the gate says so.
TEST_F(CpuGroupTest, TheCallKnowsTheUsersBusWhateverTheShellSays) {
  Landing({base_, "HEAD"});
  EXPECT_THAT(ReadOrEmpty(absl::StrCat(BusctlLog(), ".env")),
              HasSubstr(absl::StrCat("xdg=", root_, " bus=unix:path=", root_,
                                     "/no_bus\n")));
  Run("rm", {BusctlLog(), absl::StrCat(BusctlLog(), ".env")});
  Landing({base_, "HEAD"},
          {{"XDG_RUNTIME_DIR", ""}, {"DBUS_SESSION_BUS_ADDRESS", ""}});
  std::string env = ReadOrEmpty(absl::StrCat(BusctlLog(), ".env"));
  EXPECT_THAT(env, HasSubstr("xdg=/run/user/"));
  EXPECT_THAT(env, HasSubstr(" bus=unix:path=/run/user/"));
  EXPECT_THAT(env, HasSubstr("/bus\n"));
}

// A busctl that never answers is ended with the gate, by the signal.
TEST_F(CpuGroupTest, ASigtermWhileBusctlWaitsEndsTheGate) {
  ExpectSignalEnds("TERM", kSigtermExit, {base_, "HEAD"},
                   {{"FIXTURE_HANG", "busctl"}});
  EXPECT_EQ(Calls().size(), 1u);
}

// Whatever ends the gate, the servers that are still there leave the group it
// made; one that ended is left out, and with none there is no call.
TEST_F(CpuGroupTest, AnExitByAPassOrARefusalOrNoVerdictMovesTheServersOut) {
  std::string out = Server("a", "bazel-out");
  std::string coverage = Server("b", "bazel-coverage-out");
  size_t expected = 0;
  for (const Vars &extra :
       {Vars{}, Vars{{"TREE_STATUS", "3"}}, Vars{{"TREE_STATUS", "1"}}}) {
    Landing({base_, "HEAD"}, extra);
    std::vector<std::string> calls = Calls();
    ASSERT_EQ(calls.size(), expected + 2) << absl::StrJoin(calls, "\n");
    EXPECT_EQ(calls[expected + 1], Call(GateOf(calls[expected]), "dcfs-after",
                                        {Pid(out), Pid(coverage)}, 100));
    expected += 2;
  }
}

TEST_F(CpuGroupTest, ASigtermMovesTheServersOutToo) {
  std::string out = Server("a", "bazel-out");
  ExpectSignalEnds("TERM", kSigtermExit, {base_, "HEAD"},
                   ServerVars({{"FAKE_TEST_HANG", "1"}}));
  std::vector<std::string> calls = Calls();
  ASSERT_EQ(calls.size(), 2u) << absl::StrJoin(calls, "\n");
  EXPECT_EQ(calls[1], Call(GateOf(calls[0]), "dcfs-after", {Pid(out)}, 100));
}

TEST_F(CpuGroupTest, AServerThatEndedIsLeftOutAndNoneLeftIsNoCall) {
  std::string out = Server("a", "bazel-out");
  std::string coverage = Server("b", "bazel-coverage-out");
  Landing({base_, "HEAD"}, {{"FIXTURE_BUSCTL_KILL", out}});
  std::vector<std::string> calls = Calls();
  ASSERT_EQ(calls.size(), 2u) << absl::StrJoin(calls, "\n");
  EXPECT_EQ(calls[1],
            Call(GateOf(calls[0]), "dcfs-after", {Pid(coverage)}, 100));
  Run("rm", {BusctlLog()});
  servers_.erase(servers_.begin() + 1);
  Landing({base_, "HEAD"}, {{"FIXTURE_BUSCTL_KILL", out}});
  EXPECT_EQ(Calls().size(), 1u) << "a call was made with no server left";
}

}  // namespace
}  // namespace dcfs
