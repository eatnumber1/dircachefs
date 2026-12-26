// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// From which clock the kernel takes the times of files, and when relatime moves
// an access time: what dcfs's own stamps of listings follow
// (bedrock/file_clock.h, TouchAtime); no dcfs here.
//
// On ext4, xfs and btrfs each: the clock is the VFS's (fs/inode.c:current_time,
// inode_set_ctime_current), but which file systems have fine times is a flag of
// each (FS_MGTIME: these three and tmpfs, Linux v6.18 and v7.3-rc7; none at
// v6.12), and each has its own setattr and update_time around it.
#include <bits/time.h>
#include <fcntl.h>
#include <linux/mount.h>  // IWYU pragma: keep (OPEN_TREE_CLONE)
#include <sys/stat.h>     // IWYU pragma: keep (struct stat)
#include <sys/utsname.h>

#include <array>
#include <cstddef>
#include <ctime>
#include <string>
#include <utility>
#include <vector>

#include "absl/cleanup/cleanup.h"
#include "absl/functional/function_ref.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/time/time.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "bedrock/testonly/process.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/coarse_clock.h"
#include "test/qemu/guest/guest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::testing::ElementsAre;

struct Times {
  absl::Time atime;
  absl::Time mtime;
  absl::Time ctime;
};

// `path`'s times. Asking for them is what makes its next change's a fine one,
// if that comes in the same tick (fs/stat.c:fill_mg_cmtime).
absl::StatusOr<Times> TimesOf(const std::string &path) {
  ASSIGN_OR_RETURN(struct stat st, BackingFstatat(DirFd::kCwd, path));
  return Times{.atime = absl::TimeFromTimespec(st.st_atim),
               .mtime = absl::TimeFromTimespec(st.st_mtim),
               .ctime = absl::TimeFromTimespec(st.st_ctim)};
}

// Sets `path`'s access time to 1970, so that the next access moves it.
absl::Status AgeAtime(const std::string &path) {
  struct timespec times[2] = {{.tv_sec = 1, .tv_nsec = 0},
                              {.tv_sec = 0, .tv_nsec = UTIME_OMIT}};
  return BackingUtimensat(DirFd::kCwd, path, times, 0);
}

// Calls `prepare`, and then `act` from the beginning of a tick on, again until
// `act` has ended in the tick it began in: that tick's time. It ends: `act` is
// a few system calls, and ticks come milliseconds apart.
absl::StatusOr<absl::Time> InOneTick(absl::FunctionRef<absl::Status()> prepare,
                                     absl::FunctionRef<absl::Status()> act) {
  while (true) {
    RETURN_IF_ERROR(prepare());
    // Two: a fine time given before (the second test) may lie after the next
    // coarse time, which the tick rounds down, and would be the kernel's coarse
    // time then (ktime_get_coarse_real_ts64_mg), but not after the one that
    // follows.
    RETURN_IF_ERROR(NextTick().status());
    RETURN_IF_ERROR(NextTick().status());
    ASSIGN_OR_RETURN(absl::Time before, CoarseNow());
    RETURN_IF_ERROR(act());
    ASSIGN_OR_RETURN(absl::Time after, CoarseNow());
    if (before == after) return before;
  }
}

absl::StatusOr<absl::Time> FineNow() {
  ASSIGN_OR_RETURN(auto now, syscalls::clock_gettime(CLOCK_REALTIME));
  return absl::TimeFromTimespec(now);
}

class FileClockFactsTest : public ::testing::Test {
 protected:
  void SetUp() override {
    ASSERT_OK_AND_ASSIGN(dir_, MakeTempDirectory(TestTmp(), "listed_"));
    ASSERT_OK_AND_ASSIGN(
        opened_, BackingOpenat(DirFd::kCwd, dir_, O_RDONLY | O_DIRECTORY));
  }

  // Makes the next listing move the directory's access time.
  absl::Status Age() const { return AgeAtime(dir_); }
  // Reads the directory, or its end: an access either way (fs/readdir.c:
  // iterate_dir).
  absl::Status List() const {
    constexpr size_t kRoom = 1024;  // chosen: more than it has
    std::array<char, kRoom> records{};
    return BackingGetdents64(opened_, records.data(), records.size()).status();
  }

  // Changes `file`, asks for its times, changes it again (between the fine
  // times before_ and after_), and lists the directory.
  absl::Status ChangeTwiceAndList(const std::string &file) {
    RETURN_IF_ERROR(BackingFchmodat(DirFd::kCwd, file, 0600, 0));
    RETURN_IF_ERROR(TimesOf(file).status());
    ASSIGN_OR_RETURN(before_, FineNow());
    RETURN_IF_ERROR(BackingFchmodat(DirFd::kCwd, file, 0644, 0));
    ASSIGN_OR_RETURN(after_, FineNow());
    return List();
  }

  std::string dir_;
  FileDescriptor opened_;
  absl::Time before_;
  absl::Time after_;
};

// A write and a listing, each of a file nobody has asked about in that tick,
// have the coarse clock's time.
TEST_F(FileClockFactsTest, AChangeAndAListingHaveTheCoarseTime) {
  std::string file = absl::StrCat(TestTmp(), "/written");
  ASSERT_OK_AND_ASSIGN(FileDescriptor fd,
                       syscalls::open(file, O_WRONLY | O_CREAT, 0600));
  ASSERT_OK_AND_ASSIGN(
      absl::Time tick,
      InOneTick([] { return absl::OkStatus(); },
                [&] { return BackingWrite(fd, "x", 1).status(); }));
  ASSERT_OK_AND_ASSIGN(Times written, TimesOf(file));
  EXPECT_EQ(written.mtime, tick);
  EXPECT_EQ(written.ctime, tick);
  ASSERT_OK_AND_ASSIGN(
      tick, InOneTick([&] { return Age(); }, [&] { return List(); }));
  ASSERT_OK_AND_ASSIGN(Times listed, TimesOf(dir_));
  EXPECT_EQ(listed.atime, tick);
}

// Of two changes in one tick, with the first one's time asked for in between,
// the second has the fine clock's time since Linux 6.13 (multigrain
// timestamps), and a listing after it in that tick is not before it. This is
// what Context::fine_now is for: the day no kernel does this any more, it and
// its branch in TouchAtime go. (The fine clock is read on both sides of the
// change: a guest whose clock source is the tick has no finer time.)
TEST_F(FileClockFactsTest, AChangeAfterAnAskedOneInItsTickHasAFineTime) {
  std::string file = absl::StrCat(TestTmp(), "/changed");
  ASSERT_THAT(WriteFile(file, ""), IsOk());
  ASSERT_OK_AND_ASSIGN(absl::Time tick,
                       InOneTick([&] { return Age(); },
                                 [&] { return ChangeTwiceAndList(file); }));
  ASSERT_OK_AND_ASSIGN(Times changed, TimesOf(file));
  ASSERT_OK_AND_ASSIGN(Times listed, TimesOf(dir_));
  ASSERT_OK_AND_ASSIGN(struct utsname uts, syscalls::uname());
  SCOPED_TRACE(uts.release);
  if (InodeTimesFollowTheTick(uts.release)) {
    EXPECT_EQ(changed.ctime, tick);
  } else {
    EXPECT_GE(changed.ctime, before_);
    EXPECT_LE(changed.ctime, after_);
  }
  EXPECT_GE(listed.atime, changed.ctime);
}

// Of a directory listed and then changed within one tick both times are one,
// and under relatime the next listing moves the access time, once.
TEST_F(FileClockFactsTest, AnAccessTimeEqualToAChangesIsDue) {
  ASSERT_THAT(InOneTick([&] { return Age(); },
                        [&]() -> absl::Status {
                          RETURN_IF_ERROR(List());
                          return BackingFchmodat(DirFd::kCwd, dir_, 0755, 0);
                        }),
              IsOk());
  ASSERT_OK_AND_ASSIGN(Times tied, TimesOf(dir_));
  EXPECT_EQ(tied.atime, tied.ctime);
  ASSERT_THAT(NextTick(), IsOk());
  ASSERT_THAT(List(), IsOk());
  ASSERT_OK_AND_ASSIGN(Times next, TimesOf(dir_));
  EXPECT_GT(next.atime, next.ctime);
  ASSERT_THAT(NextTick(), IsOk());
  ASSERT_THAT(List(), IsOk());
  ASSERT_OK_AND_ASSIGN(Times after, TimesOf(dir_));
  EXPECT_EQ(after.atime, next.atime);
}

// On an idmapped mount no access time moves of a directory whose owner or group
// the mount does not map (fs/inode.c:atime_needs_update, HAS_UNMAPPED_ID), and
// no stat tells it from one whose owner is mapped to the id that a stat shows
// for none, which is a setting (kernel.overflowuid and kernel.overflowgid):
// each of the three looks the same by default. dcfs leaves such a one to the
// source for that (LetSourceStamp, dcfs/backing.cc).
TEST_F(FileClockFactsTest, AnUnmappedOwnersAccessTimeDoesNotMove) {
  constexpr uid_t kOverflowId = 65534;  // The default of both settings.
  constexpr uid_t kUnmapped = 5;        // chosen: not root
  constexpr uid_t kOtherUid = 4000;     // chosen
  constexpr gid_t kOtherGid = 4001;     // chosen
  auto set_overflow_ids = [](uid_t uid, gid_t gid) -> absl::Status {
    RETURN_IF_ERROR(
        WriteStringToFile("/proc/sys/kernel/overflowuid", absl::StrCat(uid)));
    return WriteStringToFile("/proc/sys/kernel/overflowgid", absl::StrCat(gid));
  };
  absl::Cleanup restore = [&] {
    EXPECT_THAT(set_overflow_ids(kOverflowId, kOverflowId), IsOk());
  };
  ASSERT_OK_AND_ASSIGN(FileDescriptor userns,
                       UserNamespaceMappingRootTo(kOverflowId));
  ASSERT_OK_AND_ASSIGN(FileDescriptor clone,
                       syscalls::open_tree(DirFd::kCwd, dir_, OPEN_TREE_CLONE));
  ASSERT_THAT(IdmapDetachedMount(clone, userns), IsOk());
  ASSERT_OK_AND_ASSIGN(opened_,
                       BackingOpenat(clone, ".", O_RDONLY | O_DIRECTORY));
  // The owner and group on the disk, what a stat shows, whether a listing moves
  // the access time.
  std::vector<std::string> seen;
  for (auto [uid, gid] :
       {std::pair<uid_t, gid_t>(0, 0), std::pair<uid_t, gid_t>(kUnmapped, 0),
        std::pair<uid_t, gid_t>(0, kUnmapped)}) {
    ASSERT_THAT(BackingFchownat(DirFd::kCwd, dir_, uid, gid, 0), IsOk());
    for (auto [shown_uid, shown_gid] :
         {std::pair<uid_t, gid_t>(kOverflowId, kOverflowId),
          std::pair<uid_t, gid_t>(kOtherUid, kOtherGid)}) {
      ASSERT_THAT(set_overflow_ids(shown_uid, shown_gid), IsOk());
      ASSERT_THAT(Age(), IsOk());
      ASSERT_OK_AND_ASSIGN(Times aged, TimesOf(dir_));
      ASSERT_THAT(List(), IsOk());
      ASSERT_OK_AND_ASSIGN(Times listed, TimesOf(dir_));
      ASSERT_OK_AND_ASSIGN(struct stat st, BackingFstat(opened_));
      seen.push_back(absl::StrCat(uid, ":", gid, " as ", st.st_uid, ":",
                                  st.st_gid,
                                  listed.atime > aged.atime ? " moves" : ""));
    }
  }
  EXPECT_THAT(
      seen, ElementsAre("0:0 as 65534:65534 moves", "0:0 as 65534:65534 moves",
                        "5:0 as 65534:65534", "5:0 as 4000:65534",
                        "0:5 as 65534:65534", "0:5 as 65534:4001"));
}

}  // namespace
}  // namespace dcfs
