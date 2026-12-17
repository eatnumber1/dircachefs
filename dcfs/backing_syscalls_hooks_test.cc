// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The overloads of backing_syscalls.h on BackingFd and BackingDirFd reach the
// same hook as their Backing* twins: a fault wrapped on the thin function
// (-Wl,--wrap of its mangled name, docs/rules/design/link-time-fault-
// injection.md) fails the twin and the overload alike. One call of each shape
// of overload: a descriptor, a directory and a path that open a descriptor,
// two directories, and two descriptors.
#include <sys/types.h>

#include <atomic>
#include <cerrno>
#include <cstddef>
#include <string_view>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "dcfs/backing_fd.h"
#include "dcfs/backing_syscalls.h"
#include "dcfs/backing_syscalls_hooks_test_fakes.h"
#include "dcfs/fd.h"
#include "dcfs/status.h"
#include "dcfs/testonly/wrapper_calls.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

// Whether the wrapped thin functions fail instead of calling the real one.
std::atomic<bool> g_armed = false;

// Whether the wrapped overload of read fails, with a code of its own.
std::atomic<bool> g_overload_armed = false;

// Which of the three syncs the wrapped thin functions fail: they take the
// same arguments, so only the wrap of each tells an overload that called the
// wrong one.
enum class Sync { kNone, kFsync, kFdatasync, kSyncfs };
std::atomic<Sync> g_sync_armed = Sync::kNone;

absl::Status Injected() { return absl::AbortedError("injected"); }

}  // namespace

absl::StatusOr<size_t> RealRead(const FileDescriptor &, void *, size_t) asm(
    "__real__ZN4dcfs8syscalls4readERKNS_14FileDescriptorEPvm");
absl::StatusOr<size_t> WrapRead(const FileDescriptor &fd, void *buf,
                                size_t count) {
  if (g_armed) {
    [[gnu::section("dcfs_wrappers"), gnu::used]] static constinit WrapperCalls
        calls asm(
            "__dcfs_wrapper_calls_"
            "_ZN4dcfs8syscalls4readERKNS_14FileDescriptorEPvm"){
            WrapperScope::kScenario, ""};
    calls.Fired();
    return Injected();
  }
  return RealRead(fd, buf, count);
}

// The overload's own symbol, called from this object and not from
// backing_syscalls.cc, which is why the wrap sees the call.
absl::StatusOr<size_t> RealBackingRead(const BackingFd &, void *, size_t) asm(
    "__real__ZN4dcfs8syscalls4readERKNS_9BackingFdEPvm");
absl::StatusOr<size_t> WrapBackingRead(const BackingFd &fd, void *buf,
                                       size_t count) {
  if (g_overload_armed) {
    [[gnu::section("dcfs_wrappers"), gnu::used]] static constinit WrapperCalls
        calls asm(
            "__dcfs_wrapper_calls_"
            "_ZN4dcfs8syscalls4readERKNS_9BackingFdEPvm"){
            WrapperScope::kScenario, ""};
    calls.Fired();
    return absl::DataLossError("injected on the overload");
  }
  return RealBackingRead(fd, buf, count);
}

absl::StatusOr<FileDescriptor>
RealOpenat(DirFd, std::string_view, int, mode_t) asm(
    "__real__ZN4dcfs8syscalls6openatENS_5DirFdENSt3__117basic_string_viewIcNS2_"
    "11char_traitsIcEEEEij");
absl::StatusOr<FileDescriptor> WrapOpenat(DirFd dirfd, std::string_view path,
                                          int flags, mode_t mode) {
  if (g_armed) {
    [[gnu::section("dcfs_wrappers"), gnu::used]] static constinit WrapperCalls
        calls asm(
            "__dcfs_wrapper_calls_"
            "_ZN4dcfs8syscalls6openatENS_5DirFdENSt3__117basic_string_"
            "viewIcNS2_11char_traitsIcEEEEij"){WrapperScope::kScenario, ""};
    calls.Fired();
    return Injected();
  }
  return RealOpenat(dirfd, path, flags, mode);
}

absl::Status
RealRenameat2(DirFd, std::string_view, DirFd, std::string_view, unsigned int) asm(
    "__real__ZN4dcfs8syscalls9renameat2ENS_5DirFdENSt3__117basic_string_viewIcN"
    "S2_11char_traitsIcEEEES1_S6_j");
absl::Status WrapRenameat2(DirFd olddirfd, std::string_view oldpath,
                           DirFd newdirfd, std::string_view newpath,
                           unsigned int flags) {
  if (g_armed) {
    [[gnu::section("dcfs_wrappers"), gnu::used]] static constinit WrapperCalls
        calls asm(
            "__dcfs_wrapper_calls_"
            "_ZN4dcfs8syscalls9renameat2ENS_5DirFdENSt3__117basic_string_"
            "viewIcNS2_11char_traitsIcEEEES1_S6_j"){WrapperScope::kScenario,
                                                    ""};
    calls.Fired();
    return Injected();
  }
  return RealRenameat2(olddirfd, oldpath, newdirfd, newpath, flags);
}

absl::StatusOr<size_t>
RealCopyFileRange(const FileDescriptor &, off_t, const FileDescriptor &, off_t, size_t, unsigned int) asm(
    "__real__ZN4dcfs8syscalls15copy_file_rangeERKNS_14FileDescriptorElS3_lmj");
absl::StatusOr<size_t> WrapCopyFileRange(const FileDescriptor &fd_in,
                                         off_t off_in,
                                         const FileDescriptor &fd_out,
                                         off_t off_out, size_t len,
                                         unsigned int flags) {
  if (g_armed) {
    [[gnu::section("dcfs_wrappers"), gnu::used]] static constinit WrapperCalls
        calls asm(
            "__dcfs_wrapper_calls_"
            "_ZN4dcfs8syscalls15copy_file_rangeERKNS_14FileDescriptorElS"
            "3_lmj"){WrapperScope::kScenario, ""};
    calls.Fired();
    return Injected();
  }
  return RealCopyFileRange(fd_in, off_in, fd_out, off_out, len, flags);
}

absl::Status RealFsync(const FileDescriptor &) asm(
    "__real__ZN4dcfs8syscalls5fsyncERKNS_14FileDescriptorE");
absl::Status WrapFsync(const FileDescriptor &fd) {
  if (g_sync_armed == Sync::kFsync) {
    [[gnu::section("dcfs_wrappers"), gnu::used]] static constinit WrapperCalls
        calls asm(
            "__dcfs_wrapper_calls_"
            "_ZN4dcfs8syscalls5fsyncERKNS_14FileDescriptorE"){
            WrapperScope::kScenario, ""};
    calls.Fired();
    return Injected();
  }
  return RealFsync(fd);
}

absl::Status RealFdatasync(const FileDescriptor &) asm(
    "__real__ZN4dcfs8syscalls9fdatasyncERKNS_14FileDescriptorE");
absl::Status WrapFdatasync(const FileDescriptor &fd) {
  if (g_sync_armed == Sync::kFdatasync) {
    [[gnu::section("dcfs_wrappers"), gnu::used]] static constinit WrapperCalls
        calls asm(
            "__dcfs_wrapper_calls_"
            "_ZN4dcfs8syscalls9fdatasyncERKNS_14FileDescriptorE"){
            WrapperScope::kScenario, ""};
    calls.Fired();
    return Injected();
  }
  return RealFdatasync(fd);
}

absl::Status RealSyncfs(const FileDescriptor &) asm(
    "__real__ZN4dcfs8syscalls6syncfsERKNS_14FileDescriptorE");
absl::Status WrapSyncfs(const FileDescriptor &fd) {
  if (g_sync_armed == Sync::kSyncfs) {
    [[gnu::section("dcfs_wrappers"), gnu::used]] static constinit WrapperCalls
        calls asm(
            "__dcfs_wrapper_calls_"
            "_ZN4dcfs8syscalls6syncfsERKNS_14FileDescriptorE"){
            WrapperScope::kScenario, ""};
    calls.Fired();
    return Injected();
  }
  return RealSyncfs(fd);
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
  EXPECT_THAT(syscalls::openat(BackingDirFd::Cwd(), "/x"),
              StatusIs(absl::StatusCode::kAborted));
}

TEST_F(HooksTest, Renameat2OfTwoBackingDirFdsReachesTheThinRenameat2) {
  FileDescriptor thin;
  BackingFd backing;
  EXPECT_THAT(BackingRenameat2(thin, "x", thin, "y", 0),
              StatusIs(absl::StatusCode::kAborted));
  EXPECT_THAT(syscalls::renameat2(BackingDirFd(backing), "x",
                                  BackingDirFd::Cwd(), "/y", 0),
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

}  // namespace
}  // namespace dcfs
