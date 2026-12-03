// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The journal line is the one formal/ForemanTrace.tla replays and
// tools/agents/foreman.py writes.
#include "tools/agents/foreman_journal.h"

#include <sys/types.h>

#include <string>

#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "dcfs/syscalls.h"
#include "dcfs/testonly/assert_ok_and_assign.h"
#include "dcfs/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs::foreman {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::StatusIs;

class JournalTest : public ::testing::Test {
 protected:
  void SetUp() override {
    ASSERT_OK_AND_ASSIGN(dir_, syscalls::mkdtemp("/tmp/journal.XXXXXX"));
    path_ = dir_ + "/journal.jsonl";
  }
  void TearDown() override { testonly::RemoveAll(dir_); }

  std::string dir_;
  std::string path_;
};

TEST(JournalLineTest, AnEventWithoutAPidIsAFourElementArray) {
  EXPECT_THAT(FormatJournalLine({.action = "admit"}),
              ::absl_testing::IsOkAndHolds(R"(["admit",1,"",""])"));
}

TEST(JournalLineTest, AChildEventEndsWithItsPid) {
  EXPECT_THAT(
      FormatJournalLine(
          {.action = "spawn", .run = 1, .role = "worker", .pid = pid_t{4242}}),
      ::absl_testing::IsOkAndHolds(R"(["spawn",1,"worker","",4242])"));
}

TEST(JournalLineTest, TheRefusedLaunchIsRunTwo) {
  EXPECT_THAT(FormatJournalLine({.action = "refuse", .run = 2}),
              ::absl_testing::IsOkAndHolds(R"(["refuse",2,"",""])"));
}

TEST_F(JournalTest, RecordsAreLinesInTheOrderTheyWereMade) {
  ASSERT_OK_AND_ASSIGN(Journal journal,
                       Journal::OpenFile(path_, Journal::Open::kCreate));
  ASSERT_THAT(journal.Record({.action = "admit"}), IsOk());
  ASSERT_THAT(journal.Record({.action = "reserve", .role = "worker"}), IsOk());
  EXPECT_THAT(
      testonly::ReadFileToString(path_),
      ::absl_testing::IsOkAndHolds(
          "[\"admit\",1,\"\",\"\"]\n[\"reserve\",1,\"worker\",\"\"]\n"));
}

TEST_F(JournalTest, AnotherWriterAppendsAndDoesNotTruncate) {
  {
    ASSERT_OK_AND_ASSIGN(Journal first,
                         Journal::OpenFile(path_, Journal::Open::kCreate));
    ASSERT_THAT(first.Record({.action = "admit"}), IsOk());
  }
  ASSERT_OK_AND_ASSIGN(Journal second,
                       Journal::OpenFile(path_, Journal::Open::kExisting));
  ASSERT_THAT(second.Record({.action = "refuse", .run = 2}), IsOk());
  EXPECT_THAT(testonly::ReadFileToString(path_),
              ::absl_testing::IsOkAndHolds(
                  "[\"admit\",1,\"\",\"\"]\n[\"refuse\",2,\"\",\"\"]\n"));
}

TEST_F(JournalTest, ExistingDoesNotCreateTheFile) {
  EXPECT_THAT(Journal::OpenFile(path_, Journal::Open::kExisting),
              StatusIs(absl::StatusCode::kNotFound));
}

}  // namespace
}  // namespace dcfs::foreman
