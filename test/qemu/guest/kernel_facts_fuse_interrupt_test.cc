// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What the kernel does with FUSE_INTERRUPT, seen by a server of the test's
// own (test/qemu/guest/raw_fuse.h): a caller (a child of the test) blocks in
// a STATFS of the mount, a signal ends its wait, and the server reads and
// answers by hand. The signal is SIGSTOP: not fatal, so the caller's wait for
// the reply goes on after the interrupt is queued (fs/fuse/dev.c:
// request_wait_answer), and the child stops only after the reply. Every wait
// is for an event: the device's poll and read, and a pidfd. Linux v7.3-rc7;
// the functions named are the same at v6.18 and v6.12.
#include <fcntl.h>
#include <linux/fuse.h>
// include-cleaner looks for the SIG* macros in <signal.h>, not <csignal>.
// NOLINTNEXTLINE(modernize-deprecated-headers): the macros' header
#include <signal.h>
#include <sys/poll.h>
#include <sys/wait.h>

#include <cerrno>
#include <csignal>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>

#include "absl/container/fixed_array.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "dcfs/backing_syscalls.h"
#include "dcfs/fd.h"
#include "dcfs/fuse_wire.h"
#include "dcfs/status.h"
#include "dcfs/syscalls.h"
#include "dcfs/syscalls_process.h"
#include "dcfs/testonly/assert_ok_and_assign.h"
#include "dcfs/testonly/process.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/raw_fuse.h"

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
      BackingOpenat(DirFd::Cwd(), fuse.mountpoint(), O_PATH | O_DIRECTORY));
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
      std::span(message->data(), message->size()), SessionState::kInitialized);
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
  t.fuse->Fail(t.statfs.unique | kInterruptBit, EAGAIN);
  ExpectInterruptOf(*t.fuse, t.statfs.unique);
  t.fuse->SendStatfs(t.statfs.unique);
  ExpectNothingReadable(*t.fuse);
  Reap(t.caller);
}

}  // namespace
}  // namespace dcfs
