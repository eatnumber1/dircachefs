// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// row_shapes_text: a table it cannot read is an error, not a smaller header.
#include "tools/parser_proof/row_shapes_text.h"

#include <string>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/strings/str_replace.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::StatusIs;
using ::testing::HasSubstr;

constexpr char kGood[] =
    "6.12.122 fs/fuse/dir.c:f#1 derived | via=x | op=3[FUSE_GETATTR] | "
    "in=16[sizeof(inarg)] | out=-\n";

TEST(RowShapesTextTest, ARowGivesAShapeAndAKernelsCallerFieldDoesNotHideIt) {
  std::string with_caller =
      "6.12.122 fs/fuse/dir.c:f#1 derived | via=x | caller=y | "
      "op=3[FUSE_GETATTR] | in=16[sizeof(inarg)] | out=-\n";
  for (const std::string &table : {std::string(kGood), with_caller}) {
    auto header = RowShapesHeader(table);
    ASSERT_THAT(header, IsOk());
    EXPECT_THAT(*header, HasSubstr("kFuseGetattrShape0"));
    EXPECT_THAT(*header, HasSubstr(".size = 16"));
    EXPECT_THAT(*header, HasSubstr("kFuseGetattrShapes = 1"));
  }
}

TEST(RowShapesTextTest, ARowTheParserRefusesIsAnError) {
  EXPECT_THAT(
      RowShapesHeader("6.12.122 f.c:f#1 derived | via=x | op=3[FUSE_GETATTR] "
                      "| in=bogus[x] | out=-\n"),
      StatusIs(absl::StatusCode::kInvalidArgument, HasSubstr("refuses")));
}

TEST(RowShapesTextTest, ADerivedRowWithNoOpOrNoInIsAnError) {
  EXPECT_THAT(RowShapesHeader("6.12.122 f.c:f#1 derived | via=x | "
                              "in=16[x] | out=-\n"),
              StatusIs(absl::StatusCode::kInvalidArgument,
                       HasSubstr("no op= or no in=")));
  EXPECT_THAT(RowShapesHeader("6.12.122 f.c:f#1 derived | via=x | "
                              "op=3[FUSE_GETATTR] | out=-\n"),
              StatusIs(absl::StatusCode::kInvalidArgument,
                       HasSubstr("no op= or no in=")));
}

TEST(RowShapesTextTest, ARowThatNamesNoOpcodeIsNoShapeOfAnOp) {
  EXPECT_THAT(RowShapesHeader("6.12.122 f.c:f#1 derived | via=x | "
                              "opcode=0[never stored] | in=- | out=-\n"),
              IsOk());
  EXPECT_THAT(
      RowShapesHeader("6.12.122 f.c:f#1 derived | via=x | opcode=any"
                      "[fuse_open_out.open_flags] | in=any | out=any\n"),
      IsOk());
}

TEST(RowShapesTextTest, ANewKindOfRowNamingNoOpcodeIsAnError) {
  EXPECT_THAT(
      RowShapesHeader("6.12.122 f.c:f#1 derived | via=x | "
                      "opcode=any[fuse_other.field] | in=16[x]\n"),
      StatusIs(absl::StatusCode::kInvalidArgument, HasSubstr("unknown kind")));
}

TEST(RowShapesTextTest, ASecondShapeIsCountedAndAnExtensionOneApart) {
  std::string two =
      "6.12.122 f.c:f#1 derived | via=x | op=3[FUSE_GETATTR] | in=16[a] | "
      "out=-\n6.18.68 f.c:f#1 derived | via=x | op=3[FUSE_GETATTR] | "
      "in=8[a] | out=-\n6.18.68 f.c:g#1 derived | via=x | "
      "op=3[FUSE_GETATTR] | in=16[a];ext[e] | out=-\n";
  auto header = RowShapesHeader(two);
  ASSERT_THAT(header, IsOk());
  EXPECT_THAT(*header, HasSubstr("kFuseGetattrShapes = 2"));
  EXPECT_THAT(*header, HasSubstr("kFuseGetattrExtensionShapes = 1"));
}

TEST(RowShapesTextTest, EveryKindOfItemIsGivenAndAShapeOnceIsCountedOnce) {
  std::string setxattr =
      "6.12.122 a.c:f#1 derived | via=x | op=3[FUSE_SETXATTR] | in=8[s];"
      "cstr[n];bytes[len == arg0.fuse_setxattr_in.size] | out=-\n";
  std::string table = "# a comment\n" + setxattr +
                      absl::StrReplaceAll(setxattr, {{"6.12.122", "6.18.68"}}) +
                      "6.12.122 a.c:h#1 derived | via=x | op=5[FUSE_COPY_FILE_"
                      "RANGE_64] | in=16[s];cstr[n] | out=-\n"
                      "6.12.122 a.c:h#2 derived | via=x | op=5[FUSE_COPY_FILE_"
                      "RANGE_64] | in=16[s];cstr[n];ext[ext] | out=-\n";
  auto header = RowShapesHeader(table);
  ASSERT_THAT(header, IsOk());
  EXPECT_THAT(*header, HasSubstr("kFuseSetxattrShapes = 1"));
  EXPECT_THAT(*header, HasSubstr("RowItemKind::kString"));
  EXPECT_THAT(*header, HasSubstr("RowItemKind::kPayload"));
  EXPECT_THAT(*header, HasSubstr("kFuseCopyFileRange64ExtensionShapes = 1"));
  EXPECT_THAT(*header, HasSubstr("kFuseCopyFileRange64Shapes = 1"));
}

TEST(RowShapesTextTest, AnOpWithoutItsBracketsIsNoOp) {
  EXPECT_THAT(
      RowShapesHeader("6.12.122 f.c:f#1 derived | via=x | op=3[FUSE_X | "
                      "in=16[x] | out=-\n"),
      StatusIs(absl::StatusCode::kInvalidArgument,
               HasSubstr("no op= or no in=")));
  EXPECT_THAT(RowShapesHeader("6.12.122 f.c:f#1 derived | via=x | op=3 | "
                              "in=16[x] | out=-\n"),
              StatusIs(absl::StatusCode::kInvalidArgument,
                       HasSubstr("no op= or no in=")));
}

}  // namespace
}  // namespace dcfs
