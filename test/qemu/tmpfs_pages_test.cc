// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Host test of tmpfs_pages.h over archives made with cpio_newc.h.
#include "test/qemu/tmpfs_pages.h"

#include <string>

#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/cpio_newc.h"

namespace dcfs::guest_margin {
namespace {

using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::HasSubstr;

constexpr unsigned kDirectory = 040755;
constexpr unsigned kFile = 0100644;
constexpr unsigned kSymlink = 0120777;

TEST(TmpfsPages, AFileTakesItsDataRoundedUpToPages) {
  std::string cpio;
  cpio::AddEntry(&cpio, "empty", kFile, "");
  cpio::AddEntry(&cpio, "one", kFile, "x");
  cpio::AddEntry(&cpio, "page", kFile, std::string(4096, 'x'));
  cpio::AddEntry(&cpio, "more", kFile, std::string(4097, 'x'));
  cpio::AddTrailer(&cpio);
  EXPECT_THAT(TmpfsPages(cpio), IsOkAndHolds(1 + 1 + 2));
}

TEST(TmpfsPages, DirectoriesAndShortSymlinksTakeNone) {
  std::string cpio;
  cpio::AddEntry(&cpio, "dir", kDirectory, "");
  cpio::AddEntry(&cpio, "short", kSymlink, std::string(127, 't'));
  cpio::AddTrailer(&cpio);
  EXPECT_THAT(TmpfsPages(cpio), IsOkAndHolds(0));
}

TEST(TmpfsPages, ATargetAndItsNulThatDoNotFitIn128BytesTakeAPage) {
  std::string at_limit;
  std::string over;
  std::string with_nul;
  cpio::AddEntry(&at_limit, "l", kSymlink, std::string(128, 't'));
  cpio::AddTrailer(&at_limit);
  EXPECT_THAT(TmpfsPages(at_limit), IsOkAndHolds(1));
  cpio::AddEntry(&over, "l", kSymlink, std::string(129, 't'));
  cpio::AddTrailer(&over);
  EXPECT_THAT(TmpfsPages(over), IsOkAndHolds(1));
  // The body ends at its first NUL: 127 bytes then a NUL and a tail.
  cpio::AddEntry(&with_nul, "l", kSymlink,
                 std::string(127, 't') + std::string(1, '\0') + "tail");
  cpio::AddTrailer(&with_nul);
  EXPECT_THAT(TmpfsPages(with_nul), IsOkAndHolds(0));
}

TEST(TmpfsPages, ArchivesOneAfterTheOtherAndZerosBetweenAreAdded) {
  std::string first;
  std::string second;
  cpio::AddEntry(&first, "a", kFile, std::string(5000, 'a'));
  cpio::AddTrailer(&first);
  cpio::AddEntry(&second, "b", kFile, std::string(100, 'b'));
  cpio::AddTrailer(&second);
  EXPECT_THAT(TmpfsPages(first + std::string(512, '\0') + second +
                         std::string(3, '\0')),
              IsOkAndHolds(2 + 1));
}

TEST(TmpfsPages, BytesThatAreNoHeaderAreAnError) {
  std::string cpio;
  cpio::AddEntry(&cpio, "a", kFile, "data");
  EXPECT_THAT(TmpfsPages(cpio + "not a header"),
              StatusIs(absl::StatusCode::kInvalidArgument,
                       HasSubstr("no cpio header")));
}

TEST(TmpfsPages, AnEntryCutShortIsAnError) {
  std::string cpio;
  cpio::AddEntry(&cpio, "a", kFile, std::string(100, 'a'));
  cpio.resize(cpio.size() - 50);
  EXPECT_THAT(TmpfsPages(cpio), StatusIs(absl::StatusCode::kInvalidArgument,
                                         HasSubstr("ends early")));
}

}  // namespace
}  // namespace dcfs::guest_margin
