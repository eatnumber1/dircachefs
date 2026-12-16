// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Every `-Wl,--wrap=X` of every test binary of the tree binds (F1546). The
// binaries are WRAP_BINARIES of tools/BUILD.bazel, read through
// tools/wrap_binaries.bzl (MANIFEST: their paths and their wrap linkopts);
// llvm-nm (NM) reads the symbols of each, and tools/wrap_binds.h judges
// them. QUERIED, a genquery of every cc rule of a test's closure whose
// linkopts mention "wrap", keeps the list complete: a new test with a --wrap
// fails here until it is listed.
#include <string>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"
#include "dcfs/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/command_runner.h"
#include "tools/process_runner.h"
#include "tools/test_environment.h"
#include "tools/wrap_binds.h"

namespace dcfs {
namespace {

using ::testing::IsEmpty;

std::string ReadFile(const std::string &path) {
  absl::StatusOr<std::string> contents = ReadFileToString(path);
  EXPECT_TRUE(contents.ok())
      << "cannot read " << path << ": " << contents.status();
  return contents.value_or("");
}

TEST(WrapBinds, TheListIsTheTreesWrapTargets) {
  std::vector<std::string> problems;
  std::vector<WrapTarget> targets = ParseWrapManifest(
      ReadFile(tools::RequiredVariable("MANIFEST")), problems);
  std::vector<std::string> queried = absl::StrSplit(
      ReadFile(tools::RequiredVariable("QUERIED")), '\n', absl::SkipEmpty());
  for (const std::string &problem : CheckWrapList(targets, queried)) {
    problems.push_back(problem);
  }
  EXPECT_THAT(problems, IsEmpty()) << absl::StrJoin(problems, "\n");
  EXPECT_GT(targets.size(), 0u);
}

TEST(WrapBinds, EveryWrapBindsInItsLinkedBinary) {
  std::vector<std::string> problems;
  std::vector<WrapTarget> targets = ParseWrapManifest(
      ReadFile(tools::RequiredVariable("MANIFEST")), problems);
  command::ProcessRunner runner("");
  std::string nm = tools::RequiredVariable("NM");
  for (const WrapTarget &target : targets) {
    absl::StatusOr<command::CommandResult> result =
        runner.Run(std::vector<std::string>{nm, "-P", target.path});
    if (!result.ok() || result->exit_code != 0) {
      problems.push_back(absl::StrCat(
          target.label, ": llvm-nm failed: ",
          result.ok() ? result->output : result.status().ToString()));
      continue;
    }
    for (const std::string &problem :
         CheckWrapBinary(target, ReadNmSymbols(result->output))) {
      problems.push_back(problem);
    }
  }
  EXPECT_THAT(problems, IsEmpty()) << absl::StrJoin(problems, "\n");
}

}  // namespace
}  // namespace dcfs
