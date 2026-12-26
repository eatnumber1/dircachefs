// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Only this target links the syscall fakes. Every observation is made before
// fixture teardown: real mounts, exports, descriptors and children must have
// been released by the failed function itself.
#include <fcntl.h>
#include <sched.h>
#include <sys/mount.h>  // IWYU pragma: keep (MS_* and MNT_DETACH macros)
#include <sys/poll.h>
#include <sys/socket.h>
#include <sys/types.h>

#include <cerrno>
#include <cstddef>
#include <string>
#include <string_view>

#include "absl/base/nullability.h"
#include "absl/cleanup/cleanup.h"
#include "absl/functional/function_ref.h"
#include "absl/log/log.h"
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
#include "test/qemu/guest/cthon04_test.h"
#include "test/qemu/guest/guest.h"
#include "test/qemu/guest/nfs_server.h"
#include "test/qemu/guest/rootfs_image.h"

namespace {

struct Faults {
  int fork_calls = 0;
  int fail_fork = 0;
  bool fail_passwd_write = false;
  bool short_passwd_write = false;
  bool fail_poll = false;
  bool fail_read = false;
  bool invalid_notification_event = false;
};

Faults faults;

}  // namespace

extern "C" {
pid_t __real_fork();
pid_t __wrap_fork();
pid_t __wrap_fork() {
  [[gnu::section("dcfs_wrappers"),
    gnu::used]] static constinit dcfs::WrapperCalls
      calls asm(
          "__dcfs_wrapper_calls_"
          "fork"){dcfs::WrapperScope::kSuite, ""};
  if (++faults.fork_calls == faults.fail_fork) {
    calls.Fired();
    errno = EAGAIN;
    return -1;
  }
  return __real_fork();
}

ssize_t __real_write(int fd, const void *absl_nonnull data, size_t size);
ssize_t __wrap_write(int fd, const void *absl_nonnull data, size_t size);
ssize_t __wrap_write(int fd, const void *absl_nonnull data, size_t size) {
  [[gnu::section("dcfs_wrappers"),
    gnu::used]] static constinit dcfs::WrapperCalls
      calls asm(
          "__dcfs_wrapper_calls_"
          "write"){dcfs::WrapperScope::kSuite, ""};
  if (std::string_view(static_cast<const char *>(data), size)
          .starts_with("_rpc:")) {
    if (faults.fail_passwd_write) {
      calls.Fired();
      errno = EIO;
      return -1;
    }
    if (faults.short_passwd_write) {
      calls.Fired();
      return static_cast<ssize_t>(size - 1);
    }
  }
  return __real_write(fd, data, size);
}

int __real_poll(pollfd *absl_nonnull fds, nfds_t size, int timeout);
int __wrap_poll(pollfd *absl_nonnull fds, nfds_t size, int timeout);
int __wrap_poll(pollfd *absl_nonnull fds, nfds_t size, int timeout) {
  [[gnu::section("dcfs_wrappers"),
    gnu::used]] static constinit dcfs::WrapperCalls
      calls asm(
          "__dcfs_wrapper_calls_"
          "poll"){dcfs::WrapperScope::kSuite, ""};
  if (faults.invalid_notification_event) {
    calls.Fired();
    faults.invalid_notification_event = false;
    fds[0].revents = POLLERR;
    return 1;
  }
  if (faults.fail_poll) {
    calls.Fired();
    faults.fail_poll = false;
    errno = EIO;
    return -1;
  }
  return __real_poll(fds, size, timeout);
}

ssize_t __real_read(int fd, void *absl_nonnull data, size_t size);
ssize_t __wrap_read(int fd, void *absl_nonnull data, size_t size);
ssize_t __wrap_read(int fd, void *absl_nonnull data, size_t size) {
  [[gnu::section("dcfs_wrappers"),
    gnu::used]] static constinit dcfs::WrapperCalls
      calls asm(
          "__dcfs_wrapper_calls_"
          "read"){dcfs::WrapperScope::kSuite, ""};
  if (faults.fail_read) {
    calls.Fired();
    faults.fail_read = false;
    errno = EIO;
    return -1;
  }
  return __real_read(fd, data, size);
}
}

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::AllOf;
using ::testing::AnyOf;
using ::testing::Eq;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::Not;

// Each scenario gets the same initially empty paths in the image. Do this
// only after its leak assertions: resetting the image must not mask a leak.
void ResetDebianImage() {
  faults = {};
  BackingUmount2(kDebian, MNT_DETACH).IgnoreError();
  // Successful rollback now removes the mountpoint too; successful setup
  // still leaves it for the scenario to use. Reset adopts either state.
  ASSERT_THAT(Mkdir(kDebian),
              AnyOf(IsOk(), StatusIs(absl::StatusCode::kAlreadyExists)));
  absl::Cleanup remove_mountpoint = [] {
    EXPECT_THAT(BackingUnlinkat(DirFd::kCwd, kDebian, AT_REMOVEDIR), IsOk());
  };
  ASSERT_OK_AND_ASSIGN(std::string device, RootfsDevice());
  ASSERT_THAT(BackingMount(device.c_str(), kDebian, "ext4", 0, nullptr),
              IsOk());
  absl::Cleanup unmount = [] {
    EXPECT_THAT(BackingUmount2(kDebian, 0), IsOk());
  };
  // Early failures need not have created these paths. A passwd left by a
  // faulty rollback has already failed ExpectNoPasswd before this reset.
  for (std::string_view dir : {kSrc, kMnt, kNfs, kRpcPipefs}) {
    BackingUnlinkat(DirFd::kCwd, Outside(dir), AT_REMOVEDIR).IgnoreError();
  }
  BackingUnlinkat(DirFd::kCwd, Outside("/etc/passwd"), 0).IgnoreError();
  BackingUnlinkat(DirFd::kCwd, absl::StrCat(TestTmp(), "/t"), AT_REMOVEDIR)
      .IgnoreError();
}

// InChild transports a failed expectation as a Status. Private mount and
// network namespaces keep mounts and the kernel NFS server's network state
// from one failure scenario out of the next one.
void ExpectIsolated(absl::FunctionRef<void()> scenario) {
  auto isolated = [&]() -> absl::StatusOr<std::string> {
    RETURN_IF_ERROR(syscalls::unshare(CLONE_NEWNS | CLONE_NEWNET));
    RETURN_IF_ERROR(
        BackingMount(nullptr, "/", nullptr, MS_REC | MS_PRIVATE, nullptr));
    faults = {};
    scenario();
    ResetDebianImage();
    if (testing::Test::HasFailure()) {
      return InternalErrorBuilder() << "guest scenario assertions failed";
    }
    return std::string();
  };
  EXPECT_THAT(InChild(isolated), IsOk());
}

void ExpectNoChildren() {
  ASSERT_OK_AND_ASSIGN(
      std::string children,
      ReadFileToString(
          absl::StrCat("/proc/self/task/", syscalls::getpid(), "/children")));
  EXPECT_THAT(children, IsEmpty());
}

void ExpectNoMount(std::string_view path) {
  ASSERT_OK_AND_ASSIGN(std::string mounts,
                       ReadFileToString("/proc/self/mountinfo"));
  EXPECT_THAT(mounts, Not(HasSubstr(absl::StrCat(" ", path, " "))));
}

void ExpectAbsent(std::string_view path) {
  EXPECT_THAT(BackingFstatat(DirFd::kCwd, path),
              StatusIs(absl::StatusCode::kNotFound))
      << path;
}

void ExpectNoImageDirectories() {
  // Inspect the image after EnterDebian has unmounted it, before resetting
  // it. Looking below the absent /debian mount would hide image leaks.
  constexpr std::string_view kInspect = "/cthon04-inspect";
  ASSERT_THAT(Mkdir(kInspect), IsOk());
  absl::Cleanup remove_mountpoint = [&] {
    EXPECT_THAT(BackingUnlinkat(DirFd::kCwd, kInspect, AT_REMOVEDIR), IsOk());
  };
  ASSERT_OK_AND_ASSIGN(std::string device, RootfsDevice());
  ASSERT_THAT(BackingMount(device.c_str(), kInspect, "ext4", 0, nullptr),
              IsOk());
  absl::Cleanup unmount = [&] {
    EXPECT_THAT(BackingUmount2(kInspect, 0), IsOk());
  };
  for (std::string_view dir : {kSrc, kMnt, kNfs}) {
    ExpectAbsent(absl::StrCat(kInspect, dir));
  }
}

void ExpectNoPasswd() {
  EXPECT_THAT(BackingFstatat(DirFd::kCwd, Outside("/etc/passwd")),
              StatusIs(absl::StatusCode::kNotFound));
}

void ExpectNfsdStopped() {
  // Reopen the control filesystem only after checking that StartServer
  // unmounted its copy. A missing stop must not pass as an unmounted fs.
  std::string control = Outside("/proc/fs/nfsd");
  ASSERT_THAT(BackingMount("nfsd", control, "nfsd", 0, nullptr), IsOk());
  absl::Cleanup unmount = [&] {
    EXPECT_THAT(BackingUmount2(control, 0), IsOk());
  };
  ASSERT_OK_AND_ASSIGN(std::string threads,
                       ReadFileToString(absl::StrCat(control, "/threads")));
  EXPECT_THAT(threads, Eq("0\n"));
}

TEST(Cthon04ReadinessTest, ExitBeforeReadyIsReportedAndReaped) {
  ASSERT_OK_AND_ASSIGN(auto channel,
                       syscalls::socketpair(AF_UNIX, SOCK_DGRAM, 0));
  ASSERT_OK_AND_ASSIGN(auto child,
                       Background::Fork([] {}, "exit-before-ready"));
  EXPECT_THAT(child->AwaitReady(channel.first),
              StatusIs(absl::StatusCode::kInternal,
                       HasSubstr("exited before READY=1")));
  child.reset();
  ExpectNoChildren();
}

// The child cannot exit before AwaitReady reads its datagram: after sending,
// it blocks on the peer until the owning Background stops and reaps it.
TEST(Cthon04ReadinessTest, MalformedNotificationsFailAndChildIsReaped) {
  for (std::string_view message : {"", "READY=", "READY=0", "READY=1x"}) {
    SCOPED_TRACE(message);
    ASSERT_OK_AND_ASSIGN(auto channel,
                         syscalls::socketpair(AF_UNIX, SOCK_DGRAM, 0));
    auto notify = [&] {
      channel.first.Close().IgnoreError();
      syscalls::send(channel.second, message.data(), message.size(), 0)
          .IgnoreError();
      char release = 0;
      BackingRead(channel.second, &release, sizeof(release)).IgnoreError();
    };
    ASSERT_OK_AND_ASSIGN(auto child,
                         Background::Fork(notify, "malformed-ready"));
    EXPECT_THAT(child->AwaitReady(channel.first),
                StatusIs(absl::StatusCode::kInternal, HasSubstr("kReady")));
    child.reset();
    ExpectNoChildren();
  }
}

TEST(Cthon04ReadinessTest, PollAndReadErrorsKeepErrnoAndReleaseChild) {
  for (bool fail_poll : {true, false}) {
    ASSERT_OK_AND_ASSIGN(auto channel,
                         syscalls::socketpair(AF_UNIX, SOCK_DGRAM, 0));
    auto notify = [&] {
      channel.first.Close().IgnoreError();
      constexpr std::string_view kReady = "READY=1";
      syscalls::send(channel.second, kReady.data(), kReady.size(), 0)
          .IgnoreError();
      char release = 0;
      BackingRead(channel.second, &release, sizeof(release)).IgnoreError();
    };
    ASSERT_OK_AND_ASSIGN(auto child,
                         Background::Fork(notify, "ready-io-error"));
    faults.fail_poll = fail_poll;
    faults.fail_read = !fail_poll;
    EXPECT_THAT(StatusToErrno(child->AwaitReady(channel.first)), Eq(EIO));
    child.reset();
    ExpectNoChildren();
  }
}

TEST(Cthon04ReadinessTest, UnexpectedNotificationEventFailsAndReapsChild) {
  ASSERT_OK_AND_ASSIGN(auto channel,
                       syscalls::socketpair(AF_UNIX, SOCK_DGRAM, 0));
  auto wait = [&] {
    channel.first.Close().IgnoreError();
    char release = 0;
    BackingRead(channel.second, &release, sizeof(release)).IgnoreError();
  };
  ASSERT_OK_AND_ASSIGN(auto child, Background::Fork(wait, "unexpected-event"));
  faults.invalid_notification_event = true;
  EXPECT_THAT(
      child->AwaitReady(channel.first),
      StatusIs(absl::StatusCode::kInternal, HasSubstr("events[0].revents")));
  child.reset();
  ExpectNoChildren();
}

TEST(Cthon04RollbackTest, AllDebianMountsAreReleasedOnLinkCommandFailure) {
  ExpectIsolated([] {
    // The ip command is forked only after root, proc, sys, dev and src
    // have been mounted. One failure must undo all five acquisitions.
    faults.fail_fork = 1;
    EXPECT_THAT(StatusToErrno(EnterDebian()), Eq(EAGAIN));
    faults = {};
    for (std::string_view path : {"/debian", "/debian/proc", "/debian/sys",
                                  "/debian/dev", "/debian/src"}) {
      ExpectNoMount(path);
    }
    ExpectAbsent(kDebian);
    ExpectAbsent(absl::StrCat(TestTmp(), "/t"));
    ExpectNoImageDirectories();
    ExpectNoChildren();
  });
}

TEST(Cthon04RollbackTest, PasswdWriteErrorsRemoveFileAndCloseDescriptor) {
  for (bool short_write : {false, true}) {
    ExpectIsolated([&] {
      ASSERT_THAT(EnterDebian(), IsOk());
      ASSERT_OK_AND_ASSIGN(auto before, ListDirectory("/proc/self/fd"));
      faults.fail_passwd_write = !short_write;
      faults.short_passwd_write = short_write;
      absl::Status result = AddRpcUser();
      faults = {};
      if (short_write) {
        EXPECT_THAT(result, StatusIs(absl::StatusCode::kInternal,
                                     HasSubstr("a short write")));
      } else {
        EXPECT_THAT(StatusToErrno(result), Eq(EIO));
      }
      ExpectNoPasswd();
      ASSERT_OK_AND_ASSIGN(auto after, ListDirectory("/proc/self/fd"));
      EXPECT_THAT(after, Eq(before));
    });
  }
}

TEST(Cthon04RollbackTest, NotifySocketIsRemovedAndClosedAfterPostBindFailure) {
  ExpectIsolated([] {
    ASSERT_THAT(EnterDebian(), IsOk());
    ASSERT_OK_AND_ASSIGN(auto before, ListDirectory("/proc/self/fd"));
    faults = {.fail_fork = 1};
    EXPECT_THAT(StatusToErrno(StartRpcbind().status()), Eq(EAGAIN));
    faults = {};
    EXPECT_THAT(
        BackingFstatat(DirFd::kCwd, Outside("/run/cthon04-rpcbind-ready")),
        StatusIs(absl::StatusCode::kNotFound));
    ASSERT_OK_AND_ASSIGN(auto after, ListDirectory("/proc/self/fd"));
    EXPECT_THAT(after, Eq(before));
    ExpectNoChildren();
  });
}

TEST(Cthon04RollbackTest,
     RpcbindReadinessErrorsReleaseChildSocketAndDescriptor) {
  for (bool fail_poll : {true, false}) {
    ExpectIsolated([&] {
      ASSERT_THAT(EnterDebian(), IsOk());
      ASSERT_THAT(AddRpcUser(), IsOk());
      ASSERT_OK_AND_ASSIGN(auto before, ListDirectory("/proc/self/fd"));
      faults.fail_poll = fail_poll;
      faults.fail_read = !fail_poll;
      EXPECT_THAT(StatusToErrno(StartRpcbind().status()), Eq(EIO));
      faults = {};
      ExpectNoChildren();
      EXPECT_THAT(
          BackingFstatat(DirFd::kCwd, Outside("/run/cthon04-rpcbind-ready")),
          StatusIs(absl::StatusCode::kNotFound));
      ASSERT_OK_AND_ASSIGN(auto after, ListDirectory("/proc/self/fd"));
      EXPECT_THAT(after, Eq(before));
    });
  }
}

using Cthon04FailureTest = Cthon04Test;

TEST_F(Cthon04FailureTest, EachFailedSpawnReleasesMountsAndEarlierChildren) {
  // rpcbind, statd, idmapd, nfsd's command, mountd: fail each fork once.
  // Subsequent cleanup commands can fork normally, including nfsd's stop.
  for (int failed_fork : {1, 2, 3, 4, 5}) {
    SCOPED_TRACE(failed_fork);
    ExpectIsolated([&] {
      ASSERT_THAT(EnterDebian(), IsOk());
      ASSERT_OK_AND_ASSIGN(auto before, ListDirectory("/proc/self/fd"));
      faults = {.fail_fork = failed_fork};
      EXPECT_THAT(StatusToErrno(StartServer(NfsVersion::kV4)), Eq(EAGAIN));
      faults = {};
      ExpectNoChildren();
      ExpectNoMount(Outside("/proc/fs/nfsd"));
      ExpectNoMount(Outside(kRpcPipefs));
      ExpectAbsent(Outside(kRpcPipefs));
      ExpectNoPasswd();
      ExpectNfsdStopped();
      ASSERT_OK_AND_ASSIGN(auto after, ListDirectory("/proc/self/fd"));
      EXPECT_THAT(after, Eq(before));
    });
  }
}

TEST_F(Cthon04FailureTest, FailedClientMountUnexportsBeforeReturning) {
  ExpectIsolated([&] {
    ASSERT_THAT(EnterDebian(), IsOk());
    LOG(INFO) << "client-mount rollback: starting server";
    ASSERT_THAT(StartServer(NfsVersion::kV4), IsOk());
    absl::Cleanup stop_server = [&] { TearDown(); };
    NfsServing serving(NfsVersion::kV4);
    // exportfs is the first fork; fail the client mount command's fork.
    faults = {.fail_fork = 2};
    LOG(INFO) << "client-mount rollback: exporting and refusing mount";
    EXPECT_THAT(StatusToErrno(serving.Serve(kSrc, 1).status()), Eq(EAGAIN));
    faults = {};
    ExpectNoMount(Outside(kNfs));
    ASSERT_OK_AND_ASSIGN(std::string exports,
                         ReadFileToString(Outside("/var/lib/nfs/etab")));
    EXPECT_THAT(exports, Not(HasSubstr(std::string(kSrc))));
  });
}

// mountd is stopped at every point of its startup: stopping it is a
// destructor's wait for its exit, which must always come.
TEST_F(Cthon04FailureTest, MountdStoppedWhileItStarts) {
  ExpectIsolated([&] {
    ASSERT_THAT(EnterDebian(), IsOk());
    ASSERT_THAT(StartServer(NfsVersion::kV4), IsOk());
    constexpr int kStartStopRounds = 60;
    for (int round = 0; round < kStartStopRounds; ++round) {
      mountd_.reset();
      ASSERT_OK_AND_ASSIGN(mountd_, StartMountd(NfsVersion::kV4));
    }
    TearDown();
  });
}

// The dcfs phase starts only once nfsd's threads are gone: nfsd keeps
// references to what it exported, and dcfs must be the backing's only user.
TEST_F(Cthon04FailureTest, DcfsIsNotStartedWhileNfsdThreadsAreUp) {
  ExpectIsolated([&] {
    ASSERT_THAT(EnterDebian(), IsOk());
    ASSERT_THAT(StartServer(NfsVersion::kV4), IsOk());
    absl::Cleanup stop_server = [&] { TearDown(); };
    EXPECT_THAT(NfsdThreads(), IsOkAndHolds(8));
    EXPECT_THAT(StartDcfs(), StatusIs(absl::StatusCode::kFailedPrecondition,
                                      HasSubstr("nfsd threads")));
    EXPECT_EQ(dcfs_, nullptr);
    ASSERT_THAT(StopNfsd(), IsOk());
    EXPECT_THAT(NfsdThreads(), IsOkAndHolds(0));
  });
}

// The cells' verdict: a lock program that ran and failed is an error naming
// it and its exit status, and a program that never ran is a different one
// (the chroot's 127), so neither passes as the other. In a private mount
// namespace like the other scenarios: the Debian image is left mounted.
TEST_F(Cthon04FailureTest, AFailingLockProgramIsAnErrorThatIsNotAMissingOne) {
  ExpectIsolated([&] {
    ASSERT_THAT(EnterDebian(), IsOk());
    // Run in a directory that does not exist, the program fails its test.
    absl::Status failed = RunLockProgram("tlock", 1, "/no-such-directory");
    EXPECT_THAT(failed,
                StatusIs(testing::_, AllOf(HasSubstr("tlock -t 1"),
                                           HasSubstr("exited with status 1"),
                                           Not(HasSubstr("status 127")))));
    EXPECT_THAT(RunLockTest(1, "/no-such-directory"),
                StatusIs(testing::_, HasSubstr("exited with status 1")));
    // A program that is not there never runs.
    EXPECT_THAT(
        RunLockProgram("no-such-build", 1, "/"),
        StatusIs(testing::_, AllOf(HasSubstr("no-such-build -t 1"),
                                   HasSubstr("exited with status 127"))));
  });
}

}  // namespace
}  // namespace dcfs
