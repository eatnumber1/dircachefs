// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The wrappers the flight recorder needs (uname, pthread_sigmask, signalfd and
// pidfd_send_signal) and the daemon's signal handlers need (sigaction) of
// bedrock/syscalls.h, which dcfs/syscalls_test.cc has the others of.
// include-cleaner attributes sigset_t to this header, not <signal.h>.
#include <bits/types/sigset_t.h>
#include <fcntl.h>
// include-cleaner looks for the SIG* macros in <signal.h>, not <csignal>.
// NOLINTNEXTLINE(modernize-deprecated-headers): the macros' header
#include <signal.h>
// WIFSIGNALED and WTERMSIG: misc-include-cleaner attributes the POSIX macros to
// this C header (docs/style.md, "A POSIX macro").
// NOLINTNEXTLINE(modernize-deprecated-headers): the macros are defined here.
#include <stdlib.h>
#include <sys/poll.h>
#include <sys/resource.h>
#include <sys/signalfd.h>
#include <sys/socket.h>
#include <sys/utsname.h>

#include <cerrno>
#include <cstdint>
#include <string>

#include "absl/cleanup/cleanup.h"
#include "absl/status/status_matchers.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/syscalls_process.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;

// The signal goes to the process the descriptor names, which is not the
// caller's; a descriptor that is not a pidfd is EBADF, a signal the kernel does
// not know EINVAL.
TEST(SyscallsWrapperTest, PidfdSendSignalSignalsTheProcessThePidfdNames) {
  ASSERT_OK_AND_ASSIGN(auto pair,
                       syscalls::socketpair(AF_UNIX, SOCK_STREAM, 0));
  auto &[mine, other] = pair;
  ASSERT_OK_AND_ASSIGN(pid_t child, syscalls::fork());
  if (child == 0) {
    mine.Close().IgnoreError();  // else it keeps the read below from EOF
    char byte = 0;
    BackingRead(other, &byte, 1).IgnoreError();  // blocks until killed
    syscalls::_exit(0);
  }
  ASSERT_OK_AND_ASSIGN(FileDescriptor pidfd, syscalls::pidfd_open(child));
  EXPECT_THAT(syscalls::pidfd_send_signal(pidfd, 0), IsOk());
  EXPECT_THAT(syscalls::poll(pidfd, POLLIN, 0), IsOkAndHolds(0));
  ASSERT_THAT(syscalls::pidfd_send_signal(pidfd, SIGKILL), IsOk());
  EXPECT_THAT(syscalls::poll(pidfd, POLLIN, -1), IsOkAndHolds(POLLIN));
  int wait_status = 0;
  EXPECT_THAT(syscalls::waitpid(child, &wait_status, 0), IsOkAndHolds(child));
  EXPECT_TRUE(WIFSIGNALED(wait_status));
  EXPECT_EQ(WTERMSIG(wait_status), SIGKILL);
  EXPECT_EQ(StatusToErrno(syscalls::pidfd_send_signal(mine, 0)), EBADF);
  ASSERT_OK_AND_ASSIGN(FileDescriptor self,
                       syscalls::pidfd_open(syscalls::getpid()));
  EXPECT_EQ(StatusToErrno(syscalls::pidfd_send_signal(self, -1)), EINVAL);
}

// uname(2) and /proc/sys/kernel/osrelease are the same field of the kernel
// (`uname -r` and the file print it).
TEST(SyscallsWrapperTest, UnameReleaseIsTheKernelsOsrelease) {
  ASSERT_OK_AND_ASSIGN(struct utsname names, syscalls::uname());
  ASSERT_OK_AND_ASSIGN(std::string osrelease,
                       ReadFileToString("/proc/sys/kernel/osrelease"));
  EXPECT_EQ(std::string(names.release) + "\n", osrelease);
}

// A blocked signal waits to be read from the descriptor, one structure per
// signal; a `how` the kernel does not know is EINVAL.
TEST(SyscallsWrapperTest, SignalfdReadsABlockedSignal) {
  sigset_t mask;
  sigemptyset(&mask);
  sigaddset(&mask, SIGUSR1);
  ASSERT_THAT(syscalls::pthread_sigmask(SIG_BLOCK, mask), IsOk());
  FileDescriptor fd;
  // However the test ends, SIGUSR1 is not left blocked for the tests after it,
  // nor unblocked while it is pending (the default action ends the process).
  // Made before the signalfd, so a signalfd that fails is covered too.
  absl::Cleanup restore = [&] {
    struct signalfd_siginfo discarded = {};
    if (fd.valid() && syscalls::poll(fd, POLLIN, 0).value_or(0) == POLLIN) {
      BackingRead(fd, &discarded, sizeof(discarded)).IgnoreError();
    }
    syscalls::pthread_sigmask(SIG_UNBLOCK, mask).IgnoreError();
  };
  ASSERT_OK_AND_ASSIGN(fd, syscalls::signalfd(mask));
  EXPECT_THAT(syscalls::poll(fd, POLLIN, 0), IsOkAndHolds(0));
  ASSERT_THAT(syscalls::kill(syscalls::getpid(), SIGUSR1), IsOk());
  EXPECT_THAT(syscalls::poll(fd, POLLIN, -1), IsOkAndHolds(POLLIN));
  struct signalfd_siginfo info = {};
  EXPECT_THAT(BackingRead(fd, &info, sizeof(info)), IsOkAndHolds(sizeof(info)));
  EXPECT_EQ(info.ssi_signo, static_cast<uint32_t>(SIGUSR1));
  EXPECT_EQ(StatusToErrno(syscalls::pthread_sigmask(-1, mask)), EINVAL);
  EXPECT_THAT(syscalls::pthread_sigmask(SIG_UNBLOCK, mask), IsOk());
}

// pthread_sigmask_old changes the mask as pthread_sigmask does and returns
// the one it replaced; a `how` the kernel does not know is EINVAL.
TEST(SyscallsWrapperTest, PthreadSigmaskOldReturnsTheReplacedMask) {
  sigset_t usr1;
  sigemptyset(&usr1);
  sigaddset(&usr1, SIGUSR1);
  ASSERT_OK_AND_ASSIGN(sigset_t before,
                       syscalls::pthread_sigmask_old(SIG_BLOCK, usr1));
  absl::Cleanup restore = [&before] {
    syscalls::pthread_sigmask(SIG_SETMASK, before).IgnoreError();
  };
  EXPECT_EQ(sigismember(&before, SIGUSR1), 0);
  ASSERT_OK_AND_ASSIGN(sigset_t blocked,
                       syscalls::pthread_sigmask_old(SIG_SETMASK, before));
  EXPECT_EQ(sigismember(&blocked, SIGUSR1), 1);
  EXPECT_EQ(StatusToErrno(syscalls::pthread_sigmask_old(-1, usr1).status()),
            EINVAL);
}

// signalfd_read takes one pending signal and returns its number; a
// descriptor that is not readable fails with read's errno, and one that is
// not a signalfd, whose read returns another size, is an error too.
TEST(SyscallsWrapperTest, SignalfdReadTakesOnePendingSignal) {
  sigset_t mask;
  sigemptyset(&mask);
  sigaddset(&mask, SIGUSR2);
  ASSERT_OK_AND_ASSIGN(sigset_t before,
                       syscalls::pthread_sigmask_old(SIG_BLOCK, mask));
  FileDescriptor fd;
  // As in SignalfdReadsABlockedSignal: never unblocked while pending.
  absl::Cleanup restore = [&] {
    if (fd.valid() && syscalls::poll(fd, POLLIN, 0).value_or(0) == POLLIN) {
      syscalls::signalfd_read(fd).IgnoreError();
    }
    syscalls::pthread_sigmask(SIG_SETMASK, before).IgnoreError();
  };
  ASSERT_OK_AND_ASSIGN(fd, syscalls::signalfd(mask));
  ASSERT_THAT(syscalls::kill(syscalls::getpid(), SIGUSR2), IsOk());
  EXPECT_THAT(syscalls::signalfd_read(fd), IsOkAndHolds(SIGUSR2));
  EXPECT_THAT(syscalls::poll(fd, POLLIN, 0), IsOkAndHolds(0));

  ASSERT_OK_AND_ASSIGN(FileDescriptor write_only,
                       BackingOpenat(DirFd::kCwd, "/dev/null", O_WRONLY));
  EXPECT_EQ(StatusToErrno(syscalls::signalfd_read(write_only).status()), EBADF);
  ASSERT_OK_AND_ASSIGN(FileDescriptor counter, syscalls::eventfd(1));
  EXPECT_FALSE(syscalls::signalfd_read(counter).ok());
}

void DoNothing(int) {}

// sigaction sets the handler, with no flags (no SA_RESTART) and nothing more
// blocked while it runs, and sigaction_handler reports it; a signal number
// the kernel does not know is EINVAL for both.
TEST(SyscallsWrapperTest, SigactionSetsTheHandlerWithoutFlags) {
  absl::Cleanup restore = [] {
    EXPECT_THAT(syscalls::sigaction(SIGUSR1, SIG_DFL), IsOk());
  };
  EXPECT_THAT(syscalls::sigaction_handler(SIGUSR1), IsOkAndHolds(SIG_DFL));
  ASSERT_THAT(syscalls::sigaction(SIGUSR1, DoNothing), IsOk());
  EXPECT_THAT(syscalls::sigaction_handler(SIGUSR1), IsOkAndHolds(DoNothing));
  struct sigaction now = {};
  ASSERT_EQ(::sigaction(SIGUSR1, nullptr, &now), 0);
  // glibc adds SA_RESTORER, its signal trampoline (sigaction(2)), which no
  // header of the C library names; none of the flags a caller chooses.
  // SA_RESETHAND is an int's sign bit, so the flags are looked at unsigned.
  EXPECT_EQ(static_cast<unsigned int>(now.sa_flags) &
                (SA_RESTART | SA_SIGINFO | SA_NODEFER | SA_RESETHAND |
                 SA_ONSTACK | SA_NOCLDSTOP | SA_NOCLDWAIT),
            0U);
  for (int sig = 1; sig < SIGRTMIN; ++sig) {
    EXPECT_EQ(sigismember(&now.sa_mask, sig), 0) << sig;
  }
  ASSERT_THAT(syscalls::sigaction(SIGUSR1, SIG_IGN), IsOk());
  EXPECT_THAT(syscalls::sigaction_handler(SIGUSR1), IsOkAndHolds(SIG_IGN));
  EXPECT_EQ(StatusToErrno(syscalls::sigaction(-1, SIG_DFL)), EINVAL);
  EXPECT_EQ(StatusToErrno(syscalls::sigaction_handler(-1).status()), EINVAL);
}

// No descriptor number is free under a limit of 0, so the kernel refuses with
// EMFILE; the limit is put back whatever the test does.
TEST(SyscallsWrapperTest, SignalfdFailsWithEmfileWhenNoDescriptorIsFree) {
  ASSERT_OK_AND_ASSIGN(struct rlimit saved, syscalls::getrlimit(RLIMIT_NOFILE));
  absl::Cleanup restore = [&] {
    syscalls::setrlimit(RLIMIT_NOFILE, saved).IgnoreError();
  };
  ASSERT_THAT(syscalls::setrlimit(RLIMIT_NOFILE,
                                  {.rlim_cur = 0, .rlim_max = saved.rlim_max}),
              IsOk());
  sigset_t mask;
  sigemptyset(&mask);
  sigaddset(&mask, SIGUSR1);
  EXPECT_EQ(StatusToErrno(syscalls::signalfd(mask).status()), EMFILE);
}

}  // namespace
}  // namespace dcfs
