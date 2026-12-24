// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What the guest test of the refused start (test/qemu/guest/
// crashed_daemon_test.cc) cannot show: how a device is read, whole, and how
// the refusal lists the programs.
#include "dcfs/mount_holders.h"

#include <sys/types.h>

#include <cstddef>
#include <cstdint>
#include <string>

#include "absl/strings/str_cat.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::testing::EndsWith;
using ::testing::HasSubstr;
using ::testing::Not;
using ::testing::StartsWith;

// The connection of the mount in the lines below: its device is 0:20, and
// 14 is 20 in hex.
constexpr uint32_t kConnection = 20;
constexpr uint32_t kConnectionInHex = 14;

// The device of a mapping is hex: "00:14" is minor 20, not 14.
TEST(MountHoldersTest, AMapsDeviceIsHexAndWhole) {
  constexpr char kLine[] =
      "7fc4f8614000-7fc4f8615000 rw-s 00000000 00:14 14      /held";
  EXPECT_TRUE(MapsLineIsOn(kLine, kConnection));
  EXPECT_FALSE(MapsLineIsOn(kLine, kConnectionInHex));
  EXPECT_FALSE(MapsLineIsOn(
      "7fc4f8614000-7fc4f8615000 rw-s 00000000 08:14 14      /held",
      kConnection));
  EXPECT_FALSE(
      MapsLineIsOn("00200000-00370000 r--p 00000000 00:02 16", kConnection));
  EXPECT_FALSE(
      MapsLineIsOn("7fc4f8615000-7fc4f8619000 r--p 00000000", kConnection));
  EXPECT_FALSE(MapsLineIsOn("", kConnection));
  EXPECT_FALSE(MapsLineIsOn("a b c zz:14 5 /x", kConnection));
}

// mountinfo's is decimal, and whole too.
TEST(MountHoldersTest, AMountinfoDeviceIsDecimalAndWhole) {
  constexpr char kLine[] =
      "36 27 0:20 / /mnt rw,relatime - fuse.dcfs /src rw,user_id=0";
  EXPECT_TRUE(MountinfoLineIs(kLine, kConnection));
  EXPECT_FALSE(MountinfoLineIs(kLine, kConnectionInHex));
  EXPECT_FALSE(MountinfoLineIs(kLine, kConnection - 1));
  EXPECT_FALSE(
      MountinfoLineIs("36 27 8:20 / /mnt rw - ext4 /dev/sda rw", kConnection));
  EXPECT_FALSE(MountinfoLineIs("36 27", kConnection));
  EXPECT_FALSE(MountinfoLineIs("", kConnection));
}

constexpr pid_t kCat = 7;
constexpr pid_t kMapper = 9;
constexpr pid_t kShell = 11;
constexpr pid_t kUnshare = 12;
// The limit the test gives: the first two of four.
constexpr size_t kNamed = 2;

TEST(MountHoldersTest, TheRefusalNamesOneLineAProgramUpToALimit) {
  HolderSearch found;
  found.holders = {
      {.pid = kCat,
       .name = "cat",
       .holds = {Holding::kOpenFile, Holding::kWorkingDirectory}},
      {.pid = kMapper, .name = "x\ny\"z", .holds = {Holding::kMapping}},
      {.pid = kShell, .name = "sh", .holds = {Holding::kRootDirectory}},
      {.pid = kUnshare, .name = "unshare", .holds = {Holding::kMountNamespace}},
  };
  std::string text = DescribeMountHolders(found, kNamed);
  EXPECT_THAT(text, StartsWith(absl::StrCat(
                        "Programs that keep it, as /proc shows:\n  PID ", kCat,
                        " (cat): an open file, its working directory\n")));
  // The name is chosen by the program: escaped, on the one line.
  EXPECT_THAT(text, HasSubstr(absl::StrCat("\n  PID ", kMapper,
                                           " (x\\ny\\\"z): a mapping\n")));
  EXPECT_THAT(text, HasSubstr(absl::StrCat(
                        "\n  and ", found.holders.size() - kNamed, " more\n")));
  EXPECT_THAT(text, Not(HasSubstr(absl::StrCat("PID ", kShell))));
  EXPECT_THAT(text, Not(HasSubstr(absl::StrCat("PID ", kUnshare))));

  std::string all = DescribeMountHolders(found, found.holders.size());
  EXPECT_THAT(all, HasSubstr(absl::StrCat("\n  PID ", kShell,
                                          " (sh): its root directory\n")));
  EXPECT_THAT(all,
              HasSubstr(absl::StrCat("\n  PID ", kUnshare,
                                     " (unshare): its mount namespace\n")));
  EXPECT_THAT(all, Not(HasSubstr(" more")));
}

TEST(MountHoldersTest, ReadsThatFailedAreSaid) {
  constexpr size_t kUnread = 3;
  HolderSearch search;
  search.unread = kUnread;
  EXPECT_THAT(DescribeMountHolders(search, kMostHoldersNamed),
              HasSubstr(absl::StrCat("\nReads in /proc that failed: ", kUnread,
                                     "; a program may be missing.\n")));
}

TEST(MountHoldersTest, WhenNobodyIsFoundItSaysSoAndWhatItCannotSee) {
  std::string text = DescribeMountHolders(HolderSearch(), kMostHoldersNamed);
  EXPECT_THAT(text, StartsWith("No program that keeps it was found in /proc."));
  EXPECT_THAT(text, Not(HasSubstr("\n  PID")));
  EXPECT_THAT(text, HasSubstr("another PID namespace"));
  EXPECT_THAT(text, HasSubstr("bind mount or an open namespace file"));
  EXPECT_THAT(text, HasSubstr("in flight on a socket"));
  EXPECT_THAT(text, EndsWith("only one thread of a program has."));
  // A mapping is found, so it is not listed as unseen.
  EXPECT_THAT(text, Not(HasSubstr("mapping")));
}

}  // namespace
}  // namespace dcfs
