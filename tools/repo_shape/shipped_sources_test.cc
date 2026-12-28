// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Runs the checks that read the sources of the shipped binaries over those that
// SHIPPED_SOURCES names. SETTINGS_FIXTURE names those of a program that reads
// two settings without a row.
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "groundrules/refusal.h"
#include "gtest/gtest.h"
#include "tools/repo_shape/checks.h"
#include "tools/repo_shape/path_checks.h"
#include "tools/repo_shape/settings_checks.h"
#include "tools/repo_shape/source_tree.h"
#include "tools/rule_tree.h"
#include "tools/test_environment.h"

namespace dcfs {
namespace {

using ::testing::_;
using ::testing::AllOf;
using ::testing::Contains;
using ::testing::Each;
using ::testing::HasSubstr;
using ::testing::Key;
using ::testing::Ne;
using ::testing::Pair;

// The lists, and the headers of the wrappers.
absl::StatusOr<SourceTree> ReadLists() {
  return ReadSourceTree(
      ".", {std::string(kBackingHeader), std::string(kBannedSymbolsList),
            std::string(kPathsList), std::string(kSettingsList),
            std::string(kSyscallsHeader)});
}

// The sources that the file at `manifest` names. Those of another repository
// are beside this one's, in `../REPOSITORY`, and lose the `../`; those of
// bedrock and fusewire lose `bedrock+/` and `fusewire+/` too, so their code is
// judged as ours.
absl::StatusOr<SourceTree> ReadShippedSources(std::string_view manifest) {
  ASSIGN_OR_RETURN(std::string lines, ReadTextFile(manifest));
  ASSIGN_OR_RETURN(
      SourceTree sources,
      ReadSourceTree(".", absl::StrSplit(lines, '\n', absl::SkipEmpty())));
  SourceTree::Files files;
  for (const auto &[path, text] : sources.files()) {
    std::string_view name = absl::StripPrefix(path, "../");
    files.emplace(
        absl::StripPrefix(absl::StripPrefix(name, "bedrock+/"), "fusewire+/"),
        text);
  }
  return SourceTree(std::move(files));
}

TEST(ShippedSources, HoldEveryCheck) {
  ASSERT_OK_AND_ASSIGN(SourceTree tree, ReadLists());
  EXPECT_THAT(tree.files(), Each(Pair(_, Ne(std::nullopt))));
  ASSERT_OK_AND_ASSIGN(SourceTree shipped,
                       ReadShippedSources(RequiredVariable("SHIPPED_SOURCES")));
  EXPECT_THAT(shipped.files(), Contains(Key("dcfs/main.cc")));
  EXPECT_THAT(shipped.files(), Contains(Key("bedrock/syscalls.cc")));
  EXPECT_THAT(shipped.files(), Contains(Key("fusewire/fuse_wire.cc")));
  EXPECT_THAT(shipped.files(), Each(Pair(_, Ne(std::nullopt))));
  for (const CheckResult &check : ShippedSourceChecks(tree, shipped)) {
    EXPECT_EQ(Report(check.refusals), "") << check.name;
  }
}

// The lists of the tree excuse no new read and no new call.
TEST(ShippedSources, OfAFixtureAreRefused) {
  ASSERT_OK_AND_ASSIGN(SourceTree tree, ReadLists());
  ASSERT_OK_AND_ASSIGN(
      SourceTree fixture,
      ReadShippedSources(RequiredVariable("SETTINGS_FIXTURE")));
  EXPECT_THAT(
      Report(ApprovedSettings(tree, fixture)),
      AllOf(HasSubstr("reads the setting `env DCFS_UNAPPROVED_FIXTURE_ENV`"),
            HasSubstr("reads the setting `flag unapproved_fixture_flag`")));
  SourceTree injected({{"dcfs/injected.h",
                        "void AfterMount() {\n  syscalls::stat(\"/\");\n"
                        "  BackingOpenat(DirFd::Cwd(), \"x\", 0);\n}\n"}});
  EXPECT_THAT(
      Report(FdsNeverPaths(tree, injected)),
      AllOf(HasSubstr("dcfs/injected.h:2: AfterMount: calls syscalls::stat"),
            HasSubstr("dcfs/injected.h:3: AfterMount: calls BackingOpenat")));
}

}  // namespace
}  // namespace dcfs
