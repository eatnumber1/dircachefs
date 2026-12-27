// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The generator of the table of test inputs a cmdline may change
// (tools/weakens_input_keys_gen.h): the source it writes, and each refusal.
#include "tools/weakens_input_keys_gen.h"

#include <string>
#include <string_view>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::absl_testing::StatusIs;

TEST(WeakensInputKeysGen, ATableBecomesAnArrayOfItsKeysInOrder) {
  ASSERT_OK_AND_ASSIGN(
      std::string source,
      GenerateInputKeys("# a comment\n\nstress_ops | grows | n | with a bar\n"
                        "  # more\ndcfs_pynfs_codes | gains | why\n"));
  EXPECT_EQ(source,
            "// Generated from tools/weakens_input_keys.txt by "
            "weakens_input_keys_gen: do not edit.\n"
            "#include \"tools/weakens_input_keys.h\"\n\n"
            "#include <span>\n\n"
            "namespace dcfs {\n"
            "namespace {\n\n"
            "constexpr InputKey kTable[] = {\n"
            "    {\"stress_ops\", InputDirection::kGrows},\n"
            "    {\"dcfs_pynfs_codes\", InputDirection::kGains},\n"
            "};\n\n"
            "}  // namespace\n\n"
            "std::span<const InputKey> WeakensInputKeyTable() { return "
            "kTable; }\n\n"
            "}  // namespace dcfs\n");
}

TEST(WeakensInputKeysGen, ALineThatIsNoThreeFieldRowIsRefused) {
  constexpr char kRefusal[] =
      "tools/weakens_input_keys.txt line 2 is not `key | direction | why`; "
      "fix: write the line as a key of letters, digits and `_`, ` | `, the "
      "direction `grows` or `gains`, ` | ` and the reason; see "
      "docs/rules/process/test-weakening.md";
  for (std::string_view text :
       {"# c\nk grows why\n", "# c\nk | grows\n", "# c\nk | grows |\n",
        "# c\n| grows | why\n", "# c\nk=1 | grows | why\n"}) {
    EXPECT_THAT(GenerateInputKeys(text),
                StatusIs(absl::StatusCode::kInvalidArgument, kRefusal))
        << text;
  }
}

TEST(WeakensInputKeysGen, AnUnknownDirectionIsRefused) {
  EXPECT_THAT(
      GenerateInputKeys("k | grows | a\nj | shrinks | b\n"),
      StatusIs(absl::StatusCode::kInvalidArgument,
               "tools/weakens_input_keys.txt line 2 has the direction "
               "`shrinks`, which is neither `grows` nor `gains`; fix: use "
               "`grows` for a number that may become larger, `gains` for a "
               "comma-separated list that may gain elements; see "
               "docs/rules/process/test-weakening.md"));
}

TEST(WeakensInputKeysGen, AKeyTwiceIsRefused) {
  EXPECT_THAT(
      GenerateInputKeys("k | grows | a\nk | gains | b\n"),
      StatusIs(absl::StatusCode::kInvalidArgument,
               "tools/weakens_input_keys.txt line 2 names the key `k` a "
               "second time; fix: keep one line for it; see "
               "docs/rules/process/test-weakening.md"));
}

TEST(WeakensInputKeysGen, ATableWithNoKeyIsRefused) {
  EXPECT_THAT(
      GenerateInputKeys("# only a comment\n"),
      StatusIs(absl::StatusCode::kInvalidArgument,
               "tools/weakens_input_keys.txt line 2 ends a table with no "
               "key; fix: list at least one key, or drop the table's "
               "reader; see docs/rules/process/test-weakening.md"));
}

}  // namespace
}  // namespace dcfs
