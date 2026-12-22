// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
//
// The opcode rows on a small enum and on rows copied from the kernels' own:
// what each status says, and that an opcode the enum gains is one new row.
#include "tools/fuse_extract/opcodes.h"

#include <algorithm>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_join.h"
#include "clang/AST/ASTContext.h"
#include "clang/Frontend/ASTUnit.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/fuse_extract/analysis.h"
#include "tools/fuse_extract/table.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::AllOf;
using ::testing::ElementsAre;
using ::testing::HasSubstr;

// include/uapi/linux/fuse.h in miniature: the enum a unit includes.
constexpr char kEnum[] = R"(
enum fuse_opcode {
  FUSE_LOOKUP = 1, FUSE_FORGET = 2, FUSE_GETATTR = 3, FUSE_SETATTR = 4,
  FUSE_GETXATTR = 22, FUSE_RMDIR = 11, CUSE_INIT = 4096,
  FUSE_INIT_BSWAP_RESERVED = 436207616,
};
)";

// What DeclaredOpcodes gives for one unit per source.
absl::StatusOr<std::vector<Opcode>> Declared(
    const std::vector<std::string> &sources) {
  std::vector<std::unique_ptr<clang::ASTUnit>> units;
  std::vector<clang::ASTContext *> contexts;
  for (const std::string &code : sources) {
    absl::StatusOr<std::unique_ptr<clang::ASTUnit>> unit = ParseUnit(
        code, {"-std=gnu11"}, absl::StrCat("fs/fuse/f", units.size(), ".c"));
    if (!unit.ok()) {
      return unit.status();
    }
    contexts.push_back(&(*unit)->getASTContext());
    units.push_back(*std::move(unit));
  }
  return DeclaredOpcodes("k", contexts);
}

// A row of each kind, as the kernels' own are.
constexpr char kDerivedGetattr[] =
    "k fs/fuse/dir.c:fuse_do_getattr#1 derived | via=fuse_simple_request | "
    "op=3[FUSE_GETATTR] | in=16[sizeof(inarg)] | out=104[sizeof(outarg)] | "
    "compat=adjusted | guard=opaque";
constexpr char kDerivedForget[] =
    "k fs/fuse/dev.c:send_forget#1 derived | via=fuse_simple_request | "
    "op=2[FUSE_FORGET] | in=8[sizeof(inarg)] | out=- | compat=none | "
    "guard=opaque";
constexpr char kHandBuiltForget[] =
    "k fs/fuse/dev.c:fuse_read_single_forget not modelled: hand-built "
    "request | op=2[FUSE_FORGET]";
constexpr char kRefusedGetxattr[] =
    "k fs/fuse/xattr.c:fuse_getxattr#1 not derived: out_args[0].size: `size` "
    "has values out_args[0].size cannot hold | op=22[FUSE_GETXATTR]";
constexpr char kOpIsAParameter[] =
    "k fs/fuse/dir.c:fuse_rename_common#1 not derived: opcode: `opcode` is a "
    "parameter: the values its callers give are not derived";

// The row of the op with `value`, whose text after the name is `rest`.
std::string At(int64_t value, std::string_view rest) {
  return absl::StrCat("k op ", absl::StrFormat("%10d", value), " ", rest);
}

std::vector<Opcode> Enum() {
  absl::StatusOr<std::vector<Opcode>> declared = Declared({kEnum});
  EXPECT_THAT(declared, IsOk());
  return declared.ok() ? *declared : std::vector<Opcode>();
}

absl::StatusOr<std::vector<std::string>> Ops(
    const std::vector<std::string> &rows) {
  return OpRows("k", Enum(), rows);
}

TEST(OpcodesTest, TheEnumGivesEveryEnumeratorByValue) {
  absl::StatusOr<std::vector<Opcode>> declared = Declared({kEnum});
  ASSERT_THAT(declared, IsOk());
  std::vector<std::string> shown;
  for (const Opcode &op : *declared) {
    shown.push_back(absl::StrCat(op.value, " ", op.name));
  }
  EXPECT_THAT(
      shown,
      ElementsAre("1 FUSE_LOOKUP", "2 FUSE_FORGET", "3 FUSE_GETATTR",
                  "4 FUSE_SETATTR", "11 FUSE_RMDIR", "22 FUSE_GETXATTR",
                  "4096 CUSE_INIT", "436207616 FUSE_INIT_BSWAP_RESERVED"));
}

// One op per status, and the counts of each kind of row.
TEST(OpcodesTest, EachOpHasItsCountsAndItsStatus) {
  absl::StatusOr<std::vector<std::string>> rows =
      Ops({kDerivedGetattr, kDerivedForget, kHandBuiltForget, kRefusedGetxattr,
           "k fs/fuse/dev.c:f consumer not modelled"});
  ASSERT_THAT(rows, IsOk());
  EXPECT_THAT(
      *rows,
      ElementsAre(
          At(1,
             "FUSE_LOOKUP | derived=0 refused=0 hand-built=0 | no row "
             "names it"),
          At(2,
             "FUSE_FORGET | derived=1 refused=0 hand-built=1 | derived, "
             "and other rows name it"),
          At(3,
             "FUSE_GETATTR | derived=1 refused=0 hand-built=0 | derived, "
             "no other row names it"),
          At(4,
             "FUSE_SETATTR | derived=0 refused=0 hand-built=0 | no row "
             "names it"),
          At(11,
             "FUSE_RMDIR | derived=0 refused=0 hand-built=0 | no row "
             "names it"),
          At(22,
             "FUSE_GETXATTR | derived=0 refused=1 hand-built=0 | named, "
             "but no row derives it"),
          At(4096,
             "CUSE_INIT | derived=0 refused=0 hand-built=0 | no row "
             "names it"),
          At(436207616,
             "FUSE_INIT_BSWAP_RESERVED | derived=0 refused=0 "
             "hand-built=0 | no row names it")));
  // The table's file is sorted bytewise: the rows are already in the order
  // of the values.
  EXPECT_TRUE(std::ranges::is_sorted(*rows));
  // No op row may read as a derived row, a refusal or a site's row to the
  // checks that tell them apart by their text.
  for (const std::string &row : *rows) {
    EXPECT_FALSE(absl::StrContains(row, " derived | ")) << row;
    EXPECT_EQ(KindOf(row), RowKind::kTable) << row;
  }
}

TEST(OpcodesTest, AnOpOnlyHandBuiltHasNoDerivedRow) {
  absl::StatusOr<std::vector<std::string>> rows =
      Ops({"k fs/fuse/dev.c:fuse_read_interrupt not modelled: hand-built "
           "request | op=11[FUSE_RMDIR]"});
  ASSERT_THAT(rows, IsOk());
  EXPECT_THAT(*rows, testing::Contains(At(11,
                                          "FUSE_RMDIR | derived=0 refused=0 "
                                          "hand-built=1 | named, but no row "
                                          "derives it")));
}

// The case that is the point of the rows: the kernel's enum gains an opcode
// that no row names, and the table gains exactly one line, for it.
TEST(OpcodesTest, ANewEnumeratorIsOneNewLineAndNothingElseMoves) {
  std::vector<std::string> rows = {kDerivedGetattr, kHandBuiltForget,
                                   kRefusedGetxattr, kOpIsAParameter};
  absl::StatusOr<std::vector<std::string>> before = Ops(rows);
  ASSERT_THAT(before, IsOk());
  absl::StatusOr<std::vector<Opcode>> grown =
      Declared({R"(enum fuse_opcode { FUSE_LOOKUP = 1, FUSE_FORGET = 2,
           FUSE_GETATTR = 3, FUSE_SETATTR = 4, FUSE_GETXATTR = 22,
           FUSE_RMDIR = 11, CUSE_INIT = 4096, FUSE_FUTURE = 60,
           FUSE_INIT_BSWAP_RESERVED = 436207616 };)"});
  ASSERT_THAT(grown, IsOk());
  absl::StatusOr<std::vector<std::string>> after = OpRows("k", *grown, rows);
  ASSERT_THAT(after, IsOk());
  std::string diff =
      DiffTable(absl::StrJoin(*before, "\n"), absl::StrJoin(*after, "\n"));
  EXPECT_EQ(diff, absl::StrCat("+ ",
                               At(60,
                                  "FUSE_FUTURE | derived=0 refused=0 "
                                  "hand-built=0 | no row names it"),
                               "\n"));
}

// A send whose opcode is a parameter names no op, so it gives no op a count;
// the incomplete row counts it, and lists the same ops the op rows count as
// refused or hand-built (both are made from the same rows).
TEST(OpcodesTest, AnOpPassedAsAParameterLeavesEveryOpWithNoSender) {
  std::vector<std::string> rows = {kOpIsAParameter, kRefusedGetxattr,
                                   kHandBuiltForget};
  absl::StatusOr<std::vector<std::string>> ops = Ops(rows);
  ASSERT_THAT(ops, IsOk());
  EXPECT_THAT(*ops, testing::Contains(At(1,
                                         "FUSE_LOOKUP | derived=0 refused=0 "
                                         "hand-built=0 | no row names it")));
  EXPECT_THAT(IncompleteRow("k", rows),
              IsOkAndHolds("k incomplete opcodes: 2[FUSE_FORGET] "
                           "22[FUSE_GETXATTR] | rows naming no opcode: 1"));
  EXPECT_THAT(*ops,
              testing::IsSupersetOf(
                  {HasSubstr(At(2,
                                "FUSE_FORGET | derived=0 refused=0 "
                                "hand-built=1")),
                   HasSubstr(At(22, "FUSE_GETXATTR | derived=0 refused=1"))}));
}

// A row that says `op=` and no number is a row this tool does not understand:
// it fails generation rather than count for no op.
TEST(OpcodesTest, AnOpFieldThatIsNotANumberFailsNamingTheRow) {
  std::string row = "k fs/fuse/a.c:f#1 not derived: opcode: why | op=FUSE_X";
  EXPECT_THAT(Ops({row}),
              StatusIs(absl::StatusCode::kInvalidArgument, HasSubstr(row)));
}

// A refusal quotes C source before its real field.
TEST(OpcodesTest, TheRealOpFieldIsTheOneOutsideQuotedSource) {
  absl::StatusOr<std::vector<std::string>> rows =
      Ops({"k fs/fuse/a.c:f#1 not derived: `x = a | op=3` is used | "
           "op=22[FUSE_GETXATTR]"});
  ASSERT_THAT(rows, IsOk());
  EXPECT_THAT(*rows, testing::Contains(HasSubstr(
                         At(22, "FUSE_GETXATTR | derived=0 refused=1"))));
  EXPECT_THAT(*rows, testing::Contains(HasSubstr(
                         At(3, "FUSE_GETATTR | derived=0 refused=0"))));
}

TEST(OpcodesTest, ARowNamingAnUndeclaredValueFailsNamingTheRow) {
  std::string row =
      "k fs/fuse/new.c:fuse_new#1 derived | via=fuse_simple_request | "
      "op=61[FUSE_NEW] | in=- | out=-";
  EXPECT_THAT(Ops({kDerivedGetattr, row}),
              StatusIs(absl::StatusCode::kFailedPrecondition,
                       AllOf(HasSubstr(row), HasSubstr("k"),
                             HasSubstr("not declared"))));
  std::string refused =
      "k fs/fuse/new.c:fuse_new#1 not derived: opcode: why | op=61[FUSE_NEW]";
  EXPECT_THAT(Ops({refused}), StatusIs(absl::StatusCode::kFailedPrecondition,
                                       HasSubstr(refused)));
  std::string built =
      "k fs/fuse/new.c:fuse_new not modelled: hand-built request | op=61";
  EXPECT_THAT(Ops({built}), StatusIs(absl::StatusCode::kFailedPrecondition,
                                     HasSubstr(built)));
}

TEST(OpcodesTest, AMissingEmptyOrDisagreedEnumFailsNamingTheKernel) {
  EXPECT_THAT(Declared({"int x;"}),
              StatusIs(absl::StatusCode::kFailedPrecondition,
                       AllOf(HasSubstr("k:"), HasSubstr("fuse_opcode"))));
  EXPECT_THAT(Declared({"enum fuse_opcode { FUSE_X };", "int y;"}), IsOk());
  // C has no empty enum (Clang rejects it), so an enum with no enumerator
  // is one with no definition.
  EXPECT_THAT(Declared({"enum fuse_opcode;"}),
              StatusIs(absl::StatusCode::kFailedPrecondition, HasSubstr("k:")));
  EXPECT_THAT(Declared({"enum fuse_opcode { FUSE_A = 1 };",
                        "enum fuse_opcode { FUSE_A = 2 };"}),
              StatusIs(absl::StatusCode::kFailedPrecondition,
                       AllOf(HasSubstr("k:"), HasSubstr("disagree"))));
  EXPECT_THAT(Declared({"enum fuse_opcode { FUSE_A = 1 };",
                        "enum fuse_opcode { FUSE_B = 1 };"}),
              StatusIs(absl::StatusCode::kFailedPrecondition,
                       AllOf(HasSubstr("k:"), HasSubstr("disagree"))));
  EXPECT_THAT(Declared({"enum fuse_opcode { FUSE_A = 1 };",
                        "enum fuse_opcode { FUSE_A = 1 };"}),
              IsOk());
  EXPECT_THAT(Declared({"enum fuse_opcode { FUSE_A = -1 };"}),
              StatusIs(absl::StatusCode::kFailedPrecondition,
                       AllOf(HasSubstr("k:"), HasSubstr("FUSE_A"))));
  // The largest value a row can show is 9999999999.
  EXPECT_THAT(Declared({"enum fuse_opcode { FUSE_A = 9999999999 };"}), IsOk());
  EXPECT_THAT(Declared({"enum fuse_opcode { FUSE_A = 10000000000 };"}),
              StatusIs(absl::StatusCode::kFailedPrecondition,
                       AllOf(HasSubstr("k:"), HasSubstr("FUSE_A"))));
}

// Another enum in the unit is not the opcodes, whatever it holds.
TEST(OpcodesTest, AnotherEnumOfTheUnitIsIgnored) {
  absl::StatusOr<std::vector<Opcode>> declared =
      Declared({"enum other { X = 1 }; enum fuse_opcode { FUSE_A = 2 };"
                " enum later { Y = 3 };"});
  ASSERT_THAT(declared, IsOk());
  ASSERT_EQ(declared->size(), 1);
  EXPECT_EQ(declared->front().name, "FUSE_A");
  EXPECT_THAT(Declared({"enum other { X = 1 };"}),
              StatusIs(absl::StatusCode::kFailedPrecondition,
                       HasSubstr("fuse_opcode")));
}

// Two enumerators of one value are both kept, each saying so; a row naming
// the value counts for both.
TEST(OpcodesTest, TwoEnumeratorsOfOneValueAreBothKeptAndSayTheyShareIt) {
  absl::StatusOr<std::vector<Opcode>> declared =
      Declared({"enum fuse_opcode { FUSE_B = 5, FUSE_A = 5, FUSE_C = 6 };"});
  ASSERT_THAT(declared, IsOk());
  absl::StatusOr<std::vector<std::string>> rows =
      OpRows("k", *declared,
             std::vector<std::string>{
                 "k fs/fuse/a.c:f#1 not derived: opcode: why | op=5[FUSE_A]"});
  ASSERT_THAT(rows, IsOk());
  EXPECT_THAT(
      *rows, ElementsAre(
                 At(5,
                    "FUSE_A | derived=0 refused=1 hand-built=0 | named, but no "
                    "row derives it | same value as FUSE_B"),
                 At(5,
                    "FUSE_B | derived=0 refused=1 hand-built=0 | named, but no "
                    "row derives it | same value as FUSE_A"),
                 At(6,
                    "FUSE_C | derived=0 refused=0 hand-built=0 | no row names "
                    "it")));
  // observed_check_test takes a line with ` derived | ` for a derived row.
  for (const std::string &row : *rows) {
    EXPECT_FALSE(absl::StrContains(row, " derived | ")) << row;
  }
}

}  // namespace
}  // namespace dcfs
