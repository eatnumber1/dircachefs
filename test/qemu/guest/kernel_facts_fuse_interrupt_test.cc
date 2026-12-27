// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What the kernel does with FUSE_INTERRUPT, seen by a server of the test's
// own (fusewire/testonly/raw_fuse.h): a caller (a child of the test) blocks in
// a STATFS of the mount, a signal ends its wait, and the server reads and
// answers by hand. The signal is SIGSTOP: not fatal, so the caller's wait for
// the reply goes on after the interrupt is queued (fs/fuse/dev.c:
// request_wait_answer), and the child stops only after the reply. Every wait
// is for an event: the device's poll and read, and a pidfd. Linux v7.3-rc7;
// the functions named are the same at v6.18 and v6.12.
#include <bits/types/sigset_t.h>
#include <fcntl.h>
#include <linux/fuse.h>
#include <sched.h>
// include-cleaner looks for the SIG* macros in <signal.h>, not <csignal>.
// NOLINTNEXTLINE(modernize-deprecated-headers): the macros' header
#include <signal.h>
#include <sys/poll.h>
#include <sys/ptrace.h>
#include <sys/socket.h>
#include <sys/wait.h>

#include <array>
#include <bit>
#include <cerrno>
#include <csignal>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <variant>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/container/fixed_array.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/syscalls_process.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "bedrock/testonly/process.h"
#include "fusewire/fuse_wire.h"
#include "fusewire/testonly/raw_fuse.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/guest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;

// The bit an INTERRUPT's unique has over its request's, and an interrupt's
// reply has over the request's (fs/fuse/dev.c:FUSE_INT_REQ_BIT).
constexpr uint64_t kInterruptBit = 1;

// A caller, a child of the test, whose one STATFS of the mount is the request
// the tests interrupt.
struct Caller {
  pid_t pid = 0;
  FileDescriptor pidfd;
};

absl::StatusOr<Caller> StartCaller(const RawFuse &fuse) {
  ASSIGN_OR_RETURN(
      FileDescriptor root,
      BackingOpenat(DirFd::kCwd, fuse.mountpoint(), O_PATH | O_DIRECTORY));
  ASSIGN_OR_RETURN(pid_t pid, syscalls::fork());
  if (pid == 0) {
    BackingFstatfs(root).status().IgnoreError();
    syscalls::_exit(0);
  }
  Caller caller;
  caller.pid = pid;
  ASSIGN_OR_RETURN(caller.pidfd, syscalls::pidfd_open(pid));
  return caller;
}

// Ends the child, which stopped when its request was answered, and reaps it.
void Reap(const Caller &caller) {
  EXPECT_THAT(syscalls::pidfd_send_signal(caller.pidfd, SIGKILL), IsOk());
  int status = 0;
  EXPECT_THAT(syscalls::waitpid(caller.pid, &status, 0), IsOk());
  EXPECT_TRUE(WIFSIGNALED(status)) << DescribeWaitStatus(status);
}

// A mount whose INIT is answered, a caller blocked in its STATFS, and, once
// ReadTheStatfs has run, the STATFS's header.
struct Interrupted {
  std::unique_ptr<RawFuse> fuse;
  Caller caller;
  RequestHeader statfs;
};

absl::StatusOr<RequestHeader> HeaderOf(const std::string &message) {
  ASSIGN_OR_RETURN(
      DecodedRequest decoded,
      DecodeDeviceMessage(std::span(message.data(), message.size()),
                          SessionState::kInitialized));
  return decoded.header;
}

// The next message of the device, waited for, and its header: for a test
// that says what comes first, which nothing here answers meanwhile.
absl::StatusOr<RequestHeader> NextHeader(RawFuse &fuse) {
  std::optional<std::string> message = fuse.Next();
  if (!message.has_value()) {
    return absl::InternalError("the connection ended before a message");
  }
  return HeaderOf(*message);
}

// Mounts, answers INIT, and starts a caller; its request has not been read.
// INIT is the one message that comes first, so it is read by Next and taken.
absl::StatusOr<Interrupted> StartInterruptTest(std::string_view name) {
  Interrupted t;
  ASSIGN_OR_RETURN(t.fuse, RawFuse::Mount(name, {}));
  std::optional<std::string> init = t.fuse->Next();
  if (!init.has_value()) return absl::InternalError("no INIT");
  t.fuse->Take(*std::move(init));
  ASSIGN_OR_RETURN(t.caller, StartCaller(*t.fuse));
  return t;
}

// Reads the caller's STATFS, which must be the next message: its caller is
// then blocked in it.
absl::Status ReadTheStatfs(Interrupted &t) {
  ASSIGN_OR_RETURN(t.statfs, NextHeader(*t.fuse));
  if (t.statfs.opcode != FUSE_STATFS) {
    return absl::FailedPreconditionError("the next message is not a STATFS");
  }
  return absl::OkStatus();
}

// Stops the caller.
absl::Status Stop(const Caller &caller) {
  return syscalls::pidfd_send_signal(caller.pidfd, SIGSTOP);
}

// Waits until the device is readable, and reads what it has: the message must
// be an INTERRUPT of `target`.
void ExpectInterruptOf(RawFuse &fuse, uint64_t target) {
  std::optional<std::string> message = fuse.Next();
  if (!message.has_value()) {
    ADD_FAILURE() << "the connection ended before an INTERRUPT";
    return;
  }
  absl::StatusOr<DecodedRequest> decoded = DecodeDeviceMessage(
      std::span<const char>(*message), SessionState::kInitialized);
  if (!decoded.ok()) {
    ADD_FAILURE() << decoded.status();
    return;
  }
  EXPECT_EQ(decoded->header.opcode, uint32_t{FUSE_INTERRUPT});
  // The unique has FUSE_INT_REQ_BIT, and names the request interrupted in
  // the body too.
  EXPECT_EQ(decoded->header.unique, target | kInterruptBit);
  EXPECT_EQ(decoded->header.nodeid, 0u);
  const auto *interrupt = std::get_if<InterruptRequest>(&decoded->body);
  if (interrupt == nullptr) {
    ADD_FAILURE() << "not decoded as an INTERRUPT";
    return;
  }
  EXPECT_EQ(interrupt->target, target);
}

// The device has no message (a non-blocking read, which fails with EAGAIN
// when the interrupt lists and the queue are empty:
// fs/fuse/dev.c:fuse_dev_do_read).
void ExpectNothingReadable(const RawFuse &fuse) {
  EXPECT_THAT(syscalls::poll(fuse.device(), POLLIN, 0), IsOkAndHolds(0));
  absl::FixedArray<char> buffer(kReadBuffer);
  absl::StatusOr<size_t> n =
      BackingRead(fuse.device(), buffer.data(), buffer.size());
  EXPECT_EQ(StatusToErrno(n.status()), EAGAIN);
}

// (i) A signal to a caller blocked in a request queues FUSE_INTERRUPT:
// fs/fuse/dev.c:request_wait_answer sets FR_INTERRUPTED and, for a request
// the server has read (FR_SENT), calls queue_interrupt. fuse_read_interrupt
// writes it: the request's unique with FUSE_INT_REQ_BIT set, and the
// request's unique in the body.
TEST(KernelFactsFuseInterruptTest, ASignalQueuesAnInterruptOfTheRequest) {
  ASSERT_OK_AND_ASSIGN(Interrupted t, StartInterruptTest("interrupt_queued"));
  ASSERT_THAT(ReadTheStatfs(t), IsOk());
  ASSERT_THAT(Stop(t.caller), IsOk());
  // The next message is the interrupt: the wait for it is the device's poll.
  ExpectInterruptOf(*t.fuse, t.statfs.unique);
  t.fuse->SendStatfs(t.statfs.unique);
  Reap(t.caller);
}

// (ii) Once the reply is written, no INTERRUPT of the request is readable,
// though it was queued before: fuse_dev_do_write calls fuse_request_end,
// which sets FR_FINISHED and, for an interrupted request, takes it off the
// interrupt list (list_del_init of intr_entry). A queue_interrupt that
// races with it sees FR_FINISHED after adding, and takes it off again
// (fuse_dev_queue_interrupt). The write returns after fuse_request_end, so
// a read after it cannot see the interrupt.
TEST(KernelFactsFuseInterruptTest, AfterTheReplyNoInterruptIsReadable) {
  ASSERT_OK_AND_ASSIGN(Interrupted t, StartInterruptTest("interrupt_replied"));
  ASSERT_THAT(ReadTheStatfs(t), IsOk());
  ASSERT_THAT(Stop(t.caller), IsOk());
  // The interrupt is queued once the device is readable, which nothing else
  // makes it (the poll is the wait; the interrupt is not read).
  ASSERT_THAT(syscalls::poll(t.fuse->device(), POLLIN, -1),
              IsOkAndHolds(POLLIN));
  t.fuse->SendStatfs(t.statfs.unique);
  ExpectNothingReadable(*t.fuse);
  Reap(t.caller);
}

// (iii) A signal to a caller whose request the server has not read queues no
// interrupt yet: request_wait_answer queues one only for an FR_SENT
// request, and fuse_dev_do_read, which sets FR_SENT, queues one itself if
// FR_INTERRUPTED is already set. So the first message read is the request,
// and the INTERRUPT of it is the next, whichever of the two ran first.
TEST(KernelFactsFuseInterruptTest, TheInterruptComesAfterItsRequestIsRead) {
  ASSERT_OK_AND_ASSIGN(Interrupted t, StartInterruptTest("interrupt_unread"));
  // The request is pending once the device is readable: the caller is in it.
  ASSERT_THAT(syscalls::poll(t.fuse->device(), POLLIN, -1),
              IsOkAndHolds(POLLIN));
  ASSERT_THAT(Stop(t.caller), IsOk());
  absl::StatusOr<RequestHeader> first = NextHeader(*t.fuse);
  ASSERT_THAT(first, IsOk());
  EXPECT_EQ(first->opcode, uint32_t{FUSE_STATFS});
  ExpectInterruptOf(*t.fuse, first->unique);
  t.fuse->SendStatfs(first->unique);
  Reap(t.caller);
}

// (iv) A reply to the INTERRUPT with EAGAIN makes the kernel queue it again,
// the server's way to say the request is not ready to be interrupted:
// fuse_dev_do_write, for a reply with FUSE_INT_REQ_BIT, calls
// queue_interrupt on EAGAIN (and sets no_interrupt on ENOSYS).
TEST(KernelFactsFuseInterruptTest, AnEagainReplyQueuesTheInterruptAgain) {
  ASSERT_OK_AND_ASSIGN(Interrupted t, StartInterruptTest("interrupt_eagain"));
  ASSERT_THAT(ReadTheStatfs(t), IsOk());
  ASSERT_THAT(Stop(t.caller), IsOk());
  ExpectInterruptOf(*t.fuse, t.statfs.unique);
  ExpectNothingReadable(*t.fuse);
  t.fuse->Fail(t.statfs.unique | kInterruptBit, ReplyError::Of<EAGAIN>());
  ExpectInterruptOf(*t.fuse, t.statfs.unique);
  t.fuse->SendStatfs(t.statfs.unique);
  ExpectNothingReadable(*t.fuse);
  Reap(t.caller);
}

// ---------------------------------------------------------------------------
// Which signals make the kernel queue a FUSE_INTERRUPT, what a waiting
// caller's /proc/TID/status says of them, who the request names, and what a
// deadly signal after a harmless one does (F3068). The caller is SCHED_FIFO on
// the one CPU the test is pinned to: once pidfd_send_signal or tgkill returns,
// the woken caller has run, queued what it queues and slept on, so /proc and
// the device show the end of the kernel's work on the signal, with no wait for
// a time. A caller the signal did not wake is still in S (interruptible); one
// it woke is in D, the killable wait of fs/fuse/dev.c:request_wait_answer.
// ---------------------------------------------------------------------------

constexpr uint64_t Bit(int sig) { return uint64_t{1} << (sig - 1); }

void CatchOne(int) {}

// What the caller does before its request, and which thread makes it.
struct CallerSetup {
  std::vector<int> handled;
  bool restart = false;  // SA_RESTART for the handled ones
  std::vector<int> ignored;
  std::vector<int> blocked;
  bool traced = false;             // PTRACE_TRACEME: the test is the tracer
  bool idle_thread = false;        // a second thread, idle in a read
  bool thread_calls = false;       // the second thread makes the request
  bool new_pid_namespace = false;  // the caller is below the server's
  // What the idle thread does when the test writes a byte to its pipe.
  enum class OnCue { kNothing, kExitGroup, kExec };
  OnCue on_cue = OnCue::kNothing;
};

// What the caller's exit status says of its STATFS.
constexpr int kStatfsWorked = 20;
constexpr int kStatfsInterrupted = 21;
constexpr int kStatfsFailed = 22;
constexpr int kSetupFailed = 23;
// The exit status of the idle thread that exits the whole process on its cue.
constexpr int kCueExit = 24;
constexpr int kFifoPriority = 1;

int ExitCodeOf(const absl::Status &status) {
  if (status.ok()) return kStatfsWorked;
  return StatusToErrno(status) == EINTR ? kStatfsInterrupted : kStatfsFailed;
}

// The idle thread's cue: the process ends or execs from this thread, which
// ends the others (kernel/exit.c:do_group_exit and fs/exec.c:de_thread go
// through zap_other_threads: a pending SIGKILL for each).
void ActOnCue(CallerSetup::OnCue cue) {
  if (cue == CallerSetup::OnCue::kExitGroup) syscalls::_exit(kCueExit);
  if (cue == CallerSetup::OnCue::kExec) {
    std::string argv[] = {"true"};
    // Returns only if the exec failed.
    syscalls::execv("/bin/true", argv).IgnoreError();
    syscalls::_exit(kSetupFailed);
  }
}

// A thread that sleeps in a read of a pipe: a signal that takes it ends the
// read, and it goes back; a byte written is its cue.
[[noreturn]] void IdleLoop(const FileDescriptor &quiet,
                           CallerSetup::OnCue on_cue) {
  char byte = 0;
  while (true) {
    absl::StatusOr<size_t> got = BackingRead(quiet, &byte, sizeof(byte));
    if (got.ok() && *got == sizeof(byte)) ActOnCue(on_cue);
  }
}

// Makes CatchOne the handler of `sig`, with SA_RESTART or without it. glibc's
// signal(3) is BSD's: SA_RESTART; the flags read back say which it is.
absl::Status Catch(int sig, bool restart) {
  if (restart) {
    if (::signal(sig, CatchOne) == SIG_ERR) {
      return InternalErrorBuilder() << "signal(" << sig << ") failed";
    }
  } else {
    RETURN_IF_ERROR(syscalls::sigaction(sig, CatchOne));
  }
  struct sigaction now = {};
  if (::sigaction(sig, nullptr, &now) != 0 ||
      ((now.sa_flags & SA_RESTART) != 0) != restart) {
    return InternalErrorBuilder()
           << "the handler of " << sig << " does not have the flags asked for";
  }
  return absl::OkStatus();
}

absl::Status Block(const std::vector<int> &signals) {
  sigset_t blocked;
  sigemptyset(&blocked);
  for (int sig : signals) sigaddset(&blocked, sig);
  return syscalls::pthread_sigmask(SIG_BLOCK, blocked);
}

absl::Status TraceMe() {
  if (::ptrace(PTRACE_TRACEME, 0, nullptr, nullptr) != 0) {
    return InternalErrorBuilder() << "ptrace(PTRACE_TRACEME) failed";
  }
  return absl::OkStatus();
}

// The caller's setup: its scheduling, then its dispositions.
absl::Status PrepareCaller(const CallerSetup &setup) {
  RETURN_IF_ERROR(syscalls::sched_setscheduler(0, SCHED_FIFO, kFifoPriority));
  for (int sig : setup.handled) RETURN_IF_ERROR(Catch(sig, setup.restart));
  for (int sig : setup.ignored) {
    RETURN_IF_ERROR(syscalls::sigaction(sig, SIG_IGN));
  }
  RETURN_IF_ERROR(Block(setup.blocked));
  if (setup.traced) RETURN_IF_ERROR(TraceMe());
  return absl::OkStatus();
}

// Ends the process with the setup's failure code unless `status` is OK.
void ExitUnlessOk(const absl::Status &status) {
  if (status.ok()) return;
  syscalls::_exit(kSetupFailed);
}

pid_t ForkOrExit() {
  absl::StatusOr<pid_t> pid = syscalls::fork();
  if (pid.ok()) return *pid;
  syscalls::_exit(kSetupFailed);
}

// Runs in the forked caller. Never returns.
[[noreturn]] void CallerMain(const CallerSetup &setup,
                             const FileDescriptor &root,
                             const FileDescriptor &ready,
                             const FileDescriptor &quiet) {
  ExitUnlessOk(PrepareCaller(setup));
  auto request = [&]() -> int {
    constexpr char kReady = 'r';
    BackingWrite(ready, &kReady, sizeof(kReady)).IgnoreError();
    return ExitCodeOf(BackingFstatfs(root).status());
  };
  if (setup.thread_calls) {
    std::thread caller([&] { syscalls::_exit(request()); });
    caller.detach();
    IdleLoop(quiet, setup.on_cue);
  }
  if (setup.idle_thread) {
    std::thread idle([&] { IdleLoop(quiet, setup.on_cue); });
    idle.detach();
  }
  syscalls::_exit(request());
}

// The caller below the server's pid namespace: a launcher, whose child is the
// init of a namespace of its own (pid 1, which a signal with a default action
// cannot end), whose child is the caller. Never returns.
[[noreturn]] void LaunchInPidNamespace(const CallerSetup &setup,
                                       const FileDescriptor &root,
                                       const FileDescriptor &ready,
                                       const FileDescriptor &quiet) {
  ExitUnlessOk(syscalls::unshare(CLONE_NEWPID));
  pid_t init = ForkOrExit();
  if (init == 0) {
    pid_t caller = ForkOrExit();
    if (caller == 0) CallerMain(setup, root, ready, quiet);
    int status = 0;
    syscalls::waitpid(caller, &status, 0).IgnoreError();
    syscalls::_exit(0);
  }
  int status = 0;
  syscalls::waitpid(init, &status, 0).IgnoreError();
  syscalls::_exit(0);
}

// A running caller: the child of the test (the caller, or its launcher), and
// a pidfd of it.
struct SignalCaller {
  pid_t launched = 0;
  FileDescriptor pidfd;
  FileDescriptor quiet_write;  // never written; its read end is the idle read
};

// Pins the calling thread, and so every process it forks, to the first CPU: so
// that a FIFO process the test starts has run, up to its first sleep, before
// the test runs on. The mask is the array of 64-bit words sched_setaffinity(2)
// documents (CPU_SET indexes by a variable, which -Wunsafe-buffer-usage
// refuses).
absl::Status PinToFirstCpu() {
  std::array<uint64_t, sizeof(cpu_set_t) / sizeof(uint64_t)> words = {};
  words.front() = 1;
  return syscalls::sched_setaffinity(0, std::bit_cast<cpu_set_t>(words));
}

// Starts the caller of `setup` in a STATFS of `mountpoint`, and waits until it
// has written that it is about to make it; as FIFO on the one CPU it is then
// blocked in the request, which the test reads next.
absl::StatusOr<SignalCaller> StartSignalCaller(const CallerSetup &setup,
                                               const std::string &mountpoint) {
  ASSIGN_OR_RETURN(FileDescriptor root, BackingOpenat(DirFd::kCwd, mountpoint,
                                                      O_PATH | O_DIRECTORY));
  ASSIGN_OR_RETURN(auto ready, syscalls::socketpair(AF_UNIX, SOCK_STREAM, 0));
  ASSIGN_OR_RETURN(auto quiet, syscalls::socketpair(AF_UNIX, SOCK_STREAM, 0));
  ASSIGN_OR_RETURN(pid_t pid, syscalls::fork());
  if (pid == 0 && setup.new_pid_namespace) {
    LaunchInPidNamespace(setup, root, ready.second, quiet.first);
  }
  if (pid == 0) CallerMain(setup, root, ready.second, quiet.first);
  // The ends that are the child's: a child that dies in its setup then ends
  // the parent's read of `ready`, which would otherwise hang.
  ready.second.Close().IgnoreError();
  quiet.first.Close().IgnoreError();
  SignalCaller caller;
  caller.launched = pid;
  ASSIGN_OR_RETURN(caller.pidfd, syscalls::pidfd_open(pid));
  caller.quiet_write = std::move(quiet.second);
  char byte = 0;
  ASSIGN_OR_RETURN(size_t said, BackingRead(ready.first, &byte, sizeof(byte)));
  if (said != sizeof(byte)) {
    return InternalErrorBuilder() << "the caller ended before its request";
  }
  return caller;
}

// What /proc/TID/status says of the signals of a thread.
struct ProcSignals {
  uint64_t pending = 0;         // SigPnd: the thread's own
  uint64_t shared_pending = 0;  // ShdPnd: the process's
  uint64_t blocked = 0;         // SigBlk
  uint64_t ignored = 0;         // SigIgn
  uint64_t caught = 0;          // SigCgt
  pid_t tracer = 0;             // TracerPid
};

// The hex masks of the status, by the name of their line.
struct MaskField {
  std::string_view name;
  uint64_t ProcSignals::*member;
};
constexpr MaskField kMaskFields[] = {
    {.name = "SigPnd", .member = &ProcSignals::pending},
    {.name = "ShdPnd", .member = &ProcSignals::shared_pending},
    {.name = "SigBlk", .member = &ProcSignals::blocked},
    {.name = "SigIgn", .member = &ProcSignals::ignored},
    {.name = "SigCgt", .member = &ProcSignals::caught},
};

// One line of the status, `name: value`, into `found`.
absl::Status ReadStatusLine(std::string_view line, ProcSignals &found) {
  std::pair<std::string_view, std::string_view> field =
      absl::StrSplit(line, absl::MaxSplits(':', 1));
  std::string_view value = absl::StripAsciiWhitespace(field.second);
  for (const MaskField &mask : kMaskFields) {
    if (field.first == mask.name &&
        !absl::SimpleHexAtoi(value, &(found.*mask.member))) {
      return InternalErrorBuilder() << "bad " << field.first << ": " << value;
    }
  }
  if (field.first == "TracerPid" && !absl::SimpleAtoi(value, &found.tracer)) {
    return InternalErrorBuilder() << "bad TracerPid: " << value;
  }
  return absl::OkStatus();
}

absl::StatusOr<ProcSignals> ReadSignals(pid_t tid) {
  ASSIGN_OR_RETURN(std::string text,
                   ReadFileToString(absl::StrCat("/proc/", tid, "/status")));
  ProcSignals found;
  for (std::string_view line : absl::StrSplit(text, '\n')) {
    RETURN_IF_ERROR(ReadStatusLine(line, found));
  }
  return found;
}

// The state letter of /proc/TID/stat: S asleep and signalable, D in an
// uninterruptible or killable sleep, R runnable, T stopped.
absl::StatusOr<char> StateOf(pid_t tid) {
  ASSIGN_OR_RETURN(std::string text,
                   ReadFileToString(absl::StrCat("/proc/", tid, "/stat")));
  size_t close = text.rfind(") ");
  if (close == std::string::npos || close + 2 >= text.size()) {
    return InternalErrorBuilder() << "a stat line with no state: " << text;
  }
  return text[close + 2];
}

// What the test sees once the kernel is done with a signal.
struct Seen {
  char state = '?';
  ProcSignals signals;
  bool interrupt_queued = false;
};

absl::StatusOr<Seen> Look(const RawFuse &fuse, pid_t tid) {
  Seen seen;
  ASSIGN_OR_RETURN(seen.state, StateOf(tid));
  ASSIGN_OR_RETURN(seen.signals, ReadSignals(tid));
  ASSIGN_OR_RETURN(short events, syscalls::poll(fuse.device(), POLLIN, 0));
  seen.interrupt_queued = events != 0;
  return seen;
}

// What a signal does to a caller blocked in a request the server has read.
struct Outcome {
  // The signal woke the caller: it is in the killable wait (D), where it
  // queued the interrupt; one it did not wake is in S.
  bool woken = false;
  // SigPnd and ShdPnd, restricted to the signal and SIGKILL.
  uint64_t thread_pending = 0;
  uint64_t process_pending = 0;
};

// Reaps the caller's launcher (the caller itself when it has none) and
// returns its wait status; a traced caller's stops are passed.
int WaitForEnd(pid_t pid) {
  int status = 0;
  do {
    EXPECT_THAT(syscalls::waitpid(pid, &status, 0), IsOk());
  } while (WIFSTOPPED(status));
  return status;
}

// Ends the caller whatever it is doing: the reply to a request it is still
// in lets it go, then SIGKILL ends it, stopped or not.
void End(RawFuse &fuse, const SignalCaller &caller, uint64_t unique) {
  fuse.SendStatfs(unique);
  EXPECT_THAT(syscalls::pidfd_send_signal(caller.pidfd, SIGKILL), IsOk());
  WaitForEnd(caller.launched);
}

// The signals whose default action ends the program (signal(7): Term and
// Core; stop, ignore and continue are the rest), the real-time ones included.
constexpr uint64_t FatalByDefault() {
  uint64_t mask = 0;
  for (int sig : {SIGHUP,    SIGINT,  SIGQUIT, SIGILL,    SIGTRAP, SIGABRT,
                  SIGBUS,    SIGFPE,  SIGKILL, SIGUSR1,   SIGSEGV, SIGUSR2,
                  SIGPIPE,   SIGALRM, SIGTERM, SIGSTKFLT, SIGXCPU, SIGXFSZ,
                  SIGVTALRM, SIGPROF, SIGIO,   SIGPWR,    SIGSYS}) {
    mask |= Bit(sig);
  }
  // Every signal from 32 to 64: glibc keeps 32 and 33 for itself and calls
  // 34 SIGRTMIN, but the kernel treats all of them alike.
  constexpr int kFirstRealTime = 32;
  constexpr int kLastSignal = 64;
  for (int sig = kFirstRealTime; sig <= kLastSignal; ++sig) mask |= Bit(sig);
  return mask;
}

// Whether the status of a caller shows a signal that ends it once the call
// returns: SIGKILL, or a pending signal that is not blocked, ignored or caught
// and whose default action ends the program. Only for a program nobody
// traces: a tracer decides at the signal-delivery-stop.
bool DeadlyFromStatus(const ProcSignals &signals) {
  uint64_t pending = signals.pending | signals.shared_pending;
  if (signals.tracer != 0) return (pending & Bit(SIGKILL)) != 0;
  uint64_t fatal =
      FatalByDefault() & ~signals.blocked & ~signals.ignored & ~signals.caught;
  return (pending & (fatal | Bit(SIGKILL))) != 0;
}

// Answers the request, so that the caller returns to user mode, and says
// whether a signal ends it there (killed, or killed with a core dump); not
// whether it exits, stops or, traced, stops for its tracer. Then ends it.
bool Dies(RawFuse &fuse, const SignalCaller &caller, uint64_t unique) {
  fuse.SendStatfs(unique);
  absl::StatusOr<syscalls::WaitIdResult> first =
      syscalls::waitid(caller.launched, WEXITED | WSTOPPED | WNOWAIT);
  EXPECT_THAT(first, IsOk());
  bool died =
      first.ok() && (first->code == CLD_KILLED || first->code == CLD_DUMPED);
  EXPECT_THAT(syscalls::pidfd_send_signal(caller.pidfd, SIGKILL), IsOk());
  WaitForEnd(caller.launched);
  return died;
}

// A mount, a caller set up as `setup` blocked in a STATFS the server has
// read. `tid` is the thread the request names.
struct Waiting {
  absl_nonnull std::unique_ptr<RawFuse> fuse;
  SignalCaller caller;
  RequestHeader statfs;
  pid_t tid = 0;
};

absl::StatusOr<Waiting> Wait(std::string_view name, const CallerSetup &setup) {
  RETURN_IF_ERROR(PinToFirstCpu());
  Waiting w;
  ASSIGN_OR_RETURN(w.fuse, RawFuse::Mount(name, {}));
  std::optional<std::string> init = w.fuse->Next();
  if (!init.has_value()) return InternalErrorBuilder() << "no INIT";
  w.fuse->Take(*std::move(init));
  ASSIGN_OR_RETURN(w.caller, StartSignalCaller(setup, w.fuse->mountpoint()));
  ASSIGN_OR_RETURN(w.statfs, NextHeader(*w.fuse));
  if (w.statfs.opcode != FUSE_STATFS) {
    return FailedPreconditionErrorBuilder()
           << "the next message is not a STATFS";
  }
  w.tid = static_cast<pid_t>(w.statfs.pid);
  return w;
}

// Answers the request and expects the process to end, killed by `sig`, as the
// status said it would (DeadlyFromStatus).
void ExpectKilledAtTheReply(Waiting &w, const ProcSignals &signals, int sig) {
  EXPECT_TRUE(DeadlyFromStatus(signals));
  w.fuse->SendStatfs(w.statfs.unique);
  int status = WaitForEnd(w.caller.launched);
  EXPECT_TRUE(WIFSIGNALED(status)) << DescribeWaitStatus(status);
  EXPECT_EQ(WTERMSIG(status), sig);
}

struct SignalCase {
  std::string_view name;
  CallerSetup setup;
  int signal = 0;
  Outcome expected;
};

// The interesting bits of the masks.
uint64_t Interest(uint64_t mask, int sig) {
  return mask & (Bit(sig) | Bit(SIGKILL));
}

// Sends the case's signal to its caller and checks what the kernel did, and
// that the status says the truth about whether the signal ends the caller.
Seen ExpectSignalCase(const SignalCase &c) {
  SCOPED_TRACE(c.name);
  absl::StatusOr<Waiting> w = Wait(absl::StrCat("signal_", c.name), c.setup);
  if (!w.ok()) {
    ADD_FAILURE() << w.status();
    return Seen{};
  }
  EXPECT_NE(w->tid, 0);
  EXPECT_THAT(syscalls::pidfd_send_signal(w->caller.pidfd, c.signal), IsOk());
  absl::StatusOr<Seen> seen = Look(*w->fuse, w->tid);
  if (!seen.ok()) {
    ADD_FAILURE() << seen.status();
    return Seen{};
  }
  EXPECT_EQ(seen->state, c.expected.woken ? 'D' : 'S');
  EXPECT_EQ(seen->interrupt_queued, c.expected.woken);
  EXPECT_EQ(Interest(seen->signals.pending, c.signal),
            c.expected.thread_pending);
  EXPECT_EQ(Interest(seen->signals.shared_pending, c.signal),
            c.expected.process_pending);
  if (c.expected.woken) ExpectInterruptOf(*w->fuse, w->statfs.unique);
  EXPECT_EQ(Dies(*w->fuse, w->caller, w->statfs.unique),
            DeadlyFromStatus(seen->signals));
  return *seen;
}

// (v) A signal that wakes the caller queues FUSE_INTERRUPT, and one that does
// not wake it queues nothing: a signal that is ignored, blocked, or SIGCONT
// with its default action (ignored) leaves the caller asleep in the
// interruptible wait (state S); any other (a handled one, with or without
// SA_RESTART, SIGTSTP and SIGSTOP, a deadly one) wakes it, it sets
// FR_INTERRUPTED, queues the interrupt (request_wait_answer) and sleeps on
// in the killable wait (state D).
TEST(KernelFactsFuseInterruptTest, WhichSignalsQueueAnInterrupt) {
  CallerSetup handles;
  handles.handled = {SIGUSR1, SIGTERM};
  CallerSetup restarts = handles;
  restarts.restart = true;
  CallerSetup ignores;
  ignores.ignored = {SIGUSR2, SIGTERM};
  CallerSetup blocks;
  blocks.blocked = {SIGUSR1, SIGTERM};
  auto expect = [](bool woken, uint64_t thread, uint64_t process) {
    return Outcome{
        .woken = woken, .thread_pending = thread, .process_pending = process};
  };
  SignalCase cases[] = {
      {.name = "handled",
       .setup = handles,
       .signal = SIGUSR1,
       .expected = expect(true, 0, Bit(SIGUSR1))},
      {.name = "handled_restart",
       .setup = restarts,
       .signal = SIGUSR1,
       .expected = expect(true, 0, Bit(SIGUSR1))},
      {.name = "tstp",
       .setup = {},
       .signal = SIGTSTP,
       .expected = expect(true, 0, Bit(SIGTSTP))},
      {.name = "stop",
       .setup = {},
       .signal = SIGSTOP,
       .expected = expect(true, 0, Bit(SIGSTOP))},
      {.name = "cont",
       .setup = {},
       .signal = SIGCONT,
       .expected = expect(false, 0, 0)},
      {.name = "ignored",
       .setup = ignores,
       .signal = SIGUSR2,
       .expected = expect(false, 0, 0)},
      {.name = "blocked",
       .setup = blocks,
       .signal = SIGUSR1,
       .expected = expect(false, 0, Bit(SIGUSR1))},
      {.name = "term_ignored",
       .setup = ignores,
       .signal = SIGTERM,
       .expected = expect(false, 0, 0)},
      {.name = "term_blocked",
       .setup = blocks,
       .signal = SIGTERM,
       .expected = expect(false, 0, Bit(SIGTERM))},
      {.name = "term_handled",
       .setup = handles,
       .signal = SIGTERM,
       .expected = expect(true, 0, Bit(SIGTERM))},
      {.name = "term",
       .setup = {},
       .signal = SIGTERM,
       .expected = expect(true, Bit(SIGKILL), Bit(SIGTERM))},
      {.name = "kill",
       .setup = {},
       .signal = SIGKILL,
       .expected = expect(true, Bit(SIGKILL), Bit(SIGKILL))},
      // A real-time signal ends the program by default like SIGTERM.
      {.name = "rt",
       .setup = {},
       .signal = SIGRTMIN,
       .expected = expect(true, Bit(SIGKILL), Bit(SIGRTMIN))},
      // A core-dumping signal is not turned into a pending SIGKILL.
      {.name = "quit",
       .setup = {},
       .signal = SIGQUIT,
       .expected = expect(true, 0, Bit(SIGQUIT))},
  };
  for (const SignalCase &c : cases) ExpectSignalCase(c);
}

// A caller that is traced: a fatal signal is not turned into a pending SIGKILL
// for it (kernel/signal.c:complete_signal needs `!p->ptrace`), because the
// tracer decides at the signal-delivery-stop whether the program gets the
// signal at all. So SigPnd shows no SIGKILL for a SIGTERM, TracerPid shows the
// tracer, and nothing in the status says whether the tracer will pass it on.
// SIGKILL is the one a tracer cannot hold back.
TEST(KernelFactsFuseInterruptTest,
     ATracedCallerIsNotMarkedDeadlyByAFatalSignal) {
  CallerSetup traced;
  traced.traced = true;
  Seen term = ExpectSignalCase({.name = "traced_term",
                                .setup = traced,
                                .signal = SIGTERM,
                                .expected = {.woken = true,
                                             .thread_pending = 0,
                                             .process_pending = Bit(SIGTERM)}});
  EXPECT_EQ(term.signals.tracer, syscalls::getpid());
  Seen kill = ExpectSignalCase({.name = "traced_kill",
                                .setup = traced,
                                .signal = SIGKILL,
                                .expected = {.woken = true,
                                             .thread_pending = Bit(SIGKILL),
                                             .process_pending = Bit(SIGKILL)}});
  EXPECT_EQ(kill.signals.tracer, syscalls::getpid());
}

// The thread of a process that is not `tid`.
absl::StatusOr<pid_t> OtherThread(pid_t tgid, pid_t tid) {
  ASSIGN_OR_RETURN(std::vector<std::string> tasks,
                   ListDirectory(absl::StrCat("/proc/", tgid, "/task")));
  for (const std::string &task : tasks) {
    pid_t other = 0;
    if (absl::SimpleAtoi(task, &other) && other != tid) return other;
  }
  return NotFoundErrorBuilder() << "no other thread of " << tgid;
}

// A caller with a second thread, idle in a read, that handles two signals.
CallerSetup TwoThreads() {
  CallerSetup two;
  two.handled = {SIGUSR1, SIGUSR2};
  two.idle_thread = true;
  return two;
}

// A signal sent to the process goes to the caller's thread when that is the
// one the kernel picks (the one asked for, if it wants the signal:
// complete_signal), and to another when the caller already has a signal
// pending: wants_signal is false for it, so the caller is not woken again and
// no second interrupt is queued; the other thread takes the second signal and,
// with it, every signal pending for the process.
TEST(KernelFactsFuseInterruptTest,
     ASecondSignalToTheProcessGoesToTheOtherThread) {
  absl::StatusOr<Waiting> w = Wait("threads_process", TwoThreads());
  ASSERT_THAT(w, IsOk());
  EXPECT_EQ(w->tid, w->caller.launched) << "the caller is the leader";
  ASSERT_THAT(syscalls::pidfd_send_signal(w->caller.pidfd, SIGUSR1), IsOk());
  ExpectInterruptOf(*w->fuse, w->statfs.unique);
  ASSERT_THAT(syscalls::pidfd_send_signal(w->caller.pidfd, SIGUSR2), IsOk());
  absl::StatusOr<Seen> seen = Look(*w->fuse, w->tid);
  ASSERT_THAT(seen, IsOk());
  EXPECT_EQ(seen->state, 'D');
  EXPECT_FALSE(seen->interrupt_queued);
  EXPECT_EQ(seen->signals.shared_pending, 0u) << "the other thread took both";
  End(*w->fuse, w->caller, w->statfs.unique);
}

// A signal sent to the other thread alone does not wake the caller.
TEST(KernelFactsFuseInterruptTest,
     ASignalToTheOtherThreadAloneDoesNotWakeTheCaller) {
  absl::StatusOr<Waiting> w = Wait("threads_other", TwoThreads());
  ASSERT_THAT(w, IsOk());
  ASSERT_OK_AND_ASSIGN(pid_t other, OtherThread(w->caller.launched, w->tid));
  ASSERT_EQ(::tgkill(w->caller.launched, other, SIGUSR1), 0);
  absl::StatusOr<Seen> seen = Look(*w->fuse, w->tid);
  ASSERT_THAT(seen, IsOk());
  EXPECT_EQ(seen->state, 'S');
  EXPECT_FALSE(seen->interrupt_queued);
  EXPECT_EQ(seen->signals.shared_pending, 0u);
  End(*w->fuse, w->caller, w->statfs.unique);
}

// A signal sent to the caller's own thread is that thread's pending (SigPnd),
// and the process's (ShdPnd) has none.
TEST(KernelFactsFuseInterruptTest, ASignalToTheCallersThreadIsItsOwnPending) {
  absl::StatusOr<Waiting> w = Wait("threads_own", TwoThreads());
  ASSERT_THAT(w, IsOk());
  ASSERT_EQ(::tgkill(w->caller.launched, w->tid, SIGUSR1), 0);
  absl::StatusOr<Seen> seen = Look(*w->fuse, w->tid);
  ASSERT_THAT(seen, IsOk());
  EXPECT_EQ(seen->state, 'D');
  EXPECT_TRUE(seen->interrupt_queued);
  EXPECT_EQ(seen->signals.pending, Bit(SIGUSR1));
  EXPECT_EQ(seen->signals.shared_pending, 0u);
  ExpectInterruptOf(*w->fuse, w->statfs.unique);
  End(*w->fuse, w->caller, w->statfs.unique);
}

// A deadly signal sent to the other thread alone is a pending SIGKILL for
// every thread, the caller's included.
TEST(KernelFactsFuseInterruptTest,
     ADeadlySignalToTheOtherThreadMarksTheCaller) {
  CallerSetup plain_two;
  plain_two.idle_thread = true;
  absl::StatusOr<Waiting> w = Wait("threads_deadly_other", plain_two);
  ASSERT_THAT(w, IsOk());
  ASSERT_OK_AND_ASSIGN(pid_t other, OtherThread(w->caller.launched, w->tid));
  ASSERT_EQ(::tgkill(w->caller.launched, other, SIGTERM), 0);
  absl::StatusOr<Seen> seen = Look(*w->fuse, w->tid);
  ASSERT_THAT(seen, IsOk());
  EXPECT_EQ(seen->state, 'D');
  EXPECT_TRUE(seen->interrupt_queued);
  EXPECT_EQ(Interest(seen->signals.pending, SIGTERM), Bit(SIGKILL));
  ExpectInterruptOf(*w->fuse, w->statfs.unique);
  ExpectKilledAtTheReply(*w, seen->signals, SIGTERM);
}

// When the second thread makes the request, the request names that thread's
// id, and /proc/TID/status is its status.
TEST(KernelFactsFuseInterruptTest, TheRequestOfASecondThreadNamesItsTid) {
  CallerSetup second;
  second.thread_calls = true;
  absl::StatusOr<Waiting> w = Wait("threads_second_calls", second);
  ASSERT_THAT(w, IsOk());
  EXPECT_NE(w->tid, w->caller.launched);
  ASSERT_THAT(syscalls::pidfd_send_signal(w->caller.pidfd, SIGTERM), IsOk());
  absl::StatusOr<Seen> seen = Look(*w->fuse, w->tid);
  ASSERT_THAT(seen, IsOk());
  EXPECT_EQ(seen->state, 'D');
  EXPECT_EQ(Interest(seen->signals.pending, SIGTERM), Bit(SIGKILL));
  EXPECT_EQ(Interest(seen->signals.shared_pending, SIGTERM), Bit(SIGTERM));
  ExpectInterruptOf(*w->fuse, w->statfs.unique);
  ExpectKilledAtTheReply(*w, seen->signals, SIGTERM);
}

// SIGQUIT to a caller with a second thread: a core-dumping signal is not a
// pending SIGKILL there either (complete_signal skips the fan-out for it), yet
// it ends the whole process at the reply.
TEST(KernelFactsFuseInterruptTest, SigquitToAProcessOfTwoThreadsIsNotMarked) {
  CallerSetup plain_two;
  plain_two.idle_thread = true;
  absl::StatusOr<Waiting> w = Wait("threads_quit", plain_two);
  ASSERT_THAT(w, IsOk());
  ASSERT_THAT(syscalls::pidfd_send_signal(w->caller.pidfd, SIGQUIT), IsOk());
  absl::StatusOr<Seen> seen = Look(*w->fuse, w->tid);
  ASSERT_THAT(seen, IsOk());
  EXPECT_EQ(seen->state, 'D');
  EXPECT_TRUE(seen->interrupt_queued);
  EXPECT_EQ(seen->signals.pending & Bit(SIGKILL), 0u);
  EXPECT_EQ(seen->signals.shared_pending & Bit(SIGQUIT), Bit(SIGQUIT));
  ExpectInterruptOf(*w->fuse, w->statfs.unique);
  ExpectKilledAtTheReply(*w, seen->signals, SIGQUIT);
}

// Another thread's exit_group, or its execve, ends the thread that waits: the
// kernel makes a pending SIGKILL of it for each other thread
// (kernel/signal.c:zap_other_threads), so the waiting caller is woken, queues
// its INTERRUPT, and shows SIGKILL in SigPnd; it is held until the reply, and
// then the process ends with the exit status asked for, or runs the new
// program, which is not a signal's death.
TEST(KernelFactsFuseInterruptTest,
     AnotherThreadsExitGroupOrExecMarksTheCaller) {
  using OnCue = CallerSetup::OnCue;
  for (OnCue cue : {OnCue::kExitGroup, OnCue::kExec}) {
    SCOPED_TRACE(cue == OnCue::kExitGroup ? "exit_group" : "execve");
    CallerSetup two;
    two.idle_thread = true;
    two.on_cue = cue;
    absl::StatusOr<Waiting> w = Wait(
        cue == OnCue::kExitGroup ? "threads_exit_group" : "threads_exec", two);
    ASSERT_THAT(w, IsOk());
    constexpr char kCue = 'c';
    ASSERT_THAT(BackingWrite(w->caller.quiet_write, &kCue, sizeof(kCue)),
                IsOk());
    absl::StatusOr<Seen> seen = Look(*w->fuse, w->tid);
    ASSERT_THAT(seen, IsOk());
    EXPECT_EQ(seen->state, 'D');
    EXPECT_TRUE(seen->interrupt_queued);
    EXPECT_EQ(seen->signals.pending & Bit(SIGKILL), Bit(SIGKILL));
    EXPECT_TRUE(DeadlyFromStatus(seen->signals));
    ExpectInterruptOf(*w->fuse, w->statfs.unique);
    EXPECT_THAT(syscalls::poll(w->caller.pidfd, POLLIN, 0), IsOkAndHolds(0))
        << "held until the reply";
    w->fuse->SendStatfs(w->statfs.unique);
    int status = WaitForEnd(w->caller.launched);
    ASSERT_TRUE(WIFEXITED(status)) << DescribeWaitStatus(status);
    EXPECT_EQ(WEXITSTATUS(status), cue == OnCue::kExitGroup ? kCueExit : 0);
  }
}

// A tracer decides whether a traced caller's deadly signal acts: the signal is
// not a pending SIGKILL (ATracedCallerIsNotMarkedDeadlyByAFatalSignal), and at
// the reply the tracee stops in the signal-delivery-stop, where the tracer
// either suppresses it (the caller goes on and finishes its call) or passes it
// on (it is killed by it).
TEST(KernelFactsFuseInterruptTest, ATracerDecidesWhetherItsCallersSignalActs) {
  for (bool pass_on : {false, true}) {
    SCOPED_TRACE(pass_on ? "the tracer passes SIGTERM on"
                         : "the tracer drops it");
    CallerSetup traced;
    traced.traced = true;
    absl::StatusOr<Waiting> w =
        Wait(pass_on ? "traced_passes" : "traced_drops", traced);
    ASSERT_THAT(w, IsOk());
    ASSERT_THAT(syscalls::pidfd_send_signal(w->caller.pidfd, SIGTERM), IsOk());
    ExpectInterruptOf(*w->fuse, w->statfs.unique);
    w->fuse->SendStatfs(w->statfs.unique);
    int stopped = 0;
    ASSERT_THAT(syscalls::waitpid(w->caller.launched, &stopped, 0), IsOk());
    ASSERT_TRUE(WIFSTOPPED(stopped)) << DescribeWaitStatus(stopped);
    EXPECT_EQ(WSTOPSIG(stopped), SIGTERM) << "signal-delivery-stop";
    ASSERT_EQ(::ptrace(PTRACE_CONT, w->caller.launched, nullptr,
                       pass_on ? SIGTERM : 0),
              0);
    int status = WaitForEnd(w->caller.launched);
    if (pass_on) {
      ASSERT_TRUE(WIFSIGNALED(status)) << DescribeWaitStatus(status);
      EXPECT_EQ(WTERMSIG(status), SIGTERM);
    } else {
      ASSERT_TRUE(WIFEXITED(status)) << DescribeWaitStatus(status);
      EXPECT_EQ(WEXITSTATUS(status), kStatfsWorked);
    }
  }
}

// An INTERRUPT with no signal pending: a tracer's PTRACE_INTERRUPT wakes the
// caller as a signal does (it is not a signal: SigPnd and ShdPnd are empty),
// and the caller queues its INTERRUPT. What the status says is "nothing
// deadly" (a tracer is there, and no SIGKILL), so it is the go-on case; the
// freezer wakes a waiting caller the same way (TIF_SIGPENDING with no signal).
TEST(KernelFactsFuseInterruptTest, AnInterruptWithNoSignalPendingIsNotDeadly) {
  CallerSetup plain;
  absl::StatusOr<Waiting> w = Wait("interrupt_no_signal", plain);
  ASSERT_THAT(w, IsOk());
  pid_t pid = w->caller.launched;
  ASSERT_EQ(::ptrace(PTRACE_SEIZE, pid, nullptr, nullptr), 0);
  ASSERT_EQ(::ptrace(PTRACE_INTERRUPT, pid, nullptr, nullptr), 0);
  absl::StatusOr<Seen> seen = Look(*w->fuse, w->tid);
  ASSERT_THAT(seen, IsOk());
  EXPECT_EQ(seen->state, 'D');
  EXPECT_TRUE(seen->interrupt_queued);
  EXPECT_EQ(seen->signals.pending, 0u);
  EXPECT_EQ(seen->signals.shared_pending, 0u);
  EXPECT_EQ(seen->signals.tracer, syscalls::getpid());
  EXPECT_FALSE(DeadlyFromStatus(seen->signals));
  ExpectInterruptOf(*w->fuse, w->statfs.unique);
  // The call goes on: the reply is its result, then the tracee stops once for
  // the interrupt and, resumed, finishes.
  w->fuse->SendStatfs(w->statfs.unique);
  int stopped = 0;
  ASSERT_THAT(syscalls::waitpid(pid, &stopped, 0), IsOk());
  ASSERT_TRUE(WIFSTOPPED(stopped)) << DescribeWaitStatus(stopped);
  ASSERT_EQ(::ptrace(PTRACE_CONT, pid, nullptr, 0), 0);
  int status = WaitForEnd(pid);
  ASSERT_TRUE(WIFEXITED(status)) << DescribeWaitStatus(status);
  EXPECT_EQ(WEXITSTATUS(status), kStatfsWorked);
}

// The server learns of a signal once: the caller queues the INTERRUPT when it
// leaves its first (interruptible) wait and never again (request_wait_answer),
// so a deadly signal after a harmless one shows the server nothing new. A
// SIGKILL is marked in every thread's SigPnd, but a SIGTERM to a caller that
// already has a signal pending is not (complete_signal returns early for a
// single thread that needs no wake-up): it waits in ShdPnd. Either way the
// caller is held in its request, in an uninterruptible wait, and ends, killed,
// at the reply.
TEST(KernelFactsFuseInterruptTest,
     ADeadlySignalAfterAHarmlessOneQueuesNothingNew) {
  for (int first : {SIGUSR1, SIGSTOP}) {
    for (int second : {SIGTERM, SIGKILL}) {
      SCOPED_TRACE(absl::StrCat("first ", first, ", then ", second));
      CallerSetup handles;
      handles.handled = {SIGUSR1};
      absl::StatusOr<Waiting> w =
          Wait(absl::StrCat("race_", first, "_", second), handles);
      ASSERT_THAT(w, IsOk());
      ASSERT_THAT(syscalls::pidfd_send_signal(w->caller.pidfd, first), IsOk());
      ExpectInterruptOf(*w->fuse, w->statfs.unique);
      // The server looks now: nothing deadly is pending.
      absl::StatusOr<Seen> before = Look(*w->fuse, w->tid);
      ASSERT_THAT(before, IsOk());
      EXPECT_EQ(before->signals.pending & Bit(SIGKILL), 0u);
      EXPECT_FALSE(before->interrupt_queued);
      // Then the signal that makes the program deadly.
      ASSERT_THAT(syscalls::pidfd_send_signal(w->caller.pidfd, second), IsOk());
      absl::StatusOr<Seen> after = Look(*w->fuse, w->tid);
      ASSERT_THAT(after, IsOk());
      EXPECT_EQ(after->state, 'D');
      EXPECT_FALSE(after->interrupt_queued) << "no second INTERRUPT";
      EXPECT_EQ(after->signals.pending & Bit(SIGKILL),
                second == SIGKILL ? Bit(SIGKILL) : 0u);
      EXPECT_EQ(after->signals.shared_pending & Bit(second), Bit(second));
      EXPECT_TRUE(DeadlyFromStatus(after->signals));
      // The program is held in its request: it ends at the reply, killed.
      EXPECT_THAT(syscalls::poll(w->caller.pidfd, POLLIN, 0), IsOkAndHolds(0));
      w->fuse->SendStatfs(w->statfs.unique);
      int status = WaitForEnd(w->caller.launched);
      ASSERT_TRUE(WIFSIGNALED(status)) << DescribeWaitStatus(status);
      EXPECT_EQ(WTERMSIG(status), second);
    }
  }
}

// An answer of ENOSYS to an INTERRUPT is "never again" (fs/fuse/dev.c:
// fuse_dev_do_write sets the connection's no_interrupt): the next caller waits
// killably from the start (request_wait_answer), so a handled signal stays
// pending and queues nothing.
TEST(KernelFactsFuseInterruptTest, AnEnosysAnswerEndsTheInterrupts) {
  CallerSetup handles;
  handles.handled = {SIGUSR1};
  absl::StatusOr<Waiting> w = Wait("interrupt_enosys", handles);
  ASSERT_THAT(w, IsOk());
  ASSERT_THAT(syscalls::pidfd_send_signal(w->caller.pidfd, SIGUSR1), IsOk());
  ExpectInterruptOf(*w->fuse, w->statfs.unique);
  w->fuse->Fail(w->statfs.unique | kInterruptBit, ReplyError::Of<ENOSYS>());
  End(*w->fuse, w->caller, w->statfs.unique);

  ASSERT_OK_AND_ASSIGN(SignalCaller next,
                       StartSignalCaller(handles, w->fuse->mountpoint()));
  ASSERT_OK_AND_ASSIGN(RequestHeader statfs, NextHeader(*w->fuse));
  ASSERT_EQ(statfs.opcode, uint32_t{FUSE_STATFS});
  EXPECT_THAT(StateOf(static_cast<pid_t>(statfs.pid)), IsOkAndHolds('D'));
  ASSERT_THAT(syscalls::pidfd_send_signal(next.pidfd, SIGUSR1), IsOk());
  absl::StatusOr<Seen> seen = Look(*w->fuse, static_cast<pid_t>(statfs.pid));
  ASSERT_THAT(seen, IsOk());
  EXPECT_EQ(seen->signals.shared_pending & Bit(SIGUSR1), Bit(SIGUSR1));
  EXPECT_FALSE(seen->interrupt_queued);
  End(*w->fuse, next, statfs.unique);
}

// A handled signal and an answer of EINTR to the interrupt: the call fails
// with EINTR whether the handler has SA_RESTART or not, and is not made
// again. (The kernel returns the server's -EINTR as the call's result, never
// -ERESTARTSYS, which is what SA_RESTART restarts.)
TEST(KernelFactsFuseInterruptTest,
     AnEintrAnswerEndsTheCallWhateverSaRestartSays) {
  for (bool restart : {false, true}) {
    SCOPED_TRACE(restart ? "SA_RESTART" : "no SA_RESTART");
    CallerSetup handles;
    handles.handled = {SIGUSR1};
    handles.restart = restart;
    absl::StatusOr<Waiting> w =
        Wait(restart ? "eintr_restart" : "eintr_plain", handles);
    ASSERT_THAT(w, IsOk());
    ASSERT_THAT(syscalls::pidfd_send_signal(w->caller.pidfd, SIGUSR1), IsOk());
    ExpectInterruptOf(*w->fuse, w->statfs.unique);
    w->fuse->Fail(w->statfs.unique, ReplyError::Of<EINTR>());
    int status = WaitForEnd(w->caller.launched);
    ASSERT_TRUE(WIFEXITED(status)) << DescribeWaitStatus(status);
    EXPECT_EQ(WEXITSTATUS(status), kStatfsInterrupted);
    ExpectNothingReadable(*w->fuse);
  }
}

// The program below: it reads directory `dir` to its end, where the second
// getdents64 is the one the test interrupts.
absl::Status ReadInterruptedOnce(const std::string &dir) {
  RETURN_IF_ERROR(syscalls::sigaction(SIGUSR1, CatchOne));
  ASSIGN_OR_RETURN(FileDescriptor fd,
                   BackingOpenat(DirFd::kCwd, dir, O_RDONLY | O_DIRECTORY));
  std::array<char, kFusePage> buffer = {};
  ASSIGN_OR_RETURN(auto first,
                   BackingGetdents64(fd, buffer.data(), buffer.size()));
  absl::Status second =
      BackingGetdents64(fd, buffer.data(), buffer.size()).status();
  ASSIGN_OR_RETURN(auto third,
                   BackingGetdents64(fd, buffer.data(), buffer.size()));
  if (first == 0 || second.ok() || StatusToErrno(second) != EINTR ||
      third != 0) {
    return InternalErrorBuilder() << "not entries, EINTR and the end";
  }
  return absl::OkStatus();
}

// A READDIR that is the device's next message once every other one before it
// is answered; not answered itself.
struct HeldReaddir {
  std::string message;
  uint64_t unique = 0;
  uint64_t offset = 0;
};

absl::StatusOr<HeldReaddir> NextReaddir(RawFuse &fuse) {
  while (std::optional<std::string> message = fuse.Next()) {
    ASSIGN_OR_RETURN(DecodedRequest request,
                     DecodeDeviceMessage(std::span<const char>(*message),
                                         SessionState::kInitialized));
    if (const auto *read = std::get_if<ReaddirRequest>(&request.body)) {
      uint64_t unique = request.header.unique;
      uint64_t offset = read->offset;
      return HeldReaddir{
          .message = *std::move(message), .unique = unique, .offset = offset};
    }
    fuse.Take(*std::move(message));
  }
  return InternalErrorBuilder() << "the connection ended before a READDIR";
}

// A signal reaches a listing as it does any request, and an answer of EINTR is
// the result of that getdents64 alone: the descriptor keeps its place, and the
// next getdents64 asks from there again.
TEST(KernelFactsFuseInterruptTest, AnEintrAnswerToAReaddirLeavesThePlace) {
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<RawFuse> fuse,
                       RawFuse::Mount("eintr_readdir", {}));
  if (std::optional<std::string> init = fuse->Next()) {
    fuse->Take(*std::move(init));
  }
  ASSERT_OK_AND_ASSIGN(pid_t pid, syscalls::fork());
  if (pid == 0) {
    ExitUnlessOk(ReadInterruptedOnce(fuse->In("d")));
    syscalls::_exit(0);
  }
  ASSERT_OK_AND_ASSIGN(FileDescriptor pidfd, syscalls::pidfd_open(pid));
  ASSERT_OK_AND_ASSIGN(HeldReaddir first, NextReaddir(*fuse));
  EXPECT_EQ(first.offset, 0u);
  fuse->Take(std::move(first.message));

  ASSERT_OK_AND_ASSIGN(HeldReaddir second, NextReaddir(*fuse));
  EXPECT_GT(second.offset, 0u);
  ASSERT_THAT(syscalls::pidfd_send_signal(pidfd, SIGUSR1), IsOk());
  ExpectInterruptOf(*fuse, second.unique);
  fuse->Fail(second.unique, ReplyError::Of<EINTR>());

  ASSERT_OK_AND_ASSIGN(HeldReaddir third, NextReaddir(*fuse));
  EXPECT_EQ(third.offset, second.offset);
  fuse->Take(std::move(third.message));
  int status = WaitForEnd(pid);
  ASSERT_TRUE(WIFEXITED(status)) << DescribeWaitStatus(status);
  EXPECT_EQ(WEXITSTATUS(status), 0);
}

// The pid a request carries is the caller's thread id in the pid namespace of
// the process that mounted (fs/fuse/req.c: pid_nr_ns(task_pid(current),
// fc->pid_ns); fs/fuse/inode.c takes fc->pid_ns from the mounting task). A
// caller in a namespace below it has the id it has there, and a /proc entry
// (/proc/PID/status says NSpid: its id here, then its own); the kernel does
// not name the INTERRUPT's pid at all (zero).
TEST(KernelFactsFuseInterruptTest, ACallerInAChildPidNamespaceHasAVisiblePid) {
  CallerSetup below;
  below.new_pid_namespace = true;
  absl::StatusOr<Waiting> w = Wait("pidns_child", below);
  ASSERT_THAT(w, IsOk());
  ASSERT_NE(w->tid, 0);
  ASSERT_OK_AND_ASSIGN(std::string status, ReadFileToString(absl::StrCat(
                                               "/proc/", w->tid, "/status")));
  // The caller is the second process of its namespace (its init is the first).
  EXPECT_THAT(status, ::testing::ContainsRegex(
                          absl::StrCat("NSpid:\t", w->tid, "\t2\n")));
  ASSERT_OK_AND_ASSIGN(FileDescriptor caller, syscalls::pidfd_open(w->tid));
  ASSERT_THAT(syscalls::pidfd_send_signal(caller, SIGTERM), IsOk());
  absl::StatusOr<Seen> seen = Look(*w->fuse, w->tid);
  ASSERT_THAT(seen, IsOk());
  EXPECT_EQ(seen->state, 'D');
  EXPECT_EQ(Interest(seen->signals.pending, SIGTERM), Bit(SIGKILL));
  ASSERT_OK_AND_ASSIGN(RequestHeader interrupt, NextHeader(*w->fuse));
  EXPECT_EQ(interrupt.opcode, uint32_t{FUSE_INTERRUPT});
  EXPECT_EQ(interrupt.pid, 0u) << "an INTERRUPT carries no pid";
  // The reply lets the caller return, and the signal ends it there.
  w->fuse->SendStatfs(w->statfs.unique);
  int ended = WaitForEnd(w->caller.launched);
  EXPECT_TRUE(WIFEXITED(ended))
      << "the launcher: " << DescribeWaitStatus(ended);
}

// The server of a mount in a pid namespace of its own, below the caller's:
// it mounts, tells the test, reads one STATFS, writes the pid it carried and
// answers it. Runs in the forked server; never returns.
[[noreturn]] void ServeOneStatfs(std::string_view name,
                                 const FileDescriptor &mounted,
                                 const FileDescriptor &result) {
  absl::StatusOr<std::unique_ptr<RawFuse>> fuse = RawFuse::Mount(name, {});
  ExitUnlessOk(fuse.status());
  std::optional<std::string> init = (*fuse)->Next();
  if (!init.has_value()) syscalls::_exit(kSetupFailed);
  (*fuse)->Take(*std::move(init));
  constexpr char kUp = 'm';
  BackingWrite(mounted, &kUp, sizeof(kUp)).IgnoreError();
  absl::StatusOr<RequestHeader> header = NextHeader(**fuse);
  ExitUnlessOk(header.status());
  uint32_t pid = header->pid;
  BackingWrite(result, &pid, sizeof(pid)).IgnoreError();
  (*fuse)->SendStatfs(header->unique);
  syscalls::_exit(0);
}

// A caller the server cannot see (the server is in a pid namespace of its
// own, below the caller's) has pid 0 in its requests, and no /proc entry in
// the server's.
TEST(KernelFactsFuseInterruptTest,
     ACallerOutsideTheServersPidNamespaceHasPidZero) {
  ASSERT_THAT(PinToFirstCpu(), IsOk());
  ASSERT_OK_AND_ASSIGN(auto mounted,
                       syscalls::socketpair(AF_UNIX, SOCK_STREAM, 0));
  ASSERT_OK_AND_ASSIGN(auto result,
                       syscalls::socketpair(AF_UNIX, SOCK_STREAM, 0));
  constexpr std::string_view kName = "pidns_invisible";
  ASSERT_OK_AND_ASSIGN(pid_t launcher, syscalls::fork());
  if (launcher == 0) {
    // The launcher: its child, the server, is the init of a new namespace.
    ExitUnlessOk(syscalls::unshare(CLONE_NEWPID));
    pid_t server = ForkOrExit();
    if (server == 0) ServeOneStatfs(kName, mounted.second, result.second);
    int status = 0;
    syscalls::waitpid(server, &status, 0).IgnoreError();
    syscalls::_exit(0);
  }
  // The ends that are the server's: its death ends the reads below.
  mounted.second.Close().IgnoreError();
  result.second.Close().IgnoreError();
  char up = 0;
  ASSERT_THAT(BackingRead(mounted.first, &up, sizeof(up)), IsOk());
  ASSERT_OK_AND_ASSIGN(
      SignalCaller caller,
      StartSignalCaller({}, absl::StrCat(TestTmp(), "/", kName)));
  uint32_t seen_pid = 1;
  ASSERT_THAT(BackingRead(result.first, &seen_pid, sizeof(seen_pid)), IsOk());
  EXPECT_EQ(seen_pid, 0u);
  int status = WaitForEnd(caller.launched);
  EXPECT_TRUE(WIFEXITED(status)) << DescribeWaitStatus(status);
  EXPECT_EQ(WEXITSTATUS(status), kStatfsWorked);
  WaitForEnd(launcher);
}

}  // namespace
}  // namespace dcfs
