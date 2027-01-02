// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// No proof, and none tried: what a program is told when a connection ends is
// the kernel's, and crux runs no coroutine. ring_dispatch_test has the order of
// the steps.
//
// A SIGTERM while a handler of today makes a change for a program, over the
// kernel's own ring: the program is told that the change was made.

// include-cleaner attributes sigset_t to this header, not to <signal.h>.
#include <bits/types/sigset_t.h>
#include <fcntl.h>
// The SIG* names: include-cleaner looks for them in <signal.h>, not
// <csignal>.
// NOLINTNEXTLINE(modernize-deprecated-headers): the names' header.
#include <signal.h>
#include <sys/mount.h>  // IWYU pragma: keep (MNT_DETACH)
#include <sys/stat.h>

#include <cerrno>
#include <cstdint>
#include <memory>
#include <string>
#include <variant>
#include <vector>

#include "absl/cleanup/cleanup.h"
#include "absl/functional/overload.h"
#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/blocking_pool.h"
#include "bedrock/fd.h"
#include "bedrock/syscalls.h"
#include "bedrock/syscalls_process.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/thread.h"
#include "dcfs/fuse_request.h"
#include "dcfs/ring_dispatch.h"
#include "fusewire/connection.h"
#include "fusewire/connection_end.h"
#include "fusewire/fuse_mount.h"
#include "fusewire/fuse_wire.h"
#include "fusewire/init_choice.h"
#include "fusewire/kernel_ring.h"
#include "fusewire/proc_dir.h"
#include "fusewire/ring_threads.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/guest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;

// The node of the directory that is made.
constexpr uint64_t kMade = 2;

// Has no names. Makes a directory, and ends this process's service meanwhile.
class StoppedInAChange final : public RequestHandler {
 public:
  void Serve(const DecodedRequest &request, ReplySink &sink) override {
    FuseRequest reply(sink, request);
    std::visit(absl::Overload{
                   [&](const LookupRequest &) {
                     EXPECT_THAT(reply.ReplyErrno(ENOENT), IsOk());
                   },
                   [&](const MkdirRequest &) {
                     EXPECT_THAT(syscalls::kill(syscalls::getpid(), SIGTERM),
                                 IsOk());
                     EntryReply made = {};
                     made.nodeid = kMade;
                     made.attr.st_ino = kMade;
                     made.attr.st_mode = S_IFDIR | S_IRWXU;
                     made.attr.st_nlink = 2;
                     EXPECT_THAT(reply.ReplyEntry(made), IsOk());
                   },
                   [&](const ForgetRequest &) { reply.ReplyNone(); },
                   [&](const BatchForgetRequest &) { reply.ReplyNone(); },
                   [&](const auto &) {
                     EXPECT_THAT(reply.ReplyUnsupported(), IsOk());
                   }},
               request.body);
  }
  bool AfterRequest() override { return false; }
  bool ForgetsFirst() const override { return false; }
  absl::StatusOr<InitChoice> Init(const InitOffer &offer) override {
    return InitChoice{.grants = InitGrants(offer), .limits = {}};
  }
  void Destroy() override {}
};

void MakeDirectory(const std::string &path, absl::Status &made) {
  made = BackingMkdirat(DirFd::kCwd, path, S_IRWXU);
}

TEST(RingDispatchStopTest, AProgramHearsOfAChangeThatAStopCameInto) {
  // First: it loads the module, which has the switch.
  ASSERT_OK_AND_ASSIGN(FileDescriptor device,
                       BackingOpenat(DirFd::kCwd, kFuseDevice, O_RDWR));
  ASSERT_THAT(WriteFile(fusewire::kKernelRingSwitch, "1"), IsOk());
  ASSERT_THAT(fusewire::RequireKernelRing(), IsOk());
  // Blocked on every thread that is started from here on, so that it stays for
  // the descriptor.
  sigset_t term;
  sigemptyset(&term);
  sigaddset(&term, SIGTERM);
  ASSERT_THAT(syscalls::pthread_sigmask(SIG_BLOCK, term), IsOk());
  ASSERT_OK_AND_ASSIGN(FileDescriptor stop, syscalls::signalfd(term));
  ASSERT_OK_AND_ASSIGN(FileDescriptor stopped, syscalls::eventfd(0));

  std::string mountpoint = absl::StrCat(::testing::TempDir(), "/stop");
  ASSERT_THAT(BackingMkdirat(DirFd::kCwd, mountpoint, S_IRWXU), IsOk());
  std::string data = FuseMountData({}, syscalls::FuseDeviceOption(device),
                                   syscalls::getuid(), syscalls::getgid());
  ASSERT_THAT(BackingMount("stop", mountpoint, "fuse", 0, data.c_str()),
              IsOk());
  absl::Cleanup unmount = [&] {
    EXPECT_THAT(BackingUmount2(mountpoint, MNT_DETACH), IsOk());
  };

  StoppedInAChange handler;
  ASSERT_OK_AND_ASSIGN(ProcDir proc, ProcDir::Open());
  RingInterrupts interrupts(proc);
  RingDispatch dispatch(handler, interrupts,
                        {.watches = {},
                         .end_check = [] { return absl::OkStatus(); },
                         .stop = stop,
                         .stopped = stopped});
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<bedrock::BlockingPool> pool,
                       bedrock::BlockingPool::Create("turns"));
  ASSERT_OK_AND_ASSIGN(std::vector<fusewire::RingThread> plan,
                       fusewire::OneRingThreadHere());
  auto choose = [&](const InitOffer &offer) { return handler.Init(offer); };
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<fusewire::Connection> connection,
                       fusewire::Connection::Start(device, mountpoint, choose,
                                                   plan, dispatch, *pool));
  absl::Status made = absl::UnknownError("It has not ended");
  {
    ASSERT_OK_AND_ASSIGN(bedrock::Thread program,
                         bedrock::Thread::Start({.name = "program"}, [&] {
                           MakeDirectory(absl::StrCat(mountpoint, "/made"),
                                         made);
                         }));
    EXPECT_THAT(connection->Serve(stopped),
                IsOkAndHolds(fusewire::EndedBy::kStop));
  }
  EXPECT_THAT(made, IsOk());
}

}  // namespace
}  // namespace dcfs
