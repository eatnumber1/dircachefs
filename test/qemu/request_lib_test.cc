// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Self-check of the request-count gate: the real
// guest/request_lib.sh delta over canned cost-counter snapshots
// (dcfs/testonly/cost_counter.h's format), and strace_lib.sh's budget
// comparison failing a request count above its budget, naming the budgets
// file. Without this, a delta that read nothing would pass every budget.
// Environment, from BUILD.bazel: BUSYBOX, STRACE_LIB, REQUEST_LIB,
// TESTUTIL.
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/busybox_shell.h"
#include "test/qemu/test_environment_value.h"

namespace dcfs {
namespace {

using ::testing::Eq;

class RequestLibTest : public testing::Test {
 protected:
  void SetUp() override {
    ASSERT_OK_AND_ASSIGN(BusyboxShell shell,
                         BusyboxShell::Create({"awk", "cat", "grep", "tr"}));
    shell_ = std::make_unique<BusyboxShell>(std::move(shell));
    strace_lib_ = TestEnvironmentValue("STRACE_LIB");
    ASSERT_FALSE(strace_lib_.empty()) << "STRACE_LIB is not set";
    ASSERT_OK_AND_ASSIGN(std::string testutil,
                         syscalls::realpath(TestEnvironmentValue("TESTUTIL")));
    // The guest has testutil on its PATH; here it is a function of the shell.
    shell_->AddFunction("testutil", absl::StrCat("'", testutil, "' \"$@\""));
    request_lib_ = TestEnvironmentValue("REQUEST_LIB");
    ASSERT_FALSE(request_lib_.empty()) << "REQUEST_LIB is not set";
    ASSERT_THAT(shell_->WriteFile(
                    "before",
                    "steps 10\ntransactions 1\ndurable_transactions 0\n"
                    "backing_calls 3\nrequest.GETATTR 4\nrequest.LOOKUP 2\n"
                    "request.OPEN 0\nrequest.OPENDIR 0\nrequest.READDIR 0\n"
                    "request.READDIRPLUS 0\n"),
                absl_testing::IsOk());
    ASSERT_THAT(shell_->WriteFile(
                    "after",
                    "steps 50\ntransactions 2\ndurable_transactions 0\n"
                    "backing_calls 9\nrequest.GETATTR 5\nrequest.LOOKUP 12\n"
                    "request.OPEN 0\nrequest.OPENDIR 0\nrequest.READDIR 0\n"
                    "request.READDIRPLUS 3\n"),
                absl_testing::IsOk());
  }

  // Sources both libraries (positional parameters 1 and 2), runs `body` in
  // the work directory's files by their names and prints its output.
  std::string Run(const std::string &body) {
    absl::StatusOr<std::string> out =
        shell_->Output(absl::StrCat(". \"$1\"\n. \"$2\"\ncd \"$3\"\n", body),
                       {strace_lib_, request_lib_, shell_->work()});
    EXPECT_THAT(out, absl_testing::IsOk());
    return out.ok() ? *out : "";
  }

  std::unique_ptr<BusyboxShell> shell_;
  std::string strace_lib_;
  std::string request_lib_;
};

TEST_F(RequestLibTest, TheDeltaOfEachOpcodeBetweenTwoSnapshots) {
  EXPECT_THAT(Run("request_delta before after"),
              Eq("LOOKUP 10\nGETATTR 1\nREADDIRPLUS 3\nREADDIR 0\n"
                 "OPENDIR 0\nOPEN 0\n"));
}

// An opcode that a snapshot lacks, or a snapshot that is not there, is a
// failure, never a count of 0 that every budget accepts.
TEST_F(RequestLibTest, AnAbsentCounterOrSnapshotFailsTheDelta) {
  ASSERT_THAT(shell_->WriteFile("lacking", "steps 10\nrequest.GETATTR 4\n"),
              absl_testing::IsOk());
  EXPECT_THAT(Run("request_delta before lacking\necho \"status=$?\""),
              Eq("status=1\n"));
  EXPECT_THAT(Run("request_delta lacking after\necho \"status=$?\""),
              Eq("status=1\n"));
  EXPECT_THAT(Run("request_delta before none\necho \"status=$?\""),
              Eq("status=1\n"));
}

TEST_F(RequestLibTest, CountsEqualToTheBudgetsAreAccepted) {
  ASSERT_THAT(shell_->WriteFile(
                  "budgets", "op LOOKUP 10\nop GETATTR 1\nop READDIRPLUS 3\n"),
              absl_testing::IsOk());
  EXPECT_THAT(Run(R"(request_delta before after >counts
strace_budget_compare budgets counts op request_budgets.txt
echo "status=$?")"),
              Eq("status=0\n"));
}

TEST_F(RequestLibTest, ACountAboveItsBudgetFailsNamingTheFile) {
  ASSERT_THAT(shell_->WriteFile("tight", "op LOOKUP 9\nop GETATTR 1\n"),
              absl_testing::IsOk());
  EXPECT_THAT(Run(R"(request_delta before after >counts
strace_budget_compare tight counts op request_budgets.txt
echo "status=$?")"),
              Eq("op LOOKUP: count rose from 9 to 10; raising a budget is a "
                 "deliberate edit of request_budgets.txt whose commit says "
                 "why\nstatus=1\n"));
}

}  // namespace
}  // namespace dcfs
