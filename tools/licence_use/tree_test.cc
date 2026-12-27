// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// docs/rules/licenses/lgpl-header-layouts.md on this tree. SHIPPED holds the
// rows of the shipped binary's own sources, SOURCES names every source it is
// built from. The two fixtures show, on xfsprogs' <xfs/xfs_fs.h> (HEADER) and
// with the build's flags, that a header is found by its notice and judged.
#include <string>
#include <string_view>
#include <vector>

#include "absl/container/btree_set.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_split.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "groundrules/refusal.h"
#include "gtest/gtest.h"
#include "tools/licence_use/policy.h"
#include "tools/test_environment.h"

namespace dcfs {
namespace {

using ::testing::AllOf;
using ::testing::Contains;
using ::testing::ElementsAre;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::Not;
using ::testing::StartsWith;

std::string Contents(const std::string &path) {
  absl::StatusOr<std::string> contents = ReadFileToString(path);
  if (!contents.ok()) {
    ADD_FAILURE() << path << ": " << contents.status();
    return "";
  }
  return *contents;
}

std::vector<std::string> Lines(const std::string &path) {
  return absl::StrSplit(Contents(path), '\n', absl::SkipEmpty());
}

// The rows of the header_uses target whose manifest is at `manifest`.
std::string RowsOfManifest(const std::string &manifest) {
  std::string rows;
  for (const std::string &path : Lines(manifest)) rows += Contents(path);
  return rows;
}

std::vector<SourceText> SourcesNamedBy(const std::string &manifest) {
  std::vector<SourceText> sources;
  for (const std::string &path : Lines(manifest)) {
    sources.push_back({.path = path, .text = Contents(path)});
  }
  return sources;
}

TEST(LicenceUseTreeTest, TheShippedSourcesUseLgplHeadersWithinTheLicence) {
  std::string manifest = RequiredVariable("SHIPPED");
  // Every source of dcfs is read, whatever it includes.
  EXPECT_THAT(Lines(manifest), Contains(HasSubstr("dcfs/main.cc")));
  std::vector<Refusal> refusals = CheckHeaderUses(RowsOfManifest(manifest));
  EXPECT_THAT(refusals, IsEmpty()) << Report(refusals);
}

TEST(LicenceUseTreeTest, NoShippedSourceHasANoticeThatItsLinkBreaks) {
  std::vector<SourceText> sources = SourcesNamedBy(RequiredVariable("SOURCES"));
  EXPECT_THAT(sources, Not(IsEmpty()));
  std::vector<Refusal> refusals = CheckNotices(sources);
  EXPECT_THAT(refusals, IsEmpty()) << Report(refusals);
}

TEST(LicenceUseTreeTest, TheArchivesOfLgplHeadersAreUnpatched) {
  std::string rows = RowsOfManifest(RequiredVariable("SHIPPED")) +
                     RowsOfManifest(RequiredVariable("APPROVED_FIXTURE"));
  absl::btree_set<std::string> archives = LgplArchives(rows);
  EXPECT_THAT(archives, Contains("xfsprogs"));
  std::string module_bazel = Contents(RequiredVariable("MODULE"));
  for (const std::string &archive : archives) {
    std::vector<Refusal> refusals = CheckUnpatched(archive, module_bazel);
    EXPECT_THAT(refusals, IsEmpty()) << Report(refusals);
  }
}

TEST(LicenceUseTreeTest, NoFileCopiesWhatAnLgplHeaderDefines) {
  std::string rows = RowsOfManifest(RequiredVariable("SHIPPED")) +
                     RowsOfManifest(RequiredVariable("APPROVED_FIXTURE"));
  std::vector<std::string> files =
      absl::StrSplit(RequiredVariable("CPP_FILES"), ' ', absl::SkipEmpty());
  EXPECT_THAT(files, Not(IsEmpty()));
  std::vector<Refusal> refusals;
  for (const std::string &file : files) {
    std::vector<Refusal> found =
        CheckNoCopies(rows, {.path = file, .text = Contents(file)});
    refusals.insert(refusals.end(), found.begin(), found.end());
  }
  EXPECT_THAT(refusals, IsEmpty()) << Report(refusals);
}

// The header that dcfs is to use says what was read: an xfsprogs that changed
// it is read again.
TEST(LicenceUseTreeTest, TheXfsHeaderIsLgplAndIncludesNothing) {
  std::string header = Contents(RequiredVariable("HEADER"));
  EXPECT_THAT(header, StartsWith("/* SPDX-License-Identifier: LGPL-2.1 */\n"));
  EXPECT_THAT(header, Not(HasSubstr("#include")));
}

TEST(LicenceUseFixtureTest, TheUnrestrictedUsesOfTheRealHeaderPass) {
  std::string rows = RowsOfManifest(RequiredVariable("APPROVED_FIXTURE"));
  EXPECT_THAT(CheckHeaderUses(rows), IsEmpty());
  EXPECT_THAT(rows,
              AllOf(HasSubstr("includes | lgpl | "),
                    HasSubstr(" | struct | xfs_bstat | 1 | "),
                    HasSubstr(" | function | bstat_get_projid | "),
                    HasSubstr(" | macro | XFS_IOC_FSBULKSTAT_SINGLE | ")));
}

TEST(LicenceUseFixtureTest, ALongFunctionOfTheRealHeaderIsRefused) {
  std::vector<std::string> texts;
  for (const Refusal &refusal :
       CheckHeaderUses(RowsOfManifest(RequiredVariable("REFUSED_FIXTURE")))) {
    texts.push_back(refusal.text());
  }
  EXPECT_THAT(texts,
              ElementsAre(HasSubstr("the function xfs_getparents_next_rec")));
}

}  // namespace
}  // namespace dcfs
