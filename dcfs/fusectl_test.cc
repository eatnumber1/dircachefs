// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// MountFusectl's mount, and its answer when one of its calls fails: each is
// wrapped by its mangled name (--wrap in dcfs/BUILD.bazel, as
// clone_source_test does) and failed on demand with EIO. The failure is the
// call's, said with why dcfs needs the mount (main.cc refuses to start with
// it), and the descriptors made before the failure are closed.

#include "bedrock/fusectl.h"

#include <fcntl.h>
#include <linux/stat.h>
#include <sys/statfs.h>

#include <cerrno>
#include <cstdint>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "bedrock/testonly/wrapper_calls.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace {

// The wrapped call that fails next.
std::string_view g_fails;

// Whether this call of `call` is the one to fail.
bool FailsNow(std::string_view call) {
  if (g_fails != call) return false;
  g_fails = "";
  return true;
}

absl::Status Injected(std::string_view call) {
  return dcfs::ErrnoToStatus(EIO, absl::StrCat(call, " (failed by the test)"));
}

}  // namespace

namespace dcfs {

// NOLINTBEGIN(misc-use-internal-linkage): the linker resolves these names, so
// they must be external
absl::StatusOr<FileDescriptor> RealFsopen(std::string_view, unsigned int) asm(
    "__real__ZN7bedrock8syscalls6fsopenENSt3__117basic_string_viewIcNS1_11ch"
    "ar_traitsIcEEEEj");
absl::StatusOr<FileDescriptor>
WrapFsopen(std::string_view fsname, unsigned int flags) asm(
    "__wrap__ZN7bedrock8syscalls6fsopenENSt3__117basic_string_viewIcNS1_11ch"
    "ar_traitsIcEEEEj");
absl::StatusOr<FileDescriptor> WrapFsopen(std::string_view fsname,
                                          unsigned int flags) {
  if (FailsNow("fsopen")) {
    [[gnu::section("dcfs_wrappers"), gnu::used]] static constinit WrapperCalls
        calls asm(
            "__dcfs_wrapper_calls_"
            "_ZN7bedrock8syscalls6fsopenENSt3__117basic_string_viewIcNS1_11ch"
            "ar_traitsIcEEEEj"){WrapperScope::kScenario, ""};
    calls.Fired();
    return Injected("fsopen");
  }
  return RealFsopen(fsname, flags);
}

absl::Status RealFsconfig(const FileDescriptor &, unsigned int) asm(
    "__real__ZN7bedrock8syscalls8fsconfigERKNS_14FileDescriptorEj");
absl::Status WrapFsconfig(const FileDescriptor &fs_fd, unsigned int cmd) asm(
    "__wrap__ZN7bedrock8syscalls8fsconfigERKNS_14FileDescriptorEj");
absl::Status WrapFsconfig(const FileDescriptor &fs_fd, unsigned int cmd) {
  if (FailsNow("fsconfig")) {
    [[gnu::section("dcfs_wrappers"), gnu::used]] static constinit WrapperCalls
        calls asm(
            "__dcfs_wrapper_calls_"
            "_ZN7bedrock8syscalls8fsconfigERKNS_14FileDescriptorEj"){
            WrapperScope::kScenario, ""};
    calls.Fired();
    return Injected("fsconfig");
  }
  return RealFsconfig(fs_fd, cmd);
}

absl::StatusOr<FileDescriptor>
RealFsmount(const FileDescriptor &, unsigned int, unsigned int) asm(
    "__real__ZN7bedrock8syscalls7fsmountERKNS_14FileDescriptorEjj");
absl::StatusOr<FileDescriptor>
WrapFsmount(const FileDescriptor &fs_fd, unsigned int flags, unsigned int attr_flags) asm(
    "__wrap__ZN7bedrock8syscalls7fsmountERKNS_14FileDescriptorEjj");
absl::StatusOr<FileDescriptor> WrapFsmount(const FileDescriptor &fs_fd,
                                           unsigned int flags,
                                           unsigned int attr_flags) {
  if (FailsNow("fsmount")) {
    [[gnu::section("dcfs_wrappers"), gnu::used]] static constinit WrapperCalls
        calls asm(
            "__dcfs_wrapper_calls_"
            "_ZN7bedrock8syscalls7fsmountERKNS_14FileDescriptorEjj"){
            WrapperScope::kScenario, ""};
    calls.Fired();
    return Injected("fsmount");
  }
  return RealFsmount(fs_fd, flags, attr_flags);
}
absl::StatusOr<struct stat> RealFstatat(DirFd, std::string_view, int) asm(
    "__real__ZN7bedrock14BackingFstatatENS_5DirFdENSt3__117basic_stri"
    "ng_viewIcNS1_11char_traitsIcEEEEi");
absl::StatusOr<struct stat>
WrapFstatat(DirFd dirfd, std::string_view path, int flags) asm(
    "__wrap__ZN7bedrock14BackingFstatatENS_5DirFdENSt3__117basic_stri"
    "ng_viewIcNS1_11char_traitsIcEEEEi");
absl::StatusOr<struct stat> WrapFstatat(DirFd dirfd, std::string_view path,
                                        int flags) {
  if (FailsNow("fstatat")) {
    [[gnu::section("dcfs_wrappers"), gnu::used]] static constinit WrapperCalls
        calls asm(
            "__dcfs_wrapper_calls_"
            "_ZN7bedrock14BackingFstatatENS_5DirFdENSt3__117basic_stri"
            "ng_viewIcNS1_11char_traitsIcEEEEi"){WrapperScope::kScenario, ""};
    calls.Fired();
    return Injected("fstatat");
  }
  return RealFstatat(dirfd, path, flags);
}
// NOLINTEND(misc-use-internal-linkage)

namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::AllOf;
using ::testing::HasSubstr;

// A detached, read-only fusectl, close-on-exec, in no mount table.
TEST(FusectlTest, MountsADetachedReadOnlyFusectl) {
  ASSERT_OK_AND_ASSIGN(std::string before,
                       ReadFileToString("/proc/self/mountinfo"));
  ASSERT_OK_AND_ASSIGN(FileDescriptor fusectl, MountFusectl());
  ASSERT_OK_AND_ASSIGN(struct statfs fs, BackingFstatfs(fusectl));
  EXPECT_EQ(fs.f_type, kFusectlSuperMagic);
  EXPECT_NE(fs.f_flags & ST_RDONLY, 0);
  EXPECT_THAT(syscalls::fcntl<F_GETFD>(fusectl), IsOkAndHolds(FD_CLOEXEC));
  EXPECT_THAT(ReadFileToString("/proc/self/mountinfo"), IsOkAndHolds(before));
}

// The failure of each call is the call's errno, with why dcfs needs the
// mount; no descriptor stays open.
TEST(FusectlTest, EachFailureIsTheCallsAndLeavesNothingOpen) {
  for (std::string_view call : {"fsopen", "fsconfig", "fsmount"}) {
    SCOPED_TRACE(call);
    ASSERT_OK_AND_ASSIGN(std::vector<std::string> before,
                         ListDirectory("/proc/self/fd"));
    g_fails = call;
    absl::StatusOr<FileDescriptor> fusectl = MountFusectl();
    EXPECT_EQ(g_fails, "") << "the call was not made";
    EXPECT_EQ(StatusToErrno(fusectl.status()), EIO);
    EXPECT_THAT(
        fusectl,
        StatusIs(::testing::_, AllOf(HasSubstr(absl::StrCat(call, " (failed")),
                                     HasSubstr("mounts fusectl for itself"))));
    EXPECT_THAT(ListDirectory("/proc/self/fd"), IsOkAndHolds(before));
  }
}

// A FUSE connection of the test's own (/dev/fuse, mounted without libfuse
// and never served) at `mountpoint`: its device, and its number, the minor
// of the mount's device. With AT_STATX_DONT_SYNC the root answers from its
// inode, with no request (fs/fuse/dir.c:fuse_update_get_attr): nothing
// serves this connection.
struct OwnConnection {
  FileDescriptor device;
  uint32_t number = 0;
};
absl::StatusOr<OwnConnection> MountOwnConnection(
    const std::string &mountpoint) {
  ASSIGN_OR_RETURN(FileDescriptor device,
                   BackingOpenat(DirFd::kCwd, "/dev/fuse", O_RDWR));
  std::string data = FuseMountData(device);
  RETURN_IF_ERROR(
      BackingMount("fusectl-test", mountpoint, "fuse", 0, data.c_str()));
  ASSIGN_OR_RETURN(struct statx root,
                   BackingStatx(DirFd::kCwd, mountpoint, AT_STATX_DONT_SYNC,
                                STATX_BASIC_STATS));
  return OwnConnection{.device = std::move(device),
                       .number = root.stx_dev_minor};
}

// A connection lives while its mount does, after its device is closed (the
// connection aborted: fs/fuse/dev.c:fuse_dev_release) as before, and is
// gone once it is unmounted. A number no connection has (anonymous device
// minors are below 1 << MINORBITS: fs/super.c:get_anon_bdev) is gone at the
// start's look.
TEST(FusectlTest, AConnectionLivesUntilItsMountGoes) {
  ASSERT_OK_AND_ASSIGN(FileDescriptor fusectl, MountFusectl());
  EXPECT_EQ(LookAtConnection(fusectl, std::numeric_limits<uint32_t>::max()),
            std::nullopt);
  ASSERT_OK_AND_ASSIGN(std::string mountpoint,
                       MakeTempDirectory(::testing::TempDir(), "fuse"));
  ASSERT_OK_AND_ASSIGN(OwnConnection own, MountOwnConnection(mountpoint));
  std::optional<DeadConnection> seen = LookAtConnection(fusectl, own.number);
  if (!seen.has_value()) FAIL() << "no connection of ours";
  DeadConnection dead = *seen;
  EXPECT_NE(dead.directory, std::nullopt);
  EXPECT_TRUE(ConnectionLives(fusectl, dead, /*own=*/std::nullopt));
  ASSERT_THAT(own.device.Close(), IsOk());
  EXPECT_TRUE(ConnectionLives(fusectl, dead, /*own=*/std::nullopt));
  ASSERT_THAT(BackingUmount2(mountpoint, 0), IsOk());
  EXPECT_FALSE(ConnectionLives(fusectl, dead, /*own=*/std::nullopt));
}

// The number of a connection that went is handed to the next mount
// (fs/super.c:get_anon_bdev, the lowest free minor). While this fusectl
// mount pins the superblock, the new connection's directory is another
// inode (kernel_facts_fusectl_test, AReusedNumberIsANewDirectory): the
// connection looked at earlier is gone, though an entry has its number; a
// look at the new one finds it alive.
TEST(FusectlTest, AReusedNumberIsNotTheConnection) {
  ASSERT_OK_AND_ASSIGN(FileDescriptor fusectl, MountFusectl());
  ASSERT_OK_AND_ASSIGN(std::string mountpoint,
                       MakeTempDirectory(::testing::TempDir(), "fuse"));
  ASSERT_OK_AND_ASSIGN(OwnConnection first, MountOwnConnection(mountpoint));
  std::optional<DeadConnection> seen = LookAtConnection(fusectl, first.number);
  if (!seen.has_value()) FAIL() << "no connection of ours";
  DeadConnection dead = *seen;
  ASSERT_THAT(BackingUmount2(mountpoint, 0), IsOk());
  ASSERT_OK_AND_ASSIGN(OwnConnection second, MountOwnConnection(mountpoint));
  ASSERT_EQ(second.number, first.number) << "the number was not reused";
  EXPECT_FALSE(ConnectionLives(fusectl, dead, /*own=*/std::nullopt));
  std::optional<DeadConnection> now = LookAtConnection(fusectl, second.number);
  if (!now.has_value()) FAIL() << "no connection of ours";
  DeadConnection alive = *now;
  EXPECT_TRUE(ConnectionLives(fusectl, alive, /*own=*/std::nullopt));
  EXPECT_THAT(BackingUmount2(mountpoint, 0), IsOk());
}

// A connection whose number is this run's own has gone, whatever its
// directory shows: a live superblock never shares a number, so this run's
// mount got it after the connection died.
TEST(FusectlTest, ThisRunsOwnNumberIsNoDeadConnection) {
  ASSERT_OK_AND_ASSIGN(FileDescriptor fusectl, MountFusectl());
  ASSERT_OK_AND_ASSIGN(std::string mountpoint,
                       MakeTempDirectory(::testing::TempDir(), "fuse"));
  ASSERT_OK_AND_ASSIGN(OwnConnection own, MountOwnConnection(mountpoint));
  std::optional<DeadConnection> seen = LookAtConnection(fusectl, own.number);
  if (!seen.has_value()) FAIL() << "no connection of ours";
  DeadConnection dead = *seen;
  EXPECT_TRUE(ConnectionLives(fusectl, dead, /*own=*/own.number + 1));
  EXPECT_FALSE(ConnectionLives(fusectl, dead, /*own=*/own.number));
  EXPECT_THAT(BackingUmount2(mountpoint, 0), IsOk());
}

// A lookup that fails otherwise than ENOENT is no evidence that the
// connection went: it counts as alive, at the start's look (with no inode
// number to compare later) and at a later one.
TEST(FusectlTest, AFailedLookupIsNoEvidenceOfAGoing) {
  ASSERT_OK_AND_ASSIGN(FileDescriptor fusectl, MountFusectl());
  g_fails = "fstatat";
  std::optional<DeadConnection> seen =
      LookAtConnection(fusectl, std::numeric_limits<uint32_t>::max());
  EXPECT_EQ(g_fails, "") << "the call was not made";
  EXPECT_THAT(seen, ::testing::Optional(::testing::Field(
                        &DeadConnection::directory, std::nullopt)));
  g_fails = "fstatat";
  EXPECT_TRUE(ConnectionLives(
      fusectl, {.number = std::numeric_limits<uint32_t>::max(), .directory = 1},
      /*own=*/std::nullopt));
  EXPECT_EQ(g_fails, "") << "the call was not made";
}

}  // namespace
}  // namespace dcfs
