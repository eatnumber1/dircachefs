// SPDX-License-Identifier: MIT
#include <sys/utsname.h>

#include <utility>

#include "absl/status/status_matchers.h"
#include "dcfs/backing.h"
#include "dcfs/context.h"
#include "dcfs/fd.h"
#include "dcfs/kernel_release.h"
#include "dcfs/protocol_events.h"
#include "dcfs/syscalls.h"
#include "dcfs/testonly/assert_ok_and_assign.h"
#include "dcfs/testonly/backing_fixture.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs::backing {
namespace {

using ::absl_testing::IsOk;
using ::testing::ElementsAre;
using testonly::BackingCallNames;
using testonly::BackingTest;

// A sync point fsyncs the source's root after its syncfs only on a kernel
// whose syncfs answers a stopped ext4 with success (before Linux 6.13): there
// the fsync is what fails. From 6.13 on, the syncfs fails itself, and the
// sync point makes only the syncfs and the read-only guard's fstatvfs.
TEST_F(BackingTest, ASyncPointFsyncsTheRootOnlyIfSyncfsMissesAStoppedExt4) {
  BackingCallNames calls;
  ctx_.events = &calls;
  ctx_.syncfs_reports_stopped_ext4 = true;
  EXPECT_THAT(SyncBacking(ctx_), IsOk());
  EXPECT_THAT(calls.names, ElementsAre("syncfs", "fstatvfs"));
  calls.names.clear();
  ctx_.syncfs_reports_stopped_ext4 = false;
  EXPECT_THAT(SyncBacking(ctx_), IsOk());
  EXPECT_THAT(calls.names, ElementsAre("syncfs", "fstatvfs", "fsync"));
  ctx_.events = &NoProtocolEvents();
}

// InitRoot reads the running kernel's release, once for the run's sync
// points, whatever the Context said before.
TEST_F(BackingTest, InitRootReadsWhetherSyncfsReportsAStoppedExt4) {
  ASSERT_OK_AND_ASSIGN(struct utsname uts, syscalls::uname());
  bool reports = SyncfsReportsStoppedExt4(uts.release);
  ctx_.syncfs_reports_stopped_ext4 = !reports;
  ASSERT_OK_AND_ASSIGN(FileDescriptor again, syscalls::dup(SourceFd()));
  ASSERT_THAT(InitRoot(ctx_, std::move(again)), IsOk());
  EXPECT_EQ(ctx_.syncfs_reports_stopped_ext4, reports) << uts.release;
}

}  // namespace
}  // namespace dcfs::backing
