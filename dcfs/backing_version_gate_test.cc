// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include <linux/magic.h>
#include <sys/statfs.h>
#include <sys/utsname.h>

#include <cerrno>
#include <cstdint>
#include <optional>
#include <utility>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/wrapper_calls.h"
#include "dcfs/backing.h"
#include "dcfs/backing_filesystem.h"
#include "dcfs/context.h"
#include "dcfs/protocol_events.h"
#include "dcfs/testonly/backing_fixture.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

// The f_type fstatfs(2) reports for every descriptor while set: a source of
// another filesystem than the test disk's ext4, which this guest cannot mount
// (f2fs has no module here).
std::optional<int64_t> g_fake_f_type;

// While set, uname(2) fails: InitRoot must pass the error on.
bool g_uname_fails = false;

using ::absl_testing::IsOk;
using ::testing::ElementsAre;

// A sync point fsyncs the source's root after its syncfs unless the source is
// a filesystem known to fail syncfs once stopped (an ext4 on Linux 6.13 or
// later, or an xfs from 5.17): there the fsync is what fails on 6.12, and the
// syncfs fails itself from 6.13 on, when the sync point makes only the syncfs
// and the read-only guard's fstatvfs.
TEST_F(BackingTest, ASyncPointFsyncsTheRootOnlyIfSyncfsMissesAStoppedExt4) {
  BackingCallNames calls;
  ctx_.events = &calls;
  // A journal proves itself; this is for an ext4 without one.
  ctx_.filesystem.sync_scheme = SyncScheme::kEachObject;
  ctx_.syncfs_fails_if_stopped = true;
  EXPECT_THAT(SyncBacking(ctx_, ctx_.request), IsOk());
  EXPECT_THAT(calls.names, ElementsAre("syncfs", "fstatvfs"));
  calls.names.clear();
  ctx_.syncfs_fails_if_stopped = false;
  EXPECT_THAT(SyncBacking(ctx_, ctx_.request), IsOk());
  EXPECT_THAT(calls.names, ElementsAre("syncfs", "fstatvfs", "fsync"));
  ctx_.events = &NoProtocolEvents();
}

// InitRoot reads the running kernel's release and the source's type, once for
// the run's sync points, whatever the Context said before.
TEST_F(BackingTest, InitRootReadsWhetherSyncfsFailsOnTheStoppedSource) {
  ASSERT_OK_AND_ASSIGN(struct utsname uts, syscalls::uname());
  ASSERT_OK_AND_ASSIGN(struct statfs source_fs, BackingFstatfs(SourceFd()));
  bool reports =
      BackingFilesystemFor(static_cast<int64_t>(source_fs.f_type), uts.release)
          .syncfs_fails_when_stopped;
  ctx_.syncfs_fails_if_stopped = !reports;
  ASSERT_OK_AND_ASSIGN(FileDescriptor again, syscalls::dup(SourceFd()));
  ASSERT_THAT(InitRoot(ctx_, ctx_.request, std::move(again)), IsOk());
  EXPECT_EQ(ctx_.syncfs_fails_if_stopped, reports) << uts.release;
  // This disk's ext4 has a journal, which the source itself says.
  EXPECT_EQ(ctx_.filesystem.sync_scheme, SyncScheme::kOneCommitProvedLater);
}

// A source that is f2fs, or any filesystem not known to fail syncfs once
// stopped, keeps the sync point's fsync on every kernel, the release saying
// what it will: InitRoot must read the source's f_type, not only the release
// (a stopped f2fs answers syncfs with 0 and fails fsync). The fake is set
// before SetUp, which runs InitRoot.
class F2fsSourceTest : public BackingTest {
 protected:
  void SetUp() override {
    g_fake_f_type = F2FS_SUPER_MAGIC;
    ASSERT_NO_FATAL_FAILURE(BackingTest::SetUp());
  }
  void TearDown() override {
    BackingTest::TearDown();
    g_fake_f_type.reset();
  }
};

TEST_F(F2fsSourceTest, InitRootKeepsTheFsyncOnAnyKernel) {
  // The wrap took effect: the source reports f2fs, not the disk's ext4.
  ASSERT_OK_AND_ASSIGN(struct statfs source_fs, BackingFstatfs(SourceFd()));
  ASSERT_EQ(static_cast<int64_t>(source_fs.f_type), F2FS_SUPER_MAGIC);
  EXPECT_FALSE(ctx_.syncfs_fails_if_stopped);
  BackingCallNames calls;
  ctx_.events = &calls;
  EXPECT_THAT(SyncBacking(ctx_, ctx_.request), IsOk());
  EXPECT_THAT(calls.names, ElementsAre("syncfs", "fstatvfs", "fsync"));
  ctx_.events = &NoProtocolEvents();
}

// A source that is xfs skips the sync point's fsync on every kernel the floor
// allows: a stopped xfs fails syncfs itself from 5.17, and an fsync of its
// idle root would answer ok anyway (xfs_dir_fsync, F752). The fake is set
// before SetUp, which runs InitRoot.
class XfsSourceTest : public BackingTest {
 protected:
  void SetUp() override {
    g_fake_f_type = XFS_SUPER_MAGIC;
    ASSERT_NO_FATAL_FAILURE(BackingTest::SetUp());
  }
  void TearDown() override {
    BackingTest::TearDown();
    g_fake_f_type.reset();
  }
};

TEST_F(XfsSourceTest, InitRootSkipsTheFsync) {
  ASSERT_OK_AND_ASSIGN(struct statfs source_fs, BackingFstatfs(SourceFd()));
  ASSERT_EQ(static_cast<int64_t>(source_fs.f_type), XFS_SUPER_MAGIC);
  EXPECT_TRUE(ctx_.syncfs_fails_if_stopped);
  BackingCallNames calls;
  ctx_.events = &calls;
  EXPECT_THAT(SyncBacking(ctx_, ctx_.request), IsOk());
  EXPECT_THAT(calls.names, ElementsAre("syncfs", "fstatvfs"));
  ctx_.events = &NoProtocolEvents();
}

// InitRoot cannot say whether the sync point may skip its fsync without the
// kernel's release, so it fails with uname(2) rather than guess.
TEST_F(BackingTest, InitRootFailsWhenTheKernelReleaseIsUnknown) {
  ASSERT_OK_AND_ASSIGN(FileDescriptor again, syscalls::dup(SourceFd()));
  g_uname_fails = true;
  absl::Status status = InitRoot(ctx_, ctx_.request, std::move(again));
  g_uname_fails = false;
  EXPECT_FALSE(status.ok());
}

}  // namespace

extern "C" {
int __real_uname(struct utsname *names);
// The prototype of each function the linker's --wrap calls instead.
decltype(__real_uname) __wrap_uname;
int __wrap_uname(struct utsname *names) {
  if (g_uname_fails) {
    [[gnu::section("dcfs_wrappers"), gnu::used]] static constinit WrapperCalls
        calls asm(
            "__dcfs_wrapper_calls_"
            "uname"){WrapperScope::kScenario, ""};
    calls.Fired();
    errno = ENOSYS;
    return -1;
  }
  return __real_uname(names);
}

int __real_fstatfs64(int fd, struct statfs *buf);
decltype(__real_fstatfs64) __wrap_fstatfs64;
int __wrap_fstatfs64(int fd, struct statfs *buf) {
  int rc = __real_fstatfs64(fd, buf);
  if (rc == 0 && g_fake_f_type.has_value()) {
    [[gnu::section("dcfs_wrappers"), gnu::used]] static constinit WrapperCalls
        calls asm(
            "__dcfs_wrapper_calls_"
            "fstatfs64"){WrapperScope::kScenario, ""};
    calls.Fired();
    buf->f_type = *g_fake_f_type;
  }
  return rc;
}
}
}  // namespace dcfs
