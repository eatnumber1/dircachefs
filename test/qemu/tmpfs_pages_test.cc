// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Host test of tmpfs_pages.h over archives made with cpio_newc.h.
#include "test/qemu/tmpfs_pages.h"

#include <cstddef>
#include <string>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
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

// A page, and the longest symlink target that tmpfs keeps in the inode (128
// bytes with its NUL; the test's targets are written without it).
constexpr size_t kPage = 4096;
constexpr size_t kInlineTarget = 128;
// Sizes of the files and targets of one test each.
constexpr size_t kTwoPageFile = 5000;
constexpr size_t kSmallFile = 100;
constexpr size_t kCutBytes = 50;

TEST(TmpfsPages, AFileTakesItsDataRoundedUpToPages) {
  std::string cpio;
  cpio::AddEntry(&cpio, "empty", kFile, "");
  cpio::AddEntry(&cpio, "one", kFile, "x");
  cpio::AddEntry(&cpio, "page", kFile, std::string(kPage, 'x'));
  cpio::AddEntry(&cpio, "more", kFile, std::string(kPage + 1, 'x'));
  cpio::AddTrailer(&cpio);
  EXPECT_THAT(TmpfsPages(cpio), IsOkAndHolds(1 + 1 + 2));
}

TEST(TmpfsPages, DirectoriesAndShortSymlinksTakeNone) {
  std::string cpio;
  cpio::AddEntry(&cpio, "dir", kDirectory, "");
  cpio::AddEntry(&cpio, "short", kSymlink, std::string(kInlineTarget - 1, 't'));
  cpio::AddTrailer(&cpio);
  EXPECT_THAT(TmpfsPages(cpio), IsOkAndHolds(0));
}

TEST(TmpfsPages, ATargetAndItsNulThatDoNotFitIn128BytesTakeAPage) {
  std::string at_limit;
  std::string over;
  std::string with_nul;
  cpio::AddEntry(&at_limit, "l", kSymlink, std::string(kInlineTarget, 't'));
  cpio::AddTrailer(&at_limit);
  EXPECT_THAT(TmpfsPages(at_limit), IsOkAndHolds(1));
  cpio::AddEntry(&over, "l", kSymlink, std::string(kInlineTarget + 1, 't'));
  cpio::AddTrailer(&over);
  EXPECT_THAT(TmpfsPages(over), IsOkAndHolds(1));
  // The body ends at its first NUL: 127 bytes then a NUL and a tail.
  cpio::AddEntry(
      &with_nul, "l", kSymlink,
      std::string(kInlineTarget - 1, 't') + std::string(1, '\0') + "tail");
  cpio::AddTrailer(&with_nul);
  EXPECT_THAT(TmpfsPages(with_nul), IsOkAndHolds(0));
}

TEST(TmpfsPages, ArchivesOneAfterTheOtherAndZerosBetweenAreAdded) {
  std::string first;
  std::string second;
  cpio::AddEntry(&first, "a", kFile, std::string(kTwoPageFile, 'a'));
  cpio::AddTrailer(&first);
  cpio::AddEntry(&second, "b", kFile, std::string(kSmallFile, 'b'));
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
  cpio::AddEntry(&cpio, "a", kFile, std::string(kSmallFile, 'a'));
  cpio.resize(cpio.size() - kCutBytes);
  EXPECT_THAT(TmpfsPages(cpio), StatusIs(absl::StatusCode::kInvalidArgument,
                                         HasSubstr("ends early")));
}

}  // namespace
}  // namespace dcfs::guest_margin
