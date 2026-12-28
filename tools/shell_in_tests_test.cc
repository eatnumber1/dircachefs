// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The tests of this repository run no shell script: none is an sh_test, none
// reaches a shell file of ours but the reproducers of kernel bugs, and no
// package has an sh_binary. SHELL_RULES and SHELL_FILES (from BUILD.bazel) are
// what the test graph holds of them; BUILD_FILES are the BUILD files.
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/str_split.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/test_environment.h"

namespace dcfs {
namespace {

using ::testing::AnyOf;
using ::testing::Each;
using ::testing::ElementsAre;
using ::testing::Eq;
using ::testing::IsEmpty;
using ::testing::Not;
using ::testing::StartsWith;

// Scripts to hand to the authors of a kernel, which a guest test runs so that
// they stay true.
constexpr std::string_view kReproducers = "//tools/kernel_bugs/";

std::vector<std::string> LinesOf(std::string_view variable) {
  absl::StatusOr<std::string> text =
      ReadFileToString(RequiredVariable(variable));
  if (!text.ok()) {
    ADD_FAILURE() << variable << ": " << text.status();
    return {};
  }
  return absl::StrSplit(*text, '\n', absl::SkipEmpty());
}

// The lines of a BUILD file's `text` that call sh_binary; a comment does not.
std::vector<std::string> ShBinaries(std::string_view text) {
  std::vector<std::string> calls;
  for (std::string_view line : absl::StrSplit(text, '\n')) {
    if (absl::StartsWith(absl::StripLeadingAsciiWhitespace(line),
                         "sh_binary(")) {
      calls.emplace_back(line);
    }
  }
  return calls;
}

TEST(ShellInTestsTest, NoTestIsAShellScript) {
  EXPECT_THAT(LinesOf("SHELL_RULES"), IsEmpty())
      << "a test is a shell script; fix: write it in C++ "
         "(docs/rules/style/everything-through-bazel.md)";
}

TEST(ShellInTestsTest, TheOnlyScriptsOfTestsAreReproducersOfKernelBugs) {
  std::vector<std::string> files = LinesOf("SHELL_FILES");
  EXPECT_THAT(files, Not(IsEmpty())) << "the query finds no shell file";
  // tools/ci_workflow reads the text of CI's first script, and runs none.
  EXPECT_THAT(files, Each(AnyOf(StartsWith(kReproducers),
                                Eq("//:.github/ci/prepare.sh"))))
      << "a test needs a shell file; fix: write a program in C++";
}

TEST(ShellInTestsTest, NoPackageHasAShellBinary) {
  std::string paths = RequiredVariable("BUILD_FILES");
  for (std::string_view path : absl::StrSplit(paths, ' ', absl::SkipEmpty())) {
    absl::StatusOr<std::string> text = ReadFileToString(path);
    ASSERT_THAT(text.status(), absl_testing::IsOk()) << path;
    EXPECT_THAT(ShBinaries(*text), IsEmpty())
        << path << " has an sh_binary; fix: write a cc_binary";
  }
}

TEST(ShellInTestsTest, ACallIsFoundAndACommentIsNot) {
  EXPECT_THAT(ShBinaries("# sh_binary(\n  sh_binary(\n    name = \"a\",\n"),
              ElementsAre("  sh_binary("));
}

}  // namespace
}  // namespace dcfs
