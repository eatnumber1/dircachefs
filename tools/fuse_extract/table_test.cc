// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/fuse_extract/table.h"

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/strings/str_cat.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::AllOf;
using ::testing::Eq;
using ::testing::Field;
using ::testing::HasSubstr;
using ::testing::Optional;

TEST(TableTest, TheSameTablesHaveNoDiff) {
  EXPECT_EQ(DiffTable("a\nb\n", "b\na\n"), "");
}

TEST(TableTest, TheDiffNamesALineEachSideLacks) {
  EXPECT_EQ(DiffTable("a\nb\nc\n", "a\nc\nd\n"), "- b\n+ d\n");
}

TEST(TableTest, ALineAtEitherEndOfEitherTableIsOneSidesAlone) {
  EXPECT_EQ(DiffTable("a\nb\n", "a\n"), "- b\n");
  EXPECT_EQ(DiffTable("b\n", "a\nb\n"), "+ a\n");
}

TEST(TableTest, ALineThatChangedIsOneRemovedAndOneAdded) {
  EXPECT_EQ(DiffTable("6.12 FUSE_X out=1\n", "6.12 FUSE_X out=2\n"),
            "- 6.12 FUSE_X out=1\n+ 6.12 FUSE_X out=2\n");
}

TEST(TableTest, ARefusalAndATableRowAreToldApartByTheirText) {
  EXPECT_EQ(KindOf("7.3.9 a.c:f#1 derived | via=x | op=1[FUSE_X]"),
            RowKind::kTable);
  EXPECT_EQ(KindOf("7.3.9 a.c:f#1 not derived: opcode: x"), RowKind::kRefusal);
  EXPECT_EQ(KindOf("7.3.9 a.c:f not derived: the function is not analysed"),
            RowKind::kRefusal);
  EXPECT_EQ(KindOf("7.3.9 a.c:g consumer not modelled"), RowKind::kTable);
  EXPECT_EQ(KindOf("7.3.9 a.c:g asks `o->n`"), RowKind::kCondition);
  EXPECT_EQ(KindOf("7.3.9 a.c:h compat minor < 4;9;12"), RowKind::kTable);
  // The compat stage's own failure is a fact about the table, not a refusal
  // of a send: it stays where the table's reader looks for it.
  EXPECT_EQ(KindOf("7.3.9 a.c:h compat not derived: minor is used"),
            RowKind::kTable);
  // A hand-built request is the table's whatever its opcode (survey.h): a
  // consumer must see it, an opcode not derived included.
  EXPECT_EQ(KindOf("7.3.9 a.c:i not modelled: hand-built request | op=2"),
            RowKind::kTable);
  EXPECT_EQ(KindOf("7.3.9 a.c:i not modelled: hand-built request | opcode "
                   "not derived: `op`"),
            RowKind::kTable);
}

TEST(TableTest, AFileIsTheHeaderOfTheOldOneAndTheSortedRowsOfItsKind) {
  std::vector<std::string> rows = {
      "7.3.9 b.c:g not derived: x\n7.3.9 a.c:f#1 derived | y\n",
      "6.12.122 a.c:f#1 derived | y\n6.12.122 c.c:h not derived: z\n"};
  EXPECT_EQ(BuildFile("# the table\n# grammar\n6.12.122 old row\n", rows,
                      RowKind::kTable),
            "# the table\n# grammar\n6.12.122 a.c:f#1 derived | y\n"
            "7.3.9 a.c:f#1 derived | y\n");
  EXPECT_EQ(BuildFile("# refusals\n", rows, RowKind::kRefusal),
            "# refusals\n6.12.122 c.c:h not derived: z\n"
            "7.3.9 b.c:g not derived: x\n");
}

// An opcode some send of which is not a derived row (a refusal naming it, a
// hand-built request) is listed once, in numeric order; a refusal or a
// hand-built request that names no opcode could be any, and is counted, as is a
// row of an object that was sent before a request was made of it.
// Derived rows, consumers and the compat row say nothing of completeness.
TEST(TableTest, TheIncompleteOpcodesAreThoseOfEverySendNotDerived) {
  std::vector<std::string> rows = {
      "7.3.9 a.c:f#1 derived | via=x | op=3[FUSE_GETATTR] | in=- | out=-",
      "7.3.9 a.c:g#1 not derived: in_numargs: why | op=22[FUSE_GETXATTR]",
      absl::StrCat("7.3.9 a.c:g#1 not derived: site not wholly derived | ",
                   "via=x | op=22[FUSE_GETXATTR] | in=- | out=8"),
      "7.3.9 a.c:h#1 not derived: opcode: the object escapes: why",
      "7.3.9 a.c:k not derived: the object `args` escapes: why",
      absl::StrCat("7.3.9 dev.c:fuse_read_forget not modelled: ",
                   "hand-built request | op=2[FUSE_FORGET]"),
      absl::StrCat("7.3.9 dev.c:other not modelled: hand-built request | ",
                   "opcode not derived: `x`"),
      "7.3.9 a.c:o#1 derived | via=x | opcode=0[never stored] | in=- | out=-",
      "7.3.9 a.c:m consumer not modelled",
      "7.3.9 a.c:n compat not derived: minor is used"};
  EXPECT_THAT(IncompleteRow("7.3.9", rows),
              IsOkAndHolds("7.3.9 incomplete opcodes: 2[FUSE_FORGET] "
                           "22[FUSE_GETXATTR] | rows naming no opcode: 4"));
  EXPECT_THAT(IncompleteRow("6.12.122", {}),
              IsOkAndHolds("6.12.122 incomplete opcodes: - | rows naming no "
                           "opcode: 0"));
}

// An OpField of this value and text.
auto IsField(int64_t value, std::string_view text) {
  return AllOf(Field(&OpField::value, value), Field(&OpField::text, text));
}

TEST(TableTest, AnOpFieldIsTheFirstOneOutsideQuotedSource) {
  EXPECT_THAT(OpFieldOf("7.3.9 a.c:f consumer not modelled"),
              IsOkAndHolds(Eq(std::nullopt)));
  EXPECT_THAT(
      OpFieldOf("7.3.9 a.c:g#1 not derived: why | op=22[FUSE_GETXATTR]"),
      IsOkAndHolds(Optional(IsField(22, "22[FUSE_GETXATTR]"))));
  // A field in the middle of a row ends at the next one.
  EXPECT_THAT(
      OpFieldOf("7.3.9 a.c:g#1 not derived: site not wholly derived | via=x "
                "| op=22[FUSE_GETXATTR] | in=- | out=8"),
      IsOkAndHolds(Optional(IsField(22, "22[FUSE_GETXATTR]"))));
  // A refusal quotes C source before its real field.
  EXPECT_THAT(
      OpFieldOf(
          "7.3.9 a.c:g#1 not derived: `x = a | op=3` is used | op=7[FUSE_X]"),
      IsOkAndHolds(Optional(IsField(7, "7[FUSE_X]"))));
  EXPECT_THAT(OpFieldOf("7.3.9 a.c:g#1 not derived: `a | op=3` only"),
              IsOkAndHolds(Eq(std::nullopt)));
}

// A backtick left open makes every ` | op=` after it look quoted: the field
// would be lost, so the row is an error.
TEST(TableTest, ARowWithAnOpenBacktickAndAnOpFieldFailsNamingTheRow) {
  std::string row = "7.3.9 a.c:g#1 not derived: `x is | op=7[FUSE_X]";
  EXPECT_THAT(OpFieldOf(row),
              StatusIs(absl::StatusCode::kInvalidArgument, HasSubstr(row)));
  EXPECT_THAT(IncompleteRow("7.3.9", std::vector<std::string>{row}),
              StatusIs(absl::StatusCode::kInvalidArgument, HasSubstr(row)));
  EXPECT_THAT(OpFieldOf("7.3.9 a.c:g#1 not derived: `x is open"),
              IsOkAndHolds(Eq(std::nullopt)));
}

TEST(TableTest, AnOpFieldThatIsNotANumberFailsNamingTheRow) {
  std::string row = "7.3.9 a.c:g#1 not derived: why | op=FUSE_X";
  EXPECT_THAT(OpFieldOf(row),
              StatusIs(absl::StatusCode::kInvalidArgument, HasSubstr(row)));
  EXPECT_THAT(IncompleteRow("7.3.9", std::vector<std::string>{row}),
              StatusIs(absl::StatusCode::kInvalidArgument, HasSubstr(row)));
}

TEST(TableTest, TheMismatchSaysHowToRegenerate) {
  std::string text = TableMismatch("a\n", "b\n", "make table");
  EXPECT_THAT(text, HasSubstr("- a\n+ b\n"));
  EXPECT_THAT(text, HasSubstr("fix: regenerate with make table\n"));
}

}  // namespace
}  // namespace dcfs
