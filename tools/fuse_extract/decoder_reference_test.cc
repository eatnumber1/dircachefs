// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/fuse_extract/decoder_reference.h"

#include <cstddef>
#include <optional>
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
  return layout.has_value() ? *layout : RowLayout{};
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
  EXPECT_NE((RowItem{.kind = RowItemKind::kPayload, .count_at = 0}),
            (RowItem{.kind = RowItemKind::kPayload, .count_at = 1}));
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

constexpr std::string_view kSetxattr =
    "8[sizeof(a)];cstr[name];bytes[len == arg0.fuse_setxattr_in.size]";

TEST(DecoderReferenceTest, APayloadIsCountedByAFieldOfTheFirstStruct) {
  EXPECT_EQ(ShapeOf(kSetxattr),
            (RowShape{{{.kind = RowItemKind::kStruct, .size = 8},
                       {.kind = RowItemKind::kString},
                       {.kind = RowItemKind::kPayload, .size = 1}}}));
  // The field is not known, or not in what the first item is.
  for (std::string_view in :
       {"8[sizeof(a)];bytes[len == arg0.fuse_setxattr_in.flags]",
        "8[sizeof(a)];bytes[len == arg0.fuse_setxattr_in.size",
        "8[sizeof(a)];bytes[size]",
        "3[sizeof(a)];bytes[len == arg0.fuse_setxattr_in.size]",
        "cstr[name];bytes[len == arg0.fuse_setxattr_in.size]",
        "bytes[len == arg0.fuse_setxattr_in.size]"}) {
    EXPECT_THAT(ParseRowShape(in), StatusIs(absl::StatusCode::kInvalidArgument))
        << in;
  }
}

TEST(DecoderReferenceTest, APayloadIsExactlyAsLongAsItsCount) {
  RowShape shape = ShapeOf(kSetxattr);
  // A count of 3, the flags, and the name `n`.
  constexpr std::string_view kHead("\x03\0\0\0flagn\0", 10);
  std::string head(kHead);
  EXPECT_THAT(Placed(shape, head + "val"),
              ElementsAre(RowPart{.offset = 0, .size = 8},
                          RowPart{.offset = 8, .size = 1},
                          RowPart{.offset = head.size(), .size = 3}));
  EXPECT_EQ(PlaceInRow(shape, head + "va"), std::nullopt);
  EXPECT_EQ(PlaceInRow(shape, head + "valu"), std::nullopt);
  head[0] = '\0';
  EXPECT_THAT(Placed(shape, head),
              ElementsAre(RowPart{.offset = 0, .size = 8},
                          RowPart{.offset = 8, .size = 1},
                          RowPart{.offset = head.size(), .size = 0}));
}

TEST(DecoderReferenceTest, AStringAndItsNulInTwoItemsAreAString) {
  EXPECT_EQ(ShapeOf("0[sizeof(z)];chars[name];nul[\"\"]"),
            ShapeOf("cstr[name]"));
  for (std::string_view in :
       {"chars[name]", "chars[name];1", "nul[\"\"]", "chars[a];chars[b]"}) {
    EXPECT_THAT(ParseRowShape(in), StatusIs(absl::StatusCode::kInvalidArgument))
        << in;
  }
}

TEST(DecoderReferenceTest, AnExtensionIsSomeBytesToTheEnd) {
  RowShape shape = ShapeOf("cstr[name];ext[ext]");
  EXPECT_EQ(PlaceInRow(shape, std::string_view("a\0", 2)), std::nullopt);
  EXPECT_THAT(Placed(shape, std::string_view("a\0xy", 4)),
              ElementsAre(RowPart{.offset = 0, .size = 1},
                          RowPart{.offset = 2, .size = 2}));
}

TEST(DecoderReferenceTest, AReplysPayloadIsCountedByTheRequest) {
  RowShape request = ShapeOf("8[sizeof(a)];cstr[name]");
  std::string_view out = "bytes[len == arg0.fuse_getxattr_in.size]";
  absl::StatusOr<RowShape> reply = ParseReplyShape(out, request);
  ASSERT_THAT(reply, IsOk());
  ASSERT_THAT(reply->items,
              ElementsAre(RowItem{.kind = RowItemKind::kPayload, .size = 1}));
  constexpr size_t kTwoBytes = 0x201;  // the little-endian count below
  EXPECT_EQ(PayloadSize(reply->items[0], std::string_view("\x01\x02\0\0", 4)),
            kTwoBytes);
  // Args that end before the count say nothing.
  EXPECT_EQ(PayloadSize(reply->items[0], std::string_view("\x01\x02\0", 3)),
            std::nullopt);
  EXPECT_EQ(PayloadSize({.kind = RowItemKind::kPayload, .count_at = 5},
                        std::string_view("\x01\x02\0\0", 4)),
            std::nullopt);
  EXPECT_THAT(ParseReplyShape(out, RowShape{}),
              StatusIs(absl::StatusCode::kInvalidArgument));
  EXPECT_EQ(ParseReplyShape("8[sizeof(b)]", RowShape{}).value(),
            ShapeOf("8[sizeof(b)]"));
}

TEST(DecoderReferenceTest, OnlyAReplysSizeMayBeUnsaid) {
  absl::StatusOr<RowShape> reply =
      ParseReplyShape("16[sizeof(a)];any[desc.length]", RowShape{});
  ASSERT_THAT(reply, IsOk());
  EXPECT_THAT(reply->items,
              ElementsAre(RowItem{.kind = RowItemKind::kStruct, .size = 16},
                          RowItem{.kind = RowItemKind::kUnsaid}));
  EXPECT_THAT(ParseRowShape("any[desc.length]"),
              StatusIs(absl::StatusCode::kInvalidArgument));
}

TEST(DecoderReferenceTest, APayloadIsCountedByAReadsOrAWritesSize) {
  constexpr size_t kSizeAt = 16;  // after the handle and the offset
  EXPECT_THAT(
      ShapeOf("40[sizeof(a)];bytes[len == arg0.fuse_write_in.size]"),
      (RowShape{
          {{.kind = RowItemKind::kStruct, .size = 40},
           {.kind = RowItemKind::kPayload, .size = 1, .count_at = kSizeAt}}}));
  absl::StatusOr<RowShape> reply = ParseReplyShape(
      "bytes[len == arg0.fuse_read_in.size]", ShapeOf("40[sizeof(a)]"));
  ASSERT_THAT(reply, IsOk());
  EXPECT_THAT(reply->items, ElementsAre(RowItem{.kind = RowItemKind::kPayload,
                                                .size = 1,
                                                .count_at = kSizeAt}));
}

TEST(DecoderReferenceTest, APayloadMayBeOfStructs) {
  constexpr size_t kStruct = 8;
  constexpr size_t kEach = 16;
  RowShape shape =
      ShapeOf("8[sizeof(a)];bytes[len == arg0.fuse_batch_forget_in.count*16]");
  EXPECT_EQ(shape,
            (RowShape{{{.kind = RowItemKind::kStruct, .size = kStruct},
                       {.kind = RowItemKind::kPayload, .size = kEach}}}));
  std::string two("\x02\0\0\0\0\0\0\0", kStruct);
  EXPECT_THAT(Placed(shape, two + std::string(2 * kEach, 'x')),
              ElementsAre(RowPart{.offset = 0, .size = kStruct},
                          RowPart{.offset = kStruct, .size = 2 * kEach}));
  EXPECT_EQ(PlaceInRow(shape, two + std::string(2, 'x')), std::nullopt);
  // A payload whose count is past the bytes there are.
  EXPECT_EQ(
      PlaceInRow(
          {{{.kind = RowItemKind::kPayload, .size = 1, .count_at = kStruct}}},
          two),
      std::nullopt);
  // More bytes than 32 bits say.
  std::string many("\x01\0\0\x10\0\0\0\0", kStruct);
  EXPECT_EQ(PlaceInRow(shape, many + std::string(kEach, 'x')), std::nullopt);
  for (std::string_view item : {"count*0", "count*", "count*x"}) {
    EXPECT_THAT(
        ParseRowShape(absl::StrCat(
            "8[sizeof(a)];bytes[len == arg0.fuse_batch_forget_in.", item, "]")),
        StatusIs(absl::StatusCode::kInvalidArgument))
        << item;
  }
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
