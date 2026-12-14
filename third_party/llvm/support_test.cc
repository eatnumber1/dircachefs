// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
//
// The Support library built from the pinned llvm-project source
// (third_party/llvm/README.md, "The source overlay") links into a guest test
// and works. StringRef is mostly header code, so the checks also call what
// only lib/Support/StringRef.cpp defines (edit_distance, the integer
// parsers): a link that left Support out would fail on them.

#include <cstdint>

#include "gtest/gtest.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/Config/llvm-config.h"  // IWYU pragma: keep (version macros)
#include "llvm/Support/Compression.h"

namespace {

TEST(LlvmSupportTest, ReportsTheVersionOfThePinnedSource) {
  // Not LLVM_VERSION_STRING: the overlay's configure.bzl does not parse the
  // empty LLVM_VERSION_SUFFIX of cmake/Modules/LLVMVersion.cmake and joins
  // "None", so that macro is "22.1.8None".
  EXPECT_EQ(LLVM_VERSION_MAJOR, 22);
  EXPECT_EQ(LLVM_VERSION_MINOR, 1);
  EXPECT_EQ(LLVM_VERSION_PATCH, 8);
}

TEST(LlvmSupportTest, StringRefSplitsAtTheFirstSeparator) {
  llvm::StringRef name = "alpha,beta,gamma";

  auto [head, tail] = name.split(',');

  EXPECT_EQ(head.str(), "alpha");
  EXPECT_EQ(tail.str(), "beta,gamma");
}

TEST(LlvmSupportTest, StringRefEditDistanceIsDefinedInSupport) {
  EXPECT_EQ(llvm::StringRef("kitten").edit_distance("sitting"), 3u);
}

TEST(LlvmSupportTest, StringRefParsesAnIntegerAndRefusesJunk) {
  std::uint64_t value = 0;

  EXPECT_FALSE(llvm::StringRef("1234").getAsInteger(10, value));
  EXPECT_EQ(value, 1234u);
  EXPECT_TRUE(llvm::StringRef("12x").getAsInteger(10, value));
}

TEST(LlvmSupportTest, CompressionLibrariesAreNotLinked) {
  // The repository has one copy of zlib and one of zstd; the overlay's own
  // (zlib-ng, zstd) are switched off, so Support reports them unavailable.
  EXPECT_FALSE(llvm::compression::zlib::isAvailable());
  EXPECT_FALSE(llvm::compression::zstd::isAvailable());
}

}  // namespace
