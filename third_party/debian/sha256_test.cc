// SPDX-License-Identifier: MIT
// SHA-256 against the vectors of FIPS 180-4 / NIST's example values.
#include "third_party/debian/sha256.h"

#include <string>

#include "gtest/gtest.h"

namespace dcfs::sha256 {
namespace {

TEST(Sha256, Empty) {
  EXPECT_EQ(Hex(""),
            "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
}

TEST(Sha256, Abc) {
  EXPECT_EQ(Hex("abc"),
            "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
}

TEST(Sha256, TwoBlocks) {
  EXPECT_EQ(Hex("abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq"),
            "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1");
}

TEST(Sha256, MillionAs) {
  EXPECT_EQ(Hex(std::string(1000000, 'a')),
            "cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0");
}

// The padding is where an implementation goes wrong: the length field needs
// the last 8 bytes of a block, so 55 bytes fit one block and 56 need two.
TEST(Sha256, PaddingBoundaries) {
  EXPECT_NE(Hex(std::string(55, 'a')), Hex(std::string(56, 'a')));
  EXPECT_NE(Hex(std::string(63, 'a')), Hex(std::string(64, 'a')));
  EXPECT_EQ(Hex(std::string(64, 'a')),
            "ffe054fe7ae0cb6dc65c3af9b61d5209f439851db43d0ba5997337df154668eb");
}

}  // namespace
}  // namespace dcfs::sha256
