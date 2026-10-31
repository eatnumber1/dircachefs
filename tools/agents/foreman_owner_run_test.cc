// SPDX-License-Identifier: MIT
// The run owner in the modes of a run (RunMode): what the worker is told, what
// a run leaves when it ends (tokens.json, summary.md, report.md, the ledger row
// and the dashboard refresh) and when it fails. The CLI is a fake `opencode`
// that prints a recorded stream (testdata/opencode_run_*.jsonl) and, in a
// write run, commits to the lane; the lane and the main repository are real git
// repositories, the dashboard commands record their arguments.
#include <fcntl.h>
#include <sys/types.h>

#include <string>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "dcfs/backing_syscalls.h"
#include "dcfs/fd.h"
#include "dcfs/syscalls.h"
#include "dcfs/syscalls_process.h"
#include "dcfs/testonly/assert_ok_and_assign.h"
#include "dcfs/testonly/files.h"
#include "gmock/gmock.h"
#include "google/protobuf/json/json.h"
#include "google/protobuf/struct.pb.h"
#include "gtest/gtest.h"
#include "tools/agents/foreman.pb.h"
#include "tools/agents/foreman_journal.h"
#include "tools/agents/foreman_owner.h"
#include "tools/process_runner.h"
#include "tools/test_first.h"

namespace dcfs::foreman {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::StatusIs;
using ::testing::AllOf;
using ::testing::Contains;
using ::testing::ElementsAre;
using ::testing::EndsWith;
using ::testing::HasSubstr;
using ::testing::Not;
using ::testing::StartsWith;

constexpr char kModel[] = "opencode-go/claude-haiku-5-5";

// The fake opencode. A write run (its config allows bash) commits to the lane
// unless $ROOT/no_commit exists; what it is given goes to $ROOT/invocations.
constexpr char kFakeOpencode[] = R"sh(#!/bin/sh
ROOT=@ROOT@
{
  echo "ARGS: $*"
  echo "STDIN: $(cat)"
  echo "CONFIG: $OPENCODE_CONFIG_CONTENT"
} >> "$ROOT/invocations"
case "$OPENCODE_CONFIG_CONTENT" in
  *'"bash":{'*)
    if [ ! -e "$ROOT/no_commit" ]; then
      echo work >> work.txt
      git add work.txt
      git commit -q -m "1.1: work"
    fi;;
esac
cat "$ROOT/events"
exit "${FAKE_EXIT:-0}"
)sh";

// A dashboard command: records its arguments, one per line, then `---`.
constexpr char kFakeDashboard[] = R"sh(#!/bin/sh
printf '%s\n' "$@" >> @ROOT@/@NAME@.args
echo --- >> @ROOT@/@NAME@.args
[ ! -e @ROOT@/@NAME@_fail ]
)sh";

// The history checks' bazel. `shutdown` and `clean --expunge` (the release of
// the gate checkout) are logged with the directory they ran in, and fail when
// $ROOT/fail_shutdown or $ROOT/fail_clean exists. Any other call is the
// test-first check: it asks for a stop when $ROOT/stop_after_check exists, and
// fails when $ROOT/bazel_fail does.
constexpr char kFakeBazel[] = R"sh(#!/bin/sh
ROOT=@ROOT@
case "$1" in
  shutdown|clean)
    echo "$* cwd=$(pwd -P)" >> "$ROOT/release.log"
    if [ -e "$ROOT/fail_$1" ]; then echo "fake $1 failed" >&2; exit 4; fi
    exit 0;;
esac
echo "$* cwd=$(pwd -P)" >> "$ROOT/checks.log"
[ ! -e "$ROOT/stop_after_check" ] || : > "$ROOT/run/control/stop"
[ ! -e "$ROOT/bazel_fail" ]
)sh";

// Main's Bazel gate (tools/agents/bazel_gate.py), which the history checks and
// the release of the gate checkout run Bazel through: it logs its arguments to
// $ROOT/gate.log and execs the Bazel it names with no claim (the real gate
// takes units of the host, which this test must not). Not the real gate, which
// has its own tests.
constexpr char kFakeGate[] = R"py(import os
import sys

with open("@ROOT@/gate.log", "a") as log:
    log.write(" ".join(sys.argv[1:]) + "\n")
os.execvp(sys.argv[1], sys.argv[1:])
)py";

// A git that cannot remove a worktree and is git for anything else.
constexpr char kGitThatCannotRemove[] = R"sh(#!/bin/sh
case "$*" in
  *"worktree remove"*) echo "fake git: cannot remove" >&2; exit 1;;
esac
exec /usr/bin/git "$@"
)sh";

// A git that logs its arguments, one call per line, and is git.
constexpr char kRecordingGit[] = R"sh(#!/bin/sh
echo "$*" >> @ROOT@/git.log
exec /usr/bin/git "$@"
)sh";

constexpr char kSubjectsScript[] = R"sh(#!/bin/bash
bad=$(git log --format=%s "$1" | grep -v -E '^[0-9]+\.[0-9]+: ' || true)
if [ -n "$bad" ]; then echo "bad subject: $bad"; exit 1; fi
)sh";

std::string Replace(std::string text, const std::string &from,
                    const std::string &to) {
  size_t at;
  while ((at = text.find(from)) != std::string::npos) {
    text.replace(at, from.size(), to);
  }
  return text;
}

std::vector<std::string> Actions(const std::string &journal) {
  std::vector<std::string> actions;
  for (std::string_view line : absl::StrSplit(journal, '\n')) {
    if (line.empty()) continue;
    actions.emplace_back(line.substr(2, line.find('"', 2) - 2));
  }
  return actions;
}

class OwnerRunTest : public ::testing::Test {
 protected:
  OwnerRunTest() : runner_("/usr/bin:/bin") {}

  void SetUp() override {
    ASSERT_OK_AND_ASSIGN(root_, syscalls::mkdtemp("/tmp/owner_run.XXXXXX"));
    run_dir_ = root_ + "/run";
    lane_ = root_ + "/lane";
    main_ = root_ + "/main";
    ASSERT_THAT(syscalls::mkdir(run_dir_, 0755), IsOk());
    ASSERT_THAT(syscalls::mkdir(run_dir_ + "/control", 0755), IsOk());
    ASSERT_THAT(syscalls::mkdir(root_ + "/bin", 0755), IsOk());
    MakeRepository(lane_);
    Git(lane_, {"switch", "-q", "-c", "topic"});
    WriteExecutable(root_ + "/opencode",
                    Replace(kFakeOpencode, "@ROOT@", root_));
    WriteExecutable(root_ + "/dl", Dashboard("dl"));
    WriteExecutable(root_ + "/dash", Dashboard("dash"));
    // The history checks' bazel.
    WriteExecutable(root_ + "/bin/bazel", Replace(kFakeBazel, "@ROOT@", root_));
    Write(root_ + "/events", Recorded("opencode_run_ok.jsonl"));
    environment_ = {absl::StrCat("PATH=", root_, "/bin:/usr/bin:/bin")};
    launch_.set_run_id("r1");
    launch_.set_lane(lane_);
    launch_.set_branch("topic");
    launch_.set_step("F1");
    launch_.set_base("main");
    launch_.set_backend("opencode");
    launch_.set_backend_binary(root_ + "/opencode");
    launch_.set_model(kModel);
    launch_.set_reviewer_model(kModel);
    launch_.set_worker_prompt("do the step");
    launch_.set_reviewer_prompt("review it");
    launch_.set_mode(RUN_MODE_SINGLE);
    launch_.set_no_history_check(true);
    launch_.add_dashboard_lanes_cmd(root_ + "/dl");
    launch_.add_dashboard_cmd(root_ + "/dash");
    launch_.set_main_repo(main_);
    // By path: the test's PATH may have a real bash and bazel.
    launch_.set_bash_binary("bash");
    launch_.set_bazel_binary(root_ + "/bin/bazel");
  }

  void TearDown() override {
    // Ends the holder of a gate, if a test started one: the end of its fifo
    // is cat's end of file. Nothing is killed by a stored pid, which a process
    // that has ended and been reaped may have left to another.
    holder_release_ = FileDescriptor();
    testonly::RemoveAll(root_);
    testonly::RemoveAll(lane_ + ".gate");
  }

  std::string Dashboard(const std::string &name) {
    return Replace(Replace(kFakeDashboard, "@ROOT@", root_), "@NAME@", name);
  }

  // A repository with one commit on `main` and a commit_subjects.sh, as a lane
  // and as the main repository.
  void MakeRepository(const std::string &dir) {
    ASSERT_THAT(syscalls::mkdir(dir, 0755), IsOk());
    Git(dir, {"init", "-q", "-b", "main"});
    Git(dir, {"config", "user.email", "t@example.com"});
    Git(dir, {"config", "user.name", "t"});
    ASSERT_THAT(syscalls::mkdir(dir + "/.github", 0755), IsOk());
    ASSERT_THAT(syscalls::mkdir(dir + "/.github/ci", 0755), IsOk());
    WriteExecutable(dir + "/.github/ci/commit_subjects.sh", kSubjectsScript);
    ASSERT_THAT(syscalls::mkdir(dir + "/tools", 0755), IsOk());
    ASSERT_THAT(syscalls::mkdir(dir + "/tools/agents", 0755), IsOk());
    Write(dir + "/tools/agents/bazel_gate.py",
          Replace(kFakeGate, "@ROOT@", root_));
    Write(dir + "/a.txt", "a\n");
    Git(dir, {"add", "."});
    Git(dir, {"commit", "-q", "-m", "1.0: base"});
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

  static void Write(const std::string &path, const std::string &text,
                    mode_t mode = 0644) {
    absl::StatusOr<FileDescriptor> fd =
        syscalls::open(path, O_WRONLY | O_CREAT | O_TRUNC, mode);
    ASSERT_THAT(fd, IsOk());
    ASSERT_THAT(backing::Write(*fd, text.data(), text.size()).status(), IsOk());
  }

  static void WriteExecutable(const std::string &path,
                              const std::string &text) {
    Write(path, text, 0755);
  }

  static std::string Recorded(const std::string &name) {
    absl::StatusOr<std::string> text =
        testonly::ReadFileToString("tools/agents/testdata/" + name);
    EXPECT_THAT(text, IsOk()) << name;
    return text.ok() ? *text : "";
  }

  // The second repository the history checks run from.
  void MakeMainRepository() { MakeRepository(main_); }

  absl::Status Run() {
    absl::StatusOr<Journal> journal =
        Journal::OpenFile(run_dir_ + "/journal.jsonl", Journal::Open::kCreate);
    if (!journal.ok()) return journal.status();
    return RunOwner(launch_, run_dir_, *std::move(journal), syscalls::waitid,
                    environment_);
  }

  std::string Read(const std::string &path) {
    absl::StatusOr<std::string> text = testonly::ReadFileToString(path);
    return text.ok() ? *text : absl::StrCat("(", text.status().ToString(), ")");
  }

  std::vector<std::string> JournalActions() {
    return Actions(Read(run_dir_ + "/journal.jsonl"));
  }

  google::protobuf::Struct Tokens() {
    google::protobuf::Struct tokens;
    EXPECT_THAT(google::protobuf::json::JsonStringToMessage(
                    Read(run_dir_ + "/tokens.json"), &tokens),
                IsOk());
    return tokens;
  }

  // The total input tokens of tokens.json, -1 when it has none.
  double TotalInputTokens() {
    google::protobuf::Struct tokens = Tokens();
    auto total = tokens.fields().find("total");
    if (total == tokens.fields().end()) return -1;
    const auto &fields = total->second.struct_value().fields();
    auto input = fields.find("input_tokens");
    return input == fields.end() ? -1 : input->second.number_value();
  }

  std::string Gate() const { return lane_ + ".gate"; }

  // A gate checkout made before the run, as another run's would be.
  void MakeGate() {
    Git(lane_, {"worktree", "add", "-q", "--detach", Gate(), "main"});
  }

  bool GateExists() { return syscalls::stat(Gate() + "/.git").ok(); }

  std::string Worktrees() {
    return Git(lane_, {"worktree", "list", "--porcelain"});
  }

  // What the release of the gate ran: bazel's `shutdown` and `clean --expunge`
  // and the directories they ran in; "" when it ran nothing.
  std::string ReleaseCalls() {
    absl::StatusOr<std::string> log =
        testonly::ReadFileToString(root_ + "/release.log");
    return log.ok() ? *log : "";
  }

  // The Bazel arguments the gate was given, one call per line.
  std::string GateCalls() {
    absl::StatusOr<std::string> log =
        testonly::ReadFileToString(root_ + "/gate.log");
    return log.ok() ? *log : "";
  }

  // The gate checkout is gone as a directory and as a worktree of the lane,
  // after a shutdown and then an expunge of bazel, both run in the gate.
  void ExpectGateReleased() {
    EXPECT_FALSE(GateExists());
    EXPECT_THAT(syscalls::stat(Gate()), StatusIs(absl::StatusCode::kNotFound));
    EXPECT_THAT(Worktrees(), Not(HasSubstr(".gate")));
    EXPECT_EQ(ReleaseCalls(),
              absl::StrCat("shutdown cwd=", Gate(),
                           "\nclean --expunge cwd=", Gate(), "\n"));
    // Through main's gate, which the checkout holds.
    EXPECT_THAT(GateCalls(),
                HasSubstr(absl::StrCat(root_, "/bin/bazel shutdown\n", root_,
                                       "/bin/bazel clean --expunge\n")));
    EXPECT_THAT(Read(run_dir_ + "/summary.md"),
                Not(HasSubstr("gate checkout not released")));
  }

  // The test-first checks that the fake Bazel ran, one per line, each ending in
  // the directory it ran in.
  std::string ChecksLog() { return Read(root_ + "/checks.log"); }

  // Makes the lane's git log its calls to git.log.
  void WatchGit() {
    WriteExecutable(root_ + "/bin/git",
                    Replace(kRecordingGit, "@ROOT@", root_));
  }

  // The gate checkout is still there as a directory and as a worktree of the
  // lane: Bazel was neither shut down nor expunged, and git removed no
  // worktree (WatchGit was called).
  void ExpectGateKept() {
    EXPECT_TRUE(GateExists());
    EXPECT_THAT(Worktrees(), HasSubstr(".gate"));
    EXPECT_EQ(ReleaseCalls(), "");
    EXPECT_THAT(Read(root_ + "/git.log"), Not(HasSubstr("worktree remove")));
    EXPECT_THAT(Read(run_dir_ + "/summary.md"),
                Not(HasSubstr("gate checkout not released")));
  }

  // A process that is not a child of this one, with `dir` as its directory and
  // `name` as argv[0]: cat, blocked reading a fifo that the test holds open.
  // Returns once cat has opened the fifo, so it has exec'ed and has its name.
  pid_t StartHolder(const std::string &dir, const std::string &name) {
    std::string fifo = root_ + "/hold.fifo";
    absl::StatusOr<test_first::CommandResult> made =
        runner_.Run(std::vector<std::string>{"mkfifo", fifo});
    EXPECT_THAT(made, IsOk());
    // The shell prints the pid of the background bash, which becomes cat, and
    // ends: cat is left to init.
    absl::StatusOr<test_first::CommandResult> started =
        runner_.Run(std::vector<std::string>{"sh", "-c",
                                             R"sh(cd "$1" || exit 1
bash -c 'exec -a "$0" cat "$1"' "$2" "$3" >/dev/null 2>&1 </dev/null &
echo $!)sh",
                                             "sh", dir, name, fifo});
    if (!started.ok() ||
        !absl::SimpleAtoi(absl::StripAsciiWhitespace(started->output),
                          &holder_pid_)) {
      ADD_FAILURE() << "no holder: " << started.status();
      return 0;
    }
    // Opening a fifo for writing waits for a reader.
    absl::StatusOr<FileDescriptor> release = syscalls::open(fifo, O_WRONLY);
    EXPECT_THAT(release, IsOk());
    if (release.ok()) holder_release_ = *std::move(release);
    return holder_pid_;
  }

  test_first::ProcessRunner runner_;
  std::string root_;
  std::string run_dir_;
  std::string lane_;
  std::string main_;
  LaunchSpec launch_;
  std::vector<std::string> environment_;
  pid_t holder_pid_ = 0;
  FileDescriptor holder_release_;
};

TEST_F(OwnerRunTest, ASingleRunWritesItsTokensSummaryAndLedgerRowThenReleases) {
  ASSERT_THAT(Run(), IsOk());

  EXPECT_THAT(JournalActions(),
              ElementsAre("admit", "reserve", "spawn", "exit", "complete",
                          "tokens_written", "summary_written", "ledger_added",
                          "release"));
  EXPECT_EQ(TotalInputTokens(), 6);
  std::string summary = Read(run_dir_ + "/summary.md");
  EXPECT_THAT(summary, StartsWith(absl::StrCat("# F1\n\nbranch topic in ",
                                               lane_, ", base main\n")));
  EXPECT_THAT(summary, HasSubstr("1.1: work"));
  EXPECT_THAT(summary, Not(HasSubstr("## error")));
  // The ledger row and the refresh, through the dashboard commands.
  std::string ledger = Read(root_ + "/dl.args");
  EXPECT_THAT(ledger, HasSubstr("ledger\nadd\nstep=F1\nagent=opencode\n"));
  EXPECT_THAT(ledger, HasSubstr("\ninput_tokens=6\n"));
  EXPECT_THAT(ledger, HasSubstr("\nnotes=foreman mode=single; worker=147;"));
  EXPECT_EQ(Read(root_ + "/dash.args"), "refresh\n---\n");
}

// A worker wrote its commit message to a file outside its lane, the write was
// refused and the run ended (foreman.py's prompt now asks for a heredoc).
TEST_F(OwnerRunTest, TheWorkerIsToldToCommitWithTheMessageInline) {
  ASSERT_THAT(Run(), IsOk());

  std::string invocations = Read(root_ + "/invocations");
  EXPECT_THAT(invocations, HasSubstr("STDIN: do the step\n"));
  EXPECT_THAT(invocations, HasSubstr("git commit -F - <<'EOF'"));
  EXPECT_THAT(invocations, HasSubstr("print the line JOB-COMPLETE"));
}

// A worker said JOB-COMPLETE with nothing committed, and the run was reported
// done. The run is failed, and says so in its summary, its ledger row and its
// journal (which has no end: the model has no failed end, as foreman.py's).
TEST_F(OwnerRunTest, AWriteRunWhoseWorkerMadeNoCommitIsFailedNotDone) {
  Write(root_ + "/no_commit", "");

  EXPECT_THAT(Run(), StatusIs(absl::StatusCode::kFailedPrecondition,
                              HasSubstr("made no commit above main")));

  EXPECT_THAT(JournalActions(),
              ElementsAre("admit", "reserve", "spawn", "exit", "tokens_written",
                          "summary_written", "ledger_added"));
  EXPECT_THAT(Read(run_dir_ + "/summary.md"),
              HasSubstr("\n## error\nthe worker made no commit above main\n"));
  EXPECT_THAT(Read(root_ + "/dl.args"), HasSubstr("; failed\n"));
  EXPECT_EQ(Read(root_ + "/dash.args"), "refresh\n---\n");
}

TEST_F(OwnerRunTest, AWorkerTurnThatFailedFailsTheRunWithItsError) {
  Write(root_ + "/events", Recorded("opencode_run_free_limit.jsonl"));
  environment_.emplace_back("FAKE_EXIT=1");

  EXPECT_THAT(Run(), StatusIs(absl::StatusCode::kFailedPrecondition,
                              HasSubstr("opencode error")));

  EXPECT_THAT(JournalActions(),
              ElementsAre("admit", "reserve", "spawn", "exit", "turn_failed",
                          "tokens_written", "summary_written", "ledger_added"));
  EXPECT_THAT(Read(run_dir_ + "/summary.md"),
              HasSubstr("\n## error\nopencode"));
}

TEST_F(OwnerRunTest, AWorkerThatEndsWithoutJobCompleteFailsTheRun) {
  Write(root_ + "/events", R"({"type":"text","sessionID":"ses_1","part":)"
                           R"({"type":"text","text":"I am done"}})"
                           "\n");

  EXPECT_THAT(Run(), StatusIs(absl::StatusCode::kFailedPrecondition,
                              HasSubstr("ended without JOB-COMPLETE")));
}

TEST_F(OwnerRunTest,
       AReadOnlyRunSavesTheWorkersTextAsTheReportAndNeedsNoCommit) {
  launch_.set_mode(RUN_MODE_READ_ONLY);

  ASSERT_THAT(Run(), IsOk());

  EXPECT_THAT(JournalActions(),
              ElementsAre("admit", "reserve", "spawn", "exit", "report_written",
                          "complete", "tokens_written", "summary_written",
                          "ledger_added", "release"));
  EXPECT_EQ(Read(run_dir_ + "/report.md"), "The file contains: alpha\n\n");
  EXPECT_THAT(
      Read(run_dir_ + "/summary.md"),
      StartsWith(absl::StrCat("# F1\n\nread-only run in ", lane_, "\n")));
  std::string invocations = Read(root_ + "/invocations");
  EXPECT_THAT(invocations, HasSubstr("\"bash\":\"deny\""));
  EXPECT_THAT(invocations, HasSubstr("nobody will answer questions"));
  EXPECT_THAT(invocations, Not(HasSubstr("git commit")));
  EXPECT_THAT(Read(root_ + "/dl.args"), HasSubstr("mode=read-only"));
}

TEST_F(OwnerRunTest, AnOrchestratedRunChecksItsHistoryBeforeTheReviewer) {
  MakeMainRepository();
  launch_.set_mode(RUN_MODE_ORCHESTRATOR);
  launch_.set_no_history_check(false);

  ASSERT_THAT(Run(), IsOk());

  EXPECT_THAT(
      JournalActions(),
      ElementsAre("admit", "reserve", "spawn", "exit", "history_checked",
                  "reserve", "spawn", "exit", "complete", "tokens_written",
                  "summary_written", "ledger_added", "release"));
  std::string summary = Read(run_dir_ + "/summary.md");
  EXPECT_THAT(summary, HasSubstr("\n## history check\n- after worker: commit "
                                 "subjects ok; test first ok\n"));
  EXPECT_THAT(summary, HasSubstr("\n## last review\nThe file contains: alpha"));
  EXPECT_THAT(Read(run_dir_ + "/history1.out"), HasSubstr("(exit 0)"));
  // One model, so one ledger row, with the review round on it.
  EXPECT_THAT(Read(root_ + "/dl.args"),
              AllOf(HasSubstr("\nrounds=1\n"),
                    HasSubstr("mode=orchestrator; worker=147; review1=")));
}

// Git or a check's program failing is not the worker's finding: the run says
// what could not be run.
TEST_F(OwnerRunTest, AHistoryCheckThatCannotRunFailsTheRunWithItsReason) {
  launch_.set_mode(RUN_MODE_ORCHESTRATOR);
  launch_.set_no_history_check(false);
  launch_.set_main_repo(root_ + "/nonexistent");

  EXPECT_THAT(Run(), StatusIs(absl::StatusCode::kFailedPrecondition,
                              HasSubstr("could not read main")));

  EXPECT_THAT(JournalActions(),
              ElementsAre("admit", "reserve", "spawn", "exit", "tokens_written",
                          "summary_written", "ledger_added"));
}

// The run has no fix round yet, so a history that fails fails the run (the
// reviewer still reviews).
TEST_F(OwnerRunTest, AFailedHistoryCheckFailsTheRunAfterTheReview) {
  MakeMainRepository();
  launch_.set_mode(RUN_MODE_ORCHESTRATOR);
  launch_.set_no_history_check(false);
  Write(root_ + "/bazel_fail", "");

  EXPECT_THAT(Run(), StatusIs(absl::StatusCode::kFailedPrecondition,
                              HasSubstr("history check failed: test first "
                                        "(exit 1)")));

  EXPECT_THAT(JournalActions(),
              ElementsAre("admit", "reserve", "spawn", "exit",
                          "history_checked", "reserve", "spawn", "exit",
                          "tokens_written", "summary_written", "ledger_added"));
  EXPECT_THAT(Read(run_dir_ + "/summary.md"),
              HasSubstr("test first FAILED (exit 1)"));
}

// Reported, never fatal: the run's verdict is the run's (foreman.py).
TEST_F(OwnerRunTest, ALedgerRowThatCannotBeAddedDoesNotFailTheRun) {
  Write(root_ + "/dl_fail", "");
  Write(root_ + "/dash_fail", "");

  ASSERT_THAT(Run(), IsOk());

  EXPECT_THAT(JournalActions(),
              ElementsAre("admit", "reserve", "spawn", "exit", "complete",
                          "tokens_written", "summary_written", "release"));
}

// A run that checked the history gives the checkout back, whatever its end.
// Each checkout has a Bazel output base of its own and with it hundreds of
// thousands of inodes (three inode emergencies on 2026-10-31).
TEST_F(OwnerRunTest, AnOrchestratedRunReleasesItsGateCheckoutAtTheEnd) {
  MakeMainRepository();
  launch_.set_mode(RUN_MODE_ORCHESTRATOR);
  launch_.set_no_history_check(false);

  ASSERT_THAT(Run(), IsOk());

  ExpectGateReleased();
}

TEST_F(OwnerRunTest, ARunWhoseHistoryCheckFailedReleasesItsGateCheckout) {
  MakeMainRepository();
  launch_.set_mode(RUN_MODE_ORCHESTRATOR);
  launch_.set_no_history_check(false);
  Write(root_ + "/bazel_fail", "");

  EXPECT_THAT(Run(), StatusIs(absl::StatusCode::kFailedPrecondition,
                              HasSubstr("history check failed")));

  ExpectGateReleased();
}

TEST_F(OwnerRunTest, ARunWhoseCheckCouldNotRunReleasesItsGateCheckout) {
  MakeMainRepository();
  launch_.set_mode(RUN_MODE_ORCHESTRATOR);
  launch_.set_no_history_check(false);
  launch_.set_bash_binary(root_ + "/bin/no-such-bash");

  EXPECT_THAT(Run(), StatusIs(absl::StatusCode::kFailedPrecondition,
                              HasSubstr("could not run")));

  ExpectGateReleased();
}

TEST_F(OwnerRunTest, AStoppedRunReleasesItsGateCheckout) {
  MakeMainRepository();
  launch_.set_mode(RUN_MODE_ORCHESTRATOR);
  launch_.set_no_history_check(false);
  // The test-first check asks for a stop, which the owner finds before it
  // starts the reviewer.
  Write(root_ + "/stop_after_check", "");

  ASSERT_THAT(Run(), IsOk());

  EXPECT_THAT(JournalActions(),
              ElementsAre("admit", "reserve", "spawn", "exit",
                          "history_checked", "stop", "stopped", "release"));
  ExpectGateReleased();
}

// A gate that this run did not make is not the run's to release: the run
// stopped before it checked anything.
TEST_F(OwnerRunTest, ARunThatCheckedNothingLeavesAnotherRunsGateAlone) {
  MakeMainRepository();
  MakeGate();
  launch_.set_mode(RUN_MODE_ORCHESTRATOR);
  launch_.set_no_history_check(false);
  Write(root_ + "/no_commit", "");

  EXPECT_THAT(Run(), StatusIs(absl::StatusCode::kFailedPrecondition,
                              HasSubstr("made no commit")));

  EXPECT_TRUE(GateExists());
  EXPECT_THAT(Worktrees(), HasSubstr(".gate"));
  EXPECT_EQ(ReleaseCalls(), "");
}

// Git failing to read main is before the check places any checkout: the one
// that is there is another run's, though nobody works in it.
TEST_F(OwnerRunTest,
       ACheckThatFailedBeforeItPlacedAGateLeavesAnotherRunsAlone) {
  MakeMainRepository();
  MakeGate();
  launch_.set_mode(RUN_MODE_ORCHESTRATOR);
  launch_.set_no_history_check(false);
  launch_.set_main_repo(root_ + "/nonexistent");

  EXPECT_THAT(Run(), StatusIs(absl::StatusCode::kFailedPrecondition,
                              HasSubstr("could not read main")));

  EXPECT_TRUE(GateExists());
  EXPECT_THAT(Worktrees(), HasSubstr(".gate"));
  EXPECT_EQ(ReleaseCalls(), "");
}

TEST_F(OwnerRunTest, ARunWithoutAHistoryCheckLeavesAnotherRunsGateAlone) {
  MakeMainRepository();
  MakeGate();
  launch_.set_mode(RUN_MODE_SINGLE);
  launch_.set_no_history_check(true);

  ASSERT_THAT(Run(), IsOk());

  EXPECT_TRUE(GateExists());
  EXPECT_THAT(Worktrees(), HasSubstr(".gate"));
  EXPECT_EQ(ReleaseCalls(), "");
}

// Two runs on one lane share the checkout: the one that ends first does not
// pull it from under the other.
TEST_F(OwnerRunTest, AGateAnotherProcessWorksInIsLeftAlone) {
  MakeMainRepository();
  MakeGate();
  pid_t holder = StartHolder(Gate(), "cat");
  launch_.set_mode(RUN_MODE_ORCHESTRATOR);
  launch_.set_no_history_check(false);

  ASSERT_THAT(Run(), IsOk());

  EXPECT_TRUE(GateExists());
  EXPECT_THAT(Worktrees(), HasSubstr(".gate"));
  EXPECT_EQ(ReleaseCalls(), "");
  EXPECT_THAT(Read(run_dir_ + "/summary.md"),
              HasSubstr(absl::StrCat("\n- gate checkout not released: pid ",
                                     holder, " works in it\n")));
}

// The Bazel server of the checkout is released with it: the release shuts it
// down itself.
TEST_F(OwnerRunTest, TheBazelServerOfTheGateDoesNotHoldIt) {
  MakeMainRepository();
  MakeGate();
  StartHolder(Gate(), "bazel(lane.gate)");
  launch_.set_mode(RUN_MODE_ORCHESTRATOR);
  launch_.set_no_history_check(false);

  ASSERT_THAT(Run(), IsOk());

  ExpectGateReleased();
}

// A step that fails is a note and nothing else: the verdict is the run's.
TEST_F(OwnerRunTest, AShutdownThatFailsIsANoteAndStopsTheRelease) {
  MakeMainRepository();
  launch_.set_mode(RUN_MODE_ORCHESTRATOR);
  launch_.set_no_history_check(false);
  Write(root_ + "/fail_shutdown", "");

  ASSERT_THAT(Run(), IsOk());

  // No expunge of an output base that a server may still hold.
  EXPECT_EQ(ReleaseCalls(), absl::StrCat("shutdown cwd=", Gate(), "\n"));
  EXPECT_TRUE(GateExists());
  std::string summary = Read(run_dir_ + "/summary.md");
  EXPECT_THAT(summary, HasSubstr("\n- gate checkout not released: "));
  EXPECT_THAT(summary, HasSubstr("shutdown failed (exit 4): fake shutdown "
                                 "failed\n"));
  EXPECT_THAT(JournalActions(), Contains("gate_not_released"));
  EXPECT_THAT(summary, HasSubstr("- after worker: commit subjects ok; test "
                                 "first ok\n"));
  EXPECT_THAT(summary, Not(HasSubstr("## error")));
}

// The stop never reaches the summary, so the note of a release that failed has
// the journal and a file of the run directory.
TEST_F(OwnerRunTest, AReleaseThatFailsOnAStoppedRunIsRecordedWithoutASummary) {
  MakeMainRepository();
  launch_.set_mode(RUN_MODE_ORCHESTRATOR);
  launch_.set_no_history_check(false);
  Write(root_ + "/stop_after_check", "");
  Write(root_ + "/fail_shutdown", "");

  ASSERT_THAT(Run(), IsOk());

  EXPECT_THAT(
      JournalActions(),
      ElementsAre("admit", "reserve", "spawn", "exit", "history_checked",
                  "stop", "stopped", "release", "gate_not_released"));
  EXPECT_THAT(Read(run_dir_ + "/gate_release.out"),
              AllOf(StartsWith("gate checkout not released: "),
                    HasSubstr("fake shutdown failed")));
  EXPECT_TRUE(GateExists());
}

// A check that could not run leaves no verdict to show, yet the checkout was
// made, and the note of a release that failed is the one place that says so.
TEST_F(OwnerRunTest, AReleaseNoteIsInTheSummaryOfARunWhoseCheckCouldNotRun) {
  MakeMainRepository();
  launch_.set_mode(RUN_MODE_ORCHESTRATOR);
  launch_.set_no_history_check(false);
  launch_.set_bash_binary(root_ + "/bin/no-such-bash");
  Write(root_ + "/fail_shutdown", "");

  EXPECT_THAT(Run(), StatusIs(absl::StatusCode::kFailedPrecondition,
                              HasSubstr("could not run")));

  EXPECT_THAT(Read(run_dir_ + "/summary.md"),
              HasSubstr("\n## history check\n- gate checkout not released: "));
}

TEST_F(OwnerRunTest, AnExpungeThatFailsIsANoteAndLeavesTheCheckoutWhole) {
  MakeMainRepository();
  launch_.set_mode(RUN_MODE_ORCHESTRATOR);
  launch_.set_no_history_check(false);
  Write(root_ + "/fail_clean", "");

  ASSERT_THAT(Run(), IsOk());

  EXPECT_EQ(ReleaseCalls(),
            absl::StrCat("shutdown cwd=", Gate(),
                         "\nclean --expunge cwd=", Gate(), "\n"));
  EXPECT_TRUE(GateExists());
  EXPECT_THAT(Worktrees(), HasSubstr(".gate"));
  std::string summary = Read(run_dir_ + "/summary.md");
  EXPECT_THAT(summary, HasSubstr("\n- gate checkout not released: "));
  EXPECT_THAT(summary, HasSubstr("fake clean failed\n"));
  EXPECT_THAT(summary, Not(HasSubstr("## error")));
}

TEST_F(OwnerRunTest, AWorktreeGitCannotRemoveIsANoteAndChangesNoVerdict) {
  MakeMainRepository();
  launch_.set_mode(RUN_MODE_ORCHESTRATOR);
  launch_.set_no_history_check(false);
  WriteExecutable(root_ + "/bin/git", kGitThatCannotRemove);

  ASSERT_THAT(Run(), IsOk());

  std::string summary = Read(run_dir_ + "/summary.md");
  EXPECT_THAT(summary, HasSubstr("\n- gate checkout not released: "));
  EXPECT_THAT(summary, HasSubstr("fake git: cannot remove\n"));
  EXPECT_THAT(summary, Not(HasSubstr("## error")));
  EXPECT_TRUE(GateExists());
}

// The gate checkout is persistent: a lane keeps one Bazel output base warm, so
// a run never gives the checkout back and never shuts Bazel down or expunges
// it (docs/plan/notes/foreman-port-2026-10-31.md, section 6).
TEST_F(OwnerRunTest, AnOrchestratedRunKeepsItsGateCheckoutAtTheEnd) {
  MakeMainRepository();
  WatchGit();
  launch_.set_mode(RUN_MODE_ORCHESTRATOR);
  launch_.set_no_history_check(false);

  ASSERT_THAT(Run(), IsOk());

  ExpectGateKept();
}

TEST_F(OwnerRunTest, ARunWhoseHistoryCheckFailedKeepsItsGateCheckout) {
  MakeMainRepository();
  WatchGit();
  launch_.set_mode(RUN_MODE_ORCHESTRATOR);
  launch_.set_no_history_check(false);
  Write(root_ + "/bazel_fail", "");

  EXPECT_THAT(Run(), StatusIs(absl::StatusCode::kFailedPrecondition,
                              HasSubstr("history check failed")));

  ExpectGateKept();
}

TEST_F(OwnerRunTest, AStoppedRunKeepsItsGateCheckout) {
  MakeMainRepository();
  WatchGit();
  launch_.set_mode(RUN_MODE_ORCHESTRATOR);
  launch_.set_no_history_check(false);
  // The test-first check asks for a stop, which the owner finds before it
  // starts the reviewer.
  Write(root_ + "/stop_after_check", "");

  ASSERT_THAT(Run(), IsOk());

  EXPECT_THAT(JournalActions(),
              ElementsAre("admit", "reserve", "spawn", "exit",
                          "history_checked", "stop", "stopped", "release"));
  ExpectGateKept();
}

// A second run on the lane takes the first run's checkout as it is, with
// whatever Bazel left in it (a file stands for the output base), moves it to
// main's tip and runs the test-first check there.
TEST_F(OwnerRunTest, ASecondRunOnTheLaneReusesTheGateAndMovesItToMainsTip) {
  MakeMainRepository();
  launch_.set_mode(RUN_MODE_ORCHESTRATOR);
  launch_.set_no_history_check(false);
  ASSERT_THAT(Run(), IsOk());
  ASSERT_TRUE(GateExists()) << "the first run's gate checkout is gone";
  Write(Gate() + "/warm-output-base", "");
  Write(main_ + "/moved.txt", "main moved\n");
  Git(main_, {"add", "moved.txt"});
  Git(main_, {"commit", "-q", "-m", "1.0: main moved"});

  testonly::RemoveAll(run_dir_);
  ASSERT_THAT(syscalls::mkdir(run_dir_, 0755), IsOk());
  ASSERT_THAT(syscalls::mkdir(run_dir_ + "/control", 0755), IsOk());
  ASSERT_THAT(Run(), IsOk());

  EXPECT_TRUE(syscalls::stat(Gate() + "/warm-output-base").ok())
      << "the second run made a new gate checkout";
  EXPECT_EQ(Git(Gate(), {"rev-parse", "HEAD"}),
            Git(main_, {"rev-parse", "main"}));
  EXPECT_EQ(ReleaseCalls(), "");
  // Both runs ran the test-first check in the one gate.
  std::vector<std::string> checks =
      absl::StrSplit(ChecksLog(), '\n', absl::SkipEmpty());
  EXPECT_THAT(checks, ElementsAre(EndsWith(" cwd=" + Gate()),
                                  EndsWith(" cwd=" + Gate())));
}

}  // namespace
}  // namespace dcfs::foreman
