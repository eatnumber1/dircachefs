// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/fuse_extract/decoder_reference.h"

#include <optional>
#include <string>
#include <string_view>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::StatusIs;
using ::testing::ElementsAre;

RowShape ShapeOf(std::string_view in) {
  absl::StatusOr<RowShape> shape = ParseRowShape(in);
  EXPECT_THAT(shape, IsOk());
  return shape.ok() ? *shape : RowShape{};
}

// Where the parts of `args` lie, a failure if they do not fit.
RowLayout Placed(const RowShape &shape, std::string_view args) {
  std::optional<RowLayout> layout = PlaceInRow(shape, args);
  EXPECT_TRUE(layout.has_value());
  return layout.value_or(RowLayout{});
}

TEST(DecoderReferenceTest, AnItemIsASizeOrAString) {
  EXPECT_EQ(ShapeOf("-"), RowShape{});
  EXPECT_EQ(ShapeOf("8[sizeof(inarg)]"),
            (RowShape{{{.kind = RowItemKind::kStruct, .size = 8}}}));
  EXPECT_EQ(ShapeOf("16[sizeof(a)];cstr[d_name]"),
            (RowShape{{{.kind = RowItemKind::kStruct, .size = 16},
                       {.kind = RowItemKind::kString}}}));
}

TEST(DecoderReferenceTest, ShapesAndPartsAreEqualByEveryField) {
  EXPECT_NE(ShapeOf("4[sizeof(a)]"), ShapeOf("8[sizeof(a)]"));
  EXPECT_NE(ShapeOf("4[sizeof(a)]"), ShapeOf("cstr[a]"));
  EXPECT_NE((RowPart{.offset = 0, .size = 1}),
            (RowPart{.offset = 0, .size = 2}));
  EXPECT_NE((RowPart{.offset = 0, .size = 1}),
            (RowPart{.offset = 1, .size = 1}));
}

TEST(DecoderReferenceTest, AnItemOfNoSizeIsNotOne) {
  EXPECT_EQ(ShapeOf("0[sizeof(struct fuse_zero_header)];cstr[name]"),
            ShapeOf("cstr[name]"));
}

TEST(DecoderReferenceTest, ASemicolonInBracketsBelongsToTheItem) {
  EXPECT_EQ(ShapeOf("cstr[a;b];8[sizeof(x)]"),
            (RowShape{{{.kind = RowItemKind::kString},
                       {.kind = RowItemKind::kStruct, .size = 8}}}));
}

TEST(DecoderReferenceTest, AnItemItDoesNotKnowIsRefused) {
  EXPECT_THAT(ParseRowShape("8[sizeof(a)];eq[size]"),
              StatusIs(absl::StatusCode::kInvalidArgument));
}

TEST(DecoderReferenceTest, AStructIsPlacedWhenItsBytesAreThere) {
  RowShape shape = ShapeOf("4[sizeof(a)]");
  EXPECT_EQ(PlaceInRow(shape, std::string(3, 'x')), std::nullopt);
  EXPECT_THAT(Placed(shape, std::string(4, 'x')),
              ElementsAre(RowPart{.offset = 0, .size = 4}));
}

TEST(DecoderReferenceTest, BytesAfterAFinalStructAreAllowed) {
  EXPECT_TRUE(
      PlaceInRow(ShapeOf("4[sizeof(a)]"), std::string(40, 'x')).has_value());
  EXPECT_TRUE(PlaceInRow(ShapeOf("-"), std::string(40, 'x')).has_value());
}

TEST(DecoderReferenceTest, AStringEndsAtItsFirstNulAndNothingFollows) {
  RowShape shape = ShapeOf("cstr[name]");
  EXPECT_EQ(PlaceInRow(shape, "ab"), std::nullopt);
  EXPECT_THAT(Placed(shape, std::string_view("ab\0", 3)),
              ElementsAre(RowPart{.offset = 0, .size = 2}));
  EXPECT_THAT(Placed(shape, std::string_view("\0", 1)),
              ElementsAre(RowPart{.offset = 0, .size = 0}));
  EXPECT_EQ(PlaceInRow(shape, std::string_view("ab\0c", 4)), std::nullopt);
}

TEST(DecoderReferenceTest, AStructBeforeAStringIsExactlyItsSize) {
  RowShape shape = ShapeOf("2[sizeof(a)];cstr[name]");
  EXPECT_THAT(Placed(shape, std::string_view("xxn\0", 4)),
              ElementsAre(RowPart{.offset = 0, .size = 2},
                          RowPart{.offset = 2, .size = 1}));
  // A struct that had grown would make "xxn" part of the name: the string
  // starts right after the size the table gives, so this has no NUL.
  EXPECT_EQ(PlaceInRow(shape, std::string_view("xxn", 3)), std::nullopt);
  EXPECT_EQ(PlaceInRow(shape, std::string_view("x", 1)), std::nullopt);
}

}  // namespace
}  // namespace dcfs
