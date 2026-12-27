// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Runs the program //tools:style_check in a workspace of three files, with a
// Bazel that answers from a list (fake_python.cc). What it plans and judges is
// scoped_check_test's and verdict_test's.
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_replace.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/script_test.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::testing::AllOf;
using ::testing::Eq;
using ::testing::Field;
using ::testing::HasSubstr;

constexpr std::string_view kOutput = "bin/dcfs/_style/a/dcfs/a.cc.tidy.txt";
constexpr std::string_view kElse =
    "dcfs/a.cc:1:3: error: do not use 'else' after 'return' "
    "[readability-else-after-return]\n";

auto Fails(std::string_view words) {
  return AllOf(Field(&ScriptOutcome::exit_code, 1),
               Field(&ScriptOutcome::output, HasSubstr(words)));
}

auto Passes(std::string_view words) {
  return AllOf(Field(&ScriptOutcome::exit_code, 0),
               Field(&ScriptOutcome::output, HasSubstr(words)));
}

class StyleCheckTest : public testing::Test {
 protected:
  void SetUp() override {
    ASSERT_OK_AND_ASSIGN(
        root_,
        ScriptNewDirectory(
            testing::UnitTest::GetInstance()->current_test_info()->name()));
    path_ = absl::StrCat(root_, "/path");
    ASSERT_THAT(MakeDirectory(path_), IsOk());
    ASSERT_THAT(syscalls::symlink(ScriptPathFromEnv("FAKE_PYTHON"),
                                  absl::StrCat(path_, "/python3")),
                IsOk());
    answers_ = absl::StrCat(
        "same_pkg_direct_rdeps(//dcfs:a.cc)|//dcfs:a\n"
        "rule\", //dcfs:a)|//dcfs:a\n"
        "labels(srcs, //dcfs:a)|//dcfs:a.cc\n"
        "labels(hdrs, //dcfs:a)|//dcfs:a.h //dcfs:generated.h\n"
        "bazel build|\n"
        "bazel info|",
        root_, "/bin\n");
    Write("dcfs/BUILD.bazel", "");
    Write("dcfs/a.cc", "int F() { return 1; }\n");
    Write("dcfs/a.h", "int F();\n");
    Write(".clang-tidy", "Checks: '-*,misc-a'\nHeaderFilterRegex: x\n");
    Write("tools/style_checks_allow.txt", "");
    Write("tools/thin_syscall_twin_sites.txt", "");
    Write("tools/unordered_walk_sites.txt", "");
    Write("tools/approved_macros.txt", "");
    Write(kOutput, "");
  }

  void Write(std::string_view path, std::string_view text) const {
    ASSERT_THAT(ScriptWriteFile(absl::StrCat(root_, "/", path), text), IsOk());
  }

  absl::StatusOr<ScriptOutcome> Check(
      const std::vector<std::string> &args) const {
    Write("answers", answers_);
    std::vector<std::pair<std::string, std::string>> environment = {
        {"PATH", path_},
        {"ANSWERS", absl::StrCat(root_, "/answers")},
        {"BUILD_WORKSPACE_DIRECTORY", root_},
        {"BUILD_WORKING_DIRECTORY", absl::StrCat(root_, "/dcfs")}};
    return RunScript(ScriptPathFromEnv("STYLE_CHECK"), args,
                     {.environment = environment});
  }

  std::string root_;
  std::string path_;     // the one directory of PATH
  std::string answers_;  // what fake_python.cc reads
};

TEST_F(StyleCheckTest, AFileIsNamedFromTheCurrentDirectoryOrInFull) {
  constexpr std::string_view kCount =
      "1 translation unit(s), 1 file(s) judged, 0 problem(s)";
  ASSERT_OK_AND_ASSIGN(ScriptOutcome here, Check({"a.cc"}));
  EXPECT_THAT(here, Passes(kCount));
  ASSERT_OK_AND_ASSIGN(ScriptOutcome in_full,
                       Check({absl::StrCat(root_, "/dcfs/a.cc")}));
  EXPECT_THAT(in_full, Passes(kCount));
}

TEST_F(StyleCheckTest, APathMayHaveDotsAndRepeatedSlashes) {
  for (std::string_view path :
       {"./a.cc", "../dcfs/a.cc", "x/../a.cc", ".//./a.cc"}) {
    ASSERT_OK_AND_ASSIGN(ScriptOutcome run, Check({std::string(path)}));
    EXPECT_THAT(run, Passes("1 translation unit(s), 1 file(s) judged")) << path;
  }
}

TEST_F(StyleCheckTest, APathThatLeavesTheWorkspaceIsRefused) {
  // (Of these only the last goes above the root wherever the test runs.)
  for (std::string_view path :
       {"../../a.cc", "../../../../../../../../a.cc", "/../a.cc"}) {
    ASSERT_OK_AND_ASSIGN(ScriptOutcome run, Check({std::string(path)}));
    EXPECT_THAT(run, Fails(absl::StrCat(path, ": not below"))) << path;
  }
}

TEST_F(StyleCheckTest, ATargetIsJudgedWithItsHeaders) {
  ASSERT_OK_AND_ASSIGN(ScriptOutcome run, Check({"//dcfs:a"}));
  EXPECT_THAT(run, Passes("1 translation unit(s), 3 file(s) judged"));
}

TEST_F(StyleCheckTest, AFindingIsPrintedAndFails) {
  Write(kOutput, kElse);
  ASSERT_OK_AND_ASSIGN(ScriptOutcome run, Check({"a.cc"}));
  EXPECT_THAT(run, Fails("new: dcfs/a.cc|"));
  EXPECT_THAT(run, Fails("1 problem(s)"));
}

TEST_F(StyleCheckTest, AFileOutsideTheWorkspaceIsRefused) {
  ASSERT_OK_AND_ASSIGN(ScriptOutcome run, Check({"/etc/passwd"}));
  EXPECT_THAT(run, Fails("/etc/passwd: not below"));
}

TEST_F(StyleCheckTest, NothingNamedIsRefused) {
  ASSERT_OK_AND_ASSIGN(ScriptOutcome run, Check({}));
  EXPECT_THAT(run, Fails("usage: style_check"));
}

TEST_F(StyleCheckTest, ItRunsUnderBazelRunAlone) {
  std::vector<std::pair<std::string, std::string>> environment = {
      {"BUILD_WORKSPACE_DIRECTORY", ""}};
  ASSERT_OK_AND_ASSIGN(ScriptOutcome run,
                       RunScript(ScriptPathFromEnv("STYLE_CHECK"), {"a.cc"},
                                 {.environment = environment}));
  EXPECT_THAT(run, Fails("run it with `bazel run"));
}

TEST_F(StyleCheckTest, WithNoPythonItSaysSo) {
  ASSERT_THAT(syscalls::unlink(absl::StrCat(path_, "/python3")), IsOk());
  ASSERT_OK_AND_ASSIGN(ScriptOutcome run, Check({"a.cc"}));
  EXPECT_THAT(run, Fails("python3"));
}

TEST_F(StyleCheckTest, ABazelThatFailsIsAnError) {
  std::string answers = answers_;
  for (std::string_view command :
       {"same_pkg_direct_rdeps", "bazel build", "bazel info"}) {
    answers_ = absl::StrReplaceAll(answers, {{command, "never asked"}});
    ASSERT_OK_AND_ASSIGN(ScriptOutcome run, Check({"a.cc"}));
    EXPECT_THAT(run, Fails("ended with wait status")) << command;
  }
}

TEST_F(StyleCheckTest, AFileItNeedsAndCannotReadIsAnError) {
  constexpr std::string_view kNeeded[] = {".clang-tidy",
                                          "tools/style_checks_allow.txt",
                                          "tools/thin_syscall_twin_sites.txt",
                                          "tools/unordered_walk_sites.txt",
                                          "tools/approved_macros.txt",
                                          kOutput};
  for (std::string_view path : kNeeded) {
    std::string whole = absl::StrCat(root_, "/", path);
    ASSERT_OK_AND_ASSIGN(std::string text, ScriptReadFile(whole));
    ASSERT_THAT(syscalls::unlink(whole), IsOk());
    ASSERT_OK_AND_ASSIGN(ScriptOutcome run, Check({"a.cc"}));
    EXPECT_THAT(run.exit_code, Eq(1)) << path;
    Write(path, text);
  }
}

TEST_F(StyleCheckTest, AListThatDoesNotParseIsAnError) {
  Write("tools/style_checks_allow.txt", "one line\n");
  ASSERT_OK_AND_ASSIGN(ScriptOutcome run, Check({"a.cc"}));
  EXPECT_THAT(run, Fails("one line"));
}

}  // namespace
}  // namespace dcfs
