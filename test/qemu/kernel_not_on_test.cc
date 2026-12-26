// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The variants that do not exist on a series kernel (NOT_ON of
// test/qemu/kernel_variants.bzl, each with the kernel change behind it) are
// also rows of test/qemu/kernel_not_on.txt, a list that only shrinks: the
// tools:grows check refuses a row added without a `Grows:` trailer, so a test
// cannot leave a kernel without that being said. This keeps the two equal.
#include <string>
#include <string_view>
#include <vector>

#include "absl/container/btree_set.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/script_test.h"

namespace {

// The rows of the file: `LABEL | KERNEL` lines, as `LABEL|KERNEL`.
absl::btree_set<std::string> FileRows(std::string_view text) {
  absl::btree_set<std::string> rows;
  for (std::string_view line : absl::StrSplit(text, '\n')) {
    line = absl::StripAsciiWhitespace(line);
    if (line.empty() || line.front() == '#') continue;
    std::vector<std::string_view> fields = absl::StrSplit(line, '|');
    if (fields.size() != 2) {
      ADD_FAILURE() << "not `LABEL | KERNEL`: " << line;
      continue;
    }
    rows.insert(absl::StrCat(absl::StripAsciiWhitespace(fields[0]), "|",
                             absl::StripAsciiWhitespace(fields[1])));
  }
  return rows;
}

TEST(KernelNotOnTest, TheListIsTheTableOfTheVariantsThatDoNotExist) {
  absl::StatusOr<std::string> file =
      dcfs::ReadFileToString(dcfs::ScriptPathFromEnv("NOT_ON_FILE"));
  ASSERT_TRUE(file.ok()) << file.status();
  std::vector<std::string> table_rows =
      absl::StrSplit(dcfs::ScriptEnv("NOT_ON_ROWS"), ';', absl::SkipEmpty());
  absl::btree_set<std::string> table(table_rows.begin(), table_rows.end());
  absl::btree_set<std::string> listed = FileRows(*file);
  std::vector<std::string> only_table;
  std::vector<std::string> only_list;
  for (const std::string &row : table) {
    if (!listed.contains(row)) only_table.push_back(row);
  }
  for (const std::string &row : listed) {
    if (!table.contains(row)) only_list.push_back(row);
  }
  EXPECT_THAT(only_table, ::testing::IsEmpty())
      << "NOT_ON has these, test/qemu/kernel_not_on.txt does not; fix: add "
         "the `LABEL | KERNEL` rows (a `Grows:` trailer says why the test "
         "leaves the kernel)";
  EXPECT_THAT(only_list, ::testing::IsEmpty())
      << "test/qemu/kernel_not_on.txt has these, NOT_ON does not; fix: "
         "delete the rows";
}

}  // namespace
