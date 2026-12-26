// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What a program gets from dcfs when the kernel refuses it the clock of files
// (row F3111): a seccomp filter makes the system call fail while dcfs serves,
// as a supervisor or a tracer may. UML, whose vDSO makes the system call for
// each read of a clock.
#include <bits/time.h>
#include <fcntl.h>
#include <linux/seccomp.h>
#include <sys/syscall.h>

#include <cerrno>
#include <future>
#include <memory>
#include <string>

#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/file_clock.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "bedrock/testonly/syscalls_extra.h"
#include "dcfs/dcfs_ioctl.h"
#include "dcfs/dcfs_ioctl_request.h"  // IWYU pragma: keep
#include "dcfs/testonly/in_process_mount.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/guest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::testing::ElementsAre;

// A change is made and answered as made, and a cached listing served. What dcfs
// cannot do without the time (a sync point, a start) fails with the clock's
// error, before anything is done. (One test: nothing takes a filter back.)
TEST(ClockFailsTest, WhatNeedsNoTimeIsServedAndWhatDoesFails) {
  std::string source = absl::StrCat(TestTmp(), "/src");
  std::string mnt = absl::StrCat(TestTmp(), "/mnt");
  ASSERT_THAT(Mkdir(source), IsOk());
  ASSERT_THAT(Mkdir(mnt), IsOk());
  ASSERT_OK_AND_ASSIGN(
      std::unique_ptr<InProcessMount> mount,
      InProcessMount::Start(source, mnt, absl::StrCat(TestTmp(), "/cache.db")));
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor root,
      BackingOpenat(DirFd::kCwd, mnt, O_RDONLY | O_DIRECTORY | O_CLOEXEC));
  ASSERT_THAT(BackingIoctl<kDcfsIocSync>(root), IsOk());

  // chosen: an errno that nothing else here gives.
  ASSERT_THAT(RefuseSyscall(SYS_clock_gettime, CLOCK_REALTIME_COARSE,
                            EOWNERDEAD, SECCOMP_FILTER_FLAG_TSYNC),
              IsOk());
  ASSERT_EQ(
      StatusToErrno(syscalls::clock_gettime(CLOCK_REALTIME_COARSE).status()),
      EOWNERDEAD);

  EXPECT_THAT(Mkdir(absl::StrCat(mnt, "/d")), IsOk());
  EXPECT_THAT(ListDirectory(source), IsOkAndHolds(ElementsAre("d")));
  EXPECT_THAT(ListDirectory(mnt), IsOkAndHolds(ElementsAre("d")));
  EXPECT_EQ(StatusToErrno(BackingIoctl<kDcfsIocSync>(root).status()),
            EOWNERDEAD);
  root = FileDescriptor();
  EXPECT_THAT(mount->Stop(), IsOk());

  EXPECT_EQ(StatusToErrno(InProcessMount::Start(
                              source, mnt, absl::StrCat(TestTmp(), "/new.db"))
                              .status()),
            EOWNERDEAD);
}

// The fine clock, which only a listing after a change in its tick asks: refused
// to one thread, as Abseil's log and the C++ library abort without this clock.
TEST(ClockFailsTest, TheFineClocksFailureIsItsErrno) {
  auto read_refused = []() -> absl::StatusOr<int> {
    RETURN_IF_ERROR(RefuseSyscall(SYS_clock_gettime, CLOCK_REALTIME, EOWNERDEAD,
                                  /*flags=*/0));
    return StatusToErrno(FineClockNow().ToStatusOr().status());
  };
  EXPECT_THAT(std::async(std::launch::async, read_refused).get(),
              IsOkAndHolds(EOWNERDEAD));
}

}  // namespace
}  // namespace dcfs
