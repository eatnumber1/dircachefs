// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/fuse_extract/wire_key.h"

#include <string>
#include <string_view>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/strings/str_cat.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::StatusIs;

// A derived row of the table's grammar with the given opcode, in side and
// compat marker.
std::string Row(std::string_view op, std::string_view in,
                std::string_view compat = "adjusted") {
  return absl::StrCat(
      "7.3.9 fs/fuse/dir.c:f#1 derived | via=fuse_simple_request | op=1[FUSE_",
      op, "] | in=", in, " | out=- | flags=in_pages:0 | compat=", compat,
      " | guard=-");
}

std::string KeyOf(std::string_view op, std::string_view in) {
  absl::StatusOr<DerivedRow> row = ParseDerivedRow(Row(op, in));
  EXPECT_THAT(row, IsOk());
  return row.ok() ? WireDevKey(*row) : "";
}

TEST(WireKeyTest, TheRowIsParsedByItsNamedFields) {
  absl::StatusOr<DerivedRow> row =
      ParseDerivedRow(Row("GETATTR", "16[sizeof(inarg)]", "none"));
  ASSERT_THAT(row, IsOk());
  EXPECT_EQ(row->kernel, "7.3.9");
  EXPECT_EQ(row->site, "fs/fuse/dir.c:f#1");
  EXPECT_EQ(row->opcode, "GETATTR");
  EXPECT_EQ(row->in, "16[sizeof(inarg)]");
  EXPECT_EQ(row->compat, "none");
}

TEST(WireKeyTest, AMalformedRowIsRefusedByWhatIsWrongWithIt) {
  for (std::string_view row :
       {// Three words that are not `derived` last.
        "7.3.9 a.c:f#1 consumer",
        // Too few fields, and a head of two words.
        "7.3.9 a.c:f#1 derived | via=x | op=1[FUSE_A] | in=- | out=-",
        "7.3.9 derived | via=x | op=1[FUSE_A] | in=- | out=- | flags=f | "
        "compat=none | guard=-",
        // An opcode with no brackets, none, and one not closed.
        "7.3.9 a.c:f#1 derived | via=x | op=1 | in=- | out=- | flags=f | "
        "compat=none | guard=-",
        "7.3.9 a.c:f#1 derived | via=x | op= | in=- | out=- | flags=f | "
        "compat=none | guard=-",
        "7.3.9 a.c:f#1 derived | via=x | op=1[FUSE_A | in=- | out=- | "
        "flags=f | compat=none | guard=-"}) {
    EXPECT_THAT(ParseDerivedRow(row),
                StatusIs(absl::StatusCode::kInvalidArgument))
        << row;
  }
}

TEST(WireKeyTest, ARowWithNoInSideHasNoKey) {
  absl::StatusOr<DerivedRow> row = ParseDerivedRow(
      "7.3.9 a.c:f#1 derived | via=x | op=1[FUSE_A] | out=- | x=1 | flags=f | "
      "compat=none | guard=-");
  ASSERT_THAT(row, IsOk());
  EXPECT_EQ(row->in, "");
  EXPECT_EQ(WireDevKey(*row), "");
}

TEST(WireKeyTest, ASemicolonInBracketsBelongsToTheItem) {
  EXPECT_EQ(KeyOf("X", "8[a;b];cstr[c;d]"), "X fixed=8 cstr=1");
}

TEST(WireKeyTest, ARefusalIsNotADerivedRow) {
  EXPECT_THAT(ParseDerivedRow("7.3.9 fs/fuse/dir.c:f#1 not derived: x"),
              StatusIs(absl::StatusCode::kInvalidArgument));
}

TEST(WireKeyTest, SizesAloneAreTheLengthOfTheBody) {
  EXPECT_EQ(KeyOf("GETATTR", "16[sizeof(inarg)]"), "GETATTR len=16");
  EXPECT_EQ(KeyOf("SETATTR", "40[a];48"), "SETATTR len=88");
  EXPECT_EQ(KeyOf("STATFS", "-"), "STATFS len=0");
}

TEST(WireKeyTest, AStructAndStringsAreFixedAndCstr) {
  EXPECT_EQ(KeyOf("GETXATTR", "8[sizeof(inarg)];cstr[name]"),
            "GETXATTR fixed=8 cstr=1");
  EXPECT_EQ(KeyOf("RMDIR", "0[sizeof(struct fuse_zero_header)];cstr[n]"),
            "RMDIR fixed=0 cstr=1");
  EXPECT_EQ(KeyOf("RENAME", "8;cstr[a];cstr[b]"), "RENAME fixed=8 cstr=2");
}

TEST(WireKeyTest, ACountedPayloadIsTheRestOfTheBody) {
  EXPECT_EQ(KeyOf("SETXATTR", "8;cstr[name];eq[size]"),
            "SETXATTR fixed=8 cstr=1 rest == *");
  EXPECT_EQ(KeyOf("WRITE", "40;eq[size]"), "WRITE fixed=40 rest == *");
}

// A name and its NUL in two items are one string on the wire; neither is
// anything without the other. An extension is of no size a key can say.
TEST(WireKeyTest, ANameAndItsNulAreOneString) {
  EXPECT_EQ(KeyOf("LOOKUP", "0[sizeof(z)];chars[name];nul[\"\"]"),
            "LOOKUP fixed=0 cstr=1");
  EXPECT_EQ(KeyOf("X", "8;chars[name]"), "");
  EXPECT_EQ(KeyOf("X", "8;chars[name];1"), "");
  EXPECT_EQ(KeyOf("X", "8;nul[\"\"]"), "");
  EXPECT_EQ(KeyOf("X", "8;cstr[name];ext[ext]"), "");
}

// A payload counted by a field is the observed key's, field and all.
TEST(WireKeyTest, APayloadAFieldCountsNamesTheField) {
  std::string key = KeyOf(
      "SETXATTR", "8;cstr[name];bytes[len == arg0.fuse_setxattr_in.size]");
  EXPECT_EQ(key, "SETXATTR fixed=8 cstr=1 rest == fuse_setxattr_in.size");
  EXPECT_TRUE(
      Explains(key, "SETXATTR fixed=8 cstr=1 rest == fuse_setxattr_in.size"));
  EXPECT_FALSE(
      Explains(key, "SETXATTR fixed=8 cstr=1 rest == fuse_setxattr_in.flags"));
  EXPECT_EQ(KeyOf("X", "8;bytes[len == arg0.s.n];4"), "");
  EXPECT_EQ(KeyOf("X", "8;bytes[len == other]"), "");
  EXPECT_EQ(KeyOf("X", "8;bytes[len == arg0.s.n"), "");
}

TEST(WireKeyTest, ItemsInAnOrderTheKeysCannotSayGiveNoKey) {
  EXPECT_EQ(KeyOf("X", "cstr[a];8"), "");
  EXPECT_EQ(KeyOf("X", "8;eq[a];cstr[b]"), "");
  EXPECT_EQ(KeyOf("X", "eq[a];eq[b]"), "");
}

TEST(WireKeyTest, ATemplateExplainsTheKeysItsShapeAllows) {
  EXPECT_TRUE(Explains("GETATTR len=16", "GETATTR len=16"));
  EXPECT_FALSE(Explains("GETATTR len=16", "GETATTR len=24"));
  EXPECT_TRUE(
      Explains("SETXATTR fixed=8 cstr=1 rest == *",
               "SETXATTR fixed=8 cstr=1 rest == fuse_setxattr_in.size"));
  EXPECT_FALSE(
      Explains("SETXATTR fixed=8 cstr=1 rest == *", "SETXATTR fixed=8 cstr=1"));
  EXPECT_FALSE(Explains("", "GETATTR len=16"));
  // The observed key names a field after `rest ==`.
  EXPECT_FALSE(Explains("WRITE fixed=40 rest == *", "WRITE fixed=40 rest == "));
}

}  // namespace
}  // namespace dcfs
