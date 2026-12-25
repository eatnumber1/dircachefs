// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The access time of a listing beside the times of changes (row F3102). The
// kernel takes files' times from its coarse clock, which moves with the tick
// (fs/inode.c:current_time, Linux v6.12, v6.18, v7.3), but from 6.13 not before
// the last fine time it gave a file, which it gives to a change in the tick of
// another whose time somebody has asked for; and relatime counts a change as
// due that is not before the access time, equal included
// (relatime_need_update). dcfs stamps the listings it serves from its cache
// itself (DirCacheFS::StampAtime).
#include <bits/time.h>
#include <sys/stat.h>  // IWYU pragma: keep (struct stat)

#include <memory>
#include <string>
#include <string_view>

#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/time/time.h"
#include "dcfs/backing_syscalls.h"
#include "dcfs/fd.h"
#include "dcfs/syscalls.h"
#include "dcfs/testonly/assert_ok_and_assign.h"
#include "dcfs/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/guest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;

absl::StatusOr<absl::Time> CoarseNow() {
  ASSIGN_OR_RETURN(auto now, syscalls::clock_gettime(CLOCK_REALTIME_COARSE));
  return absl::TimeFromTimespec(now);
}

// The coarse clock's next tick, once it has come.
absl::StatusOr<absl::Time> NextTick() {
  ASSIGN_OR_RETURN(absl::Time before, CoarseNow());
  absl::Time now = before;
  while (now == before) {
    ASSIGN_OR_RETURN(now, CoarseNow());
  }
  return now;
}

struct Times {
  absl::Time atime;
  absl::Time ctime;
};
absl::StatusOr<Times> TimesOf(std::string_view path) {
  ASSIGN_OR_RETURN(struct stat st, BackingFstatat(DirFd::Cwd(), path));
  return Times{.atime = absl::TimeFromTimespec(st.st_atim),
               .ctime = absl::TimeFromTimespec(st.st_ctim)};
}

// Makes the directory `dir`, lists it and changes it: whether within one tick.
absl::StatusOr<bool> ListedAndChangedInOneTick(const std::string &dir) {
  RETURN_IF_ERROR(Mkdir(dir));
  RETURN_IF_ERROR(NextTick().status());
  RETURN_IF_ERROR(ListDirectory(dir).status());
  RETURN_IF_ERROR(Mkdir(absl::StrCat(dir, "/changed")));
  ASSIGN_OR_RETURN(Times times, TimesOf(dir));
  return times.atime == times.ctime;
}

// The fact: of a directory listed and then changed within one tick both times
// are one, and the next listing moves the access time, once.
TEST(ListingAtimeTest, NativelyTheNextListingMovesTheTimeOfOneInTheSameTick) {
  // It ends: only a tick within a directory's few calls gives it two times, and
  // they begin with a tick. The calls take microseconds and ticks come
  // milliseconds apart, so it takes a pause of the guest just there, each time.
  std::string dir = absl::StrCat(TestTmp(), "/tie");
  ASSERT_OK_AND_ASSIGN(bool tied, ListedAndChangedInOneTick(dir));
  while (!tied) {
    absl::StrAppend(&dir, "_");
    ASSERT_OK_AND_ASSIGN(tied, ListedAndChangedInOneTick(dir));
  }
  ASSERT_THAT(NextTick(), IsOk());
  ASSERT_THAT(ListDirectory(dir), IsOk());
  ASSERT_OK_AND_ASSIGN(Times next, TimesOf(dir));
  EXPECT_GT(next.atime, next.ctime);
  ASSERT_THAT(NextTick(), IsOk());
  ASSERT_THAT(ListDirectory(dir), IsOk());
  ASSERT_OK_AND_ASSIGN(Times after, TimesOf(dir));
  EXPECT_EQ(after.atime, next.atime);
}

// After two changes of `dir` and a listing, as fast as they go, from the
// beginning of a tick on: its times. Then a stat asks for the change time.
absl::StatusOr<Times> AfterTwoChangesAndAListing(const std::string &dir) {
  RETURN_IF_ERROR(NextTick().status());
  for (mode_t mode : {0700U, 0755U}) {
    RETURN_IF_ERROR(BackingFchmodat(DirFd::Cwd(), dir, mode, 0));
    RETURN_IF_ERROR(TimesOf(dir).status());
  }
  RETURN_IF_ERROR(ListDirectory(dir).status());
  return TimesOf(dir);
}

// Whenever the ticks fall, a listing is not before a change that came before
// it, natively and through dcfs: also not one with a fine time in its own tick.
TEST(ListingAtimeTest, AListingIsNotBeforeTheChangesBeforeIt) {
  std::string source = absl::StrCat(TestTmp(), "/src");
  std::string mnt = absl::StrCat(TestTmp(), "/mnt");
  ASSERT_THAT(Mkdir(source), IsOk());
  ASSERT_THAT(Mkdir(mnt), IsOk());
  ASSERT_OK_AND_ASSIGN(
      std::unique_ptr<DcfsMount> mount,
      DcfsMount::Start({.source = source,
                        .mountpoint = mnt,
                        .cache_db = absl::StrCat(TestTmp(), "/cache.db")}));
  constexpr int kRounds = 200;  // chosen: some of them within one tick
  for (const std::string &where : {TestTmp(), mnt}) {
    std::string dir = absl::StrCat(where, "/d");
    SCOPED_TRACE(dir);
    ASSERT_THAT(Mkdir(dir), IsOk());
    int before = 0;
    for (int i = 0; i < kRounds; ++i) {
      ASSERT_OK_AND_ASSIGN(Times times, AfterTwoChangesAndAListing(dir));
      if (times.atime < times.ctime) ++before;
    }
    EXPECT_EQ(before, 0) << "of " << kRounds << " listings";
  }
  ASSERT_THAT(mount->Unmount(), IsOk());
}

}  // namespace
}  // namespace dcfs
