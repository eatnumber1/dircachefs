// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// FS_IOC_SHUTDOWN sent through a dcfs mount (row F1442; the design is
// docs/plan/notes/fs-ioc-shutdown-2026-12-19.md) stops the backing
// filesystem as the same ioctl on the backing mount does, with the caller's
// flag (russ, 2026-12-11: "For filesystem shutdown on a dcfs mount, yes I want
// it. Behave like the backing."). Then, as fault_shutdown_test pins for a stop
// made on the backing mount itself (docs/design.md, "A crashed backing
// filesystem"): dcfs keeps serving what it has cached, a create through it
// fails, its clean shutdown makes no request to the stopped filesystem and
// leaves the dirty set, and once the administrator has remounted the backing
// filesystem (another instance), the next start recovers it and serves
// exactly what the backing filesystem kept. "default" freezes first, so it
// keeps the create that no sync point made durable.
//
// vdc is the variant's filesystem (test/qemu/BUILD.bazel,
// shutdown_through_dcfs_test_*), mounted and unmounted by each case: the
// mount after a stop recovers it. btrfs has the ioctl only from Linux v7.1
// (kernel_facts_shutdown_test.cc); before it the ioctl answers ENOTTY through
// dcfs too, and stops nothing.

#include <fcntl.h>
#include <linux/capability.h>
#include <linux/magic.h>
#include <sys/statfs.h>
#include <sys/utsname.h>

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/ioctl_requests.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "dcfs/testonly/capabilities.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/dcfs_mount.h"
#include "test/qemu/guest/guest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;

// "ok", or the errno's name.
std::string Result(const absl::Status &status) {
  if (status.ok()) return "ok";
  return ErrnoToErrorName(StatusToErrno(status));
}

// Whether a kernel of release `release` (uname's) is Linux 7.1 or later,
// where btrfs has the ioctl for every build (41e706c07ef9, v7.1-rc2).
bool BtrfsHasShutdown(std::string_view release) {
  constexpr int kMajor = 7;
  constexpr int kMinor = 1;
  std::vector<std::string_view> parts =
      absl::StrSplit(release, absl::ByAnyChar(".-"));
  int major = 0;
  int minor = 0;
  return parts.size() >= 2 && absl::SimpleAtoi(parts[0], &major) &&
         absl::SimpleAtoi(parts[1], &minor) &&
         (major > kMajor || (major == kMajor && minor >= kMinor));
}

// Takes `cap` out of this thread's effective and permitted sets.
absl::Status DropMyCapability(int cap) {
  ASSIGN_OR_RETURN(syscalls::CapabilitySets sets, syscalls::capget());
  sets.effective = Without(sets.effective, cap);
  sets.permitted = Without(sets.permitted, cap);
  return syscalls::capset(sets);
}

// The ioctl on `fd` with `flag`.
std::string Stop(const FileDescriptor &fd, uint32_t flag) {
  return Result(BackingIoctl<kFsIocShutdown>(fd, &flag).status());
}

// vdc mounted at a directory of its own, the dcfs mount over a directory of
// it, and their paths.
class ShutdownThroughDcfsTest : public ::testing::Test {
 protected:
  void SetUp() override {
    ASSERT_OK_AND_ASSIGN(struct utsname uts, syscalls::uname());
    release_ = uts.release;
    // Fresh for each test: the tests share TestTmp().
    ASSERT_OK_AND_ASSIGN(backing_, syscalls::mkdtemp(absl::StrCat(
                                       TestTmp(), "/backing_XXXXXX")));
    ASSERT_OK_AND_ASSIGN(
        mnt_, syscalls::mkdtemp(absl::StrCat(TestTmp(), "/mnt_XXXXXX")));
    ASSERT_OK_AND_ASSIGN(
        cache_, syscalls::mkdtemp(absl::StrCat(TestTmp(), "/cache_XXXXXX")));
    ASSERT_NO_FATAL_FAILURE(MountBacking());
    ASSERT_OK_AND_ASSIGN(struct statfs fs, syscalls::statfs(backing_));
    fs_type_ = static_cast<uint32_t>(fs.f_type);
    has_shutdown_ = fs_type_ != BTRFS_SUPER_MAGIC || BtrfsHasShutdown(release_);
  }

  void TearDown() override {
    mount_.reset();
    if (backing_mounted_) EXPECT_THAT(BackingUmount2(backing_, 0), IsOk());
  }

  // Mounts vdc at backing_, as whichever of the three it is; ext4 with
  // commit=60, so that a change no sync point made durable stays so for
  // the case (fault_shutdown_test's reason).
  void MountBacking() {
    for (std::string type : {"ext4", "xfs", "btrfs"}) {
      std::string data = type == "ext4" ? "commit=60" : "";
      if (BackingMount("/dev/vdc", backing_, type.c_str(), 0,
                       data.empty() ? nullptr : data.c_str())
              .ok()) {
        backing_mounted_ = true;
        return;
      }
    }
    FAIL() << "/dev/vdc is none of ext4, xfs and btrfs";
  }

  // The administrator's remount of the stopped backing filesystem.
  void RemountBacking() {
    ASSERT_THAT(BackingUmount2(backing_, 0), IsOk());
    backing_mounted_ = false;
    ASSERT_NO_FATAL_FAILURE(MountBacking());
  }

  // Starts dcfs over backing_/`dir` with the cache database `db`.
  void StartDcfs(std::string_view dir, std::string_view db) {
    ASSERT_OK_AND_ASSIGN(
        mount_, StartDcfsMount({.source = absl::StrCat(backing_, "/", dir),
                                .mountpoint = mnt_,
                                .cache_db = absl::StrCat(cache_, "/", db)}));
  }

  std::string Served(std::string_view name) const {
    return absl::StrCat(mnt_, "/", name);
  }

  std::string release_;
  std::string backing_;
  std::string mnt_;
  std::string cache_;
  uint32_t fs_type_ = 0;
  bool has_shutdown_ = false;
  bool backing_mounted_ = false;
  std::unique_ptr<DaemonMount> mount_;
};

// One case per flag, each over a directory of its own.
TEST_F(ShutdownThroughDcfsTest, AStopThroughDcfsActsAsOnTheBacking) {
  struct Case {
    std::string name;
    uint32_t flag;
  };
  for (const Case &c :
       {Case{.name = "default", .flag = kShutdownDefault},
        Case{.name = "logflush", .flag = kShutdownLogflush},
        Case{.name = "nologflush", .flag = kShutdownNologflush}}) {
    SCOPED_TRACE(c.name);
    std::string source = absl::StrCat(backing_, "/", c.name);
    ASSERT_THAT(Mkdir(source), IsOk());
    // A file of the backing filesystem's own, not written in the run: the
    // kernel caches its attributes once dcfs has answered for it.
    ASSERT_THAT(WriteFile(absl::StrCat(source, "/before"), "old"), IsOk());
    ASSERT_NO_FATAL_FAILURE(StartDcfs(c.name, absl::StrCat(c.name, ".db")));
    // A create through dcfs that no sync point made durable: its rows are
    // dirty.
    ASSERT_THAT(WriteFile(Served("unsynced"), "data"), IsOk());
    ASSERT_THAT(Mkdir(Served("dir")), IsOk());
    ASSERT_EQ(Result(syscalls::stat(Served("before")).status()), "ok");
    ASSERT_OK_AND_ASSIGN(
        FileDescriptor root,
        BackingOpenat(DirFd::kCwd, mnt_, O_RDONLY | O_DIRECTORY));
    if (!has_shutdown_) {
      EXPECT_EQ(Stop(root, c.flag), "ENOTTY") << release_;
      EXPECT_THAT(WriteFile(absl::StrCat(source, "/native")), IsOk())
          << "the backing filesystem stopped";
      root = FileDescriptor();
      ASSERT_THAT(mount_->Unmount(), IsOk());
      mount_.reset();
      continue;
    }
    ASSERT_EQ(Stop(root, c.flag), "ok") << release_;
    // The backing filesystem stopped: it refuses a create made on it.
    EXPECT_NE(Result(WriteFile(absl::StrCat(source, "/native"))), "ok");
    // A create through dcfs reaches it, and fails.
    EXPECT_NE(Result(WriteFile(Served("after"))), "ok");
    // What the kernel caches it still answers (russ, 2026-12-19: "As
    // today"): the attributes of `before`, which the run did not write, on
    // every filesystem.
    EXPECT_EQ(Result(syscalls::stat(Served("before")).status()), "ok");
    // A file written in the run has no cached attributes in the kernel (a
    // zero timeout until its FORGET), so its stat reaches dcfs and the
    // backing filesystem, and the answer is the stopped filesystem's: xfs
    // fails it, ext4 and btrfs answer
    // (kernel_facts_shutdown_test.cc:AStatAfterAStopFailsOnlyOnXfs).
    EXPECT_EQ(Result(syscalls::stat(Served("unsynced")).status()),
              fs_type_ == XFS_SUPER_MAGIC ? "EIO" : "ok");
    root = FileDescriptor();
    // The shutdown makes no request to the stopped filesystem and is clean
    // (russ, 2026-12-22: "avoiding spinups during shutdown"); the dirty set
    // stays.
    ASSERT_THAT(mount_->Unmount(), IsOk());
    ASSERT_OK_AND_ASSIGN(std::string log, mount_->Log());
    EXPECT_FALSE(absl::StrContains(log, "clean shutdown incomplete")) << log;
    mount_.reset();

    // The remount is another instance of the filesystem (a new unique mount
    // id), so the next start recovers the dirty set and serves exactly what
    // the backing filesystem kept.
    ASSERT_NO_FATAL_FAILURE(RemountBacking());
    ASSERT_NO_FATAL_FAILURE(StartDcfs(c.name, absl::StrCat(c.name, ".db")));
    EXPECT_THAT(CompareTrees(source, mnt_), IsOk());
    if (c.flag == kShutdownDefault) {
      EXPECT_EQ(Result(syscalls::stat(Served("unsynced")).status()), "ok")
          << "default freezes, which writes everything back, first";
    }
    ASSERT_THAT(mount_->Unmount(), IsOk());
    ASSERT_OK_AND_ASSIGN(std::string restarted, mount_->Log());
    EXPECT_TRUE(absl::StrContains(
        restarted, "the backing filesystem was mounted again meanwhile"))
        << restarted;
    mount_.reset();
  }
}

// A root that dropped CAP_SYS_ADMIN stops nothing through dcfs: EPERM, as on
// the backing mount (or ENOTTY where the filesystem has no such ioctl), and
// the backing filesystem takes a create after.
TEST_F(ShutdownThroughDcfsTest, ACallerWithoutCapSysAdminStopsNothing) {
  std::string source = absl::StrCat(backing_, "/unprivileged");
  ASSERT_THAT(Mkdir(source), IsOk());
  ASSERT_NO_FATAL_FAILURE(StartDcfs("unprivileged", "unprivileged.db"));
  absl::StatusOr<std::string> answer =
      InChild([&]() -> absl::StatusOr<std::string> {
        RETURN_IF_ERROR(DropMyCapability(CAP_SYS_ADMIN));
        ASSIGN_OR_RETURN(
            FileDescriptor root,
            BackingOpenat(DirFd::kCwd, mnt_, O_RDONLY | O_DIRECTORY));
        return Stop(root, kShutdownNologflush);
      });
  ASSERT_THAT(answer, IsOk());
  EXPECT_EQ(*answer, has_shutdown_ ? "EPERM" : "ENOTTY") << release_;
  EXPECT_THAT(WriteFile(Served("after")), IsOk());
  EXPECT_THAT(WriteFile(absl::StrCat(source, "/native")), IsOk());
  ASSERT_THAT(mount_->Unmount(), IsOk());
  mount_.reset();
}

}  // namespace
}  // namespace dcfs
