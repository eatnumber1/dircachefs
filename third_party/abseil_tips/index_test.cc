// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The index of the pinned Tips of the Week ($INDEX and $TIPS) holds known tips:
// a bad pin, or an archive upstream has restructured, fails here and not in a
// reviewer's hands.
#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

#include "absl/container/btree_map.h"
#include "absl/container/btree_set.h"
#include "absl/strings/str_split.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "re2/re2.h"
#include "tools/script_test.h"

namespace dcfs {
namespace {

using ::testing::Contains;
using ::testing::Gt;
using ::testing::HasSubstr;
using ::testing::Pair;
using ::testing::SizeIs;

TEST(TipsIndexTest, HoldsKnownTipsAndTheTextOfEach) {
  ASSERT_OK_AND_ASSIGN(std::string index,
                       ScriptReadFile(ScriptPathFromEnv("INDEX")));
  ASSERT_OK_AND_ASSIGN(std::string tips,
                       ScriptReadFile(ScriptPathFromEnv("TIPS")));
  absl::btree_map<std::string, std::string> titles;
  absl::btree_set<std::string> numbers;
  for (std::string_view line : absl::StrSplit(index, '\n', absl::SkipEmpty())) {
    std::vector<std::string> fields = absl::StrSplit(line, '\t');
    constexpr size_t kFields = 3;
    ASSERT_THAT(fields, SizeIs(kFields)) << line;
    titles.emplace(fields[0], fields[1]);
    numbers.insert(fields[0]);
  }
  // docs/style.md cites the first two.
  EXPECT_THAT(titles, Contains(Pair("42", HasSubstr("Factory Functions"))));
  EXPECT_THAT(titles, Contains(Pair("103", HasSubstr("Flags Are Globals"))));
  EXPECT_THAT(titles, Contains(Pair("122", HasSubstr("Test Fixtures"))));
  // Fewer is an index that was cut short.
  constexpr size_t kFewestTips = 80;
  EXPECT_THAT(titles, SizeIs(Gt(kFewestTips)));

  absl::btree_set<std::string> headings;
  std::string_view rest = tips;
  std::string number;
  while (RE2::FindAndConsume(&rest, R"((?m)^# TotW #(\d+): )", &number)) {
    headings.insert(number);
  }
  EXPECT_EQ(headings, numbers);
}

}  // namespace
}  // namespace dcfs
