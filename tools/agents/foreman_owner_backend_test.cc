// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The run owner with a backend (foreman_backend.h) that runs a CLI: the
// opencode backend against a fake `opencode` executable, a script that prints
// a recorded event stream (testdata/opencode_run_*.jsonl) and records how it
// was started.
#include <fcntl.h>

#include <string>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "dcfs/backing_syscalls.h"
#include "dcfs/fd.h"
#include "dcfs/syscalls.h"
#include "dcfs/syscalls_process.h"
#include "dcfs/testonly/assert_ok_and_assign.h"
#include "dcfs/testonly/files.h"
#include "gmock/gmock.h"
#include "google/protobuf/json/json.h"
#include "gtest/gtest.h"
#include "tools/agents/foreman.pb.h"
#include "tools/agents/foreman_journal.h"
#include "tools/agents/foreman_owner.h"

namespace dcfs::foreman {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::StatusIs;
using ::testing::ElementsAre;
using ::testing::HasSubstr;

constexpr char kModel[] = "opencode-go/claude-haiku-5-5";

// The fake opencode. What it is given goes to $FAKE_OUT; what it prints and
// how it exits are $FAKE_EVENTS and $FAKE_EXIT.
constexpr char kFakeOpencode[] = R"sh(#!/bin/sh
{
  echo "ARGS: $*"
  echo "PWD: $(pwd -P)"
  echo "STDIN: $(cat)"
  echo "CONFIG: $OPENCODE_CONFIG_CONTENT"
  echo "STRAY: ${OPENCODE_CONFIG-unset}"
} >> "$FAKE_OUT"
echo "diagnostic" >&2
cat "$FAKE_EVENTS"
exit "${FAKE_EXIT:-0}"
)sh";

absl::Status WriteFile(const std::string &path, const std::string &text,
                       mode_t mode = 0644) {
  absl::StatusOr<FileDescriptor> fd =
      syscalls::open(path, O_WRONLY | O_CREAT | O_TRUNC, mode);
  if (!fd.ok()) return fd.status();
  return backing::Write(*fd, text.data(), text.size()).status();
}

// The actions of a journal, in order.
std::vector<std::string> Actions(const std::string &journal) {
  std::vector<std::string> actions;
  for (std::string_view line : absl::StrSplit(journal, '\n')) {
    if (line.empty()) continue;
    // ["action",1,...
    actions.emplace_back(line.substr(2, line.find('"', 2) - 2));
  }
  return actions;
}

class OwnerBackendTest : public ::testing::Test {
 protected:
  void SetUp() override {
    ASSERT_OK_AND_ASSIGN(root_, syscalls::mkdtemp("/tmp/owner_backend.XXXXXX"));
    run_dir_ = root_ + "/run";
    lane_ = root_ + "/lane";
    ASSERT_THAT(syscalls::mkdir(run_dir_, 0755), IsOk());
    ASSERT_THAT(syscalls::mkdir(run_dir_ + "/control", 0755), IsOk());
    ASSERT_THAT(syscalls::mkdir(lane_, 0755), IsOk());
    ASSERT_THAT(WriteFile(root_ + "/opencode", kFakeOpencode, 0755), IsOk());
    ASSERT_THAT(WriteFile(root_ + "/events", Recorded("opencode_run_ok.jsonl")),
                IsOk());
    environment_ = {"PATH=/usr/bin:/bin", "FAKE_OUT=" + root_ + "/invocations",
                    "FAKE_EVENTS=" + root_ + "/events",
                    // Config the backend must not let opencode load.
                    "OPENCODE_CONFIG=/elsewhere/opencode.json"};
    launch_.set_run_id("r1");
    launch_.set_lane(lane_);
    launch_.set_backend("opencode");
    launch_.set_backend_binary(root_ + "/opencode");
    launch_.set_model(kModel);
    launch_.set_reviewer_model(kModel);
    launch_.set_worker_prompt("do the step");
    launch_.set_reviewer_prompt("review it");
  }

  void TearDown() override { testonly::RemoveAll(root_); }

  static std::string Recorded(const std::string &name) {
    absl::StatusOr<std::string> text =
        testonly::ReadFileToString("tools/agents/testdata/" + name);
    EXPECT_THAT(text, IsOk()) << name;
    return text.ok() ? *text : "";
  }

  absl::Status Run() {
    absl::StatusOr<Journal> journal =
        Journal::OpenFile(run_dir_ + "/journal.jsonl", Journal::Open::kCreate);
    if (!journal.ok()) return journal.status();
    return RunOwner(launch_, run_dir_, *std::move(journal), syscalls::waitid,
                    environment_);
  }

  std::string Read(const std::string &path) {
    absl::StatusOr<std::string> text = testonly::ReadFileToString(path);
    EXPECT_THAT(text, IsOk()) << path;
    return text.ok() ? *text : "";
  }

  TurnResult Result(const std::string &role) {
    TurnResult result;
    EXPECT_THAT(google::protobuf::json::JsonStringToMessage(
                    Read(run_dir_ + "/" + role + ".result.json"), &result),
                IsOk());
    return result;
  }

  std::string root_;
  std::string run_dir_;
  std::string lane_;
  LaunchSpec launch_;
  std::vector<std::string> environment_;
};

TEST_F(OwnerBackendTest, EachRoleRunsAsATurnOfTheBackendInTheLane) {
  ASSERT_THAT(Run(), IsOk());

  EXPECT_THAT(Actions(Read(run_dir_ + "/journal.jsonl")),
              ElementsAre("admit", "reserve", "spawn", "exit", "reserve",
                          "spawn", "exit", "complete", "release"));
  std::string invocations = Read(root_ + "/invocations");
  EXPECT_THAT(invocations,
              HasSubstr(absl::StrCat("ARGS: run --standalone --format json "
                                     "--model ",
                                     kModel, "\n")));
  // The prompt is the turn's standard input, the lane its directory.
  EXPECT_THAT(invocations, HasSubstr("STDIN: do the step\n"));
  EXPECT_THAT(invocations, HasSubstr("STDIN: review it\n"));
  EXPECT_THAT(invocations, HasSubstr(absl::StrCat("PWD: ", lane_, "\n")));
  // The worker may edit and run commands; the reviewer may not. Neither
  // loads the config the environment names.
  EXPECT_THAT(invocations, HasSubstr("\"bash\":{\"*\":\"allow\""));
  EXPECT_THAT(invocations, HasSubstr("\"bash\":\"deny\""));
  EXPECT_THAT(invocations, HasSubstr("STRAY: unset\n"));
  EXPECT_FALSE(absl::StrContains(invocations, "STRAY: /elsewhere"));
}

TEST_F(OwnerBackendTest, TheTurnsOutputAndResultAreKept) {
  ASSERT_THAT(Run(), IsOk());

  EXPECT_EQ(Read(run_dir_ + "/worker.out"), Recorded("opencode_run_ok.jsonl"));
  EXPECT_EQ(Read(run_dir_ + "/worker.err"), "diagnostic\n");
  TurnResult result = Result("worker");
  EXPECT_EQ(result.session_id(), "ses_e9282b164ffehZqQrva5FbVYaU");
  EXPECT_TRUE(result.ended_cleanly());
  EXPECT_TRUE(result.job_complete());
  EXPECT_EQ(Result("reviewer").session_id(), result.session_id());
}

// Design note section 3: a turn ending is a journal event, never an exit.
TEST_F(OwnerBackendTest, ATurnWithoutJobCompleteIsAJournalEventNotAnExit) {
  ASSERT_THAT(WriteFile(root_ + "/events",
                        R"({"type":"text","sessionID":"ses_1","part":)"
                        R"({"type":"text","text":"I am done"}})"
                        "\n"),
              IsOk());

  ASSERT_THAT(Run(), IsOk());

  std::string journal = Read(run_dir_ + "/journal.jsonl");
  EXPECT_THAT(Actions(journal),
              ElementsAre("admit", "reserve", "spawn", "exit",
                          "no_job_complete", "reserve", "spawn", "exit",
                          "no_job_complete", "complete", "release"));
  EXPECT_THAT(journal, HasSubstr("[\"no_job_complete\",1,\"worker\""));
  EXPECT_FALSE(Result("worker").job_complete());
}

TEST_F(OwnerBackendTest, AFailedTurnIsAJournalEventWithItsError) {
  ASSERT_THAT(
      WriteFile(root_ + "/events", Recorded("opencode_run_free_limit.jsonl")),
      IsOk());
  environment_.emplace_back("FAKE_EXIT=1");

  ASSERT_THAT(Run(), IsOk());

  EXPECT_THAT(
      Actions(Read(run_dir_ + "/journal.jsonl")),
      ElementsAre("admit", "reserve", "spawn", "exit", "turn_failed", "reserve",
                  "spawn", "exit", "turn_failed", "complete", "release"));
  TurnResult result = Result("worker");
  EXPECT_FALSE(result.ended_cleanly());
  EXPECT_EQ(result.error().retry_after_ms(), 120000);
}

TEST_F(OwnerBackendTest, ARefusedModelStartsNothing) {
  launch_.set_model("anthropic/claude-opus-5-5");

  EXPECT_THAT(Run(), StatusIs(absl::StatusCode::kInvalidArgument,
                              HasSubstr("anthropic")));

  // No child was reserved, and the run released the lane.
  std::string journal = Read(run_dir_ + "/journal.jsonl");
  EXPECT_THAT(Actions(journal),
              ElementsAre("admit", "stop", "stopped", "release"));
  EXPECT_THAT(testonly::ReadFileToString(root_ + "/invocations"),
              StatusIs(absl::StatusCode::kNotFound));
}

TEST_F(OwnerBackendTest, AnUnknownBackendIsRefused) {
  launch_.set_backend("nope");

  EXPECT_THAT(Run(),
              StatusIs(absl::StatusCode::kInvalidArgument, HasSubstr("nope")));

  EXPECT_THAT(Actions(Read(run_dir_ + "/journal.jsonl")),
              ElementsAre("admit", "stop", "stopped", "release"));
}

TEST_F(OwnerBackendTest, AnOpencodeBackendWithoutItsProgramIsRefused) {
  launch_.clear_backend_binary();

  EXPECT_THAT(Run(), StatusIs(absl::StatusCode::kInvalidArgument,
                              HasSubstr("path of the opencode program")));
}

TEST_F(OwnerBackendTest, TheShellRolesStayForFakeWorkers) {
  launch_.clear_backend();
  launch_.set_worker_command("echo worker-says-hi");
  launch_.set_reviewer_command("true");

  ASSERT_THAT(Run(), IsOk());

  EXPECT_THAT(Actions(Read(run_dir_ + "/journal.jsonl")),
              ElementsAre("admit", "reserve", "spawn", "exit", "reserve",
                          "spawn", "exit", "complete", "release"));
  EXPECT_EQ(Read(run_dir_ + "/worker.out"), "worker-says-hi\n");
}

TEST_F(OwnerBackendTest, AFailingShellRoleJournalsOnlyWhatItDidBefore) {
  launch_.clear_backend();
  launch_.set_worker_command("exit 3");
  launch_.set_reviewer_command("true");

  ASSERT_THAT(Run(), IsOk());

  // formal/ForemanTrace.tla replays a fake-worker journal, so a shell role's
  // failure stays what it was: its exit, with no turn event after it.
  EXPECT_THAT(Actions(Read(run_dir_ + "/journal.jsonl")),
              ElementsAre("admit", "reserve", "spawn", "exit", "reserve",
                          "spawn", "exit", "complete", "release"));
}

}  // namespace
}  // namespace dcfs::foreman
