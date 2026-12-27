// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The overloads of backing_syscalls.h on BackingFd and BackingDirFd reach the
// same hook as their Backing* twins: a fault wrapped on the thin function
// (-Wl,--wrap of its mangled name, docs/rules/design/link-time-fault-
// injection.md) fails the twin and the overload alike. One call of each shape
// of overload: a descriptor, a directory and a path that open a descriptor,
// two directories, and two descriptors.
#include <fcntl.h>
#include <linux/fuse.h>

#include <atomic>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <ctime>
#include <span>
#include <string>
#include <string_view>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "bedrock/backing_fd.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/ioctl_fuse_backing_open.h"  // IWYU pragma: keep
#include "bedrock/status.h"
#include "bedrock/testonly/wrapper_calls.h"
#include "dcfs/backing_syscalls_hooks_test_fakes.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace bedrock {

// Instantiated in backing_syscalls.cc, which alone has its definition.
extern template absl::StatusOr<int> syscalls::ioctl<FUSE_DEV_IOC_BACKING_OPEN>(
    const FileDescriptor &device, const BackingFd &backing);

}  // namespace bedrock

namespace dcfs {

namespace {

// Whether the wrapped thin functions fail instead of calling the real one.
std::atomic<bool> g_armed = false;

// Whether the wrapped overload of read fails, with a code of its own.
std::atomic<bool> g_overload_armed = false;

// Whether the wrapped overloads that have no Backing* twin fail.
std::atomic<bool> g_new_armed = false;

// Which of the three syncs the wrapped thin functions fail: they take the
// same arguments, so only the wrap of each tells an overload that called the
// wrong one.
enum class Sync { kNone, kFsync, kFdatasync, kSyncfs };
std::atomic<Sync> g_sync_armed = Sync::kNone;

absl::Status Injected() { return absl::AbortedError("injected"); }

}  // namespace

absl::StatusOr<size_t> RealRead(const FileDescriptor &, void *, size_t) asm(
    "__real__ZN7bedrock8syscalls4readERKNS_14FileDescriptorEPvm");
absl::StatusOr<size_t> WrapRead(const FileDescriptor &fd, void *buf,
                                size_t count) {
  if (g_armed) {
    [[gnu::section("dcfs_wrappers"), gnu::used]] static constinit WrapperCalls
        calls asm(
            "__dcfs_wrapper_calls_"
            "_ZN7bedrock8syscalls4readERKNS_14FileDescriptorEPvm"){
            WrapperScope::kScenario, ""};
    calls.Fired();
    return Injected();
  }
  return RealRead(fd, buf, count);
}

// The overload's own symbol, called from this object and not from
// backing_syscalls.cc, which is why the wrap sees the call.
absl::StatusOr<size_t> RealBackingRead(const BackingFd &, void *, size_t) asm(
    "__real__ZN7bedrock8syscalls4readERKNS_9BackingFdEPvm");
absl::StatusOr<size_t> WrapBackingRead(const BackingFd &fd, void *buf,
                                       size_t count) {
  if (g_overload_armed) {
    [[gnu::section("dcfs_wrappers"), gnu::used]] static constinit WrapperCalls
        calls asm(
            "__dcfs_wrapper_calls_"
            "_ZN7bedrock8syscalls4readERKNS_9BackingFdEPvm"){
            WrapperScope::kScenario, ""};
    calls.Fired();
    return absl::DataLossError("injected on the overload");
  }
  return RealBackingRead(fd, buf, count);
}

absl::StatusOr<FileDescriptor>
RealOpenat(DirFd, std::string_view, int, mode_t) asm(
    "__real__ZN7bedrock8syscalls6openatENS_5DirFdENSt3__117basic_string_viewIcN"
    "S2_11char_traitsIcEEEEij");
absl::StatusOr<FileDescriptor> WrapOpenat(DirFd dirfd, std::string_view path,
                                          int flags, mode_t mode) {
  if (g_armed) {
    [[gnu::section("dcfs_wrappers"), gnu::used]] static constinit WrapperCalls
        calls asm(
            "__dcfs_wrapper_calls_"
            "_ZN7bedrock8syscalls6openatENS_5DirFdENSt3__117basic_stri"
            "ng_viewIcNS2_11char_traitsIcEEEEij"){WrapperScope::kScenario, ""};
    calls.Fired();
    return Injected();
  }
  return RealOpenat(dirfd, path, flags, mode);
}

absl::Status
RealRenameat2(DirFd, std::string_view, DirFd, std::string_view, unsigned int) asm(
    "__real__ZN7bedrock8syscalls9renameat2ENS_5DirFdENSt3__117basic_string_view"
    "IcNS2_11char_traitsIcEEEES1_S6_j");
absl::Status WrapRenameat2(DirFd olddirfd, std::string_view oldpath,
                           DirFd newdirfd, std::string_view newpath,
                           unsigned int flags) {
  if (g_armed) {
    [[gnu::section("dcfs_wrappers"), gnu::used]] static constinit WrapperCalls
        calls asm(
            "__dcfs_wrapper_calls_"
            "_ZN7bedrock8syscalls9renameat2ENS_5DirFdENSt3__117basic_stri"
            "ng_viewIcNS2_11char_traitsIcEEEES1_S6_j"){WrapperScope::kScenario,
                                                       ""};
    calls.Fired();
    return Injected();
  }
  return RealRenameat2(olddirfd, oldpath, newdirfd, newpath, flags);
}

absl::StatusOr<size_t>
RealCopyFileRange(const FileDescriptor &, off_t, const FileDescriptor &, off_t, size_t, unsigned int) asm(
    "__real__ZN7bedrock8syscalls15copy_file_rangeERKNS_14FileDescriptorElS3_"
    "lmj");
absl::StatusOr<size_t> WrapCopyFileRange(const FileDescriptor &fd_in,
                                         off_t off_in,
                                         const FileDescriptor &fd_out,
                                         off_t off_out, size_t len,
                                         unsigned int flags) {
  if (g_armed) {
    [[gnu::section("dcfs_wrappers"), gnu::used]] static constinit WrapperCalls
        calls asm(
            "__dcfs_wrapper_calls_"
            "_ZN7bedrock8syscalls15copy_file_rangeERKNS_14FileDescriptor"
            "ElS3_lmj"){WrapperScope::kScenario, ""};
    calls.Fired();
    return Injected();
  }
  return RealCopyFileRange(fd_in, off_in, fd_out, off_out, len, flags);
}

absl::Status RealFsync(const FileDescriptor &) asm(
    "__real__ZN7bedrock8syscalls5fsyncERKNS_14FileDescriptorE");
absl::Status WrapFsync(const FileDescriptor &fd) {
  if (g_sync_armed == Sync::kFsync) {
    [[gnu::section("dcfs_wrappers"), gnu::used]] static constinit WrapperCalls
        calls asm(
            "__dcfs_wrapper_calls_"
            "_ZN7bedrock8syscalls5fsyncERKNS_14FileDescriptorE"){
            WrapperScope::kScenario, ""};
    calls.Fired();
    return Injected();
  }
  return RealFsync(fd);
}

absl::Status RealFdatasync(const FileDescriptor &) asm(
    "__real__ZN7bedrock8syscalls9fdatasyncERKNS_14FileDescriptorE");
absl::Status WrapFdatasync(const FileDescriptor &fd) {
  if (g_sync_armed == Sync::kFdatasync) {
    [[gnu::section("dcfs_wrappers"), gnu::used]] static constinit WrapperCalls
        calls asm(
            "__dcfs_wrapper_calls_"
            "_ZN7bedrock8syscalls9fdatasyncERKNS_14FileDescriptorE"){
            WrapperScope::kScenario, ""};
    calls.Fired();
    return Injected();
  }
  return RealFdatasync(fd);
}

absl::Status RealSyncfs(const FileDescriptor &) asm(
    "__real__ZN7bedrock8syscalls6syncfsERKNS_14FileDescriptorE");
absl::Status WrapSyncfs(const FileDescriptor &fd) {
  if (g_sync_armed == Sync::kSyncfs) {
    [[gnu::section("dcfs_wrappers"), gnu::used]] static constinit WrapperCalls
        calls asm(
            "__dcfs_wrapper_calls_"
            "_ZN7bedrock8syscalls6syncfsERKNS_14FileDescriptorE"){
            WrapperScope::kScenario, ""};
    calls.Fired();
    return Injected();
  }
  return RealSyncfs(fd);
}

absl::StatusOr<BackingFd>
RealOpenTree(const BackingFd &dirfd, std::string_view path, unsigned int flags) asm(
    "__real__ZN7bedrock8syscalls9open_treeERKNS_9BackingFdENSt3__117basic_stri"
    "ng_viewIcNS4_11char_traitsIcEEEEj");
absl::StatusOr<BackingFd> WrapOpenTree(const BackingFd &dirfd,
                                       std::string_view path,
                                       unsigned int flags) {
  if (g_new_armed) {
    [[gnu::section("dcfs_wrappers"), gnu::used]] static constinit WrapperCalls
        calls asm(
            "__dcfs_wrapper_calls__ZN7bedrock8syscalls9open_treeERKNS_9Backing"
            "FdENSt3__117basic_string_viewIcNS4_11char_traitsIcEEEEj"){
            WrapperScope::kScenario, ""};
    calls.Fired();
    return Injected();
  }
  return RealOpenTree(dirfd, path, flags);
}

absl::StatusOr<int>
RealInotifyAddWatch(const FileDescriptor &inotify, const BackingFd &target, uint32_t mask) asm(
    "__real__ZN7bedrock8syscalls17inotify_add_watchERKNS_14FileDescriptorERKNS"
    "_9BackingFdEj");
absl::StatusOr<int> WrapInotifyAddWatch(const FileDescriptor &inotify,
                                        const BackingFd &target,
                                        uint32_t mask) {
  if (g_new_armed) {
    [[gnu::section("dcfs_wrappers"), gnu::used]] static constinit WrapperCalls
        calls asm(
            "__dcfs_wrapper_calls__ZN7bedrock8syscalls17inotify_add_watchERKNS"
            "_14FileDescriptorERKNS_9BackingFdEj"){WrapperScope::kScenario, ""};
    calls.Fired();
    return Injected();
  }
  return RealInotifyAddWatch(inotify, target, mask);
}

absl::StatusOr<size_t>
RealGetxattr(const BackingFd &fd, std::string_view name, void *value, size_t size) asm(
    "__real__ZN7bedrock8syscalls8getxattrERKNS_9BackingFdENSt3__117basic_strin"
    "g_viewIcNS4_11char_traitsIcEEEEPvm");
absl::StatusOr<size_t> WrapGetxattr(const BackingFd &fd, std::string_view name,
                                    void *value, size_t size) {
  if (g_new_armed) {
    [[gnu::section("dcfs_wrappers"), gnu::used]] static constinit WrapperCalls
        calls asm(
            "__dcfs_wrapper_calls__ZN7bedrock8syscalls8getxattrERKNS_9BackingF"
            "dENSt3__117basic_string_viewIcNS4_11char_traitsIcEEEEPvm"){
            WrapperScope::kScenario, ""};
    calls.Fired();
    return Injected();
  }
  return RealGetxattr(fd, name, value, size);
}

absl::StatusOr<size_t>
RealListxattr(const BackingFd &fd, void *list, size_t size) asm(
    "__real__ZN7bedrock8syscalls9listxattrERKNS_9BackingFdEPvm");
absl::StatusOr<size_t> WrapListxattr(const BackingFd &fd, void *list,
                                     size_t size) {
  if (g_new_armed) {
    [[gnu::section("dcfs_wrappers"), gnu::used]] static constinit WrapperCalls
        calls asm(
            "__dcfs_wrapper_calls__ZN7bedrock8syscalls9listxattrERKNS_9Backing"
            "FdEPvm"){WrapperScope::kScenario, ""};
    calls.Fired();
    return Injected();
  }
  return RealListxattr(fd, list, size);
}

absl::Status
RealSetxattr(const BackingFd &fd, std::string_view name, std::span<const uint8_t> value, int flags) asm(
    "__real__ZN7bedrock8syscalls8setxattrERKNS_9BackingFdENSt3__117basic_strin"
    "g_viewIcNS4_11char_traitsIcEEEENS4_4spanIKhLm18446744073709551615EEEi");
absl::Status WrapSetxattr(const BackingFd &fd, std::string_view name,
                          std::span<const uint8_t> value, int flags) {
  if (g_new_armed) {
    [[gnu::section("dcfs_wrappers"), gnu::used]] static constinit WrapperCalls
        calls asm(
            "__dcfs_wrapper_calls__ZN7bedrock8syscalls8setxattrERKNS_9BackingF"
            "dENSt3__117basic_string_viewIcNS4_11char_traitsIcEEEENS4_4spanIKh"
            "Lm18446744073709551615EEEi"){WrapperScope::kScenario, ""};
    calls.Fired();
    return Injected();
  }
  return RealSetxattr(fd, name, value, flags);
}

absl::Status RealRemovexattr(const BackingFd &fd, std::string_view name) asm(
    "__real__ZN7bedrock8syscalls11removexattrERKNS_9BackingFdENSt3__117basic_s"
    "tring_viewIcNS4_11char_traitsIcEEEE");
absl::Status WrapRemovexattr(const BackingFd &fd, std::string_view name) {
  if (g_new_armed) {
    [[gnu::section("dcfs_wrappers"), gnu::used]] static constinit WrapperCalls
        calls asm(
            "__dcfs_wrapper_calls__ZN7bedrock8syscalls11removexattrERKNS_9Back"
            "ingFdENSt3__117basic_string_viewIcNS4_11char_traitsIcEEEE"){
            WrapperScope::kScenario, ""};
    calls.Fired();
    return Injected();
  }
  return RealRemovexattr(fd, name);
}

absl::Status RealTruncate(const BackingFd &fd, off_t length) asm(
    "__real__ZN7bedrock8syscalls8truncateERKNS_9BackingFdEl");
absl::Status WrapTruncate(const BackingFd &fd, off_t length) {
  if (g_new_armed) {
    [[gnu::section("dcfs_wrappers"), gnu::used]] static constinit WrapperCalls
        calls asm(
            "__dcfs_wrapper_calls__ZN7bedrock8syscalls8truncateERK"
            "NS_9BackingFdEl"){WrapperScope::kScenario, ""};
    calls.Fired();
    return Injected();
  }
  return RealTruncate(fd, length);
}

absl::StatusOr<BackingFd> RealOpen(
    const BackingFd &fd, int flags,
    mode_t mode) asm("__real__ZN7bedrock8syscalls4openERKNS_9BackingFdEij");
absl::StatusOr<BackingFd> WrapOpen(const BackingFd &fd, int flags,
                                   mode_t mode) {
  if (g_new_armed) {
    [[gnu::section("dcfs_wrappers"), gnu::used]] static constinit WrapperCalls
        calls asm(
            "__dcfs_wrapper_calls__ZN7bedrock8syscalls4openERKNS_"
            "9BackingFdEij"){WrapperScope::kScenario, ""};
    calls.Fired();
    return Injected();
  }
  return RealOpen(fd, flags, mode);
}

absl::Status RealFchmodat(const BackingFd &fd, mode_t mode) asm(
    "__real__ZN7bedrock8syscalls8fchmodatERKNS_9BackingFdEj");
absl::Status WrapFchmodat(const BackingFd &fd, mode_t mode) {
  if (g_new_armed) {
    [[gnu::section("dcfs_wrappers"), gnu::used]] static constinit WrapperCalls
        calls asm(
            "__dcfs_wrapper_calls__ZN7bedrock8syscalls8fchmodatERK"
            "NS_9BackingFdEj"){WrapperScope::kScenario, ""};
    calls.Fired();
    return Injected();
  }
  return RealFchmodat(fd, mode);
}

absl::Status
RealUtimensat(const BackingFd &fd, const struct timespec times[2]) asm(
    "__real__ZN7bedrock8syscalls9utimensatERKNS_9BackingFdEPK8timespec");
absl::Status WrapUtimensat(const BackingFd &fd,
                           const struct timespec times[2]) {
  if (g_new_armed) {
    [[gnu::section("dcfs_wrappers"), gnu::used]] static constinit WrapperCalls
        calls asm(
            "__dcfs_wrapper_calls__ZN7bedrock8syscalls9utimensatERKNS_9Backing"
            "FdEPK8timespec"){WrapperScope::kScenario, ""};
    calls.Fired();
    return Injected();
  }
  return RealUtimensat(fd, times);
}

absl::StatusOr<std::string>
RealReadlink(const FileDescriptor &fd_dir, const BackingFd &fd) asm(
    "__real__ZN7bedrock8syscalls8readlinkERKNS_14FileDescriptorERKNS_"
    "9BackingFdE");
absl::StatusOr<std::string> WrapReadlink(const FileDescriptor &fd_dir,
                                         const BackingFd &fd) {
  if (g_new_armed) {
    [[gnu::section("dcfs_wrappers"), gnu::used]] static constinit WrapperCalls
        calls asm(
            "__dcfs_wrapper_calls__ZN7bedrock8syscalls8readlinkERK"
            "NS_14FileDescriptorERKNS_9BackingFdE"){WrapperScope::kScenario,
                                                    ""};
    calls.Fired();
    return Injected();
  }
  return RealReadlink(fd_dir, fd);
}

absl::StatusOr<int>
RealFuseBackingOpen(const FileDescriptor &device, const BackingFd &backing) asm(
    "__real__ZN7bedrock8syscalls5ioctlILm1074849025EQaa17IoctlWithArgumentIXT_"
    "EEsr3stdE9is_same_vINS_12IoctlRequestIXT_EE8ArgumentERKNS_14FileDescripto"
    "rEEEEN4absl12lts_202608178StatusOrINS_15IoctlResultTypeIXT_EE4TypeEEES7_R"
    "KNS_9BackingFdE");
absl::StatusOr<int> WrapFuseBackingOpen(const FileDescriptor &device,
                                        const BackingFd &backing) {
  if (g_new_armed) {
    [[gnu::section("dcfs_wrappers"), gnu::used]] static constinit WrapperCalls
        calls asm(
            "__dcfs_wrapper_calls__ZN7bedrock8syscalls5ioctlILm1074849025EQaa1"
            "7IoctlWithArgumentIXT_EEsr3stdE9is_same_vINS_12IoctlRequestIXT_EE"
            "8ArgumentERKNS_14FileDescriptorEEEEN4absl12lts_202608178StatusOrI"
            "NS_15IoctlResultTypeIXT_EE4TypeEEES7_RKNS_9BackingFdE"){
            WrapperScope::kScenario, ""};
    calls.Fired();
    return Injected();
  }
  return RealFuseBackingOpen(device, backing);
}

namespace {

using ::absl_testing::StatusIs;

// Arms the wrapped thin functions for one test.
class HooksTest : public ::testing::Test {
 protected:
  void SetUp() override { g_armed = true; }
  void TearDown() override { g_armed = false; }
};

TEST_F(HooksTest, ReadOfABackingFdReachesTheThinRead) {
  FileDescriptor thin;
  BackingFd backing;
  char buf[1];
  EXPECT_THAT(BackingRead(thin, buf, 1), StatusIs(absl::StatusCode::kAborted));
  EXPECT_THAT(syscalls::read(backing, buf, 1),
              StatusIs(absl::StatusCode::kAborted));
}

TEST_F(HooksTest, OpenatOfABackingDirFdReachesTheThinOpenat) {
  FileDescriptor thin;
  BackingFd backing;
  EXPECT_THAT(BackingOpenat(thin, "x"), StatusIs(absl::StatusCode::kAborted));
  EXPECT_THAT(syscalls::openat(BackingDirFd(backing), "x"),
              StatusIs(absl::StatusCode::kAborted));
  EXPECT_THAT(syscalls::openat(BackingDirFd::kCwd, "/x"),
              StatusIs(absl::StatusCode::kAborted));
}

TEST_F(HooksTest, Renameat2OfTwoBackingDirFdsReachesTheThinRenameat2) {
  FileDescriptor thin;
  BackingFd backing;
  EXPECT_THAT(BackingRenameat2(thin, "x", thin, "y", 0),
              StatusIs(absl::StatusCode::kAborted));
  EXPECT_THAT(syscalls::renameat2(BackingDirFd(backing), "x",
                                  BackingDirFd::kCwd, "/y", 0),
              StatusIs(absl::StatusCode::kAborted));
}

TEST_F(HooksTest, CopyFileRangeOfTwoBackingFdsReachesTheThinCopyFileRange) {
  FileDescriptor thin;
  BackingFd backing;
  EXPECT_THAT(BackingCopyFileRange(thin, 0, thin, 0, 1, 0),
              StatusIs(absl::StatusCode::kAborted));
  EXPECT_THAT(syscalls::copy_file_range(backing, 0, backing, 0, 1, 0),
              StatusIs(absl::StatusCode::kAborted));
}

// A wrap of the overload's own symbol intercepts a caller in another object
// file, as the later slices' fault tests wrap their calls; the thin read
// below it is not reached.
TEST(HooksOverloadTest, AWrapOfTheOverloadItselfInterceptsItsCaller) {
  BackingFd backing;
  char buf[1];
  g_overload_armed = true;
  EXPECT_THAT(syscalls::read(backing, buf, 1),
              StatusIs(absl::StatusCode::kDataLoss));
  g_overload_armed = false;
  EXPECT_EQ(StatusToErrno(syscalls::read(backing, buf, 1).status()), EBADF);
}

// fsync, fdatasync and syncfs take the same arguments: with one thin function
// failing, only the overload of that name fails.
TEST(HooksSyncTest, EachSyncOverloadReachesItsOwnThinFunction) {
  BackingFd backing;
  struct Case {
    Sync armed = Sync::kNone;
    bool fsync_fails = false;
    bool fdatasync_fails = false;
    bool syncfs_fails = false;
  };
  Case cases[] = {
      {.armed = Sync::kFsync, .fsync_fails = true},
      {.armed = Sync::kFdatasync, .fdatasync_fails = true},
      {.armed = Sync::kSyncfs, .syncfs_fails = true},
  };
  for (const Case &c : cases) {
    g_sync_armed = c.armed;
    EXPECT_EQ(syscalls::fsync(backing).code() == absl::StatusCode::kAborted,
              c.fsync_fails);
    EXPECT_EQ(syscalls::fdatasync(backing).code() == absl::StatusCode::kAborted,
              c.fdatasync_fails);
    EXPECT_EQ(syscalls::syncfs(backing).code() == absl::StatusCode::kAborted,
              c.syncfs_fails);
  }
  g_sync_armed = Sync::kNone;
}

// Not armed, the twin and the overload both reach the kernel, which refuses
// the descriptor that is not open.
TEST(HooksUnarmedTest, TheKernelAnswersBoth) {
  FileDescriptor thin;
  BackingFd backing;
  char buf[1];
  EXPECT_EQ(StatusToErrno(BackingRead(thin, buf, 1).status()), EBADF);
  EXPECT_EQ(StatusToErrno(syscalls::read(backing, buf, 1).status()), EBADF);
}

// A wrap of the overload's own symbol intercepts a caller in this object file,
// as for read above: each overload that has no Backing* twin has a symbol of
// its own, and the call below it (which would fail with the kernel's errno on
// these descriptors that are not open) is not reached.
class HooksNewCallsTest : public ::testing::Test {
 protected:
  void SetUp() override { g_new_armed = true; }
  void TearDown() override { g_new_armed = false; }

  static constexpr uint8_t kByte = 1;
  BackingFd backing_;
  FileDescriptor thin_;
};

TEST_F(HooksNewCallsTest, OpenTreeIsHooked) {
  EXPECT_THAT(syscalls::open_tree(backing_, "x", 0).status(),
              StatusIs(absl::StatusCode::kAborted));
}

TEST_F(HooksNewCallsTest, InotifyAddWatchIsHooked) {
  EXPECT_THAT(syscalls::inotify_add_watch(thin_, backing_, 0).status(),
              StatusIs(absl::StatusCode::kAborted));
}

TEST_F(HooksNewCallsTest, GetxattrIsHooked) {
  EXPECT_THAT(syscalls::getxattr(backing_, "user.x", nullptr, 0).status(),
              StatusIs(absl::StatusCode::kAborted));
}

TEST_F(HooksNewCallsTest, ListxattrIsHooked) {
  EXPECT_THAT(syscalls::listxattr(backing_, nullptr, 0).status(),
              StatusIs(absl::StatusCode::kAborted));
}

TEST_F(HooksNewCallsTest, SetxattrIsHooked) {
  EXPECT_THAT(syscalls::setxattr(backing_, "user.x", {&kByte, 1}, 0),
              StatusIs(absl::StatusCode::kAborted));
}

TEST_F(HooksNewCallsTest, RemovexattrIsHooked) {
  EXPECT_THAT(syscalls::removexattr(backing_, "user.x"),
              StatusIs(absl::StatusCode::kAborted));
}

TEST_F(HooksNewCallsTest, TruncateIsHooked) {
  EXPECT_THAT(syscalls::truncate(backing_, 0),
              StatusIs(absl::StatusCode::kAborted));
}

TEST_F(HooksNewCallsTest, OpenIsHooked) {
  EXPECT_THAT(syscalls::open(backing_, O_RDONLY).status(),
              StatusIs(absl::StatusCode::kAborted));
}

TEST_F(HooksNewCallsTest, FchmodatIsHooked) {
  EXPECT_THAT(syscalls::fchmodat(backing_, 0600),
              StatusIs(absl::StatusCode::kAborted));
}

TEST_F(HooksNewCallsTest, UtimensatIsHooked) {
  struct timespec times[2] = {};
  EXPECT_THAT(syscalls::utimensat(backing_, times),
              StatusIs(absl::StatusCode::kAborted));
}

TEST_F(HooksNewCallsTest, ReadlinkIsHooked) {
  EXPECT_THAT(syscalls::readlink(thin_, backing_).status(),
              StatusIs(absl::StatusCode::kAborted));
}

TEST_F(HooksNewCallsTest, FuseBackingOpenIsHooked) {
  EXPECT_THAT(
      syscalls::ioctl<FUSE_DEV_IOC_BACKING_OPEN>(thin_, backing_).status(),
      StatusIs(absl::StatusCode::kAborted));
}

// Not armed, the overloads reach the kernel, which refuses the descriptor that
// is not open: the by-link ones through "/proc/self/fd/-1", which names none,
// and readlink through the directory that is not open.
TEST(HooksNewCallsUnarmedTest, TheKernelAnswers) {
  BackingFd backing;
  FileDescriptor thin;
  EXPECT_EQ(StatusToErrno(syscalls::open_tree(backing, "x", 0).status()),
            EBADF);
  EXPECT_EQ(StatusToErrno(syscalls::truncate(backing, 0)), ENOENT);
  EXPECT_EQ(StatusToErrno(syscalls::readlink(thin, backing).status()), EBADF);
  EXPECT_EQ(
      StatusToErrno(
          syscalls::ioctl<FUSE_DEV_IOC_BACKING_OPEN>(thin, backing).status()),
      EBADF);
}

}  // namespace
}  // namespace dcfs
