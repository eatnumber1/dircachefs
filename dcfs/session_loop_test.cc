// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// SessionLoop's FUSE_INIT callback, which tells the waiting mount.dcfs
// wrapper that dcfs is serving, the request unique it publishes around
// each handler, and its reads of a device whose request was taken back. A
// libfuse session with custom io (as fuse_request_channel_test.cc) whose
// read() hands out forged requests: the callback runs once, after the INIT
// reply was written, and never when the INIT is refused.

#include <sys/types.h>
#include <sys/uio.h>

#include "absl/status/statusor.h"
#include "fuse_opt.h"
#define FUSE_USE_VERSION FUSE_MAKE_VERSION(3, 18)

#include <fcntl.h>

#include <bit>
#include <cerrno>
#include <cstdint>
#include <cstring>
#include <deque>
#include <string>
#include <utility>
#include <vector>

#include "absl/functional/any_invocable.h"
#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "dcfs/backing_syscalls.h"
#include "dcfs/fd.h"
#include "dcfs/session_loop.h"
#include "dcfs/status.h"
#include "dcfs/syscalls.h"
#include "dcfs/testonly/files.h"
#include "fuse_kernel.h"
#include "fuse_lowlevel.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::testing::ElementsAre;

// What the fake channel and the ops record, in order.
struct Script {
  // Handed out by read(), then ENODEV. An empty one is a request the kernel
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
  // The slot SessionLoop publishes the request's unique in
  // (Context::request_unique), and what it held as each op ran.
  uint64_t slot = 0;
  std::vector<uint64_t> uniques;
  bool refuse_init = false;
  // Whether each statfs drops the kernel's cached attributes of the root
  // (SessionLoop::DropAttributes), and what each drop returned.
  bool statfs_drops = false;
  std::vector<absl::Status> drops;
  // The errno the device's write of a notification fails with (0: none),
  // as the kernel's for one it refuses.
  int notify_errno = 0;
};

ssize_t FakeRead(int fd, void *buf, size_t size, void *userdata) {
  auto *script = static_cast<Script *>(userdata);
  // The end of the script: the device is gone, as after an unmount.
  if (script->requests.empty()) {
    errno = ENODEV;
    return -1;
  }
  std::string request = std::move(script->requests.front());
  script->requests.pop_front();
  if (request.empty()) {
    // The session owns its descriptor.
    BorrowedFd device(fd);
    absl::StatusOr<int> flags = syscalls::fcntl<F_GETFL>(device.get());
    EXPECT_THAT(flags, absl_testing::IsOk());
    script->empty_reads.emplace_back(
        (flags.value_or(0) & O_NONBLOCK) != 0 ? "non-blocking" : "blocking");
    errno = EAGAIN;
    return -1;
  }
  EXPECT_LE(request.size(), size);
  std::memcpy(buf, request.data(), request.size());
  return static_cast<ssize_t>(request.size());
}

ssize_t FakeWritev(int, struct iovec *iov, int count, void *userdata) {
  auto *script = static_cast<Script *>(userdata);
  ssize_t total = 0;
  for (int i = 0; i < count; ++i) total += static_cast<ssize_t>(iov[i].iov_len);
  struct fuse_out_header out{};
  EXPECT_GE(iov[0].iov_len, sizeof(out));
  std::memcpy(&out, iov[0].iov_base, sizeof(out));
  // A notification is the one write of unique 0 (fuse_kernel.h).
  if (out.unique == 0) {
    script->events.emplace_back("notify");
    if (script->notify_errno != 0) {
      errno = script->notify_errno;
      return -1;
    }
    return total;
  }
  script->events.emplace_back("write");
  return total;
}

void FakeInit(void *userdata, struct fuse_conn_info *conn) {
  auto *script = static_cast<Script *>(userdata);
  script->events.emplace_back("init");
  script->uniques.push_back(script->slot);
  // The way fuse_ops.cc's Init refuses: a wanted flag libfuse did not offer.
  if (script->refuse_init) {
    conn->want_ext |= std::bit_floor(~conn->capable_ext);
  }
}

// An op at whose interruption point the loop drains the device, as
// DirCacheFS's ops do through Context::interrupts, the first
// Script::draining_statfs times; it records the unique it ran under.
void FakeStatfs(fuse_req_t req, fuse_ino_t) {
  auto *script = static_cast<Script *>(fuse_req_userdata(req));
  script->uniques.push_back(script->slot);
  if (script->draining_statfs > 0) {
    --script->draining_statfs;
    script->loop->Begin(req);
    script->interrupted.push_back(script->loop->Interrupted());
    script->loop->End();
  }
  if (script->statfs_drops) {
    script->drops.push_back(script->loop->DropAttributes(FUSE_ROOT_ID));
  }
  fuse_reply_err(req, ENOENT);
}

template <typename T>
void Append(std::string &out, const T &value) {
  out.append(reinterpret_cast<const char *>(&value), sizeof(value));
}

// The unique of InitRequest().
constexpr uint64_t kInitUnique = 1;

std::string InitRequest() {
  struct fuse_in_header hdr = {};
  struct fuse_init_in in = {};
  in.major = FUSE_KERNEL_VERSION;
  in.minor = FUSE_KERNEL_MINOR_VERSION;
  hdr.opcode = FUSE_INIT;
  hdr.unique = kInitUnique;
  hdr.len = static_cast<uint32_t>(sizeof(hdr) + sizeof(in));
  std::string out;
  Append(out, hdr);
  Append(out, in);
  return out;
}

// A FUSE_STATFS of the root (it has no body), of unique `unique`.
std::string StatfsRequest(uint64_t unique = kInitUnique + 1) {
  struct fuse_in_header hdr = {};
  hdr.opcode = FUSE_STATFS;
  hdr.unique = unique;
  hdr.nodeid = FUSE_ROOT_ID;
  hdr.len = static_cast<uint32_t>(sizeof(hdr));
  std::string out;
  Append(out, hdr);
  return out;
}

// What has happened when Run starts.
struct BeforeRun {
  // fuse_session_exit, as a SIGTERM's handler calls it.
  bool exited = false;
  // How the session's stand-in for /dev/fuse, /dev/null, was opened.
  int device_flags = O_RDWR;
  // Whether the loop also polls an always-readable descriptor (/dev/null),
  // whose callback records each of its polls as the event "poll".
  bool record_polls = false;
  // The loop's end check (SetEndCheck), if any.
  absl::AnyInvocable<absl::Status()> end_check;
};

// Runs a SessionLoop over `script`; returns Run()'s result.
absl::Status RunLoop(Script &script, bool set_callback = true,
                     BeforeRun before = {}) {
  struct fuse_lowlevel_ops ops = {};
  ops.init = FakeInit;
  ops.statfs = FakeStatfs;
  char arg0[] = "session_loop_test";
  char *argv[] = {arg0};
  struct fuse_args args = FUSE_ARGS_INIT(1, argv);
  struct fuse_session *se = fuse_session_new(&args, &ops, sizeof(ops), &script);
  EXPECT_NE(se, nullptr);
  struct fuse_custom_io io = {};
  io.read = FakeRead;
  io.writev = FakeWritev;
  absl::StatusOr<FileDescriptor> dummy =
      BackingOpenat(DirFd::Cwd(), "/dev/null", before.device_flags);
  EXPECT_THAT(dummy, absl_testing::IsOk());
  EXPECT_EQ(fuse_session_custom_io(se, &io, sizeof(io),
                                   ReleaseDescriptor(std::move(*dummy))),
            0);
  if (before.exited) fuse_session_exit(se);
  // Outlives the loop, as AddOnReadable requires.
  absl::StatusOr<FileDescriptor> polled =
      BackingOpenat(DirFd::Cwd(), "/dev/null", O_RDONLY);
  absl::Status served;
  {
    SessionLoop loop(se, script.slot);
    script.loop = &loop;
    if (set_callback) {
      loop.SetOnInit([&script] { script.events.emplace_back("on_init"); });
    }
    if (before.record_polls) {
      EXPECT_THAT(polled, absl_testing::IsOk());
      loop.AddOnReadable(*polled,
                         [&script] { script.events.emplace_back("poll"); });
    }
    if (before.end_check) loop.SetEndCheck(std::move(before.end_check));
    served = loop.Run();
    script.loop = nullptr;
  }
  fuse_session_destroy(se);
  return served;
}

TEST(SessionLoopOnInitTest, RunsOnceAfterTheInitReplyWasWritten) {
  Script script;
  script.requests = {InitRequest()};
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
  EXPECT_THAT(script.events, ElementsAre("init", "write"));
}

TEST(SessionLoopOnInitTest, RunsAtMostOnce) {
  Script script;
  script.requests = {InitRequest(), InitRequest()};
  RunLoop(script).IgnoreError();
  int calls = 0;
  for (const std::string &event : script.events) calls += event == "on_init";
  EXPECT_EQ(calls, 1);
}

TEST(SessionLoopOnInitTest, NoCallbackIsFine) {
  Script script;
  script.requests = {InitRequest()};
  EXPECT_THAT(RunLoop(script, /*set_callback=*/false), absl_testing::IsOk());
}

// An exited session ends the loop, OK.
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
  constexpr uint64_t kFirst = kInitUnique + 1;
  constexpr uint64_t kReadAhead = kInitUnique + 2;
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
  constexpr uint64_t kFirst = kInitUnique + 1;
  script.requests = {InitRequest(), StatfsRequest(kFirst),
                     StatfsRequest(kFirst + 1)};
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

// The same after a readable extra's callback (DirCacheFS::OnScanDone
// commits too): the loop ends before it serves the request that came with
// it.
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
  constexpr uint64_t kFirst = kInitUnique + 1;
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

}  // namespace
}  // namespace dcfs
