// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/log_open_flags.h"

#include <fcntl.h>

#include <string>

#include "absl/container/btree_map.h"
#include "absl/strings/str_cat.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

// AbslStringify is a hidden friend: absl::StrCat finds it by ADL on
// dcfs::LogOpenFlags with no declaration visible outside the class.
TEST(LogOpenFlagsTest, PrintsTheNamesOfTheFlagsSet) {
  const std::string text =
      absl::StrCat(LogOpenFlags(O_WRONLY | O_CREAT | O_CLOEXEC));
  EXPECT_NE(text.find("O_WRONLY"), std::string::npos) << text;
  EXPECT_NE(text.find("O_CREAT"), std::string::npos) << text;
  EXPECT_NE(text.find("O_CLOEXEC"), std::string::npos) << text;
  EXPECT_EQ(text.find("O_TRUNC"), std::string::npos) << text;
  EXPECT_EQ(text.find("O_APPEND"), std::string::npos) << text;
}

TEST(LogOpenFlagsTest, SeparatesNamesWithBars) {
  EXPECT_NE(absl::StrCat(LogOpenFlags(O_TRUNC | O_APPEND)).find(" | "),
            std::string::npos);
}

// The names come in the order of their flag values, not in a hash table's
// order (which an absl hash seeds with an address, so a layout change would
// reorder the log line). Twelve flags: a hash order equal to the flag order
// by chance is one in many millions.
TEST(LogOpenFlagsTest, NamesComeInTheOrderOfTheirFlagValues) {
  absl::btree_map<int, std::string> expected_by_value = {
      {O_WRONLY, "O_WRONLY"},       {O_CREAT, "O_CREAT"},
      {O_EXCL, "O_EXCL"},           {O_NOCTTY, "O_NOCTTY"},
      {O_TRUNC, "O_TRUNC"},         {O_APPEND, "O_APPEND"},
      {O_NONBLOCK, "O_NONBLOCK"},   {O_DSYNC, "O_DSYNC"},
      {O_DIRECTORY, "O_DIRECTORY"}, {O_NOFOLLOW, "O_NOFOLLOW"},
      {O_NOATIME, "O_NOATIME"},     {O_CLOEXEC, "O_CLOEXEC"},
  };
  int flags = 0;
  for (const auto &[value, name] : expected_by_value) flags |= value;
  // O_WRONLY also sets bits of O_ACCMODE, which the log names as well, at
  // its own value.
  absl::btree_map<int, std::string> printed = expected_by_value;
  printed.emplace(O_ACCMODE, "O_ACCMODE");
  std::string expected;
  for (const auto &[value, name] : printed) {
    if (!expected.empty()) absl::StrAppend(&expected, " | ");
    absl::StrAppend(&expected, name);
  }
  EXPECT_EQ(absl::StrCat(LogOpenFlags(flags)), expected);
}

}  // namespace
}  // namespace dcfs
