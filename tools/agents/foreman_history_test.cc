// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The history checks over real git repositories: a main repository with the
// checker scripts, a lane cloned from it, and a fake `bazel` that records where
// and how it ran.
#include "tools/agents/foreman_history.h"

#include <fcntl.h>
#include <sys/stat.h>
#include <sys/types.h>

#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "absl/strings/strip.h"
#include "dcfs/backing_syscalls.h"
#include "dcfs/fd.h"
#include "dcfs/syscalls.h"
#include "dcfs/testonly/assert_ok_and_assign.h"
#include "dcfs/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/process_runner.h"

namespace dcfs::foreman {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::StatusIs;
using ::testing::AllOf;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::Not;

// A commit_subjects.sh that says where it ran from and rejects a subject that
// does not start with a step number.
constexpr char kSubjectsScript[] = R"sh(#!/bin/bash
echo "from $(cd "$(dirname "$0")/../.." && pwd -P)"
bad=$(git log --format=%s "$1" | grep -v -E '^[0-9]+\.[0-9]+: ' || true)
if [ -n "$bad" ]; then echo "bad subject: $bad"; exit 1; fi
)sh";

class HistoryTest : public ::testing::Test {
 protected:
  HistoryTest() : runner_("/usr/bin:/bin") {}

  void SetUp() override {
    ASSERT_OK_AND_ASSIGN(root_, syscalls::mkdtemp("/tmp/history.XXXXXX"));
    main_ = root_ + "/main";
    lane_ = root_ + "/lane";
    gate_ = lane_ + ".gate";
    ASSERT_THAT(syscalls::mkdir(main_, 0755), IsOk());
    Git(main_, {"init", "-q", "-b", "main"});
    Configure(main_);
    ASSERT_THAT(syscalls::mkdir(main_ + "/.github", 0755), IsOk());
    ASSERT_THAT(syscalls::mkdir(main_ + "/.github/ci", 0755), IsOk());
    Write(main_, ".github/ci/commit_subjects.sh", kSubjectsScript, 0755);
    // Main's gate, which the checks run Bazel through: it
    // logs its arguments and execs the Bazel it names with no claim (the real
    // gate takes units of the host, which this test must not), and, as the
    // gate's main does for a Bazel it cannot run, prints
    // `bazel_gate: PROGRAM: ERROR` and exits 1. With a file named
    // gate_refuses it refuses at once. This one is not the real gate
    // (tools/agents/bazel_gate.py).
    ASSERT_THAT(syscalls::mkdir(main_ + "/tools", 0755), IsOk());
    ASSERT_THAT(syscalls::mkdir(main_ + "/tools/agents", 0755), IsOk());
    Write(main_, "tools/agents/bazel_gate.py",
          absl::StrCat("import os\nimport sys\n\nroot = \"", root_,
                       R"py("
with open(root + "/gate.log", "a") as log:
    log.write(" ".join(sys.argv[1:]) + "\n")
if (os.path.exists(root + "/gate_refuses") or
    (os.path.exists(root + "/gate_refuses_weakens") and
     "//tools:weakens_tool" in sys.argv)):
    print("bazel_gate: refusing to run " + sys.argv[1], file=sys.stderr)
    sys.exit(1)
try:
    os.execvp(sys.argv[1], sys.argv[1:])
except OSError as error:
    print("bazel_gate: %s: %s" % (sys.argv[1], error), file=sys.stderr)
    sys.exit(1)
)py"));
    Write(main_, "a.txt", "a\n");
    Git(main_, {"add", "."});
    Git(main_, {"commit", "-q", "-m", "1.0: base"});
    Git(root_, {"clone", "-q", main_, lane_});
    Configure(lane_);
    Git(lane_, {"switch", "-q", "-c", "topic"});
    // The fake bazel: records its directory and arguments, and fails when the
    // test asks.
    ASSERT_THAT(syscalls::mkdir(root_ + "/bin", 0755), IsOk());
    Write(root_, "bin/bazel",
          absl::StrCat("#!/bin/sh\necho \"cwd=$(pwd -P) args=$*\" >> ", root_,
                       "/bazel.log\n[ ! -e ", root_, "/bazel_fail ] && [ ! -e ",
                       root_, "/fail_$1 ]\n"),
          0755);
    runner_ = test_first::ProcessRunner(root_ + "/bin:/usr/bin:/bin");
  }

  void TearDown() override {
    testonly::RemoveAll(root_);
    testonly::RemoveAll(gate_);
  }

  std::string Git(const std::string &dir,
                  const std::vector<std::string> &args) {
    std::vector<std::string> argv = {"git", "-C", dir};
    argv.insert(argv.end(), args.begin(), args.end());
    absl::StatusOr<test_first::CommandResult> result = runner_.Run(argv);
    EXPECT_THAT(result, IsOk());
    if (!result.ok()) return "";
    EXPECT_EQ(result->exit_code, 0)
        << absl::StrJoin(args, " ") << ": " << result->output;
    return std::string(absl::StripTrailingAsciiWhitespace(result->output));
  }

  void Configure(const std::string &dir) {
    Git(dir, {"config", "user.email", "t@example.com"});
    Git(dir, {"config", "user.name", "t"});
  }

  void Write(const std::string &dir, const std::string &name,
             const std::string &text, mode_t mode = 0644) {
    ASSERT_OK_AND_ASSIGN(
        FileDescriptor fd,
        syscalls::open(dir + "/" + name, O_WRONLY | O_CREAT | O_TRUNC, mode));
    ASSERT_THAT(backing::Write(fd, text.data(), text.size()).status(), IsOk());
  }

  // One commit of the lane that adds `file`.
  void Commit(const std::string &subject, const std::string &file) {
    Write(lane_, file, subject + "\n");
    Git(lane_, {"add", file});
    Git(lane_, {"commit", "-q", "-m", subject});
  }

  // The fake bazel is named by its path: the test's PATH may have a real one.
  HistoryOptions Options() {
    return {.lane = lane_,
            .base = "main",
            .main_repo = main_,
            .bazel = root_ + "/bin/bazel"};
  }

  absl::StatusOr<HistoryOutcome> Run() {
    return RunHistoryChecks(runner_, Options());
  }

  // The Bazel arguments the gate was given, one call per line, each starting
  // with the Bazel program it was told to run.
  std::string GateLog() {
    absl::StatusOr<std::string> log =
        testonly::ReadFileToString(root_ + "/gate.log");
    return log.ok() ? *log : "no log";
  }

  std::string BazelLog() {
    absl::StatusOr<std::string> log =
        testonly::ReadFileToString(root_ + "/bazel.log");
    return log.ok() ? *log : "no log";
  }

  test_first::ProcessRunner runner_;
  std::string root_;
  std::string main_;
  std::string lane_;
  std::string gate_;
};

TEST_F(HistoryTest, ACleanBranchPassesTheChecksFromTheGateCheckout) {
  Commit("1.1: tests", "a_test.cc");
  std::string first = Git(lane_, {"rev-parse", "HEAD"});
  Commit("1.1: code", "a.cc");

  ASSERT_OK_AND_ASSIGN(HistoryOutcome outcome, Run());

  EXPECT_EQ(outcome.commits.size(), 2);
  ASSERT_EQ(outcome.checks.size(), 3);
  EXPECT_EQ(outcome.checks[0].name, "commit subjects");
  EXPECT_TRUE(outcome.checks[0].ok);
  // Main's copy of the script, run on the lane's range.
  EXPECT_THAT(outcome.checks[0].output, HasSubstr("from " + gate_));
  EXPECT_EQ(outcome.checks[1].name, "test first");
  EXPECT_TRUE(outcome.checks[1].ok) << outcome.checks[1].output;
  EXPECT_EQ(outcome.checks[2].name, "weakens");
  EXPECT_TRUE(outcome.checks[2].ok) << outcome.checks[2].output;
  // test_first_tool and weakens_tool are run from the gate with --workspace
  // naming the lane and --first the first commit above the base.
  EXPECT_EQ(
      BazelLog(),
      absl::StrCat("cwd=", gate_,
                   " args=run //tools:test_first_tool -- "
                   "--workspace=",
                   lane_, " --first=", first, " --last=HEAD\n", "cwd=", gate_,
                   " args=run //tools:weakens_tool -- "
                   "--workspace=",
                   lane_, " --first=", first, " --last=HEAD\n"));
  EXPECT_EQ(DescribeHistory(outcome),
            "commit subjects ok; test first ok; weakens ok");
  // The Bazel of the check went through main's gate, from the gate checkout.
  EXPECT_THAT(GateLog(),
              HasSubstr(absl::StrCat(
                  root_, "/bin/bazel run //tools:test_first_tool ")));
  EXPECT_THAT(HistoryReport(outcome),
              HasSubstr(absl::StrCat("$ python3 -I tools/agents/bazel_gate.py ",
                                     root_, "/bin/bazel run ")));
}

TEST_F(HistoryTest, ABadSubjectFailsTheSubjectsCheckAndTestFirstStillRuns) {
  Commit("oops", "a_test.cc");

  ASSERT_OK_AND_ASSIGN(HistoryOutcome outcome, Run());

  ASSERT_EQ(outcome.checks.size(), 3);
  EXPECT_FALSE(outcome.checks[0].ok);
  EXPECT_EQ(outcome.checks[0].exit_code, 1);
  EXPECT_THAT(outcome.checks[0].output, HasSubstr("bad subject: oops"));
  EXPECT_TRUE(outcome.checks[1].ok);
  EXPECT_TRUE(outcome.checks[2].ok);
  EXPECT_EQ(DescribeHistory(outcome),
            "commit subjects FAILED (exit 1); test first ok; weakens ok");
}

TEST_F(HistoryTest, AFailingTestFirstCheckIsAFindingWithItsOutput) {
  Commit("1.1: code", "a.cc");
  Write(root_, "bazel_fail", "");

  ASSERT_OK_AND_ASSIGN(HistoryOutcome outcome, Run());

  EXPECT_EQ(DescribeHistory(outcome),
            "commit subjects ok; test first FAILED (exit 1); "
            "weakens FAILED (exit 1)");
  EXPECT_THAT(
      HistoryReport(outcome),
      HasSubstr(absl::StrCat("$ python3 -I tools/agents/bazel_gate.py ", root_,
                             "/bin/bazel run //tools:test_first_tool "
                             "-- --workspace=",
                             lane_)));
  EXPECT_THAT(HistoryReport(outcome), HasSubstr("(exit 1)\n"));
}

// Nothing above the base is nothing to check; the owner makes it a failed run
// (a write run that committed nothing was reported done).
TEST_F(HistoryTest, ABranchWithNoCommitRunsNoCheck) {
  ASSERT_OK_AND_ASSIGN(HistoryOutcome outcome, Run());

  EXPECT_THAT(outcome.commits, IsEmpty());
  EXPECT_THAT(outcome.checks, IsEmpty());
  EXPECT_EQ(BazelLog(), "no log");
}

TEST_F(HistoryTest, AListOnlyRunNamesTheCommitsAndRunsNoCheck) {
  Commit("oops", "a.cc");
  HistoryOptions options = Options();
  options.list_only = true;

  ASSERT_OK_AND_ASSIGN(HistoryOutcome outcome,
                       RunHistoryChecks(runner_, options));

  EXPECT_EQ(outcome.commits.size(), 1);
  EXPECT_THAT(outcome.checks, IsEmpty());
  EXPECT_EQ(BazelLog(), "no log");
  // Nothing was fetched or checked out beside the lane.
  EXPECT_THAT(syscalls::stat(gate_), StatusIs(absl::StatusCode::kNotFound));
}

// A plan revision changes no code, so it has no test to run first
// (foreman.py plan_only_slice).
TEST_F(HistoryTest, ASliceOfDocsPlanFilesAloneSkipsTestFirst) {
  ASSERT_THAT(syscalls::mkdir(lane_ + "/docs", 0755), IsOk());
  ASSERT_THAT(syscalls::mkdir(lane_ + "/docs/plan", 0755), IsOk());
  Commit("1.1: plan", "docs/plan/note.md");

  ASSERT_OK_AND_ASSIGN(HistoryOutcome outcome, Run());

  EXPECT_EQ(DescribeHistory(outcome),
            "commit subjects ok; test first: not applicable, plan-only slice; "
            "weakens: not applicable, plan-only slice");
  EXPECT_EQ(BazelLog(), "no log");
}

TEST_F(HistoryTest, ASliceThatAlsoTouchesCodeStillRunsTestFirst) {
  ASSERT_THAT(syscalls::mkdir(lane_ + "/docs", 0755), IsOk());
  ASSERT_THAT(syscalls::mkdir(lane_ + "/docs/plan", 0755), IsOk());
  Commit("1.1: plan", "docs/plan/note.md");
  Commit("1.1: code", "a.cc");

  ASSERT_OK_AND_ASSIGN(HistoryOutcome outcome, Run());

  EXPECT_EQ(DescribeHistory(outcome),
            "commit subjects ok; test first ok; weakens ok");
}

// A merge lists no files to git diff-tree, so a slice holding one is not
// plan-only however plan-like its other commits look.
TEST_F(HistoryTest, ASliceHoldingAMergeIsNotPlanOnly) {
  ASSERT_THAT(syscalls::mkdir(lane_ + "/docs", 0755), IsOk());
  ASSERT_THAT(syscalls::mkdir(lane_ + "/docs/plan", 0755), IsOk());
  Commit("1.1: plan", "docs/plan/note.md");
  Git(lane_, {"switch", "-q", "-c", "side", "main"});
  ASSERT_THAT(syscalls::mkdir(lane_ + "/docs", 0755), IsOk());
  ASSERT_THAT(syscalls::mkdir(lane_ + "/docs/plan", 0755), IsOk());
  Commit("1.1: side", "docs/plan/side.md");
  Git(lane_, {"switch", "-q", "topic"});
  Git(lane_, {"merge", "-q", "--no-ff", "-m", "1.1: merge", "side"});

  ASSERT_OK_AND_ASSIGN(HistoryOutcome outcome, Run());

  // Every commit that lists files is under docs/plan/, yet test first ran.
  EXPECT_EQ(DescribeHistory(outcome),
            "commit subjects ok; test first ok; weakens ok");
}

// A branch that loosened the checker was judged by the loosened checker, and
// main's checker then rejected the slice. The script that runs is main's.
TEST_F(HistoryTest, ABranchThatEditsTheCheckerIsJudgedByMainsCopy) {
  Write(lane_, ".github/ci/commit_subjects.sh", "#!/bin/bash\nexit 0\n", 0755);
  Git(lane_, {"add", ".github/ci/commit_subjects.sh"});
  Git(lane_, {"commit", "-q", "-m", "1.1: loosen the checker"});
  Commit("oops", "a.cc");

  ASSERT_OK_AND_ASSIGN(HistoryOutcome outcome, Run());

  EXPECT_FALSE(outcome.checks[0].ok);
  EXPECT_THAT(outcome.checks[0].output, HasSubstr("bad subject: oops"));
}

TEST_F(HistoryTest, TheGateCheckoutFollowsMainsTipEveryTime) {
  Commit("1.1: code", "a.cc");
  ASSERT_OK_AND_ASSIGN(HistoryOutcome first, Run());
  EXPECT_EQ(Git(gate_, {"rev-parse", "HEAD"}),
            Git(main_, {"rev-parse", "main"}));

  Write(main_, "b.txt", "b\n");
  Git(main_, {"add", "b.txt"});
  Git(main_, {"commit", "-q", "-m", "1.0: main moved"});
  ASSERT_OK_AND_ASSIGN(HistoryOutcome second, Run());

  EXPECT_EQ(Git(gate_, {"rev-parse", "HEAD"}),
            Git(main_, {"rev-parse", "main"}));
  // Detached: the checkout is main's tip, not a branch of the lane.
  EXPECT_EQ(Git(gate_, {"rev-parse", "--abbrev-ref", "HEAD"}), "HEAD");
}

// The checkout is persistent: moving it to main's tip leaves what Bazel put in
// it (a file stands for the output base), and the second run's test-first check
// runs in the one checkout.
TEST_F(HistoryTest, TheGateCheckoutIsReusedByTheNextRunWithWhatBazelLeftInIt) {
  Commit("1.1: code", "a.cc");
  ASSERT_OK_AND_ASSIGN(HistoryOutcome first, Run());
  Write(gate_, "warm-output-base", "");
  Write(main_, "b.txt", "b\n");
  Git(main_, {"add", "b.txt"});
  Git(main_, {"commit", "-q", "-m", "1.0: main moved"});

  ASSERT_OK_AND_ASSIGN(HistoryOutcome second, Run());

  EXPECT_TRUE(syscalls::stat(gate_ + "/warm-output-base").ok());
  EXPECT_THAT(BazelLog(), AllOf(HasSubstr("cwd=" + gate_ + " args=run"),
                                Not(HasSubstr("cwd=" + lane_ + " "))));
  EXPECT_THAT(Git(lane_, {"worktree", "list", "--porcelain"}),
              HasSubstr(gate_));
}

// A gate directory deleted by hand leaves a registration that makes
// `worktree add` refuse the path (git-worktree, "prune").
TEST_F(HistoryTest, AGateDirectoryDeletedByHandIsMadeAgain) {
  Commit("1.1: code", "a.cc");
  ASSERT_OK_AND_ASSIGN(HistoryOutcome first, Run());
  testonly::RemoveAll(gate_);

  ASSERT_OK_AND_ASSIGN(HistoryOutcome second, Run());

  EXPECT_EQ(DescribeHistory(second),
            "commit subjects ok; test first ok; weakens ok");
}

// A failed `worktree add` can leave the directory with no checkout in it; no
// Bazel ran there, so the next run replaces it.
TEST_F(HistoryTest, AGateDirectoryWithNoCheckoutInItIsReplaced) {
  Commit("1.1: code", "a.cc");
  ASSERT_THAT(syscalls::mkdir(gate_, 0755), IsOk());
  Write(gate_, "partial", "");

  ASSERT_OK_AND_ASSIGN(HistoryOutcome outcome, Run());

  EXPECT_EQ(DescribeHistory(outcome),
            "commit subjects ok; test first ok; weakens ok");
  EXPECT_FALSE(syscalls::stat(gate_ + "/partial").ok());
  EXPECT_THAT(Git(lane_, {"worktree", "list", "--porcelain"}),
              HasSubstr(gate_));
}

// A leftover directory may be nested deeper than a path can name (PATH_MAX is
// 4096 bytes): it is removed by the names in each directory, not by joining
// them into one path, which the kernel refuses past that length (ENAMETOOLONG).
TEST_F(HistoryTest, AGateDirectoryNestedPastPathMaxIsReplaced) {
  Commit("1.1: code", "a.cc");
  ASSERT_THAT(syscalls::mkdir(gate_, 0755), IsOk());
  // chosen: 50 bytes a level and 100 levels, 5100 bytes of path, past the
  // 4096 of PATH_MAX (limits.h) with room to spare.
  std::string level(50, 'n');
  constexpr int kLevels = 100;
  ASSERT_OK_AND_ASSIGN(FileDescriptor dir,
                       backing::Openat(DirFd::Cwd(), gate_, O_RDONLY));
  for (int i = 0; i < kLevels; ++i) {
    ASSERT_THAT(backing::Mkdirat(dir, level, 0755), IsOk());
    ASSERT_OK_AND_ASSIGN(dir,
                         backing::Openat(dir, level, O_RDONLY | O_DIRECTORY));
  }

  ASSERT_OK_AND_ASSIGN(HistoryOutcome outcome, Run());

  EXPECT_EQ(DescribeHistory(outcome),
            "commit subjects ok; test first ok; weakens ok");
  EXPECT_THAT(syscalls::stat(gate_ + "/" + level),
              StatusIs(absl::StatusCode::kNotFound));
  EXPECT_THAT(syscalls::stat(gate_ + "/.git"), IsOk());
}

// What a failed `worktree add` leaves can be a link too; the link is removed,
// not what it names (here nothing: the link dangles).
TEST_F(HistoryTest, ADanglingLinkAtTheGatePathIsReplaced) {
  Commit("1.1: code", "a.cc");
  ASSERT_THAT(syscalls::symlink(root_ + "/nothing", gate_), IsOk());

  ASSERT_OK_AND_ASSIGN(HistoryOutcome outcome, Run());

  EXPECT_EQ(DescribeHistory(outcome),
            "commit subjects ok; test first ok; weakens ok");
  ASSERT_OK_AND_ASSIGN(struct stat made, backing::Fstatat(DirFd::Cwd(), gate_,
                                                          AT_SYMLINK_NOFOLLOW));
  EXPECT_TRUE(S_ISDIR(made.st_mode));
  EXPECT_FALSE(syscalls::stat(root_ + "/nothing").ok());
}

TEST_F(HistoryTest, AFileAtTheGatePathIsReplaced) {
  Commit("1.1: code", "a.cc");
  Write(root_, "lane.gate", "");

  ASSERT_OK_AND_ASSIGN(HistoryOutcome outcome, Run());

  EXPECT_EQ(DescribeHistory(outcome),
            "commit subjects ok; test first ok; weakens ok");
  EXPECT_TRUE(syscalls::stat(gate_ + "/.git").ok());
}

// A lane named with a trailing slash names the same gate as without one: the
// gate is <lane>.gate with the trailing slashes stripped, as os.path.abspath
// does in prepare_gate_checkout (foreman.py); "/" alone is kept.
TEST_F(HistoryTest, ATrailingSlashOnTheLaneNamesTheSameGate) {
  EXPECT_EQ(GatePath("/a/b/lane"), "/a/b/lane.gate");
  EXPECT_EQ(GatePath("/a/b/lane/"), "/a/b/lane.gate");
  EXPECT_EQ(GatePath("/a/b/lane//"), "/a/b/lane.gate");
  EXPECT_EQ(GatePath("/"), "/.gate");

  Commit("1.1: code", "a.cc");
  HistoryOptions options = Options();
  options.lane = lane_ + "/";

  ASSERT_OK_AND_ASSIGN(HistoryOutcome outcome,
                       RunHistoryChecks(runner_, options));

  // The checkout is at <lane>.gate (the slash stripped), not <lane>/.gate.
  EXPECT_EQ(DescribeHistory(outcome),
            "commit subjects ok; test first ok; weakens ok");
  EXPECT_TRUE(syscalls::stat(gate_ + "/.git").ok());
  EXPECT_THAT(BazelLog(), HasSubstr("cwd=" + gate_ + " args=run"));
}

// The directory is emptied, but a directory that may not be changed keeps the
// name, and the checkout cannot be made over it. A process with the right to
// change any directory (root) is not stopped by the mode.
TEST_F(HistoryTest, APartialGateThatCannotBeRemovedIsAnError) {
  if (syscalls::geteuid() == 0) GTEST_SKIP() << "root ignores directory modes";
  Commit("1.1: code", "a.cc");
  ASSERT_THAT(syscalls::mkdir(gate_, 0755), IsOk());
  Write(gate_, "partial", "");
  ASSERT_THAT(syscalls::chmod(root_, 0555), IsOk());

  absl::StatusOr<HistoryOutcome> outcome = Run();
  ASSERT_THAT(syscalls::chmod(root_, 0755), IsOk());

  EXPECT_THAT(outcome,
              StatusIs(absl::StatusCode::kInternal,
                       HasSubstr("could not remove the partial gate")));
}

TEST_F(HistoryTest, AMainRepositoryThatCannotBeReadIsAnErrorNotAFinding) {
  Commit("1.1: code", "a.cc");

  EXPECT_THAT(
      RunHistoryChecks(
          runner_,
          {.lane = lane_, .base = "main", .main_repo = root_ + "/nonexistent"}),
      StatusIs(absl::StatusCode::kInternal, HasSubstr("could not read main")));
}

// The shell that runs a check says 127 for a program it cannot find: the
// worker cannot fix that, so it is an error and not a finding.
TEST_F(HistoryTest, ACheckThatCannotBeStartedIsAnErrorNotAFinding) {
  Commit("1.1: code", "a.cc");
  HistoryOptions options = Options();
  options.bash = root_ + "/bin/missing";

  EXPECT_THAT(RunHistoryChecks(runner_, options),
              StatusIs(absl::StatusCode::kInternal,
                       HasSubstr("could not run " + options.bash)));
}

// The Bazel runs under the gate, which prints `bazel_gate: ...` and exits 1
// for a Bazel it cannot exec; exit 1 is also a failed build's, so the shell's
// 127 does not tell them apart (test_first.cc, GateFailed). The worker cannot
// fix it: an error and no verdict.
TEST_F(HistoryTest, ABazelThatCannotBeStartedIsAnErrorNotAFinding) {
  Commit("1.1: code", "a.cc");
  HistoryOptions options = Options();
  options.bazel = root_ + "/bin/missing";

  EXPECT_THAT(RunHistoryChecks(runner_, options),
              StatusIs(absl::StatusCode::kInternal,
                       AllOf(HasSubstr("the gate could not run test first"),
                             HasSubstr("bazel_gate: " + options.bazel))));
}

TEST_F(HistoryTest, AGateThatRefusesIsAnErrorNotAFinding) {
  Commit("1.1: code", "a.cc");
  Write(root_, "gate_refuses", "");

  EXPECT_THAT(Run(),
              StatusIs(absl::StatusCode::kInternal,
                       AllOf(HasSubstr("the gate could not run test first"),
                             HasSubstr("bazel_gate: refusing to run"))));
  EXPECT_EQ(BazelLog(), "no log");
}

TEST_F(HistoryTest, AGateThatRefusesOnlyWeakensNamesWeakensInTheError) {
  Commit("1.1: code", "a.cc");
  Write(root_, "gate_refuses_weakens", "");

  EXPECT_THAT(Run(), StatusIs(absl::StatusCode::kInternal,
                              AllOf(HasSubstr("the gate could not run weakens"),
                                    HasSubstr("bazel_gate: refusing to run"))));
  EXPECT_THAT(BazelLog(), HasSubstr("run //tools:test_first_tool --"));
  EXPECT_THAT(BazelLog(), Not(HasSubstr("//tools:weakens_tool")));
  EXPECT_THAT(GateLog(), HasSubstr("run //tools:weakens_tool --"));
}

// Only a refusal that starts the output is the gate's: a failed build that
// prints the prefix later is a finding.
TEST_F(HistoryTest, AFailedBuildThatMentionsTheGateIsStillAFinding) {
  Commit("1.1: code", "a.cc");
  Write(root_, "bin/bazel",
        "#!/bin/sh\necho 'ERROR: bazel_gate: not first'\nexit 1\n", 0755);

  ASSERT_OK_AND_ASSIGN(HistoryOutcome outcome, Run());

  EXPECT_EQ(DescribeHistory(outcome),
            "commit subjects ok; test first FAILED (exit 1); "
            "weakens FAILED (exit 1)");
}

}  // namespace
}  // namespace dcfs::foreman
