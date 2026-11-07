// SPDX-License-Identifier: MIT
#include <sys/utsname.h>
#include <sys/vfs.h>

#include <cstdint>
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

// A sync point fsyncs the source's root after its syncfs unless the source is
// a filesystem known to fail syncfs once stopped (an ext4 on Linux 6.13 or
// later): there the fsync is what fails on 6.12, and the syncfs fails itself
// from 6.13 on, when the sync point makes only the syncfs and the read-only
// guard's fstatvfs.
TEST_F(BackingTest, ASyncPointFsyncsTheRootOnlyIfSyncfsMissesAStoppedExt4) {
  BackingCallNames calls;
  ctx_.events = &calls;
  ctx_.syncfs_fails_if_stopped = true;
  EXPECT_THAT(SyncBacking(ctx_), IsOk());
  EXPECT_THAT(calls.names, ElementsAre("syncfs", "fstatvfs"));
  calls.names.clear();
  ctx_.syncfs_fails_if_stopped = false;
  EXPECT_THAT(SyncBacking(ctx_), IsOk());
  EXPECT_THAT(calls.names, ElementsAre("syncfs", "fstatvfs", "fsync"));
  ctx_.events = &NoProtocolEvents();
}

// InitRoot reads the running kernel's release and the source's type, once for
// the run's sync points, whatever the Context said before.
TEST_F(BackingTest, InitRootReadsWhetherSyncfsFailsOnTheStoppedSource) {
  ASSERT_OK_AND_ASSIGN(struct utsname uts, syscalls::uname());
  ASSERT_OK_AND_ASSIGN(struct statfs source_fs, syscalls::fstatfs(SourceFd()));
  bool reports = SyncfsFailsOnStoppedSource(
      uts.release, static_cast<int64_t>(source_fs.f_type));
  ctx_.syncfs_fails_if_stopped = !reports;
  ASSERT_OK_AND_ASSIGN(FileDescriptor again, syscalls::dup(SourceFd()));
  ASSERT_THAT(InitRoot(ctx_, std::move(again)), IsOk());
  EXPECT_EQ(ctx_.syncfs_fails_if_stopped, reports) << uts.release;
}

}  // namespace
}  // namespace dcfs::backing
