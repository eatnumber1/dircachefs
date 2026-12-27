// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// SessionLoop's FUSE_INIT callback, which tells the waiting mount.dcfs
// wrapper that dcfs is serving, the request unique it publishes around
// each handler, and its reads of the device (one whose request was taken
// back, one that fails or is short). A fake device (FakeSource) hands out
// forged requests, and the test's handler chooses the INIT reply: the
// callback runs once, after the INIT reply was written, and never when the
// INIT is refused. And its end on a termination signal, which the wrap of
// poll(2) sends just before a wait, and the daemon's handlers of those
// signals (TerminationSignalsTest).

#include <linux/fuse.h>
#include <sys/types.h>
#include <sys/uio.h>

#include "absl/base/nullability.h"
#include "absl/status/statusor.h"

// include-cleaner attributes sigset_t to this header, not <signal.h>.
#include <bits/types/sigset_t.h>
#include <fcntl.h>
// The SIG* names: include-cleaner looks for them in <signal.h>, not
// <csignal>.
// NOLINTNEXTLINE(modernize-deprecated-headers): the names' header.
#include <signal.h>
#include <sys/poll.h>

#include <array>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <limits>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/base/log_severity.h"
#include "absl/cleanup/cleanup.h"
#include "absl/functional/any_invocable.h"
#include "absl/log/log_entry.h"
#include "absl/log/log_sink.h"
#include "absl/log/log_sink_registry.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/span_of.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/syscalls_process.h"
#include "bedrock/termination_signals.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "bedrock/testonly/wrapper_calls.h"
#include "fusewire/fuse_request.h"
#include "fusewire/fuse_wire.h"
#include "fusewire/init_choice.h"
#include "fusewire/session_loop.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::testing::ElementsAre;

// What the fake channel and the ops record, in order.
struct Script {
  // Handed out by FakeSource's reads, then ENODEV. An empty one is a
  // request the kernel
  // took back after a poll saw it (its caller was killed while it was
  // pending: test/qemu/guest/kernel_facts_test.cc:
  // AKilledCallersUnreadRequestLeavesTheDevice): the read finds the device
  // empty.
  std::deque<std::string> requests;
  std::vector<std::string> events;
  // For each read that found the device empty, whether the read was
  // "non-blocking" or "blocking". On /dev/fuse a blocking read of an empty
  // device sleeps until the next request (fs/fuse/dev.c:fuse_dev_do_read,
  // Linux v7.3-rc7), which may never come; the fake fails it with EAGAIN
  // either way so that the test ends.
  std::vector<std::string> empty_reads;
  // The loop under test, for the ops that ask it whether they were
  // interrupted, and what it answered.
  SessionLoop *loop = nullptr;
  std::vector<bool> interrupted;
  // How many of the statfs requests, first first, drain the device.
  int draining_statfs = 1;
  // How many interruption points the first draining statfs has: each
  // drains the device and asks whether the statfs was interrupted.
  int points_in_first_statfs = 1;
  // The slot SessionLoop publishes the request's unique in
  // (Context::request_unique), and what it held as each op ran.
  uint64_t slot = 0;
  std::vector<uint64_t> uniques;
  // How often the handler's AfterRequest ran.
  int after_request = 0;
  // What Interrupted() said there, outside any request, and how many of
  // `requests` were left to read then.
  std::vector<bool> interrupted_after;
  std::vector<size_t> unread_after;
  // How many pieces of work it has, each an event "work".
  int work = 0;
  // Whether a SIGTERM comes during the first.
  bool term_at_work = false;
  // The device (BeforeRun::pausing_device), which an empty read makes idle and
  // the end of the work readable again; null if it is another.
  const FileDescriptor *absl_nullable pausing = nullptr;
  bool refuse_init = false;
  // Whether each statfs drops the kernel's cached attributes of the root
  // (SessionLoop::DropAttributes), and what each drop returned.
  bool statfs_drops = false;
  std::vector<absl::Status> drops;
  // The errno the device's write of a notification fails with (0: none),
  // as the kernel's for one it refuses.
  int notify_errno = 0;
  // Whether the termination flag was set when Run returned.
  bool exited = false;
  // Whether Run found the device gone (SessionLoop::DeviceGone).
  bool device_gone = false;
  // Whether the handler wants the FORGETs first (RequestHandler::ForgetsFirst),
  // now, or once it has served a statfs.
  bool forgets_first = false;
  bool forgets_first_after_statfs = false;
  // Whether the first draining statfs sends the process SIGTERM once its
  // drain has read a request ahead.
  bool term_after_drain = false;
  // The unique a draining statfs begins its interruption points under (0:
  // its own).
  uint64_t point_unique = 0;
  // For each LOOKUP the handler served: its name as decoded, then the same
  // view read again after its interruption point drained the device.
  std::vector<std::string> lookup_names;
  // How many times the loop's Finish is called once Run has returned (the
  // daemon calls it once: main.cc).
  int finishes_after_run = 0;
  // The max_write the handler's INIT choice names.
  uint32_t init_max_write = 0;
};

// The prefix of a Script::requests entry for a read that fails (ReadFails).
constexpr std::string_view kReadFails = "read fails with errno ";

// A Script::requests entry for a read that fails with `errnum`, while more
// stays in the script.
std::string ReadFails(int errnum) { return absl::StrCat(kReadFails, errnum); }

// The entry for a read that finds the device gone, as after an unmount.
std::string DeviceGone() { return ReadFails(ENODEV); }

// The loop's device: `device` (a stand-in the loop polls and makes
// non-blocking) whose reads hand out the script's entries, then ENODEV.
class FakeSource final : public MessageSource {
 public:
  FakeSource(Script &script, const FileDescriptor &device)
      : script_(script), device_(device) {}
  const FileDescriptor &fd() const override { return device_; }
  absl::StatusOr<size_t> Read(std::span<char> buffer) override {
    // The end of the script: the device is gone, as after an unmount.
    if (script_.requests.empty()) {
      return ProducedErrnoToStatus(ENODEV, "the script's end");
    }
    std::string request = std::move(script_.requests.front());
    script_.requests.pop_front();
    if (std::string_view failure = request;
        absl::ConsumePrefix(&failure, kReadFails)) {
      int errnum = 0;
      EXPECT_TRUE(absl::SimpleAtoi(failure, &errnum)) << request;
      return ProducedErrnoToStatus(errnum, "a read the script fails");
    }
    if (request.empty()) {
      absl::StatusOr<int> flags = syscalls::fcntl<F_GETFL>(device_);
      EXPECT_THAT(flags, absl_testing::IsOk());
      bool non_blocking = flags.ok() && (*flags & O_NONBLOCK) != 0;
      script_.empty_reads.emplace_back(non_blocking ? "non-blocking"
                                                    : "blocking");
      if (script_.pausing != nullptr) {
        EXPECT_THAT(syscalls::eventfd_read(*script_.pausing), IsOk());
      }
      return ProducedErrnoToStatus(EAGAIN, "an empty device");
    }
    EXPECT_LE(request.size(), buffer.size());
    absl::c_copy(request, buffer.begin());
    return request.size();
  }

 private:
  Script &script_;
  const FileDescriptor &device_;
};

// The bit an INTERRUPT's unique, and a reply to it, has over its request's
// (fs/fuse/dev.c:FUSE_INT_REQ_BIT, Linux v7.3-rc7).
constexpr uint64_t kInterruptBit = 1;

// Records a message SessionLoop writes, as writev(2) of the device takes
// it: its count of bytes, or -1 and errno.
ssize_t FakeWritev(std::span<const struct iovec> parts, Script *script) {
  ssize_t total = 0;
  for (const struct iovec &part : parts) {
    total += static_cast<ssize_t>(part.iov_len);
  }
  const struct iovec &first = parts.front();
  EXPECT_GE(first.iov_len, sizeof(struct fuse_out_header));
  auto out = Load<struct fuse_out_header>(
      SpanOf(static_cast<const char *>(first.iov_base), first.iov_len));
  // A notification is the one write of unique 0 (include/uapi/linux/fuse.h).
  if (out.unique == 0) {
    script->events.emplace_back("notify");
    if (script->notify_errno != 0) {
      errno = script->notify_errno;
      return -1;
    }
    return total;
  }
  // EAGAIN, which no op here replies: libfuse's answer to an INTERRUPT of a
  // request it has not begun (3.18.2 lib/fuse_lowlevel.c:check_interrupt).
  if (out.error == -EAGAIN) {
    script->events.emplace_back(
        absl::StrCat("EAGAIN to ", out.unique & ~kInterruptBit));
    return total;
  }
  // EIO, which no op here replies either: the answer to a message the
  // decoder refuses.
  if (out.error == -EIO) {
    script->events.emplace_back(absl::StrCat("EIO to ", out.unique));
    return total;
  }
  // EPROTO: the answer to a refused INIT.
  if (out.error == -EPROTO) {
    script->events.emplace_back(absl::StrCat("EPROTO to ", out.unique));
    return total;
  }
  script->events.emplace_back("write");
  return total;
}

// The fake device's side of what SessionLoop writes (replies,
// notifications).
class ScriptSink final : public ReplySink {
 public:
  explicit ScriptSink(Script &script) : script_(script) {}
  absl::Status Write(std::span<const struct iovec> parts) override {
    if (FakeWritev(parts, &script_) < 0) {
      return ErrnoToStatus(errno, "fake device write");
    }
    return absl::OkStatus();
  }

 private:
  Script &script_;
};

// The handler of the requests SessionLoop hands on: a STATFS at whose
// interruption point the loop drains the device, as DirCacheFS's ops do
// through Context::interrupts, the first Script::draining_statfs times; it
// records the unique it ran under, and answers ENOENT. And a LOOKUP, whose
// name is a view into the message served: it records the name before and
// after one interruption point (Script::lookup_names), and answers ENOENT.
// The test sends no other request it hands on. Its Init records the event
// "init" and the unique it ran under, and grants what was offered (or
// refuses, with Script::refuse_init); its Destroy records the event
// "destroy".
class FakeStatfs final : public RequestHandler {
 public:
  explicit FakeStatfs(Script &script) : script_(script) {}
  void Serve(const DecodedRequest &request, ReplySink &sink) override {
    FuseRequest fr(sink, request);
    if (std::holds_alternative<ForgetRequest>(request.body) ||
        std::holds_alternative<BatchForgetRequest>(request.body)) {
      script_.events.emplace_back("forget");
      fr.ReplyNone();
      return;
    }
    script_.uniques.push_back(script_.slot);
    if (const auto *lookup = std::get_if<LookupRequest>(&request.body)) {
      script_.lookup_names.emplace_back(lookup->name);
      script_.loop->Begin(request.header.unique);
      script_.interrupted.push_back(script_.loop->Interrupted());
      script_.loop->End();
      script_.lookup_names.emplace_back(lookup->name);
      EXPECT_THAT(fr.ReplyErrno(ENOENT), IsOk());
      return;
    }
    if (script_.draining_statfs > 0) {
      --script_.draining_statfs;
      int points = std::exchange(script_.points_in_first_statfs, 1);
      script_.loop->Begin(script_.point_unique != 0 ? script_.point_unique
                                                    : request.header.unique);
      for (int i = 0; i < points; ++i) {
        script_.interrupted.push_back(script_.loop->Interrupted());
      }
      script_.loop->End();
      if (std::exchange(script_.term_after_drain, false)) {
        EXPECT_THAT(syscalls::kill(syscalls::getpid(), SIGTERM), IsOk());
      }
    }
    if (script_.statfs_drops) {
      script_.drops.push_back(script_.loop->DropAttributes(FUSE_ROOT_ID));
    }
    EXPECT_THAT(fr.ReplyErrno(ENOENT), IsOk());
    if (script_.forgets_first_after_statfs) script_.forgets_first = true;
  }
  bool ForgetsFirst() const override { return script_.forgets_first; }
  absl::StatusOr<InitChoice> Init(const InitOffer &offer) override {
    script_.events.emplace_back("init");
    script_.uniques.push_back(script_.slot);
    if (script_.refuse_init) {
      return absl::FailedPreconditionError("the test refuses the INIT");
    }
    return InitChoice{.grants = InitGrants(offer),
                      .limits = {.max_write = script_.init_max_write}};
  }
  bool AfterRequest() override {
    ++script_.after_request;
    script_.interrupted_after.push_back(script_.loop->Interrupted());
    script_.unread_after.push_back(script_.requests.size());
    if (script_.work == 0) return false;
    script_.events.emplace_back("work");
    if (std::exchange(script_.term_at_work, false)) {
      EXPECT_THAT(syscalls::kill(syscalls::getpid(), SIGTERM), IsOk());
    }
    if (--script_.work > 0) return true;
    if (script_.pausing != nullptr) {
      EXPECT_THAT(syscalls::eventfd_write(*script_.pausing, 1), IsOk());
    }
    return false;
  }
  void Destroy() override { script_.events.emplace_back("destroy"); }

 private:
  Script &script_;
};

template <typename T>
void Append(std::string &out, const T &value) {
  out.append(reinterpret_cast<const char *>(&value), sizeof(value));
}

// The kernel's uniques step by two from an even one: bit 0 marks an
// INTERRUPT (fs/fuse/dev.c:fuse_get_unique_locked, fs/fuse/fuse_dev_i.h:
// FUSE_REQ_ID_STEP and FUSE_INT_REQ_BIT, Linux v7.3-rc7), so a test of
// interrupts uses even uniques alone.
constexpr uint64_t kUniqueStep = 2;
// The unique of InitRequest().
constexpr uint64_t kInitUnique = kUniqueStep;

std::string InitRequest(uint64_t unique = kInitUnique,
                        uint32_t major = FUSE_KERNEL_VERSION,
                        uint32_t minor = FUSE_KERNEL_MINOR_VERSION) {
  struct fuse_in_header hdr = {};
  struct fuse_init_in in = {};
  in.major = major;
  in.minor = minor;
  hdr.opcode = FUSE_INIT;
  hdr.unique = unique;
  hdr.len = static_cast<uint32_t>(sizeof(hdr) + sizeof(in));
  std::string out;
  Append(out, hdr);
  Append(out, in);
  return out;
}

// A FUSE_STATFS of the root (it has no body), of unique `unique`.
std::string StatfsRequest(uint64_t unique = kInitUnique + kUniqueStep) {
  struct fuse_in_header hdr = {};
  hdr.opcode = FUSE_STATFS;
  hdr.unique = unique;
  hdr.nodeid = FUSE_ROOT_ID;
  hdr.len = static_cast<uint32_t>(sizeof(hdr));
  std::string out;
  Append(out, hdr);
  return out;
}

// A message of `opcode` on the root, of unique `unique`, whose arguments are
// `args`.
std::string RawMessage(uint32_t opcode, uint64_t unique,
                       std::string_view args) {
  struct fuse_in_header hdr = {};
  hdr.opcode = opcode;
  hdr.unique = unique;
  hdr.nodeid = FUSE_ROOT_ID;
  hdr.len = static_cast<uint32_t>(sizeof(hdr) + args.size());
  std::string out;
  Append(out, hdr);
  out.append(args);
  return out;
}

// A FUSE_LOOKUP of `name` in the root, of unique `unique`: the name with
// its terminating NUL (include/uapi/linux/fuse.h: FUSE_LOOKUP).
std::string LookupMessage(uint64_t unique, std::string_view name) {
  std::string args(name);
  args.push_back('\0');
  return RawMessage(FUSE_LOOKUP, unique, args);
}

// `message` with its header's len set to `len`.
std::string WithLen(std::string message, uint32_t len) {
  Store(std::span(message).subspan(offsetof(struct fuse_in_header, len)), len);
  return message;
}

// `message` with an extension in its header: total_extlen 1, in 8-byte
// units (include/uapi/linux/fuse.h: fuse_in_header), with no bytes added,
// so that only the field makes the decoder refuse it.
std::string WithAnExtension(std::string message) {
  constexpr uint16_t kOneUnit = 1;
  Store(
      std::span(message).subspan(offsetof(struct fuse_in_header, total_extlen)),
      kOneUnit);
  return message;
}

// The log lines at WARNING and above while it lives, each its severity's
// name, a space, then the text.
class WarningLines : public absl::LogSink {
 public:
  WarningLines() { absl::AddLogSink(this); }
  WarningLines(const WarningLines &) = delete;
  WarningLines &operator=(const WarningLines &) = delete;
  WarningLines(WarningLines &&) = delete;
  WarningLines &operator=(WarningLines &&) = delete;
  ~WarningLines() override { absl::RemoveLogSink(this); }
  void Send(const absl::LogEntry &entry) override {
    if (entry.log_severity() >= absl::LogSeverity::kWarning) {
      lines.push_back(absl::StrCat(absl::LogSeverityName(entry.log_severity()),
                                   " ", entry.text_message()));
    }
  }
  std::vector<std::string> lines;
};

// The FUSE_INTERRUPT the kernel sends for request `target`: the target's
// unique with kInterruptBit set, and the target in the body
// (fs/fuse/dev.c:fuse_read_interrupt, Linux v7.3-rc7).
std::string InterruptMessage(uint64_t target) {
  struct fuse_in_header hdr = {};
  struct fuse_interrupt_in in = {};
  in.unique = target;
  hdr.opcode = FUSE_INTERRUPT;
  hdr.unique = target | kInterruptBit;
  hdr.len = static_cast<uint32_t>(sizeof(hdr) + sizeof(in));
  std::string out;
  Append(out, hdr);
  Append(out, in);
  return out;
}

// The signals that end the session (bedrock/termination_signals.h), as SigBlk
// bits (proc(5): bit N-1 for signal N).
constexpr uint64_t kTeardownBits = (uint64_t{1} << (SIGHUP - 1)) |
                                   (uint64_t{1} << (SIGINT - 1)) |
                                   (uint64_t{1} << (SIGTERM - 1));

// The SigBlk mask of a /proc status file.
absl::StatusOr<uint64_t> BlockedSignals(std::string_view status_path) {
  ASSIGN_OR_RETURN(std::string status, ReadFileToString(status_path));
  for (std::string_view line : absl::StrSplit(status, '\n')) {
    if (absl::ConsumePrefix(&line, "SigBlk:")) {
      uint64_t mask = 0;
      if (!absl::SimpleHexAtoi(absl::StripAsciiWhitespace(line), &mask)) {
        return absl::InternalError(absl::StrCat("SigBlk: ", line));
      }
      return mask;
    }
  }
  return absl::NotFoundError(absl::StrCat("no SigBlk line in ", status_path));
}

// Every thread of the process but the caller, by tid.
absl::StatusOr<std::vector<std::string>> OtherThreads() {
  ASSIGN_OR_RETURN(std::vector<std::string> tids,
                   ListDirectory("/proc/self/task"));
  std::erase(tids, absl::StrCat(syscalls::gettid()));
  return tids;
}

// The termination flag of a run with the daemon's signal handlers set
// (BeforeRun::handle_signals); the wrapper below acts only while it is set.
TerminationFlag *g_signalled_flag = nullptr;
// How many waits without a timeout are left before the one the wrapper
// sends SIGTERM before (0: none).
int g_waits_before_term = 0;
// Whether the device is idle (BeforeRun::idle_device): a wait entered with
// the termination flag already set would then sleep for good.
bool g_idle_device = false;
// The waits without a timeout entered with the flag already set: the
// signal that ended it was spent, and the wait ends only when a request or
// an extra comes.
int g_lost_wakeups = 0;

// The signal the wrapper sends (BeforeRun::signal_before_wait).
int g_signal_before_wait = SIGTERM;
// The waits a SIGPIPE ended with EINTR (PipeDuringIdleWait).
int g_interrupted_waits = 0;

// A SIGPIPE that comes during the loop's wait, as the kernel delivers it:
// blocked, sent, then unblocked by ppoll's mask for the wait over the idle
// device, so its handler runs inside the wait, which ends with EINTR
// (fs/select.c:do_poll: a pending signal and nothing ready, Linux v7.3-rc7).
// Then the device becomes readable, for the loop's next wait. Returns the
// wait's result.
int PipeDuringIdleWait(struct pollfd *fds, nfds_t nfds) {
  absl::StatusOr<syscalls::SignalHandler> now =
      syscalls::sigaction_handler(SIGPIPE);
  EXPECT_THAT(now, IsOk());
  // The daemon catches SIGPIPE with a handler that does nothing
  // (bedrock/termination_signals.h), not SIG_IGN, which would discard the
  // signal when it is sent, and the wait would sleep for good.
  if (!now.ok() || *now == SIG_IGN || *now == SIG_DFL) {
    ADD_FAILURE() << "SIGPIPE has no handler";
    errno = EINTR;
    return -1;
  }
  sigset_t pipe;
  sigemptyset(&pipe);
  sigaddset(&pipe, SIGPIPE);
  absl::StatusOr<sigset_t> before =
      syscalls::pthread_sigmask_old(SIG_BLOCK, pipe);
  EXPECT_THAT(before, IsOk());
  EXPECT_THAT(syscalls::kill(syscalls::getpid(), SIGPIPE), IsOk());
  int n = ppoll(fds, nfds, nullptr, &*before);
  int error = errno;
  EXPECT_THAT(syscalls::pthread_sigmask(SIG_SETMASK, *before), IsOk());
  if (n == -1 && error == EINTR) ++g_interrupted_waits;
  // RunLoop owns the idle device's eventfd.
  BorrowedFd device(fds[0].fd);
  EXPECT_THAT(syscalls::eventfd_write(device.get(), 1), IsOk());
  errno = error;
  return n;
}

// A termination signal (g_signal_before_wait: SIGTERM unless a test names
// another) to the process (process-directed, as `kill -TERM` sends it) just
// before a wait, the latest moment a signal can come in. Whether the wait
// must not be entered: a handler has already set the termination flag and
// the device is idle, so a real wait would sleep for good.
bool TermBeforeWaitLosesIt() {
  EXPECT_THAT(syscalls::kill(syscalls::getpid(), g_signal_before_wait), IsOk());
  if (!g_signalled_flag->IsSet()) return false;
  ++g_lost_wakeups;
  return g_idle_device;
}

// Whether the signal comes just before this wait of `timeout`.
bool SignalsBeforeThisWait(int timeout) {
  if (timeout >= 0 || g_signalled_flag == nullptr || g_waits_before_term == 0) {
    return false;
  }
  return --g_waits_before_term == 0;
}

// Whether the poll of the device in the next drain fails; cleared as it does.
bool g_next_drains_poll_fails = false;

}  // namespace
}  // namespace dcfs

namespace dcfs {
namespace {

// The sigaction call that fails, as for an invalid signal (EINVAL): the signal
// it is for, and which of the three calls TerminationSignals makes.
enum class SigactionFault { kNone, kRead, kInstall, kRestore };
SigactionFault g_sigaction_fault = SigactionFault::kNone;
int g_sigaction_fault_signal = 0;

// Whether the sigaction call of `sig` with `action` (null: it reads) is the
// one that fails.
bool SigactionFails(int sig, const struct sigaction *absl_nullable action) {
  if (g_sigaction_fault == SigactionFault::kNone ||
      sig != g_sigaction_fault_signal) {
    return false;
  }
  if (action == nullptr) return g_sigaction_fault == SigactionFault::kRead;
  return g_sigaction_fault == (action->sa_handler == SIG_DFL
                                   ? SigactionFault::kRestore
                                   : SigactionFault::kInstall);
}

// The errno the next restore of the signal mask (pthread_sigmask with
// SIG_SETMASK) and the next read of a signalfd fail with (0: none); each is
// cleared as it is used.
int g_restore_mask_error = 0;
int g_signalfd_read_error = 0;

}  // namespace
}  // namespace dcfs

extern "C" {
int __real_poll(struct pollfd *fds, nfds_t nfds, int timeout);
int __real_sigaction(int sig, const struct sigaction *absl_nullable act,
                     struct sigaction *absl_nullable old);
// The prototype of the function the linker's --wrap calls instead.
decltype(__real_poll) __wrap_poll;
decltype(__real_sigaction) __wrap_sigaction;

// The call of an invalid signal, which the kernel refuses with EINVAL: the
// failure of sigaction(2) the way it happens, with no errno set here.
int __wrap_sigaction(int sig, const struct sigaction *absl_nullable act,
                     struct sigaction *absl_nullable old) {
  if (!dcfs::SigactionFails(sig, act)) return __real_sigaction(sig, act, old);
  [[gnu::section("dcfs_wrappers"),
    gnu::used]] static constinit dcfs::WrapperCalls
      calls asm(
          "__dcfs_wrapper_calls_"
          "sigaction"){dcfs::WrapperScope::kScenario, ""};
  calls.Fired();
  return __real_sigaction(-1, act, old);
}

// A wait in poll(2) without a timeout (a negative one): the loop's wait for
// a request. A look at one descriptor alone: a drain's, before it reads.
int __wrap_poll(struct pollfd *fds, nfds_t nfds, int timeout) {
  bool signals = dcfs::SignalsBeforeThisWait(timeout);
  bool fails = nfds == 1 && timeout == 0 &&
               std::exchange(dcfs::g_next_drains_poll_fails, false);
  if (!signals && !fails) return __real_poll(fds, nfds, timeout);
  [[gnu::section("dcfs_wrappers"),
    gnu::used]] static constinit dcfs::WrapperCalls
      calls asm(
          "__dcfs_wrapper_calls_"
          "poll"){dcfs::WrapperScope::kScenario, ""};
  calls.Fired();
  // More entries than a process may have descriptors: EINVAL, before the kernel
  // reads any (fs/select.c:do_sys_poll, Linux v7.3-rc7). None is given, as
  // ASan would read them all.
  if (fails) {
    return __real_poll(nullptr, std::numeric_limits<nfds_t>::max(), 0);
  }
  if (dcfs::g_signal_before_wait == SIGPIPE) {
    return dcfs::PipeDuringIdleWait(fds, nfds);
  }
  if (dcfs::TermBeforeWaitLosesIt()) {
    errno = EINTR;
    return -1;
  }
  return __real_poll(fds, nfds, timeout);
}
}

namespace dcfs {
namespace {

// What has happened when Run starts.
struct BeforeRun {
  // The termination flag set, as a SIGTERM's handler sets it.
  bool exited = false;
  // How the session's stand-in for /dev/fuse, /dev/null, was opened.
  int device_flags = O_RDWR;
  // Whether the loop also polls an always-readable descriptor (/dev/null),
  // whose callback records each of its polls as the event "poll".
  bool record_polls = false;
  // The loop's end check (SetEndCheck), if any.
  absl::AnyInvocable<absl::Status()> end_check = nullptr;
  // Whether the on_init callback fails.
  bool on_init_fails = false;
  // Whether the daemon's signal handlers are set for the run, as main.cc
  // sets them.
  bool handle_signals = false;
  // With them, the wait without a timeout (counting from 1) that the wrap
  // of poll sends SIGTERM just before (0: none).
  int term_before_wait = 0;
  // The signal sent there instead of SIGTERM: SIGPIPE, which comes during
  // the wait (PipeDuringIdleWait, with an idle device), or another
  // termination signal.
  int signal_before_wait = SIGTERM;
  // Whether the device is an idle mount's instead, never readable (an
  // eventfd whose counter stays 0).
  bool idle_device = false;
  // Whether it is an eventfd that Script::pausing then names, readable first.
  bool pausing_device = false;
  // Whether a descriptor added (AddOnReadable) leaves work, the first time.
  bool extra_leaves_work = false;
};

// The on_init callback: records itself, and fails if told to.
absl::Status RecordOnInit(Script &script, bool fails) {
  script.events.emplace_back("on_init");
  if (fails) return InternalErrorBuilder() << "on_init failed";
  return absl::OkStatus();
}

// Runs a SessionLoop over `script`; returns Run()'s result.
absl::Status RunLoop(Script &script, bool set_callback = true,
                     BeforeRun before = {}) {
  // The device the loop polls and reads (FakeSource).
  absl::StatusOr<FileDescriptor> device =
      before.idle_device || before.pausing_device
          ? syscalls::eventfd(before.pausing_device ? 1 : 0)
          : BackingOpenat(DirFd::kCwd, "/dev/null", before.device_flags);
  EXPECT_THAT(device, absl_testing::IsOk());
  if (before.pausing_device) script.pausing = &*device;
  FakeSource source(script, *device);
  TerminationFlag termination;
  if (before.exited) termination.Set();
  std::optional<TerminationSignals> handlers;
  if (before.handle_signals) {
    handlers.emplace(TerminationSignals::Install(termination));
    g_lost_wakeups = 0;
    g_waits_before_term = before.term_before_wait;
    g_signal_before_wait = before.signal_before_wait;
    g_interrupted_waits = 0;
    g_idle_device = before.idle_device;
    g_signalled_flag = &termination;
  }
  // Outlives the loop, as AddOnReadable requires.
  absl::StatusOr<FileDescriptor> polled =
      BackingOpenat(DirFd::kCwd, "/dev/null", O_RDONLY);
  absl::Status served;
  {
    ScriptSink sink(script);
    FakeStatfs statfs(script);
    SessionLoop loop(source, script.slot, sink, statfs, termination);
    script.loop = &loop;
    if (set_callback) {
      loop.SetOnInit([&script, fails = before.on_init_fails] {
        return RecordOnInit(script, fails);
      });
    }
    if (before.record_polls) {
      EXPECT_THAT(polled, absl_testing::IsOk());
      loop.AddOnReadable(*polled,
                         [&script] { script.events.emplace_back("poll"); });
    }
    if (before.extra_leaves_work) {
      EXPECT_THAT(polled, absl_testing::IsOk());
      loop.AddOnReadable(*polled, [&script, &loop] {
        if (absl::c_linear_search(script.events, "extra")) return;
        script.events.emplace_back("extra");
        loop.WorkIsLeft();
      });
    }
    if (before.end_check) loop.SetEndCheck(std::move(before.end_check));
    served = loop.Run();
    script.device_gone = loop.DeviceGone();
    for (int i = 0; i < script.finishes_after_run; ++i) loop.Finish();
    script.loop = nullptr;
  }
  script.exited = termination.IsSet();
  g_signalled_flag = nullptr;
  handlers.reset();
  return served;
}

TEST(SessionLoopOnInitTest, RunsOnceAfterTheInitReplyWasWritten) {
  Script script;
  script.requests = {InitRequest()};
  EXPECT_THAT(RunLoop(script), absl_testing::IsOk());
  EXPECT_THAT(script.events, ElementsAre("init", "write", "on_init"));
}

// The wrapper that could not be told ends the run with the callback's
// status, before the message after the INIT is served.
TEST(SessionLoopOnInitTest, AFailedCallbackEndsTheRunAtOnce) {
  Script script;
  script.requests = {InitRequest(), StatfsRequest()};
  EXPECT_THAT(
      RunLoop(script, /*set_callback=*/true, {.on_init_fails = true}),
      absl_testing::StatusIs(absl::StatusCode::kInternal, "on_init failed"));
  EXPECT_THAT(script.events, ElementsAre("init", "write", "on_init"));
}

// A kernel newer than dcfs was built for is served
// (docs/rules/design/older-build-newer-kernel.md).
TEST(SessionLoopOnInitTest, AnInitOfANewerMinorIsServed) {
  Script script;
  script.requests = {InitRequest(kInitUnique, FUSE_KERNEL_VERSION,
                                 FUSE_KERNEL_MINOR_VERSION + 1)};
  EXPECT_THAT(RunLoop(script), absl_testing::IsOk());
  EXPECT_THAT(script.events, ElementsAre("init", "write", "on_init"));
}

// Fails if Process() does not publish: the slot would hold 0 in the op.
TEST(SessionLoopUniqueTest, AnOpRunsUnderItsRequestsUnique) {
  Script script;
  script.requests = {InitRequest()};
  EXPECT_THAT(RunLoop(script), absl_testing::IsOk());
  EXPECT_THAT(script.uniques, ElementsAre(kInitUnique));
  EXPECT_EQ(script.slot, 0);
}

TEST(SessionLoopOnInitTest, NeverRunsForARefusedInit) {
  Script script;
  script.refuse_init = true;
  script.requests = {InitRequest()};
  EXPECT_THAT(GetErrnoFromStatus(RunLoop(script)),
              absl_testing::IsOkAndHolds(EPROTO));
  EXPECT_THAT(script.events,
              ElementsAre("init", absl::StrCat("EPROTO to ", kInitUnique)));
}

// A choice whose max_write the loop's read buffers cannot hold with a
// WRITE's headers (fs/fuse/dev.c:fuse_dev_do_read fails a read smaller than
// that with EINVAL, Linux v7.3-rc7) fails AnswerInit's RET_CHECK: the INIT
// is answered EPROTO, the loop ends with EPROTO, mount.dcfs's wrapper is
// never told dcfs is serving, and the session's end runs no Destroy.
TEST(SessionLoopOnInitTest, AChoiceTheBuffersCannotHoldIsRefused) {
  Script script;
  script.init_max_write =
      static_cast<uint32_t>(ReadBufferSize(syscalls::page_size()));
  script.requests = {InitRequest()};
  script.finishes_after_run = 1;
  EXPECT_THAT(GetErrnoFromStatus(RunLoop(script)),
              absl_testing::IsOkAndHolds(EPROTO));
  EXPECT_THAT(script.events,
              ElementsAre("init", absl::StrCat("EPROTO to ", kInitUnique)));
}

// The most a choice's max_write may be: the read buffers less a WRITE's
// headers. At it the INIT is answered OK and on_init runs; one byte more is
// refused as above.
TEST(SessionLoopOnInitTest, TheLargestMaxWriteTheBuffersHoldIsAccepted) {
  Script script;
  script.init_max_write =
      static_cast<uint32_t>(ReadBufferSize(syscalls::page_size()) -
                            (kFuseInHeaderSize + kFuseWriteInSize));
  script.requests = {InitRequest()};
  EXPECT_THAT(RunLoop(script), absl_testing::IsOk());
  EXPECT_THAT(script.events, ElementsAre("init", "write", "on_init"));
}

TEST(SessionLoopOnInitTest, OneByteMoreThanTheBuffersHoldIsRefused) {
  Script script;
  script.init_max_write =
      static_cast<uint32_t>(ReadBufferSize(syscalls::page_size()) -
                            (kFuseInHeaderSize + kFuseWriteInSize) + 1);
  script.requests = {InitRequest()};
  script.finishes_after_run = 1;
  EXPECT_THAT(GetErrnoFromStatus(RunLoop(script)),
              absl_testing::IsOkAndHolds(EPROTO));
  EXPECT_THAT(script.events,
              ElementsAre("init", absl::StrCat("EPROTO to ", kInitUnique)));
}

// An INIT the decoder refuses (here one cut short) is answered EIO and
// leaves the session awaiting an INIT: the loop ends with EPROTO, as for an
// INIT libfuse refuses, before it reads anything more, and mount.dcfs's
// wrapper is never told that dcfs is serving.
TEST(SessionLoopOnInitTest, NeverRunsForAnInitTheDecoderRefuses) {
  Script script;
  // chosen: fuse_init_in's major alone.
  constexpr size_t kAShortInit = sizeof(uint32_t);
  script.requests = {
      RawMessage(FUSE_INIT, kInitUnique, std::string(kAShortInit, '\0')),
      StatfsRequest()};
  EXPECT_THAT(GetErrnoFromStatus(RunLoop(script)),
              absl_testing::IsOkAndHolds(EPROTO));
  EXPECT_THAT(script.events, ElementsAre(absl::StrCat("EIO to ", kInitUnique)));
  EXPECT_EQ(script.requests.size(), 1);
}

// An INIT of a major other than 7, the only one there is
// (include/uapi/linux/fuse.h: FUSE_KERNEL_VERSION, Linux v7.3-rc7), is
// refused: the loop ends with EPROTO before it reads on, mount.dcfs's
// wrapper is never told that dcfs is serving, and the session's end runs
// no Destroy: no INIT was answered. libfuse answered a higher major OK
// with its own version, for a second INIT (lib/fuse_lowlevel.c:_do_init,
// libfuse 3.18.2), and refused a lower one without ending the session.
TEST(SessionLoopOnInitTest, AnInitOfAnotherMajorLeavesNoInitAnswered) {
  for (uint32_t major : {FUSE_KERNEL_VERSION - 1U, FUSE_KERNEL_VERSION + 1U}) {
    SCOPED_TRACE(major);
    Script script;
    script.requests = {InitRequest(kInitUnique, major),
                       RawMessage(FUSE_DESTROY, kInitUnique + kUniqueStep, "")};
    script.finishes_after_run = 1;
    EXPECT_THAT(GetErrnoFromStatus(RunLoop(script)), IsOkAndHolds(EPROTO));
    EXPECT_THAT(script.events, ::testing::Not(::testing::Contains("on_init")));
    EXPECT_THAT(script.events, ::testing::Not(::testing::Contains("destroy")));
    EXPECT_EQ(script.requests.size(), 1);
  }
}

TEST(SessionLoopOnInitTest, RunsAtMostOnce) {
  Script script;
  script.requests = {InitRequest(), InitRequest()};
  EXPECT_THAT(RunLoop(script), IsOk());
  int calls = 0;
  for (const std::string &event : script.events) calls += event == "on_init";
  EXPECT_EQ(calls, 1);
}

// A DESTROY runs the handler's Destroy, then is answered OK, libfuse's
// order (3.18.2 lib/fuse_lowlevel.c:_do_destroy): the kernel waits for the
// reply, so nothing the session ends on is left running once it has it.
TEST(SessionLoopDestroyTest, ADestroyRunsDestroyBeforeItsReply) {
  Script script;
  script.requests = {InitRequest(),
                     RawMessage(FUSE_DESTROY, kInitUnique + kUniqueStep, "")};
  EXPECT_THAT(RunLoop(script), IsOk());
  EXPECT_THAT(script.events,
              ElementsAre("init", "write", "on_init", "destroy", "write"));
}

// No kernel sends a second INIT after a DESTROY (each connection's DESTROY
// is its last message: fs/fuse/inode.c:fuse_conn_destroy, Linux v7.3-rc7),
// but a session that is sent one and a second DESTROY runs Destroy once.
TEST(SessionLoopDestroyTest, ASecondDestroyRunsNoSecondDestroy) {
  constexpr uint64_t kFirstDestroy = kInitUnique + kUniqueStep;
  constexpr uint64_t kSecondInit = kFirstDestroy + kUniqueStep;
  constexpr uint64_t kSecondDestroy = kSecondInit + kUniqueStep;
  Script script;
  script.requests = {InitRequest(), RawMessage(FUSE_DESTROY, kFirstDestroy, ""),
                     InitRequest(kSecondInit),
                     RawMessage(FUSE_DESTROY, kSecondDestroy, "")};
  EXPECT_THAT(RunLoop(script), IsOk());
  EXPECT_THAT(script.events, ::testing::Contains("destroy").Times(1));
}

// The daemon calls Finish once, but a second call runs no second Destroy.
TEST(SessionLoopFinishTest, ASecondFinishRunsNoSecondDestroy) {
  Script script;
  script.requests = {InitRequest()};
  script.finishes_after_run = 2;
  EXPECT_THAT(RunLoop(script), IsOk());
  EXPECT_THAT(script.events,
              ElementsAre("init", "write", "on_init", "destroy"));
}

TEST(SessionLoopOnInitTest, NoCallbackIsFine) {
  Script script;
  script.requests = {InitRequest()};
  EXPECT_THAT(RunLoop(script, /*set_callback=*/false), absl_testing::IsOk());
}

// A termination flag set before Run (a signal's handler ran before the loop
// blocked the signals) ends the loop, OK.
TEST(SessionLoopExitTest, AnExitedSessionEndsTheLoop) {
  Script script;
  script.requests = {InitRequest()};
  EXPECT_THAT(RunLoop(script, /*set_callback=*/true, {.exited = true}),
              absl_testing::IsOk());
  EXPECT_THAT(script.events, ::testing::IsEmpty());
}

// F1583: a request the loop's poll saw can leave the device before the read
// (its caller killed while it was pending), and a blocking read of the
// device would then sleep with the request being served still unanswered.
// Fails if the drain at an interruption point reads the device blocking.
TEST(SessionLoopDrainTest, ReadsTheDeviceNonBlocking) {
  Script script;
  script.requests = {InitRequest(), StatfsRequest(), ""};
  EXPECT_THAT(RunLoop(script), absl_testing::IsOk());
  EXPECT_THAT(script.interrupted, ElementsAre(false));
  EXPECT_THAT(script.empty_reads, ElementsAre("non-blocking"));
  // The statfs was answered.
  EXPECT_THAT(script.events, ElementsAre("init", "write", "on_init", "write"));
}

// The loop's own read finding the device empty (what its poll saw was taken
// back) waits for the next request: it is not an error, and the read was not
// one that could sleep.
TEST(SessionLoopDrainTest, AnEmptyDeviceAtTheLoopsReadIsNoError) {
  Script script;
  script.requests = {"", InitRequest()};
  EXPECT_THAT(RunLoop(script), absl_testing::IsOk());
  EXPECT_THAT(script.empty_reads, ElementsAre("non-blocking"));
  EXPECT_THAT(script.events, ElementsAre("init", "write", "on_init"));
}

// A request the drain read ahead is served before the loop waits again: the
// device no longer holds it, so a poll would not report it, and would wait
// for the next message. Fails if Run waits on the device first. A readable
// extra is served before it, as before a request the poll sees (a change of
// the kernel's writeback settings, read before the request is decided):
// fails if Run serves the queued request without looking at the extras.
TEST(SessionLoopDrainTest, ARequestReadAheadIsServedWithoutAnotherPoll) {
  Script script;
  constexpr uint64_t kFirst = kInitUnique + kUniqueStep;
  constexpr uint64_t kReadAhead = kFirst + kUniqueStep;
  script.requests = {InitRequest(), StatfsRequest(kFirst),
                     StatfsRequest(kReadAhead)};
  EXPECT_THAT(RunLoop(script, /*set_callback=*/true, {.record_polls = true}),
              absl_testing::IsOk());
  EXPECT_THAT(script.uniques, ElementsAre(kInitUnique, kFirst, kReadAhead));
  // The first statfs's drain read the second ahead; its reply follows the
  // first's with no wait between them, only the extra served.
  EXPECT_THAT(script.events,
              ElementsAre("poll", "init", "write", "on_init", "poll", "write",
                          "poll", "write", "poll"));
}

// The daemon's own work follows each request (RequestHandler::AfterRequest),
// one read ahead too, and no INIT.
TEST(SessionLoopDrainTest, TheDaemonsWorkFollowsEachRequest) {
  Script script;
  constexpr uint64_t kFirst = kInitUnique + kUniqueStep;
  script.requests = {InitRequest(), StatfsRequest(kFirst),
                     StatfsRequest(kFirst + kUniqueStep)};
  EXPECT_THAT(RunLoop(script, /*set_callback=*/true), absl_testing::IsOk());
  EXPECT_EQ(script.after_request, 2);
}

// Work that is not done goes on a piece at a time: one after a request, then
// the request that waits, then the next; and with no request waiting, without
// a wait, until it is done.
TEST(SessionLoopDrainTest, ARequestIsServedBetweenTwoPiecesOfWork) {
  Script script;
  constexpr uint64_t kFirst = kInitUnique + kUniqueStep;
  script.draining_statfs = 0;
  script.requests = {InitRequest(), StatfsRequest(kFirst),
                     StatfsRequest(kFirst + kUniqueStep), ""};
  constexpr int kPieces = 4;
  script.work = kPieces;
  EXPECT_THAT(RunLoop(script, /*set_callback=*/true, {.pausing_device = true}),
              absl_testing::IsOk());
  EXPECT_THAT(script.events,
              ElementsAre("init", "write", "on_init", "write", "work", "write",
                          "work", "work", "work"));
}

// A descriptor added may leave work too (the sync timer's does): it goes on
// with no request before it.
TEST(SessionLoopDrainTest, AnExtraDescriptorMayLeaveWork) {
  Script script;
  script.requests = {InitRequest(), ""};
  constexpr int kPieces = 2;
  script.work = kPieces;
  EXPECT_THAT(RunLoop(script, /*set_callback=*/true,
                      {.pausing_device = true, .extra_leaves_work = true}),
              absl_testing::IsOk());
  EXPECT_THAT(script.events,
              ElementsAre("extra", "init", "write", "on_init", "work", "work"));
}

// A request's decoded name points into the message being served (the
// decoder's result points into it), and a drain inside the request reads
// the next message ahead: into a buffer of its own, so the name served is
// still the request's after the drain, and the message read ahead, served
// next, is whole. Fails if a drain reads into the buffer the request being
// served was read into: the first LOOKUP's name would read the second's.
TEST(SessionLoopDrainTest, ADrainLeavesTheRequestBeingServedIntact) {
  Script script;
  constexpr uint64_t kFirst = kInitUnique + kUniqueStep;
  constexpr uint64_t kReadAhead = kFirst + kUniqueStep;
  // Names of one length, so that the second's bytes would fall exactly on
  // the first's.
  script.requests = {InitRequest(), LookupMessage(kFirst, "first"),
                     LookupMessage(kReadAhead, "other"), ""};
  EXPECT_THAT(RunLoop(script), IsOk());
  EXPECT_THAT(script.uniques, ElementsAre(kInitUnique, kFirst, kReadAhead));
  EXPECT_THAT(script.lookup_names,
              ElementsAre("first", "first", "other", "other"));
  EXPECT_THAT(script.interrupted, ElementsAre(false, false));
  EXPECT_THAT(script.events,
              ElementsAre("init", "write", "on_init", "write", "write"));
}

// A drain that finds the device gone (ENODEV: the mount unmounted) ends the
// loop once the request being served is answered: nothing after it is read.
// Fails if the loop reads on.
TEST(SessionLoopDrainTest, ADeviceGoneAtADrainEndsTheLoopAfterTheRequest) {
  Script script;
  constexpr uint64_t kFirst = kInitUnique + kUniqueStep;
  constexpr uint64_t kAfter = kFirst + kUniqueStep;
  script.requests = {InitRequest(), StatfsRequest(kFirst), DeviceGone(),
                     StatfsRequest(kAfter)};
  EXPECT_THAT(RunLoop(script), absl_testing::IsOk());
  EXPECT_THAT(script.uniques, ElementsAre(kInitUnique, kFirst));
  EXPECT_THAT(script.events, ElementsAre("init", "write", "on_init", "write"));
  EXPECT_THAT(script.requests, ElementsAre(StatfsRequest(kAfter)));
}

// A drain whose poll of the device fails (ENOMEM, poll(2)) reads nothing, and
// the request being served goes on; the loop's next wait decides.
TEST(SessionLoopDrainTest, AFailedPollAtADrainEndsOnlyTheDrain) {
  Script script;
  constexpr uint64_t kFirst = kInitUnique + kUniqueStep;
  constexpr uint64_t kAfter = kFirst + kUniqueStep;
  script.requests = {InitRequest(), StatfsRequest(kFirst),
                     StatfsRequest(kAfter)};
  WarningLines log;
  g_next_drains_poll_fails = true;
  EXPECT_THAT(RunLoop(script), IsOk());
  EXPECT_FALSE(g_next_drains_poll_fails);
  EXPECT_THAT(script.uniques, ElementsAre(kInitUnique, kFirst, kAfter));
  EXPECT_THAT(script.unread_after, ElementsAre(1, 0)) << "nothing read ahead";
  EXPECT_THAT(log.lines,
              ElementsAre(::testing::StartsWith("WARNING checkpoint: ")));
}

// Between two requests, in the daemon's own work, none is interrupted, and
// asking reads no request ahead of its turn.
TEST(SessionLoopDrainTest, OutsideARequestNothingIsInterruptedOrRead) {
  Script script;
  constexpr uint64_t kFirst = kInitUnique + kUniqueStep;
  constexpr uint64_t kSecond = kFirst + kUniqueStep;
  // The first has a point of its own, at which the device is empty.
  script.requests = {InitRequest(), StatfsRequest(kFirst), "",
                     StatfsRequest(kSecond)};
  EXPECT_THAT(RunLoop(script), IsOk());
  EXPECT_THAT(script.interrupted_after, ElementsAre(false, false));
  EXPECT_THAT(script.unread_after, ElementsAre(1, 0));
}

// The loop says that the device was gone only if a read said ENODEV or
// ECONNABORTED (a read that raced with the abort), its own or a drain's, and
// then ends without a failure: not after a read that failed with anything
// else. The stop asks the kernel about the mount only then
// (dcfs/superblock_probe.h).
TEST(SessionLoopDrainTest, OnlyAnAbortedConnectionSaysTheDeviceIsGone) {
  constexpr uint64_t kFirst = kInitUnique + kUniqueStep;
  Script at_its_own_read;
  at_its_own_read.requests = {InitRequest()};
  EXPECT_THAT(RunLoop(at_its_own_read), absl_testing::IsOk());
  EXPECT_TRUE(at_its_own_read.device_gone);
  Script at_a_drain;
  at_a_drain.requests = {InitRequest(), StatfsRequest(kFirst), DeviceGone()};
  EXPECT_THAT(RunLoop(at_a_drain), absl_testing::IsOk());
  EXPECT_TRUE(at_a_drain.device_gone);
  Script raced;
  raced.requests = {InitRequest(), ReadFails(ECONNABORTED), StatfsRequest()};
  EXPECT_THAT(RunLoop(raced), absl_testing::IsOk());
  EXPECT_TRUE(raced.device_gone);
  EXPECT_THAT(raced.requests, ElementsAre(StatfsRequest()));
  Script raced_at_a_drain;
  raced_at_a_drain.requests = {InitRequest(), StatfsRequest(kFirst),
                               ReadFails(ECONNABORTED), StatfsRequest()};
  EXPECT_THAT(RunLoop(raced_at_a_drain), absl_testing::IsOk());
  EXPECT_TRUE(raced_at_a_drain.device_gone);
  EXPECT_THAT(raced_at_a_drain.requests, ElementsAre(StatfsRequest()));
  Script failed;
  failed.requests = {InitRequest(), ReadFails(EIO)};
  EXPECT_THAT(RunLoop(failed), testing::Not(absl_testing::IsOk()));
  EXPECT_FALSE(failed.device_gone);
}

// A failed or short read at a drain ends the drain alone: the request being
// served is answered, and the loop's next read decides (a real device fails
// it again). Nothing is answered for the bytes of a short read, which no
// request of the kernel's is. Fails if such a read ends the loop or is
// served.
TEST(SessionLoopDrainTest, AFailedOrShortReadAtADrainEndsOnlyTheDrain) {
  // chosen: fewer bytes than fuse_in_header's 40.
  constexpr size_t kShort = 8;
  for (const std::string &bad : {ReadFails(EIO), std::string(kShort, '\0')}) {
    SCOPED_TRACE(bad);
    Script script;
    constexpr uint64_t kFirst = kInitUnique + kUniqueStep;
    constexpr uint64_t kAfter = kFirst + kUniqueStep;
    script.requests = {InitRequest(), StatfsRequest(kFirst), bad,
                       StatfsRequest(kAfter)};
    EXPECT_THAT(RunLoop(script), absl_testing::IsOk());
    EXPECT_THAT(script.uniques, ElementsAre(kInitUnique, kFirst, kAfter));
    EXPECT_THAT(script.events,
                ElementsAre("init", "write", "on_init", "write", "write"));
  }
}

// The loop's own read failing ends the loop with the read's errno, and
// nothing after it is read. None of these does a read of the device return
// (fs/fuse/dev.c:fuse_dev_do_read, Linux v7.3-rc7): EIO; ENOENT, which libfuse
// took for an interrupted read and read again (3.18.2
// lib/fuse_lowlevel.c:_fuse_session_receive_buf); and EINTR, which libfuse
// returned to be polled again: a non-blocking read never waits (the same
// fuse_dev_do_read: EAGAIN), so no signal interrupts one.
TEST(SessionLoopReadTest, AFailedReadEndsTheLoopWithItsErrno) {
  for (int errnum : {EIO, ENOENT, EINTR}) {
    SCOPED_TRACE(errnum);
    Script script;
    script.requests = {InitRequest(), ReadFails(errnum), StatfsRequest()};
    EXPECT_THAT(GetErrnoFromStatus(RunLoop(script)), IsOkAndHolds(errnum));
    EXPECT_THAT(script.events, ElementsAre("init", "write", "on_init"));
    EXPECT_THAT(script.requests, ElementsAre(StatfsRequest()));
  }
}

// A read shorter than fuse_in_header is no message of the kernel's (it
// writes whole messages: fs/fuse/dev.c:fuse_dev_do_read, Linux v7.3-rc7):
// the loop ends with EIO, as libfuse's read ended it (3.18.2
// _fuse_session_receive_buf), and reads nothing more.
TEST(SessionLoopReadTest, AReadShorterThanAHeaderEndsTheLoopWithEio) {
  // chosen: fewer bytes than fuse_in_header's 40.
  constexpr size_t kShort = 8;
  Script script;
  script.requests = {InitRequest(), std::string(kShort, '\0'), StatfsRequest()};
  EXPECT_THAT(GetErrnoFromStatus(RunLoop(script)), IsOkAndHolds(EIO));
  EXPECT_THAT(script.events, ElementsAre("init", "write", "on_init"));
  EXPECT_THAT(script.requests, ElementsAre(StatfsRequest()));
}

// An INTERRUPT of a request read ahead marks it, and is answered nothing:
// with one thread every interrupt names the request served or one read
// ahead (kernel_facts_fuse_interrupt_test.cc: the kernel queues one only
// for a request read, and none after its reply). Fails while libfuse owns
// the interrupts: it answers the INTERRUPT of a request it has not begun
// EAGAIN when it begins another (3.18.2 lib/fuse_lowlevel.c:
// check_interrupt), and the second request read ahead runs unmarked.
TEST(SessionLoopDrainTest, AnInterruptOfARequestReadAheadMarksIt) {
  Script script;
  constexpr uint64_t kFirst = kInitUnique + kUniqueStep;
  constexpr uint64_t kSecond = kFirst + kUniqueStep;
  constexpr uint64_t kThird = kSecond + kUniqueStep;
  // The first statfs's interruption points read the second and the third
  // ahead, then the third's INTERRUPT; the device is then empty. All three
  // statfs drain.
  constexpr int kPoints = 3;
  script.requests = {
      InitRequest(),         StatfsRequest(kFirst),    StatfsRequest(kSecond),
      StatfsRequest(kThird), InterruptMessage(kThird), ""};
  script.draining_statfs = kPoints;
  script.points_in_first_statfs = kPoints;
  EXPECT_THAT(RunLoop(script), IsOk());
  EXPECT_THAT(script.uniques,
              ElementsAre(kInitUnique, kFirst, kSecond, kThird));
  // The first statfs's three points, then the second's and the third's.
  EXPECT_THAT(script.interrupted,
              ElementsAre(false, false, false, false, true));
  EXPECT_THAT(script.events, ElementsAre("init", "write", "on_init", "write",
                                         "write", "write"));
}

// A handler that asks for it gets every FORGET that is on the device before the
// request that was read, an earlier one read ahead too; the requests after it
// keep their order, and an INTERRUPT of it finds it. One that does not ask gets
// them as they come.
TEST(SessionLoopDrainTest, TheForgetsComeBeforeARequestIfTheHandlerAsks) {
  constexpr uint64_t kFirst = kInitUnique + kUniqueStep;
  constexpr uint64_t kSecond = kFirst + kUniqueStep;
  constexpr uint64_t kThird = kSecond + kUniqueStep;
  struct fuse_forget_in one = {.nlookup = 1};
  std::string args;
  Append(args, one);
  std::string forget = RawMessage(FUSE_FORGET, /*unique=*/0, args);
  auto run = [&](bool now, bool after_statfs) {
    Script script;
    script.forgets_first = now;
    script.forgets_first_after_statfs = after_statfs;
    script.requests = {InitRequest(),
                       StatfsRequest(kFirst),
                       StatfsRequest(kSecond),
                       StatfsRequest(kThird),
                       InterruptMessage(kFirst),
                       forget,
                       ""};
    EXPECT_THAT(RunLoop(script), IsOk());
    EXPECT_THAT(script.uniques,
                ElementsAre(kInitUnique, kFirst, kSecond, kThird));
    EXPECT_THAT(script.interrupted, ElementsAre(now));
    return script.events;
  };
  EXPECT_THAT(run(false, false),
              ElementsAre("init", "write", "on_init", "write", "write", "write",
                          "forget"));
  EXPECT_THAT(run(true, false),
              ElementsAre("init", "write", "on_init", "forget", "write",
                          "write", "write"));
  EXPECT_THAT(run(false, true), ElementsAre("init", "write", "on_init", "write",
                                            "forget", "write", "write"));
}

// A batch of them too. What was read with them and cannot be decoded is refused
// in its turn, and an INTERRUPT is no request that they come before.
TEST(SessionLoopDrainTest, OnlyForgetsComeBeforeARequest) {
  constexpr uint64_t kFirst = kInitUnique + kUniqueStep;
  constexpr uint64_t kSecond = kFirst + kUniqueStep;
  std::string args;
  struct fuse_batch_forget_in batch = {};
  batch.count = 1;
  Append(args, batch);
  Append(args, fuse_forget_one{.nodeid = FUSE_ROOT_ID, .nlookup = 1});
  Script script;
  script.forgets_first = true;
  script.requests = {InitRequest(), InterruptMessage(kFirst),
                     StatfsRequest(kFirst),
                     // No request: its header is of a longer message.
                     WithLen(StatfsRequest(kFirst), sizeof(fuse_in_header) + 1),
                     WithAnExtension(StatfsRequest(kSecond)),
                     RawMessage(FUSE_BATCH_FORGET, /*unique=*/0, args), ""};
  EXPECT_THAT(RunLoop(script), IsOk());
  EXPECT_THAT(script.uniques, ElementsAre(kInitUnique, kFirst));
  EXPECT_THAT(script.events,
              ElementsAre("init", "write", "on_init", "forget", "write",
                          absl::StrCat("EIO to ", kSecond)));
}

// One that the interruption points of an earlier request read ahead, behind the
// next request, comes before that too.
TEST(SessionLoopDrainTest, AForgetReadAheadComesBeforeTheRequestsReadWithIt) {
  constexpr uint64_t kFirst = kInitUnique + kUniqueStep;
  constexpr uint64_t kSecond = kFirst + kUniqueStep;
  struct fuse_forget_in one = {.nlookup = 1};
  std::string args;
  Append(args, one);
  Script script;
  script.points_in_first_statfs = 2;
  script.forgets_first_after_statfs = true;
  script.requests = {InitRequest(), StatfsRequest(kFirst),
                     StatfsRequest(kSecond),
                     RawMessage(FUSE_FORGET, /*unique=*/0, args), ""};
  EXPECT_THAT(RunLoop(script), IsOk());
  EXPECT_THAT(script.uniques, ElementsAre(kInitUnique, kFirst, kSecond));
  EXPECT_THAT(script.events, ElementsAre("init", "write", "on_init", "write",
                                         "forget", "write"));
}

// An INTERRUPT naming no request read and not answered cannot come from a
// correct kernel (kernel_facts_fuse_interrupt_test.cc: the kernel queues
// one only for a request read, and none after its reply): it is dropped,
// with one WARNING per run (a second run says it again), and answered
// nothing. Fails while libfuse owns the interrupts: it keeps them, and
// answers one EAGAIN when it begins the next request (3.18.2
// lib/fuse_lowlevel.c:check_interrupt).
TEST(SessionLoopDrainTest, AnInterruptOfNoRequestIsDroppedWithOneWarning) {
  constexpr uint64_t kFirst = kInitUnique + kUniqueStep;
  constexpr uint64_t kSecond = kFirst + kUniqueStep;
  // chosen: uniques no request of the script has.
  constexpr uint64_t kNoRequest = 98;
  constexpr uint64_t kNoOtherRequest = kNoRequest + kUniqueStep;
  WarningLines log;
  constexpr int kRuns = 2;
  for (int run = 0; run < kRuns; ++run) {
    Script script;
    // The first statfs's drain reads both INTERRUPTs, then finds the device
    // empty; the second statfs comes after.
    script.requests = {InitRequest(),
                       StatfsRequest(kFirst),
                       InterruptMessage(kNoRequest),
                       InterruptMessage(kNoOtherRequest),
                       "",
                       StatfsRequest(kSecond)};
    EXPECT_THAT(RunLoop(script), IsOk());
    EXPECT_THAT(script.uniques, ElementsAre(kInitUnique, kFirst, kSecond));
    EXPECT_THAT(script.interrupted, ElementsAre(false));
    EXPECT_THAT(script.events,
                ElementsAre("init", "write", "on_init", "write", "write"));
  }
  constexpr std::string_view kStray = "WARNING a FUSE_INTERRUPT of no request";
  EXPECT_THAT(log.lines, ElementsAre(::testing::StartsWith(kStray),
                                     ::testing::StartsWith(kStray)));
}

// A DESTROY read ahead at an interruption point is libfuse's to answer, and
// once answered it is no request read and not answered: an INTERRUPT naming
// it later is dropped with the WARNING, as one naming no request. Fails if
// the DESTROY stays in the table, where the INTERRUPT finds it.
TEST(SessionLoopDrainTest, ADestroyReadAheadLeavesNothingInTheTable) {
  constexpr uint64_t kFirst = kInitUnique + kUniqueStep;
  constexpr uint64_t kDestroy = kFirst + kUniqueStep;
  constexpr uint64_t kInitAgain = kDestroy + kUniqueStep;
  constexpr uint64_t kLast = kInitAgain + kUniqueStep;
  Script script;
  // The first statfs's drain reads the DESTROY ahead; after it, an INIT
  // again, and the last statfs's drain reads an INTERRUPT of the DESTROY.
  script.requests = {InitRequest(),
                     StatfsRequest(kFirst),
                     RawMessage(FUSE_DESTROY, kDestroy, ""),
                     InitRequest(kInitAgain),
                     StatfsRequest(kLast),
                     InterruptMessage(kDestroy),
                     ""};
  script.draining_statfs = 2;
  WarningLines log;
  EXPECT_THAT(RunLoop(script), IsOk());
  EXPECT_THAT(script.uniques,
              ElementsAre(kInitUnique, kFirst, kInitAgain, kLast));
  EXPECT_THAT(script.interrupted, ElementsAre(false, false));
  EXPECT_THAT(log.lines, ElementsAre(::testing::StartsWith(
                             "WARNING a FUSE_INTERRUPT of no request")));
}

// An INTERRUPT the loop reads itself, between requests, not in a drain, is
// handled as one a drain reads: here it names no request, so it is dropped
// with the WARNING and answered nothing.
TEST(SessionLoopDrainTest, AnInterruptReadBetweenRequestsIsDroppedTheSameWay) {
  constexpr uint64_t kFirst = kInitUnique + kUniqueStep;
  // chosen: a unique no request of the script has.
  constexpr uint64_t kNoRequest = 98;
  Script script;
  script.requests = {InitRequest(), InterruptMessage(kNoRequest),
                     StatfsRequest(kFirst)};
  script.draining_statfs = 0;
  WarningLines log;
  EXPECT_THAT(RunLoop(script), IsOk());
  EXPECT_THAT(script.uniques, ElementsAre(kInitUnique, kFirst));
  EXPECT_THAT(script.events, ElementsAre("init", "write", "on_init", "write"));
  EXPECT_THAT(log.lines, ElementsAre(::testing::StartsWith(
                             "WARNING a FUSE_INTERRUPT of no request")));
}

// A message the drain reads ahead that the decoder refuses is served after
// the current request as any message the loop reads: answered EIO there.
TEST(SessionLoopDrainTest, ARefusedMessageReadAheadIsAnsweredEioAfter) {
  constexpr uint64_t kFirst = kInitUnique + kUniqueStep;
  constexpr uint64_t kRefused = kFirst + kUniqueStep;
  Script script;
  // A LOOKUP whose name has no NUL.
  script.requests = {InitRequest(), StatfsRequest(kFirst),
                     RawMessage(FUSE_LOOKUP, kRefused, "abc")};
  EXPECT_THAT(RunLoop(script), IsOk());
  EXPECT_THAT(script.interrupted, ElementsAre(false));
  EXPECT_THAT(script.events, ElementsAre("init", "write", "on_init", "write",
                                         absl::StrCat("EIO to ", kRefused)));
}

// An interruption point of a request the loop has not read (none in the
// daemon: FuseDispatch begins each under the unique of the request it
// serves) finds no INTERRUPT of it: not interrupted.
TEST(SessionLoopDrainTest, APointOfARequestNotReadIsNotInterrupted) {
  constexpr uint64_t kFirst = kInitUnique + kUniqueStep;
  // chosen: a unique no request of the script has.
  constexpr uint64_t kNotRead = 98;
  Script script;
  script.requests = {InitRequest(), StatfsRequest(kFirst), ""};
  script.point_unique = kNotRead;
  EXPECT_THAT(RunLoop(script), IsOk());
  EXPECT_THAT(script.interrupted, ElementsAre(false));
}

// A message the decoder refuses cannot come from a correct kernel (here a
// LOOKUP whose name has no NUL, and a FORGET cut short): it is answered EIO,
// except a FORGET, which nothing waits for, and its ERROR is logged once
// per opcode per run, so twice in two runs
// (docs/plan/notes/own-fuse-protocol-2026-12-19.md, section 2.2). Fails
// while libfuse decodes: it hands the LOOKUP to the op this test does not
// fill, which it answers ENOSYS, and logs nothing.
TEST(SessionLoopRefusalTest, ARefusedMessageIsAnsweredEioAndLoggedOnce) {
  constexpr uint64_t kFirst = kInitUnique + kUniqueStep;
  constexpr uint64_t kSecond = kFirst + kUniqueStep;
  constexpr uint64_t kForget = kSecond + kUniqueStep;
  // chosen: half of fuse_forget_in.
  constexpr size_t kHalfAForget = sizeof(uint32_t);
  WarningLines log;
  constexpr int kRuns = 2;
  for (int run = 0; run < kRuns; ++run) {
    Script script;
    script.requests = {
        InitRequest(), RawMessage(FUSE_LOOKUP, kFirst, "abc"),
        RawMessage(FUSE_LOOKUP, kSecond, "abc"),
        RawMessage(FUSE_FORGET, kForget, std::string(kHalfAForget, '\0'))};
    EXPECT_THAT(RunLoop(script), IsOk());
    EXPECT_THAT(script.events, ElementsAre("init", "write", "on_init",
                                           absl::StrCat("EIO to ", kFirst),
                                           absl::StrCat("EIO to ", kSecond)));
  }
  int lookups = 0;
  int forgets = 0;
  for (const std::string &line : log.lines) {
    if (!line.starts_with("ERROR ")) continue;
    // fuse_wire's refusal names the opcode (fusewire/fuse_wire.cc: Malformed).
    if (absl::StrContains(line, absl::StrCat("opcode ", FUSE_LOOKUP, ":"))) {
      ++lookups;
    }
    if (absl::StrContains(line, absl::StrCat("opcode ", FUSE_FORGET, ":"))) {
      ++forgets;
    }
  }
  EXPECT_EQ(lookups, kRuns) << absl::StrJoin(log.lines, "\n");
  EXPECT_EQ(forgets, kRuns) << absl::StrJoin(log.lines, "\n");
}

// A message whose header the decoder refuses (here its len is not the bytes
// read, which the kernel's always are: fs/fuse/dev.c:fuse_copy_args, Linux
// v7.3-rc7) is not one the kernel framed, so its unique names no request it
// waits on: it is answered nothing, and the loop goes on. Its ERROR is said
// once per run, so twice in two runs.
TEST(SessionLoopRefusalTest, AMessageWithARefusedHeaderIsAnsweredNothing) {
  constexpr uint64_t kFirst = kInitUnique + kUniqueStep;
  constexpr uint64_t kSecond = kFirst + kUniqueStep;
  constexpr uint64_t kServed = kSecond + kUniqueStep;
  // chosen: more than the bytes a STATFS has.
  constexpr uint32_t kLongerLen = sizeof(struct fuse_in_header) + 8;
  WarningLines log;
  constexpr int kRuns = 2;
  for (int run = 0; run < kRuns; ++run) {
    Script script;
    script.requests = {
        InitRequest(), WithLen(StatfsRequest(kFirst), kLongerLen),
        WithLen(StatfsRequest(kSecond), kLongerLen), StatfsRequest(kServed)};
    script.draining_statfs = 0;
    EXPECT_THAT(RunLoop(script), IsOk());
    EXPECT_THAT(script.uniques, ElementsAre(kInitUnique, kServed));
    EXPECT_THAT(script.events,
                ElementsAre("init", "write", "on_init", "write"));
  }
  int refused = 0;
  for (const std::string &line : log.lines) {
    if (line.starts_with("ERROR ") &&
        absl::StrContains(line, "-byte message")) {
      ++refused;
    }
  }
  EXPECT_EQ(refused, kRuns) << absl::StrJoin(log.lines, "\n");
}

// A header with extensions (total_extlen non-zero), which the kernel sends
// only when dcfs granted one and dcfs grants none, frames a message (its
// len is the bytes read), so the request it names is answered: EIO, as any
// body the decoder refuses (Refuse), with the ERROR once per opcode per
// run, so twice in two runs.
TEST(SessionLoopRefusalTest, AnExtensionIsAnsweredEioAndLoggedOncePerRun) {
  constexpr uint64_t kFirst = kInitUnique + kUniqueStep;
  constexpr uint64_t kSecond = kFirst + kUniqueStep;
  WarningLines log;
  constexpr int kRuns = 2;
  for (int run = 0; run < kRuns; ++run) {
    Script script;
    script.requests = {InitRequest(), WithAnExtension(StatfsRequest(kFirst)),
                       WithAnExtension(StatfsRequest(kSecond))};
    EXPECT_THAT(RunLoop(script), IsOk());
    EXPECT_THAT(script.uniques, ElementsAre(kInitUnique));
    EXPECT_THAT(script.events, ElementsAre("init", "write", "on_init",
                                           absl::StrCat("EIO to ", kFirst),
                                           absl::StrCat("EIO to ", kSecond)));
  }
  int refused = 0;
  for (const std::string &line : log.lines) {
    if (line.starts_with("ERROR ") && absl::StrContains(line, "extension")) {
      ++refused;
    }
  }
  EXPECT_EQ(refused, kRuns) << absl::StrJoin(log.lines, "\n");
}

// A device whose status flags cannot be set stops the loop with fcntl's errno,
// before any read: F_SETFL of an O_PATH descriptor fails with EBADF
// (fs/fcntl.c:check_fcntl_cmd, Linux v7.3-rc7).
TEST(SessionLoopDrainTest, ADeviceThatCannotBeMadeNonBlockingStopsTheLoop) {
  Script script;
  script.requests = {InitRequest()};
  EXPECT_THAT(GetErrnoFromStatus(RunLoop(script, /*set_callback=*/true,
                                         {.device_flags = O_PATH})),
              absl_testing::IsOkAndHolds(EBADF));
  EXPECT_THAT(script.events, ::testing::IsEmpty());
}

// A failed end check (main.cc: the failure of the cache's
// storage its connection holds) ends the loop with that status after the
// request it failed in, before the loop serves anything else: the request
// read ahead stays unserved.
TEST(SessionLoopEndCheckTest, AFailedCheckEndsTheLoopAfterTheRequest) {
  Script script;
  constexpr uint64_t kFirst = kInitUnique + kUniqueStep;
  script.requests = {InitRequest(), StatfsRequest(kFirst),
                     StatfsRequest(kFirst + kUniqueStep)};
  // Fails once the first statfs has run.
  absl::Status failed = absl::DataLossError("the cache failed");
  absl::Status served =
      RunLoop(script, /*set_callback=*/true,
              {.end_check = [&script, failed]() -> absl::Status {
                return script.uniques.size() < 2 ? absl::OkStatus() : failed;
              }});
  EXPECT_EQ(served, failed);
  EXPECT_THAT(script.uniques, ElementsAre(kInitUnique, kFirst));
}

// The same after a readable extra's callback (WritebackWatch::OnChanges
// reads, the end check may commit): the loop ends before it serves the
// request that came with it.
TEST(SessionLoopEndCheckTest, AFailedCheckAfterAnExtraEndsTheLoop) {
  Script script;
  script.requests = {InitRequest()};
  absl::Status failed = absl::DataLossError("the cache failed");
  absl::Status served = RunLoop(
      script, /*set_callback=*/true,
      {.record_polls = true, .end_check = [&script, failed]() -> absl::Status {
         return script.events.empty() ? absl::OkStatus() : failed;
       }});
  EXPECT_EQ(served, failed);
  EXPECT_THAT(script.events, ElementsAre("poll"));
}

// A drop of the attributes of an inode the kernel does not hold is no
// error: the kernel has nothing of it to drop, and refuses the
// notification with ENOENT (fs/fuse/inode.c:fuse_reverse_inval_inode, Linux
// v7.3-rc7), as it does for an object a change replaced that it never
// looked up. Any other refusal is returned.
TEST(SessionLoopDropTest, AnInodeTheKernelDoesNotHoldHasNothingToDrop) {
  Script script;
  constexpr uint64_t kFirst = kInitUnique + kUniqueStep;
  script.requests = {InitRequest(), StatfsRequest(kFirst)};
  script.draining_statfs = 0;
  script.statfs_drops = true;
  script.notify_errno = ENOENT;
  EXPECT_THAT(RunLoop(script), absl_testing::IsOk());
  EXPECT_THAT(script.events,
              ElementsAre("init", "write", "on_init", "notify", "write"));
  EXPECT_THAT(script.drops, ElementsAre(absl_testing::IsOk()));

  Script refused;
  refused.requests = {InitRequest(), StatfsRequest(kFirst)};
  refused.draining_statfs = 0;
  refused.statfs_drops = true;
  refused.notify_errno = EINVAL;
  EXPECT_THAT(RunLoop(refused), absl_testing::IsOk());
  ASSERT_EQ(refused.drops.size(), 1u);
  EXPECT_EQ(StatusToErrno(refused.drops[0]), EINVAL) << refused.drops[0];
}

// A termination signal after Run looked at the termination flag and before
// its wait began must still end the wait (docs/design.md, "Shutdown"). Sent
// process-directed at the last moment before the wait. Fails if the
// daemon's handler can run outside the wait: the flag is then set before a
// wait that nothing ends (the device stands for an idle mount).
TEST(SessionLoopSignalTest, ATerminationSignalJustBeforeAnIdleWaitEndsIt) {
  // Every other thread (a sanitizer runtime's; dcfs makes none) blocks
  // them, so only this one can take the signal: else the handler could run
  // there, while this thread waits.
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> others, OtherThreads());
  for (const std::string &tid : others) {
    std::string status = absl::StrCat("/proc/self/task/", tid, "/status");
    EXPECT_THAT(BlockedSignals(status),
                IsOkAndHolds(::testing::Truly([](uint64_t blocked) {
                  return (blocked & kTeardownBits) == kTeardownBits;
                })))
        << "thread " << tid;
  }

  Script script;
  EXPECT_THAT(
      RunLoop(
          script, /*set_callback=*/true,
          {.handle_signals = true, .term_before_wait = 1, .idle_device = true}),
      IsOk());
  EXPECT_EQ(g_waits_before_term, 0) << "no wait without a timeout";
  EXPECT_EQ(g_lost_wakeups, 0)
      << "the flag was set before the wait: it would have slept";
  EXPECT_TRUE(script.exited);
  EXPECT_THAT(script.events, ::testing::IsEmpty());
}

// A termination signal known at a wait that also finds a request ready
// reads no further request: the loop ends with the rest left in the kernel,
// which the connection's end fails. Fails if the signal waits until the
// device is idle (the loop would serve every request), or if the loop reads
// the request the wait reported (left in the script otherwise).
TEST(SessionLoopSignalTest, ATerminationSignalStartsNoFurtherRequest) {
  Script script;
  constexpr uint64_t kFirst = kInitUnique + kUniqueStep;
  constexpr uint64_t kSecond = kFirst + kUniqueStep;
  script.requests = {InitRequest(), StatfsRequest(kFirst),
                     StatfsRequest(kSecond)};
  script.draining_statfs = 0;
  // The second wait: the INIT has been answered.
  EXPECT_THAT(RunLoop(script, /*set_callback=*/true,
                      {.handle_signals = true, .term_before_wait = 2}),
              IsOk());
  EXPECT_EQ(g_waits_before_term, 0) << "fewer than two waits";
  EXPECT_THAT(script.uniques, ElementsAre(kInitUnique));
  EXPECT_THAT(script.events, ElementsAre("init", "write", "on_init"));
  EXPECT_THAT(script.requests,
              ElementsAre(StatfsRequest(kFirst), StatfsRequest(kSecond)));
  EXPECT_TRUE(script.exited);
}

// ... nor another piece of the daemon's own work: a stop waits for no disk.
TEST(SessionLoopSignalTest, ATerminationSignalStartsNoFurtherWork) {
  Script script;
  script.requests = {InitRequest(), StatfsRequest(kInitUnique + kUniqueStep),
                     ""};
  script.draining_statfs = 0;
  constexpr int kPieces = 3;
  script.work = kPieces;
  script.term_at_work = true;
  EXPECT_THAT(RunLoop(script, /*set_callback=*/true,
                      {.handle_signals = true, .pausing_device = true}),
              IsOk());
  EXPECT_THAT(absl::c_count(script.events, "work"), 1);
  EXPECT_TRUE(script.exited);
}

// A request read ahead at an interruption point has left the kernel, so a
// termination signal that comes after the read ends the loop only once that
// request is answered; nothing after it is read. Fails if the loop ends
// with the request unanswered (its caller would wait for ever on a live
// connection, ENOTCONN only at the connection's end), or reads on.
TEST(SessionLoopSignalTest, ARequestReadAheadIsAnsweredBeforeTheEnd) {
  Script script;
  constexpr uint64_t kFirst = kInitUnique + kUniqueStep;
  constexpr uint64_t kReadAhead = kFirst + kUniqueStep;
  script.requests = {InitRequest(), StatfsRequest(kFirst),
                     StatfsRequest(kReadAhead),
                     StatfsRequest(kReadAhead + kUniqueStep)};
  script.term_after_drain = true;
  // The read-ahead request drains too: after the signal, which has exited
  // the session, its drain must read nothing (Drain), or the loop would
  // read on, one request per request served.
  script.draining_statfs = 2;
  EXPECT_THAT(RunLoop(script, /*set_callback=*/true, {.handle_signals = true}),
              IsOk());
  EXPECT_THAT(script.uniques, ElementsAre(kInitUnique, kFirst, kReadAhead));
  EXPECT_THAT(script.interrupted, ElementsAre(false, false));
  EXPECT_THAT(script.events,
              ElementsAre("init", "write", "on_init", "write", "write"));
  EXPECT_THAT(script.requests,
              ElementsAre(StatfsRequest(kReadAhead + kUniqueStep)));
  EXPECT_TRUE(script.exited);
  // The first request's: the signal is not known yet. None after it is.
  EXPECT_EQ(script.after_request, 1);
}

// A termination signal the daemon inherited as ignored (nohup's SIGHUP),
// which Install leaves ignored, does not end the loop while it serves
// either, as under libfuse, whose loop blocked nothing: the loop serves on.
// A signal it does handle ends the loop at that wait. Fails if Run blocks
// the ignored signal: the kernel never ignores a blocked signal
// (kernel/signal.c:sig_ignored, Linux v7.3-rc7), so it is read from the
// signalfd and ends the loop.
TEST(SessionLoopSignalTest, AnIgnoredTerminationSignalLeavesTheLoopServing) {
  for (bool ignored : {true, false}) {
    SCOPED_TRACE(ignored ? "ignored" : "handled");
    if (ignored) ASSERT_THAT(syscalls::sigaction(SIGHUP, SIG_IGN), IsOk());
    absl::Cleanup restore = [] {
      EXPECT_THAT(syscalls::sigaction(SIGHUP, SIG_DFL), IsOk());
    };
    Script script;
    constexpr uint64_t kAfter = kInitUnique + kUniqueStep;
    script.requests = {InitRequest(), StatfsRequest(kAfter)};
    script.draining_statfs = 0;
    // The second wait: the INIT has been answered.
    EXPECT_THAT(RunLoop(script, /*set_callback=*/true,
                        {.handle_signals = true,
                         .term_before_wait = 2,
                         .signal_before_wait = SIGHUP}),
                IsOk());
    EXPECT_EQ(g_waits_before_term, 0) << "fewer than two waits";
    if (ignored) {
      EXPECT_THAT(script.uniques, ElementsAre(kInitUnique, kAfter));
      EXPECT_FALSE(script.exited);
    } else {
      EXPECT_THAT(script.uniques, ElementsAre(kInitUnique));
      EXPECT_TRUE(script.exited);
    }
  }
}

// A signal other than the three that has a handler on the serving thread
// (SIGPIPE's, which does nothing) ends the loop's wait with EINTR; the
// loop then waits again and serves what comes. Fails if the EINTR ends the
// loop or fails it, or is taken for a request.
TEST(SessionLoopSignalTest, AnotherSignalsEintrEndsOnlyTheWait) {
  Script script;
  script.requests = {InitRequest()};
  EXPECT_THAT(RunLoop(script, /*set_callback=*/true,
                      {.handle_signals = true,
                       .term_before_wait = 1,
                       .signal_before_wait = SIGPIPE,
                       .idle_device = true}),
              IsOk());
  EXPECT_EQ(g_waits_before_term, 0) << "no wait without a timeout";
  EXPECT_EQ(g_interrupted_waits, 1);
  EXPECT_THAT(script.events, ElementsAre("init", "write", "on_init"));
}

// ---------------------------------------------------------------------------
// The daemon's termination-signal handlers (bedrock/termination_signals.h): the
// rules of libfuse's fuse_set_signal_handlers and fuse_remove_signal_handlers
// (3.18.2 lib/fuse_signals.c) that dcfs keeps. That a handler takes no
// SA_RESTART is syscalls::sigaction's (syscalls_signals_test), and that a
// SIGPIPE ends the loop's wait with EINTR and nothing more is
// AnotherSignalsEintrEndsOnlyTheWait's.
// ---------------------------------------------------------------------------

// The signals that end the daemon, and with them the one whose handler does
// nothing.
constexpr std::array kTermination = {SIGHUP, SIGINT, SIGTERM};
constexpr std::array kHandled = {SIGHUP, SIGINT, SIGTERM, SIGPIPE};

// Delivers `sig` to this thread: blocked, sent to the process, then
// unblocked, so its action is taken here before the unblock returns (every
// other thread of the process, a sanitizer runtime's, blocks it:
// ATerminationSignalJustBeforeAnIdleWaitEndsIt checks).
void Deliver(int sig) {
  sigset_t set;
  sigemptyset(&set);
  sigaddset(&set, sig);
  ASSERT_OK_AND_ASSIGN(sigset_t before,
                       syscalls::pthread_sigmask_old(SIG_BLOCK, set));
  EXPECT_THAT(syscalls::kill(syscalls::getpid(), sig), IsOk());
  EXPECT_THAT(syscalls::pthread_sigmask(SIG_SETMASK, before), IsOk());
}

// Whether `sig` has a handler of its own: neither SIG_DFL nor SIG_IGN.
bool HasHandler(int sig) {
  absl::StatusOr<syscalls::SignalHandler> handler =
      syscalls::sigaction_handler(sig);
  EXPECT_THAT(handler, IsOk());
  return handler.ok() && *handler != SIG_DFL && *handler != SIG_IGN;
}

TEST(TerminationSignalsTest, EachTerminationSignalSetsTheFlag) {
  for (int sig : kTermination) {
    SCOPED_TRACE(absl::StrCat("signal ", sig));
    TerminationFlag flag;
    TerminationSignals handlers = TerminationSignals::Install(flag);
    // Else the signal's default action would end the test.
    ASSERT_TRUE(HasHandler(sig));
    EXPECT_FALSE(flag.IsSet());
    Deliver(sig);
    EXPECT_TRUE(flag.IsSet());
  }
}

// SIGPIPE's handler does nothing: it neither ends the process nor sets the
// flag. Not SIG_IGN, which would discard the signal when sent and leave a
// wait asleep.
TEST(TerminationSignalsTest, SigpipeHasAHandlerThatSetsNothing) {
  TerminationFlag flag;
  TerminationSignals handlers = TerminationSignals::Install(flag);
  ASSERT_TRUE(HasHandler(SIGPIPE));
  Deliver(SIGPIPE);
  EXPECT_FALSE(flag.IsSet());
}

TEST(TerminationSignalsTest, TheEndPutsTheDefaultsBack) {
  TerminationFlag flag;
  {
    TerminationSignals handlers = TerminationSignals::Install(flag);
    for (int sig : kHandled) EXPECT_TRUE(HasHandler(sig)) << sig;
  }
  for (int sig : kHandled) {
    EXPECT_THAT(syscalls::sigaction_handler(sig), IsOkAndHolds(SIG_DFL)) << sig;
  }
}

// An ignore inherited through execve (nohup's SIGHUP) stays, during and
// after; the other signals get their handlers all the same.
TEST(TerminationSignalsTest, AnIgnoredSignalKeepsItsIgnore) {
  ASSERT_THAT(syscalls::sigaction(SIGHUP, SIG_IGN), IsOk());
  absl::Cleanup restore = [] {
    EXPECT_THAT(syscalls::sigaction(SIGHUP, SIG_DFL), IsOk());
  };
  TerminationFlag flag;
  {
    TerminationSignals handlers = TerminationSignals::Install(flag);
    EXPECT_THAT(syscalls::sigaction_handler(SIGHUP), IsOkAndHolds(SIG_IGN));
    for (int sig : {SIGINT, SIGTERM, SIGPIPE}) {
      EXPECT_TRUE(HasHandler(sig)) << sig;
    }
    Deliver(SIGHUP);
    EXPECT_FALSE(flag.IsSet());
  }
  EXPECT_THAT(syscalls::sigaction_handler(SIGHUP), IsOkAndHolds(SIG_IGN));
  EXPECT_THAT(syscalls::sigaction_handler(SIGTERM), IsOkAndHolds(SIG_DFL));
}

// The handlers set the flag of the installation there now, never an
// earlier one's.
TEST(TerminationSignalsTest, ASignalSetsTheCurrentInstallationsFlag) {
  TerminationFlag first;
  {
    TerminationSignals handlers = TerminationSignals::Install(first);
  }
  TerminationFlag second;
  TerminationSignals handlers = TerminationSignals::Install(second);
  ASSERT_TRUE(HasHandler(SIGTERM));
  Deliver(SIGTERM);
  EXPECT_FALSE(first.IsSet());
  EXPECT_TRUE(second.IsSet());
}

// A move hands the handlers over: the end of the object moved from changes
// nothing, the end of the one moved to puts the defaults back.
TEST(TerminationSignalsTest, AMovedInstallationEndsOnce) {
  TerminationFlag flag;
  std::optional<TerminationSignals> moved_to;
  {
    TerminationSignals handlers = TerminationSignals::Install(flag);
    moved_to.emplace(std::move(handlers));
  }
  ASSERT_TRUE(HasHandler(SIGTERM));
  Deliver(SIGTERM);
  EXPECT_TRUE(flag.IsSet());
  moved_to.reset();
  EXPECT_THAT(syscalls::sigaction_handler(SIGTERM), IsOkAndHolds(SIG_DFL));
}

// The signals of `flag` (TerminationFlag::signals), in order.
std::vector<int> SignalsOf(const TerminationFlag &flag) {
  std::vector<int> members;
  for (int sig : kHandled) {
    if (sigismember(&flag.signals(), sig) == 1) members.push_back(sig);
  }
  return members;
}

// The flag names the termination signals whose handler sets it while the
// installation lives (those SessionLoop::Run blocks and reads): not an
// ignored one, not SIGPIPE, and none once it ends.
TEST(TerminationSignalsTest, TheFlagNamesTheSignalsWhoseHandlerSetsIt) {
  {
    TerminationFlag flag;
    {
      TerminationSignals handlers = TerminationSignals::Install(flag);
      EXPECT_THAT(SignalsOf(flag), ElementsAre(SIGHUP, SIGINT, SIGTERM));
    }
    EXPECT_THAT(SignalsOf(flag), ::testing::IsEmpty());
  }
  ASSERT_THAT(syscalls::sigaction(SIGHUP, SIG_IGN), IsOk());
  absl::Cleanup restore = [] {
    EXPECT_THAT(syscalls::sigaction(SIGHUP, SIG_DFL), IsOk());
  };
  TerminationFlag flag;
  TerminationSignals handlers = TerminationSignals::Install(flag);
  EXPECT_THAT(SignalsOf(flag), ElementsAre(SIGINT, SIGTERM));
}

// While one installation lives, another installs nothing: its flag names no
// signal and is never set, the first's handlers stay and set the first's
// flag, and the second's end changes nothing. Fails if the second takes the
// handlers over (the first's end would then put the defaults back under
// it, or clear the flag its handlers set).
TEST(TerminationSignalsTest, ASecondInstallationWhileOneLivesInstallsNothing) {
  TerminationFlag first;
  TerminationSignals handlers = TerminationSignals::Install(first);
  TerminationFlag second;
  {
    TerminationSignals again = TerminationSignals::Install(second);
    EXPECT_THAT(SignalsOf(second), ::testing::IsEmpty());
  }
  ASSERT_TRUE(HasHandler(SIGTERM));
  Deliver(SIGTERM);
  EXPECT_TRUE(first.IsSet());
  EXPECT_FALSE(second.IsSet());
}

TEST(TerminationSignalsTest, AnActionThatCannotBeReadLeavesTheSignalAsItIs) {
  WarningLines log;
  TerminationFlag flag;
  g_sigaction_fault = SigactionFault::kRead;
  g_sigaction_fault_signal = SIGINT;
  {
    TerminationSignals handlers = TerminationSignals::Install(flag);
    g_sigaction_fault = SigactionFault::kNone;
    EXPECT_THAT(SignalsOf(flag), ElementsAre(SIGHUP, SIGTERM));
    EXPECT_FALSE(HasHandler(SIGINT));
    EXPECT_TRUE(HasHandler(SIGTERM));
  }
  ASSERT_EQ(log.lines.size(), 1);
  EXPECT_THAT(log.lines[0],
              ::testing::HasSubstr("the signal's action is unknown"));
}

TEST(TerminationSignalsTest, AHandlerThatCannotBeSetLeavesTheSignalAsItWas) {
  WarningLines log;
  TerminationFlag flag;
  g_sigaction_fault = SigactionFault::kInstall;
  g_sigaction_fault_signal = SIGTERM;
  {
    TerminationSignals handlers = TerminationSignals::Install(flag);
    g_sigaction_fault = SigactionFault::kNone;
    EXPECT_THAT(SignalsOf(flag), ElementsAre(SIGHUP, SIGINT));
    EXPECT_FALSE(HasHandler(SIGTERM));
    EXPECT_TRUE(HasHandler(SIGINT));
  }
  ASSERT_EQ(log.lines.size(), 1);
  EXPECT_THAT(log.lines[0], ::testing::HasSubstr("the signal has no handler"));
}

// A handler that stays (the restore fails) must not end the process when its
// signal comes: it finds no flag and does nothing.
TEST(TerminationSignalsTest, AHandlerThatStaysAfterTheEndSetsNothing) {
  WarningLines log;
  TerminationFlag flag;
  {
    TerminationSignals handlers = TerminationSignals::Install(flag);
    g_sigaction_fault = SigactionFault::kRestore;
    g_sigaction_fault_signal = SIGTERM;
  }
  g_sigaction_fault = SigactionFault::kNone;
  ASSERT_TRUE(HasHandler(SIGTERM));
  Deliver(SIGTERM);
  EXPECT_FALSE(flag.IsSet());
  EXPECT_THAT(syscalls::sigaction(SIGTERM, SIG_DFL), IsOk());
  ASSERT_EQ(log.lines.size(), 1);
  EXPECT_THAT(log.lines[0],
              ::testing::HasSubstr("the signal's handler stays installed"));
}

// Run puts the mask it found back when it ends. If that fails the daemon's
// termination signals stay blocked, which the log says; the test puts the
// mask back itself.
TEST(SessionLoopSignalTest, AMaskThatCannotBeRestoredIsLogged) {
  WarningLines log;
  sigset_t none;
  sigemptyset(&none);
  absl::StatusOr<sigset_t> before =
      syscalls::pthread_sigmask_old(SIG_BLOCK, none);
  ASSERT_THAT(before, IsOk());
  Script script;
  g_restore_mask_error = EINVAL;
  EXPECT_THAT(RunLoop(script, /*set_callback=*/true, {.exited = true}), IsOk());
  EXPECT_EQ(g_restore_mask_error, 0) << "the restore was not attempted";
  EXPECT_THAT(syscalls::pthread_sigmask(SIG_SETMASK, *before), IsOk());
  ASSERT_EQ(log.lines.size(), 1);
  EXPECT_THAT(log.lines[0], ::testing::HasSubstr("stay blocked"));
}

// The read of the signalfd that a ready poll was followed by fails: the
// signal stays pending, which the log says, and the session ends as for any
// termination signal (the handler runs when Run restores the mask).
TEST(SessionLoopSignalTest, ASignalThatCannotBeReadStillEndsTheSession) {
  WarningLines log;
  Script script;
  g_signalfd_read_error = EINVAL;
  EXPECT_THAT(
      RunLoop(
          script, /*set_callback=*/true,
          {.handle_signals = true, .term_before_wait = 1, .idle_device = true}),
      IsOk());
  EXPECT_EQ(g_signalfd_read_error, 0) << "the read was not attempted";
  EXPECT_TRUE(script.exited);
  ASSERT_EQ(log.lines.size(), 1);
  EXPECT_THAT(log.lines[0], ::testing::HasSubstr("stays pending"));
}

}  // namespace

// The calls of SessionLoop that the fault tests fail, by their mangled
// names, as subprocess_test's do.
// NOLINTBEGIN(misc-use-internal-linkage): the linker resolves these names
absl::Status RealSigmask(int how, const sigset_t &set) asm(
    "__real__ZN7bedrock8syscalls15pthread_sigmaskEiRK10__sigset_t");
absl::Status WrapSigmask(int how, const sigset_t &set) asm(
    "__wrap__ZN7bedrock8syscalls15pthread_sigmaskEiRK10__sigset_t");
absl::StatusOr<int> RealSignalfdRead(const FileDescriptor &fd) asm(
    "__real__ZN7bedrock8syscalls13signalfd_readERKNS_14FileDescriptorE");
absl::StatusOr<int> WrapSignalfdRead(const FileDescriptor &fd) asm(
    "__wrap__ZN7bedrock8syscalls13signalfd_readERKNS_14FileDescriptorE");
// NOLINTEND(misc-use-internal-linkage)

absl::Status WrapSigmask(int how, const sigset_t &set) {
  if (how != SIG_SETMASK || g_restore_mask_error == 0) {
    return RealSigmask(how, set);
  }
  [[gnu::section("dcfs_wrappers"), gnu::used]] static constinit WrapperCalls
      calls asm(
          "__dcfs_wrapper_calls_"
          "_ZN7bedrock8syscalls15pthread_sigmaskEiRK10__sigset_t"){
          WrapperScope::kScenario, ""};
  calls.Fired();
  return ErrnoToStatus(std::exchange(g_restore_mask_error, 0),
                       "pthread_sigmask");
}

absl::StatusOr<int> WrapSignalfdRead(const FileDescriptor &fd) {
  if (g_signalfd_read_error == 0) return RealSignalfdRead(fd);
  [[gnu::section("dcfs_wrappers"), gnu::used]] static constinit WrapperCalls
      calls asm(
          "__dcfs_wrapper_calls_"
          "_ZN7bedrock8syscalls13signalfd_readERKNS_14FileDescriptorE"){
          WrapperScope::kScenario, ""};
  calls.Fired();
  return ErrnoToStatus(std::exchange(g_signalfd_read_error, 0),
                       "signalfd read");
}

}  // namespace dcfs
