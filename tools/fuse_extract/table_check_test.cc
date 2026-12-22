// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
//
// The table the kernels' own fs/fuse source gives, byte for byte against the
// checked-in files. The rows of the three kernels are the action outputs of
// //tools/fuse_extract:rows_*; the product build never depends on them.
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/str_split.h"
#include "dcfs/testonly/files.h"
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
