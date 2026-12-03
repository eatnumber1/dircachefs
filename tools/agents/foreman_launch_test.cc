// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// `foreman launch` and `foreman stop` against the lifecycle of
// formal/foreman.tla, with fake workers (shell command lines). The tests run
// the foreman binary, so the launcher is a process that ends while its run
// goes on. The journals of the runs are exported for the TLC replay
// (//formal:foreman_cc_journals) to $DCFS_FOREMAN_JOURNAL_DIR.
#include "tools/agents/foreman_launch.h"

#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/wait.h>

#include <cstdlib>
#include <iterator>
#include <string>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"
#include "dcfs/backing_syscalls.h"
#include "dcfs/syscalls.h"
#include "dcfs/syscalls_flock.h"
#include "dcfs/syscalls_process.h"
#include "dcfs/testonly/assert_ok_and_assign.h"
#include "dcfs/testonly/files.h"
#include "gmock/gmock.h"
#include "google/protobuf/json/json.h"
#include "google/protobuf/struct.pb.h"
#include "gtest/gtest.h"
#include "tools/agents/foreman.pb.h"
#include "tools/agents/foreman_claim.h"
#include "tools/process_runner.h"
#include "tools/test_first.h"

namespace dcfs::foreman {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::AllOf;
using ::testing::ElementsAre;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::Not;

constexpr char kPath[] = "/usr/bin:/bin";

// The exit codes of foreman_main.cc.
constexpr int kRefused = 3;

// One line of a journal, as the test reads it (not the production struct).
struct Line {
  std::string action;
  int run = 0;
  std::string role;
  long pid = 0;
  bool operator==(const Line &) const = default;
};

// The (action, run, role) of each line.
std::vector<std::string> Shape(const std::vector<Line> &lines) {
  std::vector<std::string> shape;
  for (const Line &line : lines) {
    shape.push_back(absl::StrCat(line.action, ":", line.run, ":", line.role));
  }
  return shape;
}

class LaunchTest : public ::testing::Test {
 protected:
  LaunchTest() : git_(kPath) {}

  void SetUp() override {
    const char *foreman = std::getenv("FOREMAN");
    ASSERT_NE(foreman, nullptr);
    foreman_ = foreman;
    ASSERT_OK_AND_ASSIGN(root_, syscalls::mkdtemp("/tmp/launch.XXXXXX"));
    lane_ = root_ + "/lane";
    runs_ = root_ + "/runs";
    ASSERT_THAT(syscalls::mkdir(lane_, 0755), IsOk());
    ASSERT_THAT(syscalls::mkdir(runs_, 0755), IsOk());
    ASSERT_THAT(syscalls::mkdir(root_ + "/ctl", 0755), IsOk());
    Git({"init", "-q", "-b", "main"});
    Git({"config", "user.email", "t@example.com"});
    Git({"config", "user.name", "t"});
    Write(lane_ + "/a.txt", "a\n");
    Git({"add", "a.txt"});
    Git({"commit", "-q", "-m", "base"});
    for (const char *name : {"ready", "go", "go2", "go3"}) {
      Sh(absl::StrCat("mkfifo ", root_, "/ctl/", name));
    }
  }

  void TearDown() override {
    // A run that a failed test left going is stopped, not orphaned.
    if (!run_id_.empty() && !ended_) {
      Foreman({"stop", "--runs=" + runs_, "--run=" + run_id_}).IgnoreError();
      WaitForTheRunToEnd();
    }
    if (bystander_ > 0) {
      syscalls::kill(bystander_, SIGKILL).IgnoreError();
      int status = 0;
      syscalls::waitpid(bystander_, &status, 0).IgnoreError();
    }
    testonly::RemoveAll(root_);
  }

  std::string Fifo(const std::string &name) { return root_ + "/ctl/" + name; }

  std::string Git(const std::vector<std::string> &args) {
    std::vector<std::string> argv = {"git", "-C", lane_};
    argv.insert(argv.end(), args.begin(), args.end());
    absl::StatusOr<test_first::CommandResult> result = git_.Run(argv);
    EXPECT_THAT(result, IsOk());
    if (!result.ok()) return "";
    EXPECT_EQ(result->exit_code, 0) << result->output;
    return std::string(absl::StripTrailingAsciiWhitespace(result->output));
  }

  void Sh(const std::string &script) {
    const std::vector<std::string> argv = {"sh", "-c", script};
    ASSERT_OK_AND_ASSIGN(test_first::CommandResult run, git_.Run(argv));
    ASSERT_EQ(run.exit_code, 0) << run.output;
  }

  static void Write(const std::string &path, const std::string &text) {
    absl::StatusOr<FileDescriptor> fd =
        syscalls::open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    ASSERT_THAT(fd, IsOk());
    ASSERT_THAT(backing::Write(*fd, text.data(), text.size()).status(), IsOk());
  }

  // Runs the foreman binary to its end: its exit code and its output.
  absl::StatusOr<test_first::CommandResult> Foreman(
      std::vector<std::string> args) {
    args.insert(args.begin(), foreman_);
    return git_.Run(args);
  }

  // Launches a run in the lane; returns what the binary did.
  absl::StatusOr<test_first::CommandResult> RunLaunch(
      const std::string &branch, const std::string &worker,
      const std::string &reviewer = "true") {
    return Foreman({"launch", "--mode=turns", "--lane=" + lane_,
                    "--branch=" + branch, "--step=F1", "--runs=" + runs_,
                    "--worker_command=" + worker,
                    "--reviewer_command=" + reviewer});
  }

  // Launches and keeps the run id.
  void LaunchOk(const std::string &branch, const std::string &worker,
                const std::string &reviewer = "true") {
    ASSERT_OK_AND_ASSIGN(test_first::CommandResult run,
                         RunLaunch(branch, worker, reviewer));
    ASSERT_EQ(run.exit_code, 0) << run.output;
    run_id_ = std::string(absl::StripAsciiWhitespace(run.output));
    ASSERT_FALSE(run_id_.empty());
  }

  std::string RunDir() { return runs_ + "/" + run_id_; }

  // The worker that tells the test it is up (on the fifo `ready`), starts a
  // grandchild in its group, and then blocks until the test writes to `go`.
  std::string BlockingWorker(bool with_grandchild) {
    return absl::StrCat(with_grandchild
                            ? absl::StrCat("cat ", Fifo("go2"), " & echo $! > ",
                                           root_, "/grandchild; ")
                            : "",
                        "echo up > ", Fifo("ready"), "; read x < ", Fifo("go"));
  }

  // Blocks until the worker of BlockingWorker is up.
  void AwaitTheWorker() {
    ASSERT_OK_AND_ASSIGN(FileDescriptor fd,
                         syscalls::open(Fifo("ready"), O_RDONLY));
    ASSERT_OK_AND_ASSIGN(std::string text, testonly::ReadAll(fd));
    ASSERT_EQ(text, "up\n");
  }

  // Lets the blocked worker go on; the open blocks until it reads.
  void ReleaseTheWorker() {
    ASSERT_OK_AND_ASSIGN(FileDescriptor fd,
                         syscalls::open(Fifo("go"), O_WRONLY));
    ASSERT_THAT(backing::Write(fd, "go\n", 3).status(), IsOk());
  }

  // The run owner holds the lane's claim for its life, so a blocking flock of
  // the lock file returns when it has ended (no polling, no pid).
  void WaitForTheRunToEnd() {
    ASSERT_OK_AND_ASSIGN(
        FileDescriptor lock,
        syscalls::open(lane_ + "/" + std::string(kLockFileName), O_RDWR));
    ASSERT_THAT(syscalls::flock(lock, LOCK_EX), IsOk());
    ended_ = true;
  }

  std::vector<Line> ReadJournal() {
    std::vector<Line> lines;
    absl::StatusOr<std::string> text =
        testonly::ReadFileToString(RunDir() + "/journal.jsonl");
    EXPECT_THAT(text, IsOk());
    if (!text.ok()) return lines;
    for (std::string_view line : absl::StrSplit(*text, '\n')) {
      if (line.empty()) continue;
      google::protobuf::ListValue array;
      EXPECT_THAT(google::protobuf::json::JsonStringToMessage(line, &array),
                  IsOk());
      Line parsed;
      parsed.action = array.values(0).string_value();
      parsed.run = static_cast<int>(array.values(1).number_value());
      parsed.role = array.values(2).string_value();
      if (array.values_size() > 4) {
        parsed.pid = static_cast<long>(array.values(4).number_value());
      }
      lines.push_back(parsed);
    }
    return lines;
  }

  // Copies the run's journal for the TLC replay, when the build asks for it.
  void ExportJournal(const std::string &name) {
    const char *dir = std::getenv("DCFS_FOREMAN_JOURNAL_DIR");
    if (dir == nullptr) return;
    ASSERT_OK_AND_ASSIGN(std::string text, testonly::ReadFileToString(
                                               RunDir() + "/journal.jsonl"));
    Write(absl::StrCat(dir, "/", name, ".jsonl"), text);
  }

  // Everything a refused launch must leave as it was: the lane's paths with
  // their sizes and times, the refs, and the names in the runs directory. The
  // lock file is the claim itself, made before the decision.
  std::string Snapshot() {
    std::string out = Git({"for-each-ref"}) + "\n" + Git({"rev-parse", "HEAD"});
    absl::StatusOr<std::vector<std::string>> tree = testonly::ListTree(lane_);
    EXPECT_THAT(tree, IsOk());
    for (const std::string &path : *tree) {
      if (absl::EndsWith(path, kLockFileName)) continue;
      absl::StatusOr<struct stat> st = syscalls::stat(path);
      if (!st.ok()) continue;
      absl::StrAppend(&out, "\n", path, " ", st->st_size, " ",
                      st->st_mtim.tv_sec, ".", st->st_mtim.tv_nsec);
    }
    absl::StatusOr<std::vector<std::string>> runs =
        testonly::ListDirectory(runs_);
    EXPECT_THAT(runs, IsOk());
    return absl::StrCat(out, "\nruns: ", absl::StrJoin(*runs, ","));
  }

  // Blocks until the process has exited (a pidfd polls readable then); a pid
  // that is already gone has no pidfd.
  static void AwaitExit(pid_t pid) {
    absl::StatusOr<FileDescriptor> pidfd = syscalls::pidfd_open(pid);
    if (!pidfd.ok()) {
      EXPECT_THAT(pidfd, StatusIs(absl::StatusCode::kNotFound));
      return;
    }
    // -1: no timeout (poll(2)).
    EXPECT_THAT(syscalls::poll(*pidfd, POLLIN, -1), IsOk());
  }

  std::vector<Line> CleanRun() {
    return {{"admit", 1, ""},           {"reserve", 1, "worker"},
            {"spawn", 1, "worker"},     {"exit", 1, "worker"},
            {"reserve", 1, "reviewer"}, {"spawn", 1, "reviewer"},
            {"exit", 1, "reviewer"},    {"complete", 1, ""},
            {"release", 1, ""}};
  }

  test_first::ProcessRunner git_;
  std::string foreman_;
  std::string root_;
  std::string lane_;
  std::string runs_;
  std::string run_id_;
  bool ended_ = false;
  pid_t bystander_ = 0;
};

TEST_F(LaunchTest, ACleanRunJournalsItsWholeLifecycleAndReleasesTheLane) {
  ASSERT_NO_FATAL_FAILURE(LaunchOk("topic", "true", "true"));
  ASSERT_NO_FATAL_FAILURE(WaitForTheRunToEnd());

  const std::vector<Line> journal = ReadJournal();
  EXPECT_THAT(
      Shape(journal),
      ElementsAre("admit:1:", "reserve:1:worker", "spawn:1:worker",
                  "exit:1:worker", "reserve:1:reviewer", "spawn:1:reviewer",
                  "exit:1:reviewer", "complete:1:", "release:1:"));
  ASSERT_EQ(journal.size(), 9);
  EXPECT_GT(journal[2].pid, 0);
  EXPECT_EQ(journal[2].pid, journal[3].pid);
  EXPECT_EQ(journal[5].pid, journal[6].pid);
  EXPECT_NE(journal[2].pid, journal[5].pid);
  ASSERT_NO_FATAL_FAILURE(ExportJournal("clean"));

  // The lane is free again, and on the step's branch.
  EXPECT_THAT(Claim::Acquire(lane_), IsOk());
  EXPECT_EQ(Git({"rev-parse", "--abbrev-ref", "HEAD"}), "topic");
}

TEST_F(LaunchTest, ForemanWaitExitsWithOutcomeOnCleanRun) {
  ASSERT_NO_FATAL_FAILURE(LaunchOk("topic", "true", "true"));
  ASSERT_OK_AND_ASSIGN(
      test_first::CommandResult result,
      Foreman({"wait", "--runs=" + runs_, "--run=" + run_id_}));
  EXPECT_EQ(result.exit_code, 0) << result.output;
  EXPECT_THAT(result.output, HasSubstr("complete"));
}

TEST_F(LaunchTest, ForemanWaitAcceptsPositionalRunArgument) {
  ASSERT_NO_FATAL_FAILURE(LaunchOk("topic", "true", "true"));
  ASSERT_OK_AND_ASSIGN(test_first::CommandResult result,
                       Foreman({"wait", "--runs=" + runs_, run_id_}));
  EXPECT_EQ(result.exit_code, 0) << result.output;
  EXPECT_THAT(result.output, HasSubstr("complete"));
}

// A corrupt owner.pid is the error exit, not the refusal (3): nothing about the
// invocation was refused.
TEST_F(LaunchTest, ForemanWaitOnACorruptOwnerPidExitsWithTheErrorCode) {
  const std::string run_dir = runs_ + "/corrupt";
  ASSERT_THAT(syscalls::mkdir(run_dir, 0755), IsOk());
  Write(run_dir + "/journal.jsonl", "[\"admit\",1,\"\",\"\"]\n");
  Write(run_dir + "/owner.pid", "not-a-pid\n");
  ASSERT_OK_AND_ASSIGN(test_first::CommandResult result,
                       Foreman({"wait", "--runs=" + runs_, "corrupt"}));
  EXPECT_EQ(result.exit_code, 1) << result.output;
}

absl::StatusOr<std::string> UnreadableStartTime(pid_t) {
  return absl::InternalError("no /proc/PID/stat");
}

// A lane argument that was not a directory crashed a launch twice on
// 2026-10-27. It is refused first, with a message, before the claim writes a
// lock file anywhere.
TEST_F(LaunchTest, ALaneThatIsNotADirectoryIsRefusedFirstWithAMessage) {
  const std::string missing = root_ + "/missing";
  const std::string file = lane_ + "/a.txt";
  for (const std::string &lane : {missing, file}) {
    LaunchOptions options = {.lane = lane,
                             .branch = "topic",
                             .step = "F1",
                             .runs_dir = runs_,
                             .worker_command = "true",
                             .reviewer_command = "true"};
    EXPECT_THAT(
        Launch(git_, options),
        StatusIs(absl::StatusCode::kInvalidArgument,
                 AllOf(HasSubstr(lane), HasSubstr("is not a directory"))))
        << lane;
  }
  EXPECT_THAT(syscalls::stat(missing + "/" + std::string(kLockFileName)),
              StatusIs(absl::StatusCode::kNotFound));
  EXPECT_THAT(testonly::ListDirectory(runs_), IsOkAndHolds(IsEmpty()));
}

TEST_F(LaunchTest, TheBinaryRefusesALaneThatIsNotADirectoryWithExitThree) {
  ASSERT_OK_AND_ASSIGN(
      test_first::CommandResult run,
      Foreman({"launch", "--lane=" + root_ + "/missing", "--branch=topic",
               "--step=F1", "--runs=" + runs_}));
  EXPECT_EQ(run.exit_code, kRefused) << run.output;
  EXPECT_THAT(run.output, HasSubstr("is not a directory"));
}

// A step label whose F number nobody issued is refused (foreman.py
// f_number_problem). The answer is dashboard_lanes.py's: `f-number check F187`
// prints `issued` or `unissued`.
class FNumberTest : public LaunchTest {
 protected:
  // A dashboard_lanes.py that records its arguments and prints `answer`.
  std::vector<std::string> FakeDashboardLanes(const std::string &answer,
                                              int exit_code = 0) {
    Write(root_ + "/dashboard_lanes",
          absl::StrCat("#!/bin/sh\necho \"$@\" >> ", root_, "/dl.args\necho ",
                       answer, "\nexit ", exit_code, "\n"));
    Sh("chmod +x " + root_ + "/dashboard_lanes");
    return {root_ + "/dashboard_lanes"};
  }

  LaunchOptions Options(const std::vector<std::string> &dashboard_lanes) {
    return {.lane = lane_,
            .branch = "topic",
            .step = "F187s1",
            .runs_dir = runs_,
            .worker_command = "true",
            .reviewer_command = "true",
            .mode = RUN_MODE_SINGLE,
            .dashboard_lanes_cmd = dashboard_lanes,
            .dashboard_cmd = {"true"},
            .main_repo = root_ + "/main"};
  }
};

TEST_F(FNumberTest, AnF187NobodyIssuedIsRefusedBeforeTheClaim) {
  std::vector<std::string> cmd = FakeDashboardLanes("unissued");
  EXPECT_THAT(Launch(git_, Options(cmd)),
              StatusIs(absl::StatusCode::kInvalidArgument,
                       AllOf(HasSubstr("F187"), HasSubstr("was not issued"))));
  ASSERT_OK_AND_ASSIGN(std::string args,
                       testonly::ReadFileToString(root_ + "/dl.args"));
  EXPECT_EQ(args, "f-number check F187\n");
  // Nothing was written: no lock file, no run directory.
  EXPECT_THAT(syscalls::stat(lane_ + "/" + std::string(kLockFileName)),
              StatusIs(absl::StatusCode::kNotFound));
  EXPECT_THAT(testonly::ListDirectory(runs_), IsOkAndHolds(IsEmpty()));
}

TEST_F(FNumberTest, ACheckThatCannotBeReadRefusesAndSaysSo) {
  std::vector<std::string> cmd = FakeDashboardLanes("boom", 1);
  EXPECT_THAT(
      Launch(git_, Options(cmd)),
      StatusIs(absl::StatusCode::kInvalidArgument,
               AllOf(HasSubstr("could not check F187"), HasSubstr("boom"))));
}

TEST_F(FNumberTest, AModeThatWritesASummaryNeedsTheDashboardCommands) {
  LaunchOptions options = Options({});
  options.dashboard_lanes_cmd.clear();
  EXPECT_THAT(Launch(git_, options),
              StatusIs(absl::StatusCode::kInvalidArgument,
                       HasSubstr("--dashboard_lanes_cmd")));
}

TEST_F(FNumberTest, AWriteRunThatChecksItsHistoryNeedsTheMainRepository) {
  std::vector<std::string> cmd = FakeDashboardLanes("issued");
  LaunchOptions options = Options(cmd);
  options.main_repo.clear();
  EXPECT_THAT(
      Launch(git_, options),
      StatusIs(absl::StatusCode::kInvalidArgument, HasSubstr("--main_repo")));
}

// The number is the digits right after the first F of the label (foreman.py
// f_number_problem); FIX-F5 has none, so it is not checked.
TEST(FNumberOfTest, IsTheDigitsRightAfterTheFirstF) {
  EXPECT_EQ(FNumberOf("F187s3"), "F187");
  EXPECT_EQ(FNumberOf("F257-decide2"), "F257");
  EXPECT_EQ(FNumberOf("25.33-F12"), "F12");
  EXPECT_EQ(FNumberOf("FIX-F5"), "");
  EXPECT_EQ(FNumberOf("25.33"), "");
  EXPECT_EQ(FNumberOf(""), "");
}

TEST(ParseRunModeTest, NamesTheFourModesAndRefusesTheRest) {
  EXPECT_THAT(ParseRunMode("orchestrator"),
              IsOkAndHolds(RUN_MODE_ORCHESTRATOR));
  EXPECT_THAT(ParseRunMode("single"), IsOkAndHolds(RUN_MODE_SINGLE));
  EXPECT_THAT(ParseRunMode("read-only"), IsOkAndHolds(RUN_MODE_READ_ONLY));
  EXPECT_THAT(ParseRunMode("turns"), IsOkAndHolds(RUN_MODE_TURNS));
  EXPECT_THAT(ParseRunMode("fast"),
              StatusIs(absl::StatusCode::kInvalidArgument,
                       HasSubstr("--mode fast is not orchestrator")));
}

// foreman.py default_main_repo: the flag, else $DCFS_MAIN_REPO, else the
// checkout under the home directory.
TEST(MainRepoOfTest, IsTheFlagThenTheEnvironmentThenTheHome) {
  EXPECT_EQ(MainRepoOf("/flag", "/env", "/home/u"), "/flag");
  EXPECT_EQ(MainRepoOf("", "/env", "/home/u"), "/env");
  EXPECT_EQ(MainRepoOf("", "", "/home/u"), "/home/u/Sources/dircachefs");
}

TEST(DashboardCommandTest, IsTheFlagSplitAtSpacesOrThePythonScriptOfMain) {
  EXPECT_THAT(DashboardCommand("python3 /x/lanes.py  --db", "/main", "a.py"),
              ElementsAre("python3", "/x/lanes.py", "--db"));
  EXPECT_THAT(DashboardCommand("", "/main", "dashboard.py"),
              ElementsAre("python3", "-I", "/main/tools/agents/dashboard.py"));
}

// A launch that fails once the owner is forked has told its caller there is no
// run; no owner may go on holding the lane, with no pid file to find it by.
// The worker blocks on a fifo, so a surviving owner would still hold the claim.
TEST_F(LaunchTest, ALaunchThatFailsAfterTheForkLeavesNoOwner) {
  LaunchOptions options = {.lane = lane_,
                           .branch = "topic",
                           .step = "F1",
                           .runs_dir = runs_,
                           .worker_command = BlockingWorker(false),
                           .reviewer_command = "true",
                           .start_ticks = UnreadableStartTime};
  EXPECT_THAT(Launch(git_, options), StatusIs(absl::StatusCode::kInternal));

  absl::StatusOr<Claim> claim = Claim::Acquire(lane_);
  EXPECT_THAT(claim, IsOk()) << "an owner still holds the lane";
  if (!claim.ok()) {
    // Lets the surviving owner end: the worker is up, then released.
    AwaitTheWorker();
    ReleaseTheWorker();
    WaitForTheRunToEnd();
  }
}

TEST_F(LaunchTest, TheRunRecordsItsLaunchAndEachChildWithAStableHandle) {
  ASSERT_NO_FATAL_FAILURE(LaunchOk("topic", "true", "true"));
  ASSERT_NO_FATAL_FAILURE(WaitForTheRunToEnd());

  ASSERT_OK_AND_ASSIGN(std::string launch_json,
                       testonly::ReadFileToString(RunDir() + "/launch.json"));
  LaunchSpec launch;
  ASSERT_THAT(google::protobuf::json::JsonStringToMessage(launch_json, &launch),
              IsOk());
  EXPECT_EQ(launch.run_id(), run_id_);
  EXPECT_EQ(launch.branch(), "topic");
  EXPECT_EQ(launch.step(), "F1");

  ASSERT_OK_AND_ASSIGN(std::string table_json,
                       testonly::ReadFileToString(RunDir() + "/children.json"));
  ChildTable table;
  ASSERT_THAT(google::protobuf::json::JsonStringToMessage(table_json, &table),
              IsOk());
  ASSERT_EQ(table.children_size(), 2);
  const std::vector<Line> journal = ReadJournal();
  EXPECT_EQ(table.children(0).role(), "worker");
  EXPECT_EQ(table.children(0).pid(), journal[2].pid);
  EXPECT_FALSE(table.children(0).start_ticks().empty());
  EXPECT_EQ(table.children(0).state(), "exited");
  EXPECT_EQ(table.children(1).role(), "reviewer");
  EXPECT_EQ(table.children(1).state(), "exited");
}

// `--backend` names the backend of both roles; the fake opencode prints one
// text event with a session and JOB-COMPLETE, whatever it is asked.
TEST_F(LaunchTest, ARunNamesItsBackendAndRunsItsRolesThroughIt) {
  Write(root_ + "/opencode",
        "#!/bin/sh\ncat >/dev/null\n"
        "echo '{\"type\":\"text\",\"sessionID\":\"ses_L\",\"part\":"
        "{\"type\":\"text\",\"text\":\"JOB-COMPLETE\"}}'\n");
  Sh("chmod +x " + root_ + "/opencode");
  ASSERT_OK_AND_ASSIGN(
      test_first::CommandResult run,
      Foreman({"launch", "--mode=turns", "--lane=" + lane_, "--branch=topic",
               "--step=F1", "--runs=" + runs_, "--backend=opencode",
               "--backend_binary=" + root_ + "/opencode",
               "--model=opencode-go/claude-haiku-5-5",
               "--worker_prompt=do the step", "--reviewer_prompt=review it"}));
  ASSERT_EQ(run.exit_code, 0) << run.output;
  run_id_ = std::string(absl::StripAsciiWhitespace(run.output));
  ASSERT_NO_FATAL_FAILURE(WaitForTheRunToEnd());

  EXPECT_THAT(
      Shape(ReadJournal()),
      ElementsAre("admit:1:", "reserve:1:worker", "spawn:1:worker",
                  "exit:1:worker", "reserve:1:reviewer", "spawn:1:reviewer",
                  "exit:1:reviewer", "complete:1:", "release:1:"));
  ASSERT_OK_AND_ASSIGN(std::string launch_json,
                       testonly::ReadFileToString(RunDir() + "/launch.json"));
  LaunchSpec launch;
  ASSERT_THAT(google::protobuf::json::JsonStringToMessage(launch_json, &launch),
              IsOk());
  EXPECT_EQ(launch.backend(), "opencode");
  EXPECT_EQ(launch.worker_prompt(), "do the step");
  EXPECT_EQ(launch.reviewer_prompt(), "review it");
  EXPECT_EQ(launch.model(), "opencode-go/claude-haiku-5-5");
  ASSERT_OK_AND_ASSIGN(
      std::string result_json,
      testonly::ReadFileToString(RunDir() + "/reviewer.result.json"));
  TurnResult result;
  ASSERT_THAT(google::protobuf::json::JsonStringToMessage(result_json, &result),
              IsOk());
  EXPECT_EQ(result.session_id(), "ses_L");
  EXPECT_TRUE(result.job_complete());
}

// The production path of a run: the binary checks the F number, the owner runs
// the worker (a fake opencode that commits to the lane), and the run ends with
// its summary, tokens and ledger row.
TEST_F(LaunchTest, ASingleRunThroughTheBinaryLeavesItsSummaryAndLedgerRow) {
  Write(root_ + "/opencode",
        "#!/bin/sh\ncat >/dev/null\n"
        "echo work >> work.txt\ngit add work.txt\n"
        "git commit -q -m '1.1: work'\n"
        "echo '{\"type\":\"text\",\"sessionID\":\"ses_L\",\"part\":"
        "{\"type\":\"text\",\"text\":\"JOB-COMPLETE\"}}'\n");
  Write(root_ + "/dl",
        absl::StrCat("#!/bin/sh\n[ \"$1\" = f-number ] && { echo issued; exit "
                     "0; }\nprintf '%s\\n' \"$@\" >> ",
                     root_, "/dl.args\n"));
  Write(root_ + "/dash",
        absl::StrCat("#!/bin/sh\necho \"$@\" >> ", root_, "/dash.args\n"));
  Sh(absl::StrCat("chmod +x ", root_, "/opencode ", root_, "/dl ", root_,
                  "/dash"));
  ASSERT_OK_AND_ASSIGN(
      test_first::CommandResult run,
      Foreman({"launch", "--mode=single", "--no_history_check",
               "--lane=" + lane_, "--branch=topic", "--step=F1",
               "--runs=" + runs_, "--backend=opencode",
               "--backend_binary=" + root_ + "/opencode",
               "--model=opencode-go/claude-haiku-5-5",
               "--worker_prompt=do the step",
               "--dashboard_lanes_cmd=" + root_ + "/dl",
               "--dashboard_cmd=" + root_ + "/dash"}));
  ASSERT_EQ(run.exit_code, 0) << run.output;
  run_id_ = std::string(absl::StripAsciiWhitespace(run.output));
  ASSERT_NO_FATAL_FAILURE(WaitForTheRunToEnd());

  EXPECT_THAT(
      Shape(ReadJournal()),
      ElementsAre("admit:1:", "reserve:1:worker", "spawn:1:worker",
                  "exit:1:worker", "complete:1:", "tokens_written:1:",
                  "summary_written:1:", "ledger_added:1:", "release:1:"));
  ASSERT_OK_AND_ASSIGN(std::string summary,
                       testonly::ReadFileToString(RunDir() + "/summary.md"));
  EXPECT_THAT(summary, HasSubstr("1.1: work"));
  ASSERT_OK_AND_ASSIGN(std::string ledger,
                       testonly::ReadFileToString(root_ + "/dl.args"));
  EXPECT_THAT(ledger, HasSubstr("ledger\nadd\nstep=F1\nagent=opencode\n"));
  EXPECT_THAT(testonly::ReadFileToString(root_ + "/dash.args"),
              IsOkAndHolds("refresh\n"));
}

TEST_F(LaunchTest, AModeThatIsNotOneOfTheFourIsRefused) {
  ASSERT_OK_AND_ASSIGN(
      test_first::CommandResult run,
      Foreman({"launch", "--mode=bogus", "--lane=" + lane_, "--branch=topic",
               "--step=F1", "--runs=" + runs_}));
  EXPECT_EQ(run.exit_code, kRefused) << run.output;
  EXPECT_THAT(run.output, HasSubstr("--mode bogus"));
}

// A read-only run has no branch: the lane stays on the branch it was on, and
// the worker's text is the report.
TEST_F(LaunchTest, AReadOnlyRunThroughTheBinaryLeavesTheLaneOnItsBranch) {
  Write(root_ + "/opencode",
        "#!/bin/sh\ncat >/dev/null\n"
        "printf '%s\\n' '{\"type\":\"text\",\"sessionID\":\"ses_L\",\"part\":"
        "{\"type\":\"text\",\"text\":\"all fine\\n\\nJOB-COMPLETE\"}}'\n");
  Write(root_ + "/dl", "#!/bin/sh\n[ \"$1\" = f-number ] && echo issued\n:\n");
  Write(root_ + "/dash", "#!/bin/sh\n:\n");
  Sh(absl::StrCat("chmod +x ", root_, "/opencode ", root_, "/dl ", root_,
                  "/dash"));
  ASSERT_OK_AND_ASSIGN(
      test_first::CommandResult run,
      Foreman({"launch", "--mode=read-only", "--lane=" + lane_, "--step=F1",
               "--runs=" + runs_, "--backend=opencode",
               "--backend_binary=" + root_ + "/opencode",
               "--model=opencode-go/claude-haiku-5-5",
               "--worker_prompt=survey it",
               "--dashboard_lanes_cmd=" + root_ + "/dl",
               "--dashboard_cmd=" + root_ + "/dash"}));
  ASSERT_EQ(run.exit_code, 0) << run.output;
  run_id_ = std::string(absl::StripAsciiWhitespace(run.output));
  ASSERT_NO_FATAL_FAILURE(WaitForTheRunToEnd());

  EXPECT_EQ(Git({"rev-parse", "--abbrev-ref", "HEAD"}), "main");
  EXPECT_THAT(testonly::ReadFileToString(RunDir() + "/report.md"),
              IsOkAndHolds("all fine\n\n"));
}

// Without --dashboard_lanes_cmd the command is dashboard_lanes.py of the main
// repository: $DCFS_MAIN_REPO, else ~/Sources/dircachefs (foreman.py's
// default_main_repo). The script says the number is not issued, so the launch
// is refused after it has run.
TEST_F(LaunchTest, TheDashboardCommandDefaultsToTheMainRepositorysScript) {
  for (const std::string &main :
       {root_ + "/by_env", root_ + "/home/Sources/dircachefs"}) {
    Sh(absl::StrCat("mkdir -p ", main, "/tools/agents"));
    Write(main + "/tools/agents/dashboard_lanes.py",
          absl::StrCat("import sys\n"
                       "open('",
                       main,
                       ".args', 'a').write(' '.join(sys.argv[1:]) + '\\n')\n"
                       "print('unissued')\n"));
  }
  const std::vector<std::string> launch = {
      foreman_,         "launch",    "--lane=" + lane_,
      "--branch=topic", "--step=F1", "--runs=" + runs_};
  std::vector<std::string> from_env = {"env",
                                       "DCFS_MAIN_REPO=" + root_ + "/by_env"};
  from_env.insert(from_env.end(), launch.begin(), launch.end());
  ASSERT_OK_AND_ASSIGN(test_first::CommandResult by_env, git_.Run(from_env));
  EXPECT_EQ(by_env.exit_code, kRefused) << by_env.output;
  EXPECT_THAT(by_env.output, HasSubstr("was not issued"));
  EXPECT_THAT(testonly::ReadFileToString(root_ + "/by_env.args"),
              IsOkAndHolds("f-number check F1\n"));

  std::vector<std::string> from_home = {"env", "-u", "DCFS_MAIN_REPO",
                                        "HOME=" + root_ + "/home"};
  from_home.insert(from_home.end(), launch.begin(), launch.end());
  ASSERT_OK_AND_ASSIGN(test_first::CommandResult by_home, git_.Run(from_home));
  EXPECT_EQ(by_home.exit_code, kRefused) << by_home.output;
  EXPECT_THAT(
      testonly::ReadFileToString(root_ + "/home/Sources/dircachefs.args"),
      IsOkAndHolds("f-number check F1\n"));
}

TEST_F(LaunchTest, ASecondLaunchOfAHeldLaneIsRefusedAndNothingChanges) {
  ASSERT_NO_FATAL_FAILURE(LaunchOk("topic", BlockingWorker(false)));
  ASSERT_NO_FATAL_FAILURE(AwaitTheWorker());
  const std::string before = Snapshot();
  const std::string holder = run_id_;

  ASSERT_OK_AND_ASSIGN(test_first::CommandResult second,
                       RunLaunch("other", "true"));
  EXPECT_EQ(second.exit_code, kRefused);
  EXPECT_THAT(second.output, HasSubstr(holder));
  EXPECT_EQ(Snapshot(), before);
  const std::vector<std::string> probe = {"git",
                                          "-C",
                                          lane_,
                                          "rev-parse",
                                          "--verify",
                                          "--quiet",
                                          "refs/heads/other"};
  ASSERT_OK_AND_ASSIGN(test_first::CommandResult other, git_.Run(probe));
  EXPECT_NE(other.exit_code, 0);

  ASSERT_NO_FATAL_FAILURE(ReleaseTheWorker());
  ASSERT_NO_FATAL_FAILURE(WaitForTheRunToEnd());
  const std::vector<Line> journal = ReadJournal();
  EXPECT_EQ(absl::c_count(Shape(journal), "refuse:2:"), 1);
  std::vector<Line> without_refusal;
  absl::c_copy_if(journal, std::back_inserter(without_refusal),
                  [](const Line &line) { return line.action != "refuse"; });
  EXPECT_THAT(Shape(without_refusal), Shape(CleanRun()));
  ASSERT_NO_FATAL_FAILURE(ExportJournal("refused"));
}

TEST_F(LaunchTest, ARefusalBeforeTheHolderPublishesNamesNoEarlierRun) {
  ASSERT_NO_FATAL_FAILURE(LaunchOk("topic", "true", "true"));
  ASSERT_NO_FATAL_FAILURE(WaitForTheRunToEnd());
  const std::string finished = run_id_;
  const std::vector<Line> before = ReadJournal();

  // Run B has the claim and has not published: the launch's preflight and
  // apply come first.
  ASSERT_OK_AND_ASSIGN(Claim unpublished, Claim::Acquire(lane_));
  ASSERT_OK_AND_ASSIGN(test_first::CommandResult third,
                       RunLaunch("other", "true"));

  EXPECT_EQ(third.exit_code, kRefused);
  EXPECT_THAT(third.output, Not(HasSubstr(finished)));
  EXPECT_EQ(Shape(ReadJournal()), Shape(before));
}

TEST_F(LaunchTest, ADirtyLaneIsRefusedBeforeAnythingIsWritten) {
  Write(lane_ + "/a.txt", "changed\n");
  const std::string before = Snapshot();

  ASSERT_OK_AND_ASSIGN(test_first::CommandResult run,
                       RunLaunch("topic", "true"));
  EXPECT_EQ(run.exit_code, kRefused);
  EXPECT_THAT(run.output, HasSubstr("uncommitted"));
  EXPECT_EQ(Snapshot(), before);
  // The claim was taken for the decision and dropped with it.
  EXPECT_THAT(Claim::Acquire(lane_), IsOk());
}

TEST_F(LaunchTest, ABranchWithCommitsTheBaseLacksIsContinuedNotReset) {
  Git({"switch", "-q", "-c", "topic"});
  Write(lane_ + "/topic.txt", "t\n");
  Git({"add", "topic.txt"});
  Git({"commit", "-q", "-m", "topic work"});
  const std::string tip = Git({"rev-parse", "topic"});
  Git({"switch", "-q", "main"});
  Write(lane_ + "/b.txt", "b\n");
  Git({"add", "b.txt"});
  Git({"commit", "-q", "-m", "main moved"});

  ASSERT_NO_FATAL_FAILURE(LaunchOk("topic", "true", "true"));
  ASSERT_NO_FATAL_FAILURE(WaitForTheRunToEnd());

  EXPECT_EQ(Git({"rev-parse", "--abbrev-ref", "HEAD"}), "topic");
  EXPECT_EQ(Git({"rev-parse", "topic"}), tip);
}

TEST_F(LaunchTest, AStopSignalsExactlyTheRecordedChildrenAndWaitsForThem) {
  // A process of the test's own that the run never recorded.
  ASSERT_OK_AND_ASSIGN(bystander_, syscalls::fork());
  if (bystander_ == 0) {
    const std::vector<std::string> argv = {"sh", "-c",
                                           "read x < " + Fifo("go3")};
    syscalls::execv("/bin/sh", argv).IgnoreError();
    syscalls::_exit(127);
  }
  ASSERT_NO_FATAL_FAILURE(LaunchOk("topic", BlockingWorker(true)));
  ASSERT_NO_FATAL_FAILURE(AwaitTheWorker());
  ASSERT_OK_AND_ASSIGN(std::string gc_text,
                       testonly::ReadFileToString(root_ + "/grandchild"));
  const pid_t grandchild = std::stoi(gc_text);

  ASSERT_OK_AND_ASSIGN(
      test_first::CommandResult stop,
      Foreman({"stop", "--runs=" + runs_, "--run=" + run_id_}));
  ASSERT_EQ(stop.exit_code, 0) << stop.output;
  ASSERT_NO_FATAL_FAILURE(WaitForTheRunToEnd());

  const std::vector<Line> journal = ReadJournal();
  EXPECT_THAT(Shape(journal),
              ElementsAre("admit:1:", "reserve:1:worker", "spawn:1:worker",
                          "stop:1:", "signal:1:worker", "exit:1:worker",
                          "stopped:1:", "release:1:"));
  ASSERT_EQ(journal.size(), 8);
  EXPECT_EQ(journal[2].pid, journal[4].pid);
  EXPECT_EQ(journal[2].pid, journal[5].pid);
  ASSERT_NO_FATAL_FAILURE(ExportJournal("stop"));

  // The worker's group is gone (the grandchild exits on the group's signal),
  // and the process nobody recorded is still there.
  AwaitExit(grandchild);
  EXPECT_THAT(syscalls::kill(bystander_, 0), IsOk());
}

TEST_F(LaunchTest, TheRunWaitsForAChildThatOutlivesTheLauncher) {
  ASSERT_NO_FATAL_FAILURE(LaunchOk("topic", BlockingWorker(false)));
  // The launcher has returned; the worker, its child, is still running.
  ASSERT_NO_FATAL_FAILURE(AwaitTheWorker());

  EXPECT_THAT(Claim::Acquire(lane_), StatusIs(absl::StatusCode::kUnavailable));
  for (const Line &line : ReadJournal()) {
    EXPECT_NE(line.action, "exit");
    EXPECT_NE(line.action, "complete");
    EXPECT_NE(line.action, "release");
  }

  ASSERT_NO_FATAL_FAILURE(ReleaseTheWorker());
  ASSERT_NO_FATAL_FAILURE(WaitForTheRunToEnd());
  EXPECT_THAT(Shape(ReadJournal()), Shape(CleanRun()));
  ASSERT_NO_FATAL_FAILURE(ExportJournal("outlive"));
}

}  // namespace
}  // namespace dcfs::foreman
