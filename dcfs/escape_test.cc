// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The escapes by example. That every text of up to three bytes escapes to
// printable forms and back is proved: //tools/parser_proof:escape_3_bytes.
#include "bedrock/escape.h"

#include <optional>
#include <string>
#include <string_view>

#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::testing::Eq;
using ::testing::Optional;

TEST(EscapeBytesTest, PlainTextIsUnchanged) {
  EXPECT_EQ(EscapeBytes(""), "");
  EXPECT_EQ(EscapeBytes("plain name.txt"), "plain name.txt");
  EXPECT_EQ(EscapeBytes("~!#$%&'()*+,-./:;<=>?@[]^_`{|}"),
            "~!#$%&'()*+,-./:;<=>?@[]^_`{|}");
}

TEST(EscapeBytesTest, SpecificEscapes) {
  EXPECT_EQ(EscapeBytes("a\nb"), "a\\nb");
  EXPECT_EQ(EscapeBytes("a\rb"), "a\\rb");
  EXPECT_EQ(EscapeBytes("a\tb"), "a\\tb");
  EXPECT_EQ(EscapeBytes("a\\b"), "a\\\\b");
  EXPECT_EQ(EscapeBytes("a\"b"), "a\\\"b");
  EXPECT_EQ(EscapeBytes("\x01"), "\\x01");
  EXPECT_EQ(EscapeBytes("\x1f"), "\\x1f");
  EXPECT_EQ(EscapeBytes("\x7f"), "\\x7f");
  EXPECT_EQ(EscapeBytes("\x80"), "\\x80");
  EXPECT_EQ(EscapeBytes("\xff"), "\\xff");
  // A name that already looks like an escape is escaped itself.
  EXPECT_EQ(EscapeBytes("\\n"), "\\\\n");
  EXPECT_EQ(EscapeBytes("\\x41"), "\\\\x41");
  // A NUL (never in a name, but in an xattr value) is an ordinary byte.
  EXPECT_EQ(EscapeBytes(std::string_view("a\0b", 3)), "a\\x00b");
  // Valid UTF-8 is escaped byte by byte: it is not text.
  EXPECT_EQ(EscapeBytes("caf\xc3\xa9"), "caf\\xc3\\xa9");
}

TEST(UnescapeBytesTest, Inverts) {
  EXPECT_THAT(UnescapeBytes("a\\nb\\\\\\x41\\xff\\\""),
              Optional(Eq("a\nb\\A\xff\"")));
  EXPECT_THAT(UnescapeBytes(""), Optional(Eq("")));
}

TEST(UnescapeBytesTest, RejectsMalformedInput) {
  EXPECT_EQ(UnescapeBytes("\\"), std::nullopt);
  EXPECT_EQ(UnescapeBytes("abc\\"), std::nullopt);
  EXPECT_EQ(UnescapeBytes("\\x"), std::nullopt);
  EXPECT_EQ(UnescapeBytes("\\x4"), std::nullopt);
  EXPECT_EQ(UnescapeBytes("\\xzz"), std::nullopt);
  EXPECT_EQ(UnescapeBytes("\\q"), std::nullopt);
  EXPECT_EQ(UnescapeBytes("\\040"), std::nullopt);
  // Raw bytes the escaper never emits.
  EXPECT_EQ(UnescapeBytes("a\nb"), std::nullopt);
  EXPECT_EQ(UnescapeBytes("a\xff"), std::nullopt);
  EXPECT_EQ(UnescapeBytes("\""), std::nullopt);
  // Upper-case hex digits are not what the escaper emits either.
  EXPECT_EQ(UnescapeBytes("\\xFF"), std::nullopt);
}

}  // namespace
}  // namespace dcfs
