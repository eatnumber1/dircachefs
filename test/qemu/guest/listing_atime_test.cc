// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The access time of a listing beside the times of the changes before it, as
// the kernel and as dcfs, which stamps the listings it serves from its cache
// itself (DirCacheFS::StampAtime), give them (row F3102). The kernel's rules
// alone: kernel_facts_clock_test.cc.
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
#include "dcfs/testonly/assert_ok_and_assign.h"
#include "dcfs/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/coarse_clock.h"
#include "test/qemu/guest/guest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;

struct Times {
  absl::Time atime;
  absl::Time ctime;
};
absl::StatusOr<Times> TimesOf(std::string_view path) {
  ASSIGN_OR_RETURN(struct stat st, BackingFstatat(DirFd::Cwd(), path));
  return Times{.atime = absl::TimeFromTimespec(st.st_atim),
               .ctime = absl::TimeFromTimespec(st.st_ctim)};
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
