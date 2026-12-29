// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// CloneSource when one of its calls fails: each is wrapped by its
// mangled name (--wrap in dcfs/BUILD.bazel, as backing_fault_test does) and
// failed on demand with EIO. The error comes back, and for every call before
// the return the caller is back in its own mount namespace, root and working
// directory (formal/ident.tla, HostMountsKept). Each case runs in a forked
// child: a failure after the unshare may leave it elsewhere.

#include "dcfs/clone_source.h"

#include <fcntl.h>
#include <linux/mount.h>
#include <sys/statvfs.h>
#include <sys/types.h>

#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/base/no_destructor.h"
#include "absl/cleanup/cleanup.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/proc_file.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/syscalls_process.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/wrapper_calls.h"
#include "dcfs/mounts_below.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

// include-cleaner looks for WIFEXITED in <stdlib.h>, not <cstdlib>.
// NOLINTNEXTLINE(modernize-deprecated-headers): the macros' header
#include <stdlib.h>

namespace {

// The wrapped call that fails next, after `skip` of its calls succeed.
struct Fault {
  std::string_view call;
  int skip = 0;
};
Fault g_fault;

// While `g_recording`, the paths BackingOpenat is given and how many times
// BackingMount is called: what CloneSource calls the backing filesystem's.
bool g_recording = false;
absl::NoDestructor<std::vector<std::string>> g_backing_opens;
int g_backing_mounts = 0;

// Whether this call of `call` is the one to fail.
bool FailsNow(std::string_view call) {
  if (g_fault.call != call) return false;
  if (g_fault.skip-- > 0) return false;
  g_fault.call = "";
  return true;
}

absl::Status Injected(std::string_view call) {
  return dcfs::ErrnoToStatus(EIO, absl::StrCat(call, " (failed by the test)"));
}

}  // namespace

namespace dcfs {

// NOLINTBEGIN(misc-use-internal-linkage): the linker resolves these names, so
// they must be external
absl::StatusOr<FileDescriptor>
RealOpenat(DirFd, std::string_view, int, mode_t) asm(
    "__real__ZN7bedrock13BackingOpenatENS_5DirFdENSt3__117basic_stri"
    "ng_viewIcNS1_11char_traitsIcEEEEij");
absl::StatusOr<FileDescriptor>
WrapOpenat(DirFd dirfd, std::string_view path, int flags, mode_t mode) asm(
    "__wrap__ZN7bedrock13BackingOpenatENS_5DirFdENSt3__117basic_stri"
    "ng_viewIcNS1_11char_traitsIcEEEEij");
absl::StatusOr<FileDescriptor> WrapOpenat(DirFd dirfd, std::string_view path,
                                          int flags, mode_t mode) {
  if (g_recording) {
    [[gnu::section("dcfs_wrappers"), gnu::used]] static constinit WrapperCalls
        calls asm(
            "__dcfs_wrapper_calls_"
            "_ZN7bedrock13BackingOpenatENS_5DirFdENSt3__117basic_string"
            "_viewIcNS1_11char_traitsIcEEEEij"){WrapperScope::kScenario, ""};
    calls.Fired();
    g_backing_opens->emplace_back(path);
  }
  return RealOpenat(dirfd, path, flags, mode);
}

// The thin openat, which BackingOpenat and the namespace's own opens both
// reach: every open of CloneSource fails here, in the order it makes them.
absl::StatusOr<FileDescriptor>
RealThinOpenat(DirFd, std::string_view, int, mode_t) asm(
    "__real__ZN7bedrock8syscalls6openatENS_5DirFdENSt3__117basic_stri"
    "ng_viewIcNS2_11char_traitsIcEEEEij");
absl::StatusOr<FileDescriptor>
WrapThinOpenat(DirFd dirfd, std::string_view path, int flags, mode_t mode) asm(
    "__wrap__ZN7bedrock8syscalls6openatENS_5DirFdENSt3__117basic_stri"
    "ng_viewIcNS2_11char_traitsIcEEEEij");
absl::StatusOr<FileDescriptor> WrapThinOpenat(DirFd dirfd,
                                              std::string_view path, int flags,
                                              mode_t mode) {
  if (FailsNow("openat")) {
    [[gnu::section("dcfs_wrappers"), gnu::used]] static constinit WrapperCalls
        calls asm(
            "__dcfs_wrapper_calls_"
            "_ZN7bedrock8syscalls6openatENS_5DirFdENSt3__117basic_string"
            "_viewIcNS2_11char_traitsIcEEEEij"){WrapperScope::kScenario, ""};
    calls.Fired();
    return Injected("openat");
  }
  return RealThinOpenat(dirfd, path, flags, mode);
}

absl::StatusOr<struct stat> RealFstat(const FileDescriptor &) asm(
    "__real__ZN7bedrock12BackingFstatERKNS_14FileDescriptorE");
absl::StatusOr<struct stat> WrapFstat(const FileDescriptor &fd) asm(
    "__wrap__ZN7bedrock12BackingFstatERKNS_14FileDescriptorE");
absl::StatusOr<struct stat> WrapFstat(const FileDescriptor &fd) {
  if (FailsNow("fstat")) {
    [[gnu::section("dcfs_wrappers"), gnu::used]] static constinit WrapperCalls
        calls asm(
            "__dcfs_wrapper_calls_"
            "_ZN7bedrock12BackingFstatERKNS_14FileDescriptorE"){
            WrapperScope::kScenario, ""};
    calls.Fired();
    return Injected("fstat");
  }
  return RealFstat(fd);
}

absl::Status RealUnshare(int) asm("__real__ZN7bedrock8syscalls7unshareEi");
absl::Status WrapUnshare(int flags) asm(
    "__wrap__ZN7bedrock8syscalls7unshareEi");
absl::Status WrapUnshare(int flags) {
  if (FailsNow("unshare")) {
    [[gnu::section("dcfs_wrappers"), gnu::used]] static constinit WrapperCalls
        calls asm(
            "__dcfs_wrapper_calls_"
            "_ZN7bedrock8syscalls7unshareEi"){WrapperScope::kScenario, ""};
    calls.Fired();
    return Injected("unshare");
  }
  return RealUnshare(flags);
}

absl::Status RealSetns(const FileDescriptor &, int) asm(
    "__real__ZN7bedrock8syscalls5setnsERKNS_14FileDescriptorEi");
absl::Status WrapSetns(const FileDescriptor &fd, int nstype) asm(
    "__wrap__ZN7bedrock8syscalls5setnsERKNS_14FileDescriptorEi");
absl::Status WrapSetns(const FileDescriptor &fd, int nstype) {
  if (FailsNow("setns")) {
    [[gnu::section("dcfs_wrappers"), gnu::used]] static constinit WrapperCalls
        calls asm(
            "__dcfs_wrapper_calls_"
            "_ZN7bedrock8syscalls5setnsERKNS_14FileDescriptorEi"){
            WrapperScope::kScenario, ""};
    calls.Fired();
    return Injected("setns");
  }
  return RealSetns(fd, nstype);
}

absl::Status RealFchdir(const FileDescriptor &) asm(
    "__real__ZN7bedrock8syscalls6fchdirERKNS_14FileDescriptorE");
absl::Status WrapFchdir(const FileDescriptor &fd) asm(
    "__wrap__ZN7bedrock8syscalls6fchdirERKNS_14FileDescriptorE");
absl::Status WrapFchdir(const FileDescriptor &fd) {
  if (FailsNow("fchdir")) {
    [[gnu::section("dcfs_wrappers"), gnu::used]] static constinit WrapperCalls
        calls asm(
            "__dcfs_wrapper_calls_"
            "_ZN7bedrock8syscalls6fchdirERKNS_14FileDescriptorE"){
            WrapperScope::kScenario, ""};
    calls.Fired();
    return Injected("fchdir");
  }
  return RealFchdir(fd);
}

absl::Status RealChroot(std::string_view) asm(
    "__real__ZN7bedrock8syscalls6chrootENSt3__117basic_stri"
    "ng_viewIcNS1_11char_traitsIcEEEE");
absl::Status WrapChroot(std::string_view path) asm(
    "__wrap__ZN7bedrock8syscalls6chrootENSt3__117basic_stri"
    "ng_viewIcNS1_11char_traitsIcEEEE");
absl::Status WrapChroot(std::string_view path) {
  if (FailsNow("chroot")) {
    [[gnu::section("dcfs_wrappers"), gnu::used]] static constinit WrapperCalls
        calls asm(
            "__dcfs_wrapper_calls_"
            "_ZN7bedrock8syscalls6chrootENSt3__117basic_string_viewIcNS"
            "1_11char_traitsIcEEEE"){WrapperScope::kScenario, ""};
    calls.Fired();
    return Injected("chroot");
  }
  return RealChroot(path);
}

absl::StatusOr<FileDescriptor>
RealOpenTree(DirFd, std::string_view, unsigned int) asm(
    "__real__ZN7bedrock8syscalls9open_treeENS_5DirFdENSt3__117basic_stri"
    "ng_viewIcNS2_11char_traitsIcEEEEj");
absl::StatusOr<FileDescriptor>
WrapOpenTree(DirFd dirfd, std::string_view path, unsigned int flags) asm(
    "__wrap__ZN7bedrock8syscalls9open_treeENS_5DirFdENSt3__117basic_stri"
    "ng_viewIcNS2_11char_traitsIcEEEEj");
absl::StatusOr<FileDescriptor> WrapOpenTree(DirFd dirfd, std::string_view path,
                                            unsigned int flags) {
  if (FailsNow("open_tree")) {
    [[gnu::section("dcfs_wrappers"), gnu::used]] static constinit WrapperCalls
        calls asm(
            "__dcfs_wrapper_calls_"
            "_ZN7bedrock8syscalls9open_treeENS_5DirFdENSt3__117basic_st"
            "ring_viewIcNS2_11char_traitsIcEEEEj"){WrapperScope::kScenario, ""};
    calls.Fired();
    return Injected("open_tree");
  }
  return RealOpenTree(dirfd, path, flags);
}

absl::Status
RealMountSetattr(DirFd, std::string_view, unsigned int, const struct mount_attr &) asm(
    "__real__ZN7bedrock8syscalls13mount_setattrENS_5DirFdENSt3__117basic_stri"
    "ng_viewIcNS2_11char_traitsIcEEEEjRK10mount_attr");
absl::Status
WrapMountSetattr(DirFd dirfd, std::string_view path, unsigned int flags, const struct mount_attr &attr) asm(
    "__wrap__ZN7bedrock8syscalls13mount_setattrENS_5DirFdENSt3__117basic_stri"
    "ng_viewIcNS2_11char_traitsIcEEEEjRK10mount_attr");
absl::Status WrapMountSetattr(DirFd dirfd, std::string_view path,
                              unsigned int flags,
                              const struct mount_attr &attr) {
  if (FailsNow("mount_setattr")) {
    [[gnu::section("dcfs_wrappers"), gnu::used]] static constinit WrapperCalls
        calls asm(
            "__dcfs_wrapper_calls_"
            "_ZN7bedrock8syscalls13mount_setattrENS_5DirFdENSt3__117bas"
            "ic_string_viewIcNS2_11char_traitsIcEEEEjRK10mount_attr"){
            WrapperScope::kScenario, ""};
    calls.Fired();
    return Injected("mount_setattr");
  }
  return RealMountSetattr(dirfd, path, flags, attr);
}

// The thin readlinkat and mount take char pointers;
// their wrappers are declared with void pointers, which the ABI passes alike,
// since no char * is written here (docs/style.md 1.2).
absl::StatusOr<size_t>
RealReadlinkat(DirFd, std::string_view, void *, size_t) asm(
    "__real__ZN7bedrock8syscalls10readlinkatENS_5DirFdENSt3__117bas"
    "ic_string_viewIcNS2_11char_traitsIcEEEEPcm");
absl::StatusOr<size_t>
WrapReadlinkat(DirFd dirfd, std::string_view path, void *buf, size_t size) asm(
    "__wrap__ZN7bedrock8syscalls10readlinkatENS_5DirFdENSt3__117bas"
    "ic_string_viewIcNS2_11char_traitsIcEEEEPcm");
absl::StatusOr<size_t> WrapReadlinkat(DirFd dirfd, std::string_view path,
                                      void *buf, size_t size) {
  if (FailsNow("readlinkat")) {
    [[gnu::section("dcfs_wrappers"), gnu::used]] static constinit WrapperCalls
        calls asm(
            "__dcfs_wrapper_calls_"
            "_ZN7bedrock8syscalls10readlinkatENS_5DirFdENSt3__117basic_s"
            "tring_viewIcNS2_11char_traitsIcEEEEPcm"){WrapperScope::kScenario,
                                                      ""};
    calls.Fired();
    return Injected("readlinkat");
  }
  return RealReadlinkat(dirfd, path, buf, size);
}

absl::Status
RealMount(const void *, std::string_view, const void *, uint64_t, const void *) asm(
    "__real__ZN7bedrock12BackingMountEPKcNSt3__117basic_stri"
    "ng_viewIcNS2_11char_traitsIcEEEES1_mPKv");
absl::Status
WrapMount(const void *source, std::string_view target, const void *fstype, uint64_t flags, const void *data) asm(
    "__wrap__ZN7bedrock12BackingMountEPKcNSt3__117basic_stri"
    "ng_viewIcNS2_11char_traitsIcEEEES1_mPKv");
absl::Status WrapMount(const void *source, std::string_view target,
                       const void *fstype, uint64_t flags, const void *data) {
  // Fired by any call, the test's own mount of /proc included.
  [[gnu::section("dcfs_wrappers"), gnu::used]] static constinit WrapperCalls
      calls asm(
          "__dcfs_wrapper_calls_"
          "_ZN7bedrock12BackingMountEPKcNSt3__117basic_string_viewIcN"
          "S2_11char_traitsIcEEEES1_mPKv"){WrapperScope::kScenario, ""};
  calls.Fired();
  if (g_recording) ++g_backing_mounts;
  return RealMount(source, target, fstype, flags, data);
}

// The thin mount, which the remount of "/" reaches and BackingMount does.
absl::Status
RealThinMount(const void *, std::string_view, const void *, uint64_t, const void *) asm(
    "__real__ZN7bedrock8syscalls5mountEPKcNSt3__117basic_stri"
    "ng_viewIcNS3_11char_traitsIcEEEES2_mPKv");
absl::Status
WrapThinMount(const void *source, std::string_view target, const void *fstype, uint64_t flags, const void *data) asm(
    "__wrap__ZN7bedrock8syscalls5mountEPKcNSt3__117basic_stri"
    "ng_viewIcNS3_11char_traitsIcEEEES2_mPKv");
absl::Status WrapThinMount(const void *source, std::string_view target,
                           const void *fstype, uint64_t flags,
                           const void *data) {
  if (FailsNow("mount")) {
    [[gnu::section("dcfs_wrappers"), gnu::used]] static constinit WrapperCalls
        calls asm(
            "__dcfs_wrapper_calls_"
            "_ZN7bedrock8syscalls5mountEPKcNSt3__117basic_string_viewIcN"
            "S3_11char_traitsIcEEEES2_mPKv"){WrapperScope::kScenario, ""};
    calls.Fired();
    return Injected("mount");
  }
  return RealThinMount(source, target, fstype, flags, data);
}

absl::StatusOr<struct statvfs> RealFstatvfs(const FileDescriptor &) asm(
    "__real__ZN7bedrock15BackingFstatvfsERKNS_14FileDescriptorE");
absl::StatusOr<struct statvfs> WrapFstatvfs(const FileDescriptor &fd) asm(
    "__wrap__ZN7bedrock15BackingFstatvfsERKNS_14FileDescriptorE");
absl::StatusOr<struct statvfs> WrapFstatvfs(const FileDescriptor &fd) {
  if (FailsNow("fstatvfs")) {
    [[gnu::section("dcfs_wrappers"), gnu::used]] static constinit WrapperCalls
        calls asm(
            "__dcfs_wrapper_calls_"
            "_ZN7bedrock15BackingFstatvfsERKNS_14FileDescriptorE"){
            WrapperScope::kScenario, ""};
    calls.Fired();
    return Injected("fstatvfs");
  }
  return RealFstatvfs(fd);
}
// NOLINTEND(misc-use-internal-linkage)

namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::ElementsAre;
using ::testing::HasSubstr;

// What a child reports by its exit status.
constexpr int kAsExpected = 0;
constexpr int kNotTheFault = 1;
constexpr int kNotBack = 2;
constexpr int kSetupFailed = 3;
// chosen: the shift of a child's exit status in its wait status (wait(2),
// WEXITSTATUS).
constexpr int kExitStatusShift = 8;

// What a caller's place is: its mount namespace's /proc inode, its root's
// device and inode, and its working directory.
struct Place {
  ino_t ns = 0;
  dev_t root_dev = 0;
  ino_t root_ino = 0;
  std::string cwd;
  friend bool operator==(const Place &, const Place &) = default;
};
absl::StatusOr<Place> Here() {
  ASSIGN_OR_RETURN(struct stat ns,
                   BackingFstatat(DirFd::kCwd, "/proc/thread-self/ns/mnt"));
  ASSIGN_OR_RETURN(struct stat root, BackingFstatat(DirFd::kCwd, "/"));
  ASSIGN_OR_RETURN(std::string cwd, syscalls::getcwd());
  return Place{.ns = ns.st_ino,
               .root_dev = root.st_dev,
               .root_ino = root.st_ino,
               .cwd = std::move(cwd)};
}

// A call to fail, how many of its calls succeed first, and whether the
// caller is back in its namespace, at its root and in its directory after
// the failure.
struct Case {
  std::string_view call;
  int skip;
  bool back;
};

constexpr Case kCases[] = {
    // Before the unshare: the caller's namespace, root, directory and /proc
    // fd directory.
    {.call = "openat", .skip = 0, .back = true},
    {.call = "openat", .skip = 1, .back = true},
    {.call = "openat", .skip = 2, .back = true},
    {.call = "openat", .skip = 3, .back = true},
    {.call = "unshare", .skip = 0, .back = true},
    // In the new namespace: its own /proc file, the setns into it and the
    // propagation change, then the clone, then back.
    {.call = "openat", .skip = 4, .back = true},
    {.call = "setns", .skip = 0, .back = true},
    {.call = "mount", .skip = 0, .back = true},
    {.call = "readlinkat", .skip = 0, .back = true},
    {.call = "openat", .skip = 5, .back = true},
    {.call = "fstat", .skip = 0, .back = true},
    {.call = "fstat", .skip = 1, .back = true},
    {.call = "fstatvfs", .skip = 0, .back = true},
    {.call = "fstatvfs", .skip = 1, .back = true},
    {.call = "open_tree", .skip = 0, .back = true},
    {.call = "mount_setattr", .skip = 0, .back = true},
    {.call = "openat", .skip = 6, .back = true},
    // The return itself.
    {.call = "setns", .skip = 1, .back = false},
    {.call = "fchdir", .skip = 0, .back = false},
    {.call = "chroot", .skip = 0, .back = false},
    {.call = "fchdir", .skip = 1, .back = false},
};

// OpenMountStats's own.
constexpr Case kMountStatsCases[] = {
    {.call = "openat", .skip = 0, .back = true},
    {.call = "open_tree", .skip = 0, .back = true},
    {.call = "openat", .skip = 7, .back = true},
    {.call = "chroot", .skip = 0, .back = true},
    {.call = "openat", .skip = 8, .back = true},
};

using CloneCall = absl::StatusOr<FileDescriptor>(const FileDescriptor &);

// What a child chrooted at `root`, in its directory /sub, reports by its
// exit status after `c`'s call fails in its `clone_source`(`source`).
int CloneFailingIn(const Case &c, CloneCall &clone_source,
                   const FileDescriptor &source, const std::string &root) {
  if (!syscalls::chroot(root).ok() || !syscalls::chdir("/sub").ok()) {
    return kSetupFailed;
  }
  absl::StatusOr<Place> before = Here();
  g_fault = {.call = c.call, .skip = c.skip};
  absl::StatusOr<FileDescriptor> clone = clone_source(source);
  if (StatusToErrno(clone.status()) != EIO) return kNotTheFault;
  if (!c.back) return before.ok() ? kAsExpected : kSetupFailed;
  absl::StatusOr<Place> after = Here();
  return before.ok() && after.ok() && *after == *before ? kAsExpected
                                                        : kNotBack;
}

// Each of `cases` in a child chrooted at a directory that is no mount's root,
// in a directory below it: what ReturnTo restores differs from what setns
// gives.
void ExpectEachComesBack(std::span<const Case> cases, CloneCall &clone_source) {
  std::string root = absl::StrCat(
      ::testing::TempDir(), "/",
      ::testing::UnitTest::GetInstance()->current_test_info()->name());
  for (std::string_view dir : {"", "/proc", "/sub"}) {
    ASSERT_THAT(BackingMkdirat(DirFd::kCwd, absl::StrCat(root, dir), 0755),
                IsOk());
  }
  ASSERT_THAT(
      BackingMount("proc", absl::StrCat(root, "/proc"), "proc", 0, nullptr),
      IsOk());
  absl::Cleanup unmount = [&root] {
    EXPECT_THAT(BackingUmount2(absl::StrCat(root, "/proc"), 0), IsOk());
  };
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor source,
      BackingOpenat(DirFd::kCwd, ::testing::TempDir(), O_RDONLY | O_DIRECTORY));
  for (const Case &c : cases) {
    SCOPED_TRACE(absl::StrCat(c.call, " after ", c.skip));
    ASSERT_OK_AND_ASSIGN(pid_t child, syscalls::fork());
    if (child == 0) {
      syscalls::_exit(CloneFailingIn(c, clone_source, source, root));
    }
    int status = -1;
    ASSERT_THAT(syscalls::waitpid(child, &status, 0), IsOkAndHolds(child));
    EXPECT_EQ(status, kAsExpected << kExitStatusShift);
  }
}

TEST(CloneSourceFaultTest, EachFailureComesBack) {
  ExpectEachComesBack(kCases, CloneSource);
}

TEST(CloneSourceFaultTest, EachFailureOfTheMountStatsComesBack) {
  ExpectEachComesBack(kMountStatsCases, OpenMountStats);
}

// The text, from the mount held apart, or why there is none.
TEST(CloneSourceFaultTest, TheMountStatsOfTheHeldMountAreRead) {
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor source,
      BackingOpenat(DirFd::kCwd, ::testing::TempDir(), O_RDONLY | O_DIRECTORY));
  HeldSourceMount held(std::move(source));
  EXPECT_THAT(ReadMountStats(held),
              IsOkAndHolds(HasSubstr(" mounted on / with fstype ")));
  g_fault = {.call = "open_tree", .skip = 0};
  EXPECT_EQ(StatusToErrno(ReadMountStats(held).status()), EIO);
}

// The file tells of the clone alone, now and later, and the caller is where it
// was.
TEST(CloneSourceTest, TheMountStatsAreOfTheCloneAlone) {
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor source,
      BackingOpenat(DirFd::kCwd, ::testing::TempDir(), O_RDONLY | O_DIRECTORY));
  ASSERT_OK_AND_ASSIGN(Place before, Here());
  ASSERT_OK_AND_ASSIGN(FileDescriptor stats, OpenMountStats(source));
  EXPECT_THAT(Here(), IsOkAndHolds(before));
  auto mounts = [&]() -> absl::StatusOr<std::vector<std::string>> {
    ASSIGN_OR_RETURN(std::string text, ReadProcFile(stats));
    std::vector<std::string> points;
    for (std::string_view line :
         absl::StrSplit(text, '\n', absl::SkipEmpty())) {
      std::vector<std::string_view> words = absl::StrSplit(line, ' ');
      constexpr size_t kPoint = 4;  // "device D mounted on P with fstype T"
      if (words.front() != "device") continue;
      points.emplace_back(words.at(kPoint));
    }
    return points;
  };
  EXPECT_THAT(mounts(), IsOkAndHolds(ElementsAre("/")));
  std::string other = absl::StrCat(::testing::TempDir(), "/other");
  ASSERT_THAT(BackingMkdirat(DirFd::kCwd, other, 0755), IsOk());
  ASSERT_THAT(BackingMount("proc", other, "proc", 0, nullptr), IsOk());
  absl::Cleanup unmount = [&other] {
    EXPECT_THAT(BackingUmount2(other, 0), IsOk());
  };
  EXPECT_THAT(mounts(), IsOkAndHolds(ElementsAre("/")));
}

// The calls CloneSource makes on the backing filesystem are the opens of
// SOURCE (where its /proc link says it is) and of the clone's root, and no
// mount: its /proc, namespace, root and propagation calls are the process's
// own (docs/style.md 1.6b), which a trace of the backing, a budget of its
// calls and a fault sweep of it must not see.
TEST(CloneSourceTest, TheBackingSeesOnlySourceAndItsClone) {
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor source,
      BackingOpenat(DirFd::kCwd, ::testing::TempDir(), O_RDONLY | O_DIRECTORY));
  ASSERT_OK_AND_ASSIGN(std::string source_path,
                       syscalls::readlink(ProcFdPath(source)));
  g_backing_opens->clear();
  g_backing_mounts = 0;
  g_recording = true;
  absl::StatusOr<FileDescriptor> clone = CloneSource(source);
  g_recording = false;
  ASSERT_THAT(clone, IsOk());
  EXPECT_THAT(*g_backing_opens, ElementsAre(source_path, "."));
  EXPECT_EQ(g_backing_mounts, 0);
}

// A SOURCE whose mount cannot be asked whether it is idmapped is refused, not
// taken for one that is not: here a mount that is in no namespace.
TEST(CloneSourceTest, AMountThatCannotBeAskedForItsMappingIsRefused) {
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor source,
      BackingOpenat(DirFd::kCwd, ::testing::TempDir(), O_RDONLY | O_DIRECTORY));
  ASSERT_OK_AND_ASSIGN(SourceClones clones, CloneSourceToServe(source));
  EXPECT_EQ(clones.id_map, "");
  EXPECT_THAT(CloneSourceToServe(clones.serving),
              StatusIs(absl::StatusCode::kNotFound, HasSubstr("map ids")));
}

// The question, and each of the two clones, can fail.
TEST(CloneSourceFaultTest, EachFailureOfTheClonesToServeComesBack) {
  EXPECT_EQ(StatusToErrno(CloneSourceToServe(FileDescriptor()).status()),
            EBADF);
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor source,
      BackingOpenat(DirFd::kCwd, ::testing::TempDir(), O_RDONLY | O_DIRECTORY));
  for (int clones_before : {0, 1}) {
    SCOPED_TRACE(clones_before);
    g_fault = {.call = "open_tree", .skip = clones_before};
    EXPECT_EQ(StatusToErrno(CloneSourceToServe(source).status()), EIO);
  }
}

// One private namespace serves both clones: a second one would fail here. While
// it lives, its copy of the mount table keeps what is unmounted meanwhile.
TEST(CloneSourceTest, TheClonesToServeAreMadeInOneNamespace) {
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor source,
      BackingOpenat(DirFd::kCwd, ::testing::TempDir(), O_RDONLY | O_DIRECTORY));
  g_fault = {.call = "unshare", .skip = 1};
  EXPECT_THAT(CloneSourceToServe(source), IsOk());
  EXPECT_EQ(g_fault.skip, 0);
  g_fault = {};
}

// The clone for dcfs's own reads differs from the other by noatime alone: it
// refuses no less, and follows a noatime SOURCE.
TEST(CloneSourceTest, TheNoAtimeCloneHasTheSourcesOtherFlags) {
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor source,
      BackingOpenat(DirFd::kCwd, ::testing::TempDir(), O_RDONLY | O_DIRECTORY));
  ASSERT_OK_AND_ASSIGN(FileDescriptor clone, CloneSource(source));
  ASSERT_OK_AND_ASSIGN(FileDescriptor no_atime, CloneSourceNoAtime(source));
  ASSERT_OK_AND_ASSIGN(struct statvfs of_source, BackingFstatvfs(source));
  ASSERT_OK_AND_ASSIGN(struct statvfs of_clone, BackingFstatvfs(clone));
  ASSERT_OK_AND_ASSIGN(struct statvfs of_no_atime, BackingFstatvfs(no_atime));
  EXPECT_EQ(of_clone.f_flag, of_source.f_flag);
  constexpr uint64_t kAccessTimeRule = ST_RELATIME | ST_NODIRATIME | ST_NOATIME;
  EXPECT_EQ(of_no_atime.f_flag & kAccessTimeRule, ST_NOATIME);
  EXPECT_EQ(of_no_atime.f_flag | kAccessTimeRule,
            of_source.f_flag | kAccessTimeRule);
}

}  // namespace
}  // namespace dcfs
