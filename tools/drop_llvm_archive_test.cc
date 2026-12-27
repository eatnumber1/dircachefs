// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The drop of the LLVM archive over a repository cache with two archives, as
// CI runs it, and the reading of the pin.
#include "tools/drop_llvm_archive.h"

#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_replace.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/script_test.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::testing::ElementsAre;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::Not;

constexpr std::string_view kPinned =
    "dddddddddddddddddddddddddddddddddddddddddddddddddddddddddddddddd";
constexpr std::string_view kOther =
    "eeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeee";

// The shape of MODULE.bazel's llvm_distribution call, between two others.
constexpr std::string_view kModule = R"(other_distribution(
    name = "other",
    sha256 = "eeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeee",
)

llvm_distribution(
    name = "dcfs_llvm",
    llvm_major_version = "22",
    runtime_debs = {
        "https://x/y.deb": [
            "3333333333333333333333333333333333333333333333333333333333333333",
            "lib",
        ],
    },
    sha256 = "dddddddddddddddddddddddddddddddddddddddddddddddddddddddddddddddd",
    url = "https://x/LLVM-22.1.8-Linux-X64.tar.xz",
)

other_distribution(
    name = "another",
    sha256 = "eeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeee",
)
)";

TEST(LlvmArchiveHashTest, IsTheOnePinOfTheCall) {
  EXPECT_THAT(LlvmArchiveHash(kModule), IsOkAndHolds(kPinned));
}

TEST(LlvmArchiveHashTest, AnyOtherShapeIsAnError) {
  std::string pin = absl::StrCat("    sha256 = \"", kPinned, "\",\n");
  for (const std::string &instead :
       {std::string(), absl::StrCat(pin, pin),
        std::string("    sha256 = \"dd\",\n"),
        std::string("    sha256 = \"dd\n"),
        absl::StrReplaceAll(pin, {{"ddd\"", "ddg\""}}),
        absl::StrCat("    ", pin)}) {
    EXPECT_THAT(LlvmArchiveHash(absl::StrReplaceAll(kModule, {{pin, instead}})),
                Not(IsOk()))
        << instead;
  }
}

class DropLlvmArchiveTest : public ::testing::Test {
 protected:
  void SetUp() override {
    ASSERT_OK_AND_ASSIGN(home_, ScriptNewDirectory("home"));
    ASSERT_THAT(ScriptWriteFile(home_ + "/MODULE.bazel", kModule), IsOk());
    for (std::string_view hash : {kPinned, kOther}) {
      ASSERT_THAT(ScriptWriteFile(Archive(hash) + "/file", "x"), IsOk());
    }
  }
  void TearDown() override { RemoveAll(home_); }

  std::string Archive(std::string_view hash) const {
    return absl::StrCat(
        home_, "/.cache/bazel-repo-cache/content_addressable/sha256/", hash);
  }

  // The program with `workspace` as its checkout and `home` as its HOME.
  static ScriptOutcome Run(const std::string &workspace,
                           const std::string &home) {
    std::vector<std::pair<std::string, std::string>> environment = {
        {"HOME", home}};
    std::vector<std::string> arguments;
    if (!workspace.empty()) arguments.push_back(workspace);
    absl::StatusOr<ScriptOutcome> run =
        RunScript(ScriptPathFromEnv("DROP_LLVM_ARCHIVE"), arguments,
                  {.environment = environment});
    EXPECT_THAT(run, IsOk());
    return run.ok() ? *run : ScriptOutcome{.exit_code = -1};
  }

  std::string home_;
};

TEST_F(DropLlvmArchiveTest, RemovesThePinnedArchiveAndNothingElse) {
  ScriptOutcome outcome = Run(home_, home_);
  EXPECT_EQ(outcome.exit_code, 0) << outcome.output;
  EXPECT_THAT(ListDirectory(Archive(kPinned)), IsOkAndHolds(IsEmpty()));
  EXPECT_THAT(ListDirectory(Archive(kOther)),
              IsOkAndHolds(ElementsAre("file")));
  // A cache without the archive is as wanted.
  EXPECT_EQ(Run(home_, home_).exit_code, 0);
}

TEST_F(DropLlvmArchiveTest, FailsAndRemovesNothingWithoutAPin) {
  ASSERT_THAT(ScriptWriteFile(home_ + "/MODULE.bazel", "none\n"), IsOk());
  ScriptOutcome outcome = Run(home_, home_);
  EXPECT_EQ(outcome.exit_code, 1);
  EXPECT_THAT(outcome.output, HasSubstr("no one sha256"));
  EXPECT_THAT(ListDirectory(Archive(kPinned)),
              IsOkAndHolds(ElementsAre("file")));
}

TEST_F(DropLlvmArchiveTest, FailsWithoutTheModuleFile) {
  ASSERT_OK_AND_ASSIGN(std::string empty, ScriptNewDirectory("empty"));
  ScriptOutcome outcome = Run(empty, home_);
  EXPECT_EQ(outcome.exit_code, 1);
  EXPECT_THAT(outcome.output, HasSubstr("MODULE.bazel"));
}

TEST_F(DropLlvmArchiveTest, WithoutACheckoutOrAHomeItSaysHowToRunIt) {
  for (const ScriptOutcome &outcome : {Run("", home_), Run(home_, "")}) {
    EXPECT_EQ(outcome.exit_code, 2);
    EXPECT_THAT(outcome.output, HasSubstr("drop_llvm_archive WORKSPACE"));
  }
}

}  // namespace
}  // namespace dcfs
