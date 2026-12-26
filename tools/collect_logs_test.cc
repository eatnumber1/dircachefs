// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Self-check of .github/ci/collect-logs.sh, the script is
// COLLECT_LOGS_SH: over a tree shaped like bazel-testlogs, where Bazel leaves
// the test outputs read-only (files 0444 in directories 0555), every log,
// result and console file is copied, not only the first of each directory.
// The CI coverage job lost 157 files of its artifact to `cp --parents`
// refusing the second file of a read-only directory.
#include <filesystem>
#include <string>
#include <string_view>
#include <system_error>

#include "absl/status/status_matchers.h"
#include "absl/strings/str_cat.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/script_test.h"

namespace dcfs {
namespace {

namespace fs = std::filesystem;

using ::absl_testing::IsOk;

class CollectLogsTest : public ::testing::Test {
 protected:
  void SetUp() override {
    ASSERT_OK_AND_ASSIGN(work_, ScriptNewDirectory("work"));
  }

  // Bazel's read-only outputs cannot be removed as they are.
  void TearDown() override {
    std::error_code error;
    for (const fs::directory_entry &entry :
         fs::recursive_directory_iterator(work_, error)) {
      fs::permissions(entry.path(), fs::perms::owner_all, fs::perm_options::add,
                      error);
    }
  }

  std::string work_;
};

TEST_F(CollectLogsTest, EveryFileOfAReadOnlyTreeIsCopied) {
  std::string logs = absl::StrCat(work_, "/real-testlogs");
  std::string test = absl::StrCat(logs, "/dcfs/a_test");
  std::string outputs = absl::StrCat(test, "/test.outputs");
  ASSERT_THAT(ScriptWriteFile(absl::StrCat(test, "/test.log"), "log\n"),
              IsOk());
  ASSERT_THAT(ScriptWriteFile(absl::StrCat(test, "/test.xml"), "xml\n"),
              IsOk());
  ASSERT_THAT(ScriptWriteFile(absl::StrCat(outputs, "/serial.log"), "serial\n"),
              IsOk());
  ASSERT_THAT(ScriptWriteFile(absl::StrCat(outputs, "/qemu-__dcfs_a_test.dat"),
                              "coverage\n"),
              IsOk());
  ASSERT_THAT(
      ScriptWriteFile(absl::StrCat(outputs, "/qemu-__dcfs_a_test-boot2.dat"),
                      "other\n"),
      IsOk());
  for (const fs::directory_entry &entry : fs::directory_iterator(outputs)) {
    fs::permissions(entry.path(), fs::perms::owner_read |
                                      fs::perms::group_read |
                                      fs::perms::others_read);
  }
  for (std::string_view name : {"test.log", "test.xml"}) {
    fs::permissions(absl::StrCat(test, "/", name), fs::perms::owner_read |
                                                       fs::perms::group_read |
                                                       fs::perms::others_read);
  }
  fs::permissions(outputs, fs::perms::owner_read | fs::perms::owner_exec |
                               fs::perms::group_read | fs::perms::group_exec |
                               fs::perms::others_read | fs::perms::others_exec);
  std::string checkout = absl::StrCat(work_, "/checkout");
  fs::create_directories(checkout);
  fs::create_symlink(logs, absl::StrCat(checkout, "/bazel-testlogs"));

  ASSERT_OK_AND_ASSIGN(ScriptOutcome run,
                       RunScript(ScriptPathFromEnv("COLLECT_LOGS_SH"),
                                 {"label"}, {.directory = checkout}));
  EXPECT_EQ(run.exit_code, 0) << run.output;
  for (std::string_view file :
       {"test.log", "test.xml", "test.outputs/serial.log",
        "test.outputs/qemu-__dcfs_a_test.dat",
        "test.outputs/qemu-__dcfs_a_test-boot2.dat"}) {
    EXPECT_TRUE(fs::is_regular_file(
        absl::StrCat(checkout, "/ci-test-logs/label/dcfs/a_test/", file)))
        << file << " was not copied";
  }
}

}  // namespace
}  // namespace dcfs
