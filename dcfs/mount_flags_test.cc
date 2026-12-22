// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/mount_flags.h"

#include <sys/mount.h>  // IWYU pragma: keep (MS_* macros)
#include <sys/statvfs.h>

#include <cstdint>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/strings/str_cat.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::AllOf;
using ::testing::HasSubstr;

// A mount whose f_flag has the three flags `flags` names, and some other
// flags of statvfs that are no business of the mirror.
struct statvfs StatvfsOf(const MountFlags &flags, bool others) {
  struct statvfs vfs = {};
  if (flags.nosuid) vfs.f_flag |= ST_NOSUID;
  if (flags.nodev) vfs.f_flag |= ST_NODEV;
  if (flags.noexec) vfs.f_flag |= ST_NOEXEC;
  if (others) vfs.f_flag |= ST_RDONLY | ST_NOATIME | ST_RELATIME;
  return vfs;
}

MATCHER_P(SameFlags, expected, "") {
  return arg.nosuid == expected.nosuid && arg.nodev == expected.nodev &&
         arg.noexec == expected.noexec;
}

// Whether `actual` has the three flags `expected` names.
void ExpectFlags(const MountFlags &actual, const MountFlags &expected) {
  EXPECT_EQ(actual.nosuid, expected.nosuid);
  EXPECT_EQ(actual.nodev, expected.nodev);
  EXPECT_EQ(actual.noexec, expected.noexec);
}

// The dcfs mount has the backing mount's three flags, set or not, for all
// eight combinations, and no other flag of f_flag changes them.
TEST(MountFlagsTest, TheFlagsAreTheBackingMounts) {
  for (bool nosuid : {false, true}) {
    for (bool nodev : {false, true}) {
      for (bool noexec : {false, true}) {
        MountFlags flags = {.nosuid = nosuid, .nodev = nodev, .noexec = noexec};
        ExpectFlags(MountFlagsOf(StatvfsOf(flags, false)), flags);
        ExpectFlags(MountFlagsOf(StatvfsOf(flags, true)), flags);
      }
    }
  }
}

// Each flag, and read-only, is its own bit of the mount call's word, and
// nothing else is set: no flag is forced on (libfuse's start at nosuid,nodev
// is gone with it).
// libfuse's mount starts at nosuid,nodev: each flag is named so that it ends
// as the backing's.
TEST(MountFlagsTest, EveryFlagIsNamedToLibfuse) {
  for (bool nosuid : {false, true}) {
    for (bool nodev : {false, true}) {
      for (bool noexec : {false, true}) {
        EXPECT_THAT(LibfuseMountFlags(
                        {.nosuid = nosuid, .nodev = nodev, .noexec = noexec}),
                    testing::ElementsAre(nosuid ? "nosuid" : "suid",
                                         nodev ? "nodev" : "dev",
                                         noexec ? "noexec" : "exec"))
            << nosuid << nodev << noexec;
      }
    }
  }
}

// The eight combinations of the three flags.
std::vector<MountFlags> EveryCombination() {
  std::vector<MountFlags> all;
  for (bool nosuid : {false, true}) {
    for (bool nodev : {false, true}) {
      for (bool noexec : {false, true}) {
        all.push_back({.nosuid = nosuid, .nodev = nodev, .noexec = noexec});
      }
    }
  }
  return all;
}

// The word of `flags` and `read_only`, bit by bit.
uint64_t ExpectedWord(const MountFlags &flags, bool read_only) {
  uint64_t word = 0;
  if (read_only) word |= MS_RDONLY;
  if (flags.nosuid) word |= MS_NOSUID;
  if (flags.nodev) word |= MS_NODEV;
  if (flags.noexec) word |= MS_NOEXEC;
  return word;
}

TEST(MountFlagsTest, EachFlagIsItsBitOfTheMountCall) {
  for (bool read_only : {false, true}) {
    for (const MountFlags &flags : EveryCombination()) {
      EXPECT_EQ(MountFlagWord(flags, read_only), ExpectedWord(flags, read_only))
          << read_only << flags.nosuid << flags.nodev << flags.noexec;
    }
  }
}

// One flag of the table: how to reach it in a MountFlags and in a request,
// and the looser option's name.
struct FlagColumn {
  bool MountFlags::*flag;
  FlagRequest MountFlagRequest::*request;
  std::string_view looser;
};

constexpr FlagColumn kColumns[] = {
    {.flag = &MountFlags::nosuid,
     .request = &MountFlagRequest::nosuid,
     .looser = "suid"},
    {.flag = &MountFlags::nodev,
     .request = &MountFlagRequest::nodev,
     .looser = "dev"},
    {.flag = &MountFlags::noexec,
     .request = &MountFlagRequest::noexec,
     .looser = "exec"},
};

// Per flag, the backing's flag against the request (russ, 2026-12-21: "the
// mount helper may apply mount's generic flags to make our mount stricter,
// yes."): nothing asked gives the backing's; the stricter one sets it
// whatever the backing has; the looser one cannot loosen, and where the
// backing has the flag it is refused by the option's name. Each flag on its
// own: the others stay as the backing has them.
TEST(ApplyRequestTest, EachFlagAgainstTheBackings) {
  for (const FlagColumn &column : kColumns) {
    for (bool backing_has : {false, true}) {
      MountFlags backing;
      backing.*column.flag = backing_has;
      MountFlagRequest unasked;
      EXPECT_THAT(ApplyRequest(backing, unasked),
                  IsOkAndHolds(SameFlags(backing)))
          << column.looser << backing_has;

      MountFlagRequest stricter;
      stricter.*column.request = FlagRequest::kStricter;
      MountFlags set = backing;
      set.*column.flag = true;
      EXPECT_THAT(ApplyRequest(backing, stricter), IsOkAndHolds(SameFlags(set)))
          << column.looser << backing_has;

      MountFlagRequest looser;
      looser.*column.request = FlagRequest::kLooser;
      if (backing_has) {
        EXPECT_THAT(
            ApplyRequest(backing, looser),
            StatusIs(
                absl::StatusCode::kInvalidArgument,
                AllOf(HasSubstr(absl::StrCat(column.looser, " is refused")),
                      HasSubstr("no looser than the backing"))))
            << column.looser;
      } else {
        EXPECT_THAT(ApplyRequest(backing, looser),
                    IsOkAndHolds(SameFlags(backing)))
            << column.looser;
      }
    }
  }
}

// The three flags together: each is the backing's or the request's.
TEST(ApplyRequestTest, TheFlagsAreIndependent) {
  MountFlags backing = {.nosuid = true, .nodev = false, .noexec = false};
  MountFlagRequest request = {.nosuid = FlagRequest::kUnasked,
                              .nodev = FlagRequest::kStricter,
                              .noexec = FlagRequest::kLooser};
  EXPECT_THAT(ApplyRequest(backing, request),
              IsOkAndHolds(SameFlags(
                  MountFlags{.nosuid = true, .nodev = true, .noexec = false})));
}

}  // namespace
}  // namespace dcfs
