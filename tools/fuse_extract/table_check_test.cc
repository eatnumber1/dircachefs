// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
//
// The table the kernels' own fs/fuse source gives, byte for byte against the
// checked-in files. The rows of the three kernels are the action outputs of
// //tools/fuse_extract:rows_*; the product build never depends on them.
#include <cstddef>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/container/btree_set.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/str_split.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/fuse_extract/table.h"
#include "tools/test_environment.h"

namespace dcfs {
namespace {

constexpr char kRegenerate[] = "`bazel run //tools/fuse_extract:table_regen`";

std::vector<std::string> ReadAll(std::string_view variable) {
  std::vector<std::string> texts;
  for (std::string_view path :
       absl::StrSplit(RequiredVariable(variable), ' ', absl::SkipEmpty())) {
    absl::StatusOr<std::string> text = ReadFileToString(path);
    EXPECT_THAT(text, absl_testing::IsOk());
    texts.push_back(text.ok() ? *std::move(text) : "");
  }
  return texts;
}

void CheckFile(std::string_view variable, RowKind kind) {
  absl::StatusOr<std::string> expected =
      ReadFileToString(RequiredVariable(variable));
  ASSERT_THAT(expected, absl_testing::IsOk());
  std::string actual = BuildFile(*expected, ReadAll("ROWS"), kind);
  EXPECT_TRUE(actual == *expected)
      << TableMismatch(*expected, actual, kRegenerate);
}

TEST(FuseTableTest, TheCheckedInTableIsWhatTheKernelsGive) {
  CheckFile("TABLE", RowKind::kTable);
}

TEST(FuseTableTest, TheCheckedInRefusalsAreWhatTheKernelsGive) {
  CheckFile("REFUSALS", RowKind::kRefusal);
}

TEST(FuseTableTest, TheCheckedInConditionsAreWhatTheKernelsGive) {
  CheckFile("CONDITIONS", RowKind::kCondition);
}

// The site (`KERNEL FILE:FUNC#N`) a row of a send names, or "" for a row of
// a function, an object or a fact.
std::string SiteOf(std::string_view line) {
  if (line.starts_with('#')) {
    return "";
  }
  size_t end = line.find(" not derived");
  end = end == std::string_view::npos ? line.find(" derived | ") : end;
  std::string_view head = line.substr(0, end);
  return end == std::string_view::npos || !absl::StrContains(head, '#')
             ? ""
             : std::string(head);
}

// A send site is derived whole or not at all: when one of its shapes is
// refused, every shape of it is in refusals.txt and none in table.txt, or a
// reader of the table alone would take a partial set for the whole.
TEST(FuseTableTest, NoSiteIsInBothFiles) {
  absl::StatusOr<std::string> table =
      ReadFileToString(RequiredVariable("TABLE"));
  absl::StatusOr<std::string> refusals =
      ReadFileToString(RequiredVariable("REFUSALS"));
  ASSERT_THAT(table, absl_testing::IsOk());
  ASSERT_THAT(refusals, absl_testing::IsOk());
  absl::btree_set<std::string> derived;
  for (std::string_view line : absl::StrSplit(*table, '\n')) {
    if (std::string site = SiteOf(line); !site.empty()) {
      derived.insert(std::move(site));
    }
  }
  int refused = 0;
  for (std::string_view line : absl::StrSplit(*refusals, '\n')) {
    std::string site = SiteOf(line);
    refused += site.empty() ? 0 : 1;
    EXPECT_FALSE(derived.contains(site))
        << site << " has rows in both table.txt and refusals.txt";
  }
  EXPECT_GT(refused, 0) << "a check that saw no refused site";
}

// A copy to user memory in no class may hand over any request, so that every
// other row of the kernel would say less than it seems to (copies.h).
TEST(FuseTableTest, EveryCopyHasAClass) {
  absl::StatusOr<std::string> refusals =
      ReadFileToString(RequiredVariable("REFUSALS"));
  ASSERT_THAT(refusals, absl_testing::IsOk());
  for (std::string_view line : absl::StrSplit(*refusals, '\n')) {
    EXPECT_FALSE(absl::StrContains(line, " copy#") ||
                 absl::StrContains(line, " copy not derived"))
        << line;
  }
}

// The table's claim that an engine invariant a kernel breaks fails the build
// holds only if LLVM's asserts were on in the run that made each kernel's
// rows: the tool says so in the stats it writes (extract_main.cc).
TEST(FuseTableTest, EveryKernelsRowsWereMadeWithLlvmAssertionsOn) {
  int checked = 0;
  for (const std::string &text : ReadAll("STATS")) {
    EXPECT_TRUE(absl::StartsWith(text, "assertions: on\n"))
        << "the rows were not made by a tool with LLVM's asserts on. The tool "
           "of the rows genrules is //tools/fuse_extract:fuse_extract_asserted "
           "(asserting.bzl), which builds the analysis in fastbuild, without "
           "-DNDEBUG, in the exec configuration in every build mode; a "
           "genrule that runs the tool built another way, or a stats file made "
           "by hand, does not count.";
    ++checked;
  }
  EXPECT_EQ(checked, 3) << "the stats of the three kernels";
}

}  // namespace
}  // namespace dcfs
