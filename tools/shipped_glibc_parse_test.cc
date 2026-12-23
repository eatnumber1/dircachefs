// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What tools/shipped_glibc.cc reads out of llvm-readelf's output, on canned
// text: it runs in every build, the tests that read the binary (the
// shipped_glibc_test) only in the unsanitized ones.
#include <string>
#include <vector>

#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/shipped_glibc.h"

namespace dcfs {
namespace {

using ::testing::ElementsAre;
using ::testing::IsEmpty;

TEST(ShippedGlibcParsing, ASeededForeignLibraryIsFound) {
  std::vector<std::string> sonames = NeededLibraries(
      " 0x01 (NEEDED)  Shared library: [libc.so.6]\n"
      " 0x01 (NEEDED)  Shared library: [libfuse3.so.3]\n"
      " 0x01 (NEEDED)  Shared library: [ld-linux-x86-64.so.2]\n"
      " 0x0e (SONAME)  Library soname: [libx.so]\n");
  EXPECT_THAT(sonames, ElementsAre("libc.so.6", "libfuse3.so.3",
                                   "ld-linux-x86-64.so.2"));
  EXPECT_THAT(ForeignLibraries(sonames), ElementsAre("libfuse3.so.3"));
}

TEST(ShippedGlibcParsing, ASeededNewerVersionIsTheHighest) {
  EXPECT_EQ(
      HighestGlibcVersion("1: 0 FUNC GLOBAL DEFAULT UND read@GLIBC_2.2.5 (2)\n"
                          "2: 0 FUNC GLOBAL DEFAULT UND a@GLIBC_2.38 (3)\n"
                          "3: 0 FUNC GLOBAL DEFAULT UND b@GLIBC_2.4 (4)\n"
                          "4: 0 FUNC GLOBAL DEFAULT UND c@GLIBC_2.100 (5)\n"),
      "2.100");
  EXPECT_EQ(HighestGlibcVersion("1: 0 FUNC x\n"), "");
}

TEST(ShippedGlibcParsing, ALineWithoutBracketsAndAPrivateVersionAreSkipped) {
  EXPECT_THAT(NeededLibraries(" 0x01 (NEEDED)  Shared library: libc.so.6\n"
                              " 0x01 (NEEDED)  Shared library: [libc.so.6\n"),
              IsEmpty());
  EXPECT_EQ(HighestGlibcVersion("1: 0 FUNC UND a@GLIBC_PRIVATE (2)\n"
                                "2: 0 FUNC UND b@GLIBC_2.3 (3)\n"),
            "2.3");
  EXPECT_TRUE(IsGlibcLibrary("libm.so.6"));
  EXPECT_FALSE(IsGlibcLibrary("ld-linux-x86-64"));
}

}  // namespace
}  // namespace dcfs
