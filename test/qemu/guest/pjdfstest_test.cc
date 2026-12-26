// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The pjdfstest runner (test/qemu/guest/pjdfstest.h) over a small suite
// written here, run by the guest's own shell.
#include "test/qemu/guest/pjdfstest.h"

#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/test_environment_value.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::ElementsAre;
using ::testing::HasSubstr;

constexpr std::string_view kTable =
    "# a comment\n"
    "\n"
    "even rename/.*[02468]\\.t\n"
    "odd rename/\n"
    "odd open/\n"
    "empty chflags/\n";

class PjdfstestTest : public testing::Test {
 protected:
  void SetUp() override {
    work_ = absl::StrCat(TestEnvironmentValue("TEST_TMPDIR"), "/suite");
    ASSERT_THAT(MakeDirectory(work_), IsOk());
    for (std::string_view below : {"/guest", "/stripped_pjdfstest"}) {
      ASSERT_THAT(MakeDirectory(absl::StrCat(work_, below)), IsOk());
    }
    ASSERT_THAT(MakeDirectory(Tests()), IsOk());
    ASSERT_THAT(MakeDirectory(Root()), IsOk());
    ASSERT_THAT(WriteStringToFile(absl::StrCat(Tests(), "/misc.sh"), ""),
                IsOk());
  }
  void TearDown() override { RemoveAll(work_); }

  std::string Tests() const {
    return absl::StrCat(work_, "/stripped_pjdfstest/tests");
  }
  std::string Root() const { return absl::StrCat(work_, "/root"); }

  // The guest's own shell, by its whole path: a run starts in another
  // directory.
  static std::vector<std::string> Shell() {
    return {absl::StrCat(TestEnvironmentValue("TEST_SRCDIR"), "/",
                         TestEnvironmentValue("TEST_WORKSPACE"), "/",
                         TestEnvironmentValue("PJDFSTEST_BUSYBOX")),
            "sh"};
  }

  void AddTest(std::string_view directory, std::string_view name,
               std::string_view script) {
    std::string path = absl::StrCat(Tests(), "/", directory);
    if (!ListDirectory(path).ok()) ASSERT_THAT(MakeDirectory(path), IsOk());
    ASSERT_THAT(WriteStringToFile(absl::StrCat(path, "/", name), script),
                IsOk());
  }

  absl::StatusOr<PjdfstestRun> Run(const std::vector<std::string> &files) {
    return RunPjdfstest(Shell(), Tests(), files, Root());
  }

  // Runs the shard "odd" of kTable, which has `checks` checks.
  absl::StatusOr<PjdfstestFailures> RunOdd(int checks, std::string_view list) {
    EXPECT_THAT(WriteStringToFile(
                    absl::StrCat(work_, "/guest/pjdfstest.shards"), kTable),
                IsOk());
    EXPECT_THAT(
        WriteStringToFile(absl::StrCat(work_, "/guest/pjdfstest.checks"),
                          absl::StrCat("odd ", checks, "\n")),
        IsOk());
    return RunPjdfstestShard({.data = work_, .shell = Shell()}, "odd", list,
                             Root());
  }

 private:
  std::string work_;
};

TEST_F(PjdfstestTest, AShardIsTheFilesWhoseFirstMatchingLineNamesIt) {
  AddTest("rename", "00.t", "");
  AddTest("rename", "01.t", "");
  AddTest("rename", "02.t", "");
  AddTest("rename", "notes", "");
  AddTest("open", "00.t", "");
  EXPECT_THAT(PjdfstestShard(Tests(), kTable, "even"),
              IsOkAndHolds(ElementsAre("rename/00.t", "rename/02.t")));
  EXPECT_THAT(PjdfstestShard(Tests(), kTable, "odd"),
              IsOkAndHolds(ElementsAre("open/00.t", "rename/01.t")));
}

TEST_F(PjdfstestTest, AShardWithNoTestFileIsAnError) {
  AddTest("rename", "00.t", "");
  EXPECT_THAT(PjdfstestShard(Tests(), kTable, "empty"),
              StatusIs(absl::StatusCode::kNotFound));
  EXPECT_THAT(PjdfstestShard(Tests(), kTable, "unknown"),
              StatusIs(absl::StatusCode::kNotFound));
}

TEST_F(PjdfstestTest, AnAbsentSuiteIsAnError) {
  EXPECT_THAT(PjdfstestShard(absl::StrCat(Tests(), "/absent"), kTable, "even"),
              StatusIs(absl::StatusCode::kNotFound));
}

TEST_F(PjdfstestTest, TheNumberOfChecksOfAShard) {
  EXPECT_THAT(PjdfstestChecks("# n\nrest 7\nrest2 12\n", "rest2"),
              IsOkAndHolds(12));
  EXPECT_THAT(PjdfstestChecks("rest 7\nrest2 12\n", "chown"),
              StatusIs(absl::StatusCode::kNotFound));
  EXPECT_THAT(PjdfstestChecks("rest many\n", "rest"),
              StatusIs(absl::StatusCode::kNotFound));
}

TEST_F(PjdfstestTest, AListIsReadForTheFilesThatRun) {
  EXPECT_THAT(PjdfstestListed("# why\nopen/00.t:3\n\nopen/00.t:12\n"
                              "open/000.t:1\nrename/00.t:1\n",
                              std::vector<std::string>{"open/00.t"}),
              ElementsAre("open/00.t:12", "open/00.t:3"));
}

TEST_F(PjdfstestTest, ARunCountsTheChecksAndNamesTheFailures) {
  AddTest("open", "00.t",
          "echo 1..3\necho ok 1\necho 'not ok 2 - tried x, expected ok 9'\n"
          "echo '# not ok 7'\necho ok 3\n");
  AddTest("open", "01.t", "echo 1..1\necho not ok 1\nexit 1\n");
  ASSERT_OK_AND_ASSIGN(PjdfstestRun run, Run({"open/00.t", "open/01.t"}));
  EXPECT_EQ(run.checks, 4);
  EXPECT_THAT(run.failures, ElementsAre("open/00.t:2", "open/01.t:1"));
}

// The suite names its files relative to where it starts, and finds its own
// helpers by the path it was started by.
TEST_F(PjdfstestTest, ATestFileRunsInTheDirectoryUnderTest) {
  AddTest("open", "00.t",
          "echo made > here\n[ -f \"${0%/*}/../misc.sh\" ] && "
          "echo ok 1\n");
  ASSERT_OK_AND_ASSIGN(PjdfstestRun run, Run({"open/00.t"}));
  EXPECT_EQ(run.checks, 1);
  EXPECT_THAT(ReadFileToString(absl::StrCat(Root(), "/here")),
              IsOkAndHolds("made\n"));
}

TEST_F(PjdfstestTest, AShardsFailuresAreBesideThoseListedForIt) {
  AddTest("open", "00.t", "echo ok 1\necho not ok 2\n");
  AddTest("rename", "02.t", "echo not ok 1\n");
  ASSERT_OK_AND_ASSIGN(PjdfstestFailures failures,
                       RunOdd(2, "open/00.t:1\nrename/02.t:1\n"));
  EXPECT_THAT(failures.seen, ElementsAre("open/00.t:2"));
  EXPECT_THAT(failures.listed, ElementsAre("open/00.t:1"));
}

TEST_F(PjdfstestTest, ASuiteThatStoppedEarlyIsAnError) {
  AddTest("open", "00.t", "echo not ok 1\n");
  EXPECT_THAT(RunOdd(2, ""),
              StatusIs(absl::StatusCode::kFailedPrecondition,
                       HasSubstr("ran 1 checks, not 2; failing: open/00.t:1")));
}

TEST_F(PjdfstestTest, ADirectoryThatIsNotThereIsAnError) {
  AddTest("open", "00.t", "echo ok 1\n");
  EXPECT_FALSE(RunPjdfstest(Shell(), Tests(),
                            std::vector<std::string>{"open/00.t"},
                            absl::StrCat(Root(), "/absent"))
                   .ok());
}

}  // namespace
}  // namespace dcfs
