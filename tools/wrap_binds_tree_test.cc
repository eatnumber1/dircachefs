// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Every `-Wl,--wrap=X` of every test binary of the tree binds (F1546). The
// binaries are WRAP_BINARIES of tools/BUILD.bazel, read through
// tools/wrap_binaries.bzl (MANIFEST: their paths and their wrap linkopts);
// llvm-nm (NM) reads the symbols of each, and tools/wrap_binds.h judges
// them. QUERIED, a genquery of every cc rule of a test's closure whose
// linkopts mention "wrap", keeps the list complete: a new test with a --wrap
// fails here until it is listed.
#include <string>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "groundrules/refusal.h"
#include "gtest/gtest.h"
#include "tools/test_environment.h"
#include "tools/wrap_binds.h"
#include "weakens/command_runner.h"
#include "weakens/process_runner.h"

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
  std::vector<Refusal> problems;
  std::vector<WrapTarget> targets =
      ParseWrapManifest(ReadFile(RequiredVariable("MANIFEST")), problems);
  std::vector<std::string> queried = absl::StrSplit(
      ReadFile(RequiredVariable("QUERIED")), '\n', absl::SkipEmpty());
  for (Refusal &problem : CheckWrapList(targets, queried)) {
    problems.push_back(std::move(problem));
  }
  EXPECT_THAT(problems, IsEmpty()) << Report(problems);
  EXPECT_GT(targets.size(), 0u);
}

TEST(WrapBinds, EveryWrapBindsInItsLinkedBinary) {
  std::vector<Refusal> problems;
  // Not verdicts on a binary: llvm-nm could not read it.
  std::vector<std::string> nm_failures;
  std::vector<WrapTarget> targets =
      ParseWrapManifest(ReadFile(RequiredVariable("MANIFEST")), problems);
  ProcessRunner runner("");
  std::string nm = RequiredVariable("NM");
  for (const WrapTarget &target : targets) {
    absl::StatusOr<CommandResult> result =
        runner.Run(std::vector<std::string>{nm, "-P", target.path});
    if (!result.ok() || result->exit_code != 0) {
      nm_failures.push_back(absl::StrCat(
          target.label, ": llvm-nm failed: ",
          result.ok() ? result->output : result.status().ToString()));
      continue;
    }
    for (Refusal &problem :
         CheckWrapBinary(target, ReadNmSymbols(result->output))) {
      problems.push_back(std::move(problem));
    }
  }
  EXPECT_THAT(nm_failures, IsEmpty()) << absl::StrJoin(nm_failures, "\n");
  EXPECT_THAT(problems, IsEmpty()) << Report(problems);
}

}  // namespace
}  // namespace dcfs
