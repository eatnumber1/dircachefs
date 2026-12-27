// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What /proc/TID/syscall shows a FUSE server of the thread whose request it is
// answering (F1045): only it tells a chown(2) of nobody new from the removal of
// the set-id bits before a write, which are the same SETATTR. It says "running"
// of a thread that has not gone to sleep yet (lib/syscall.c:
// task_current_syscall): the server then waits for its next context switch or
// its exit (kernel/events/core.c:perf_poll), and looks again. Read at Linux
// v7.3-rc7, v6.18 and v6.12, and run on each, with the system calls of i386
// programs too.
#include <fcntl.h>
#include <linux/fuse.h>
#include <linux/limits.h>
#include <sched.h>
// include-cleaner looks for the SIG* macros in <signal.h>, not <csignal>.
// NOLINTNEXTLINE(modernize-deprecated-headers): the macros' header
#include <signal.h>
#include <sys/mman.h>
#include <sys/poll.h>
#include <sys/socket.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <iterator>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/functional/function_ref.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/context_switches.h"
#include "bedrock/fd.h"
#include "bedrock/proc_status.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/syscalls_process.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "bedrock/testonly/syscalls_extra.h"
#include "fusewire/chown_calls.h"
#include "fusewire/fuse_wire.h"
#include "fusewire/testonly/raw_fuse.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/guest.h"
#include "test/qemu/guest/i386_calls.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;

// include/linux/sched.h, the same on the three kernels; the ninth field of
// /proc/TID/stat (proc_pid_stat(5)).
constexpr uint64_t kPfIoWorker = 0x10;
constexpr uint64_t kPfKthread = 0x00200000;
// An id that chown(2) leaves as it is, as the C library passes it and as a
// caller that fills the whole register does. The kernel takes the lower half.
constexpr uint64_t kSameId = std::numeric_limits<uint32_t>::max();
constexpr uint64_t kSameIdWide = std::numeric_limits<uint64_t>::max();
// The same for i386's calls of 16-bit ids (kernel/uid16.c).
constexpr uint64_t kSameId16 = std::numeric_limits<uint16_t>::max();
constexpr mode_t kSetuidMode = 04755;
constexpr uint64_t kLength = 4;

// The line of /proc/`tid`/syscall.
absl::StatusOr<std::string> SyscallLine(pid_t tid) {
  ASSIGN_OR_RETURN(std::string text,
                   ReadFileToString(absl::StrCat("/proc/", tid, "/syscall")));
  return std::string(absl::StripAsciiWhitespace(text));
}

// The system call that thread `tid` waits in, once it waits.
absl::StatusOr<ProcSyscall> CallOf(pid_t tid) {
  ASSIGN_OR_RETURN(ContextSwitches switches, ContextSwitches::Open(tid));
  while (true) {
    // Read after the event is open: a switch from here on ends the wait.
    ASSIGN_OR_RETURN(std::string line, SyscallLine(tid));
    ASSIGN_OR_RETURN(std::optional<ProcSyscall> call, ParseProcSyscall(line));
    if (call.has_value()) return *call;
    ASSIGN_OR_RETURN(bool lives, switches.Await());
    if (!lives) return InternalErrorBuilder() << "thread " << tid << " exited";
  }
}

// The PF_ flags of thread `tid`.
absl::StatusOr<uint64_t> FlagsOf(pid_t tid) {
  ASSIGN_OR_RETURN(std::string stat,
                   ReadFileToString(absl::StrCat("/proc/", tid, "/stat")));
  // The name may hold anything, a parenthesis too; the state follows it.
  std::vector<std::string_view> fields =
      absl::StrSplit(std::string_view(stat).substr(stat.rfind(')') + 2), ' ');
  constexpr size_t kFlagsAfterName = 6;
  uint64_t flags = 0;
  if (fields.size() <= kFlagsAfterName ||
      !absl::SimpleAtoi(fields[kFlagsAfterName], &flags)) {
    return InternalErrorBuilder() << "no flags: " << stat;
  }
  return flags;
}

// What the server sees of a caller while its request waits for the reply.
struct Seen {
  pid_t tid = 0;
  ProcSyscall call;
  uint64_t flags = 0;
};

// The look at the caller of a request that has not been answered.
class Look {
 public:
  void AtCallerOf(const RequestHeader &header) {
    seen_ = SeeThread(static_cast<pid_t>(header.pid));
  }
  // Looks at the caller of `fuse`'s next SETATTR, which must come while this
  // lives.
  void AtNextSetattrOf(RawFuse &fuse) {
    fuse.OnNext(FUSE_SETATTR, [this](const RequestHeader &header) {
      AtCallerOf(header);
      return false;  // The server answers it.
    });
  }
  const absl::StatusOr<Seen> &seen() const { return seen_; }

 private:
  static absl::StatusOr<Seen> SeeThread(pid_t tid) {
    ASSIGN_OR_RETURN(ProcSyscall call, CallOf(tid));
    ASSIGN_OR_RETURN(uint64_t flags, FlagsOf(tid));
    return Seen{.tid = tid, .call = call, .flags = flags};
  }

  absl::StatusOr<Seen> seen_ = InternalErrorBuilder() << "no request came";
};

bool SetsNothing(const RawFuse &fuse, size_t from) {
  AttrChanges set =
      Find<SetattrRequest>(fuse.Decoded(from), "SETATTR").second.changes;
  return !set.mode && !set.uid && !set.gid && !set.size && !set.atime &&
         !set.mtime && !set.kill_suidgid;
}

// What the server sees of `change`, which sends a SETATTR that sets nothing,
// made by alice without any capability.
absl::StatusOr<Seen> SeenOfAlices(RawFuse &fuse,
                                  absl::FunctionRef<absl::Status()> change) {
  Look look;
  look.AtNextSetattrOf(fuse);
  size_t from = fuse.LogSize();
  EXPECT_THAT(fuse.Serve([&] {
    return InChild(
        [&]() -> absl::StatusOr<std::string> {
          RETURN_IF_ERROR(change());
          return "ok";
        },
        Identity{.uid = kAliceUid, .gid = kAliceGid, .groups = {}});
  }),
              IsOkAndHolds("ok"));
  EXPECT_TRUE(SetsNothing(fuse, from));
  return look.seen();
}

// A mount whose file "f" is alice's and setuid.
absl::StatusOr<std::unique_ptr<RawFuse>> MountAlices(std::string_view name) {
  ASSIGN_OR_RETURN(std::unique_ptr<RawFuse> fuse,
                   RawFuse::Mount(name, {.default_permissions = true,
                                         .handle_killpriv_v2 = true}));
  fuse->SetAccess(kFile, kAliceUid, kAliceGid, kSetuidMode);
  return fuse;
}

// What a test passes for an argument of a system call.
enum class Argument : uint8_t {
  kNothing,  // 0
  kOne,
  kPathPointer,
  kFileDescriptor,    // of the file, open for writing
  kSourceDescriptor,  // of a file of kLength bytes at least
  kBufferPointer,     // to kLength bytes
  kBufferSize,        // kLength
  kVectorPointer,     // to an iovec of the buffer
  kWorkingDirectory,  // AT_FDCWD
  kNobodyNew,         // kSameId
  kNobodyNewWide,     // kSameIdWide
  kNobodyNew16,       // kSameId16
};

// Whose table a system call's number is of.
enum class Abi : uint8_t { kNative, kI386 };

// A system call that changes a file.
struct Changer {
  std::string_view name;
  int64_t number;
  std::array<Argument, kSyscallArguments> args;
  Abi abi = Abi::kNative;
};

using enum Argument;
constexpr Changer kNativeChangers[] = {
#ifdef SYS_chown
    {.name = "chown",
     .number = SYS_chown,
     .args = {kPathPointer, kNobodyNew, kNobodyNew}},
    {.name = "lchown",
     .number = SYS_lchown,
     .args = {kPathPointer, kNobodyNewWide, kNobodyNewWide}},
#endif
    {.name = "fchown",
     .number = SYS_fchown,
     .args = {kFileDescriptor, kNobodyNew, kNobodyNew}},
    {.name = "fchownat",
     .number = SYS_fchownat,
     .args = {kWorkingDirectory, kPathPointer, kNobodyNew, kNobodyNew}},
    {.name = "write",
     .number = SYS_write,
     .args = {kFileDescriptor, kBufferPointer, kBufferSize}},
    {.name = "pwrite64",
     .number = SYS_pwrite64,
     .args = {kFileDescriptor, kBufferPointer, kBufferSize}},
    {.name = "writev",
     .number = SYS_writev,
     .args = {kFileDescriptor, kVectorPointer, kOne}},
    {.name = "pwritev",
     .number = SYS_pwritev,
     .args = {kFileDescriptor, kVectorPointer, kOne}},
    {.name = "pwritev2",
     .number = SYS_pwritev2,
     .args = {kFileDescriptor, kVectorPointer, kOne}},
    {.name = "fallocate",
     .number = SYS_fallocate,
     .args = {kFileDescriptor, kNothing, kNothing, kBufferSize}},
    {.name = "sendfile",
     .number = SYS_sendfile,
     .args = {kFileDescriptor, kSourceDescriptor, kNothing, kBufferSize}},
};

// Those, and i386's: each call of the chown family, and writes.
std::vector<Changer> Changers() {
  std::vector<Changer> changers(std::begin(kNativeChangers),
                                std::end(kNativeChangers));
#ifdef __x86_64__
  auto add = [&](std::string_view name, int64_t number,
                 std::array<Argument, kSyscallArguments> args) {
    changers.push_back(
        {.name = name, .number = number, .args = args, .abi = Abi::kI386});
  };
  const I386Calls &calls = kI386Calls;
  add("i386-chown", calls.chown, {kPathPointer, kNobodyNew16, kNobodyNew16});
  add("i386-lchown", calls.lchown, {kPathPointer, kNobodyNew, kNobodyNew});
  add("i386-fchown", calls.fchown,
      {kFileDescriptor, kNobodyNew16, kNobodyNew16});
  add("i386-chown32", calls.chown32, {kPathPointer, kNobodyNew, kNobodyNew});
  add("i386-lchown32", calls.lchown32, {kPathPointer, kNobodyNew, kNobodyNew});
  add("i386-fchown32", calls.fchown32,
      {kFileDescriptor, kNobodyNew, kNobodyNew});
  add("i386-fchownat", calls.fchownat,
      {kWorkingDirectory, kPathPointer, kNobodyNew, kNobodyNew});
  add("i386-write", calls.write,
      {kFileDescriptor, kBufferPointer, kBufferSize});
  add("i386-pwrite64", calls.pwrite64,
      {kFileDescriptor, kBufferPointer, kBufferSize});
  add("i386-writev", calls.writev, {kFileDescriptor, kVectorPointer, kOne});
#endif
  return changers;
}

bool IsNobodyNew(Argument argument) {
  return argument == kNobodyNew || argument == kNobodyNewWide ||
         argument == kNobodyNew16;
}

// What the calls point to, below 4 GiB, where an i386 call reaches.
struct Pointed {
  std::array<char, PATH_MAX> path;
  std::array<char, kLength> data;
  iovec vector;
  // struct compat_iovec (include/linux/compat.h): two 32-bit numbers.
  std::array<uint32_t, 2> i386_vector;
};

absl::StatusOr<Pointed *absl_nonnull> MapPointed(std::string_view path) {
  if (path.size() >= PATH_MAX) return InternalErrorBuilder() << path;
  // For the life of the process, which is a child of the test.
  ASSIGN_OR_RETURN(
      void *absl_nonnull address,
      syscalls::mmap(nullptr, sizeof(Pointed), PROT_READ | PROT_WRITE,
                     MAP_PRIVATE | MAP_ANONYMOUS | MAP_32BIT, FileDescriptor(),
                     0));
  auto *pointed = new (address) Pointed{};
  std::ranges::copy(path, pointed->path.begin());
  pointed->vector = {.iov_base = pointed->data.data(), .iov_len = kLength};
  pointed->i386_vector = {
      static_cast<uint32_t>(reinterpret_cast<uintptr_t>(pointed->data.data())),
      kLength};
  return pointed;
}

uint64_t Pointer(const void *absl_nonnull address) {
  return reinterpret_cast<uintptr_t>(address);
}

// `changer` on `path`, which "f" of a RawFuse is.
absl::Status Make(const Changer &changer, const std::string &path) {
  ASSIGN_OR_RETURN(FileDescriptor file,
                   BackingOpenat(DirFd::kCwd, path, O_WRONLY));
  ASSIGN_OR_RETURN(FileDescriptor source,
                   BackingOpenat(DirFd::kCwd, "/proc/self/exe", O_RDONLY));
  ASSIGN_OR_RETURN(Pointed *absl_nonnull pointed, MapPointed(path));
  auto value = [&](Argument argument) -> SyscallArgument {
    switch (argument) {
      case kNothing:
        return uint64_t{0};
      case kOne:
        return uint64_t{1};
      case kPathPointer:
        return Pointer(pointed->path.data());
      case kFileDescriptor:
        return std::cref(file);
      case kSourceDescriptor:
        return std::cref(source);
      case kBufferPointer:
        return Pointer(pointed->data.data());
      case kBufferSize:
        return kLength;
      case kVectorPointer:
        return changer.abi == Abi::kI386 ? Pointer(&pointed->i386_vector)
                                         : Pointer(&pointed->vector);
      case kWorkingDirectory:
        return static_cast<uint64_t>(int64_t{AT_FDCWD});
      case kNobodyNew:
        return kSameId;
      case kNobodyNewWide:
        return kSameIdWide;
      case kNobodyNew16:
        return kSameId16;
    }
  };
  std::array<SyscallArgument, kSyscallArguments> args;
  std::ranges::transform(changer.args, args.begin(), value);
#ifdef __x86_64__
  if (changer.abi == Abi::kI386) {
    return MakeI386Syscall(changer.number, args).status();
  }
#endif
  return MakeSyscall(changer.number, args).status();
}

void ExpectShown(const Changer &changer, const Seen &seen) {
  EXPECT_EQ(seen.call.number, changer.number);
  EXPECT_EQ(seen.flags & (kPfIoWorker | kPfKthread), 0u);
  for (size_t i = 0; i < changer.args.size(); ++i) {
    if (!IsNobodyNew(changer.args[i])) continue;
    // What is above the kernel's own half of a register is not promised.
    EXPECT_EQ(static_cast<uint32_t>(seen.call.args[i]),
              changer.args[i] == kNobodyNew16 ? kSameId16 : kSameId);
  }
  EXPECT_EQ(IsAChownOfNobodyNew(seen.call),
            std::ranges::any_of(changer.args, IsNobodyNew));
}

TEST(CallerSyscallFactsTest, TheCallerOfASetattrIsShownInItsCall) {
  for (const Changer &changer : Changers()) {
    SCOPED_TRACE(changer.name);
    ASSERT_OK_AND_ASSIGN(std::unique_ptr<RawFuse> fuse,
                         MountAlices(absl::StrCat("call-", changer.name)));
    ASSERT_OK_AND_ASSIGN(Seen seen, SeenOfAlices(*fuse, [&] {
                           return Make(changer, fuse->In("f"));
                         }));
    ExpectShown(changer, seen);
  }
}

// The overlayfs makes the change in the thread that asked for it.
TEST(CallerSyscallFactsTest, SoItIsThroughAnOverlayfs) {
  for (const Changer &changer : Changers()) {
    SCOPED_TRACE(changer.name);
    ASSERT_OK_AND_ASSIGN(std::unique_ptr<RawFuse> fuse,
                         MountAlices(absl::StrCat("under-", changer.name)));
    std::string merged = absl::StrCat(TestTmp(), "/over-", changer.name);
    ASSERT_THAT(MountOverlayOn(*fuse, merged), IsOk());
    absl::StatusOr<Seen> seen = SeenOfAlices(
        *fuse, [&] { return Make(changer, absl::StrCat(merged, "/f")); });
    EXPECT_THAT(fuse->Serve([&] { return BackingUmount2(merged, 0); }), IsOk());
    ASSERT_THAT(seen, IsOk());
    ExpectShown(changer, *seen);
  }
}

// A thread that is not its process's first has its own line.
TEST(CallerSyscallFactsTest, AThreadIsShownByItsOwnId) {
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<RawFuse> fuse, MountAlices("thread"));
  Look look;
  look.AtNextSetattrOf(*fuse);
  // Serve calls it on a thread of its own.
  EXPECT_THAT(fuse->Serve([&] {
    return BackingFchownat(DirFd::kCwd, fuse->In("f"), static_cast<uid_t>(-1),
                           static_cast<gid_t>(-1), 0);
  }),
              IsOk());
  ASSERT_THAT(look.seen(), IsOk());
  EXPECT_EQ(look.seen()->tid, fuse->caller_thread());
  EXPECT_NE(look.seen()->tid, syscalls::getpid());
  EXPECT_EQ(look.seen()->call.number, SYS_fchownat);
}

// A worker of an io_uring shows the registers its creator had when it made it,
// whatever the worker does (kernel/fork.c:create_io_thread), so its line says
// nothing; its flags say that it is one.
TEST(CallerSyscallFactsTest, AnIoUringWorkerIsTheOneItsFlagsName) {
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<RawFuse> fuse, MountAlices("worker"));
  auto write = [&]() -> absl::Status {
    ASSIGN_OR_RETURN(FileDescriptor fd,
                     BackingOpenat(DirFd::kCwd, fuse->In("f"), O_WRONLY));
    std::array<std::byte, kLength> data = {};
    return WriteByIoUringWorker(fd, data).status();
  };
  ASSERT_OK_AND_ASSIGN(Seen seen, SeenOfAlices(*fuse, write));
  EXPECT_NE(seen.flags & kPfIoWorker, 0u);
  EXPECT_EQ(seen.call.number, SYS_io_uring_enter);
}

// A process that never sleeps, in no system call.
absl::StatusOr<pid_t> StartSpinning() {
  ASSIGN_OR_RETURN(pid_t pid, syscalls::fork());
  if (pid == 0) {
    std::atomic<uint64_t> turns = 0;
    while (true) turns.fetch_add(1, std::memory_order_relaxed);
  }
  return pid;
}

absl::Status KillAndReap(pid_t pid) {
  RETURN_IF_ERROR(syscalls::kill(pid, SIGKILL));
  int status = 0;
  return syscalls::waitpid(pid, &status, 0).status();
}

// A caller killed while its SETATTR waits stays in the call until the reply
// (fs/fuse/dev.c:request_wait_answer), so its id is no other thread's.
TEST(CallerSyscallFactsTest, AKilledCallerStaysInItsCall) {
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<RawFuse> fuse, MountAlices("killed"));
  Look look;
  fuse->OnNext(FUSE_SETATTR, [&](const RequestHeader &header) {
    EXPECT_THAT(syscalls::kill(static_cast<pid_t>(header.pid), SIGKILL),
                IsOk());
    // The device has the request's INTERRUPT once the caller has seen the
    // signal: no other request comes.
    EXPECT_THAT(syscalls::poll(fuse->device(), POLLIN, -1),
                IsOkAndHolds(POLLIN));
    look.AtCallerOf(header);
    return false;
  });
  int status = 0;
  EXPECT_THAT(fuse->Serve([&]() -> absl::Status {
    ASSIGN_OR_RETURN(pid_t pid, syscalls::fork());
    if (pid == 0) {
      absl::Status changed =
          BackingFchownat(DirFd::kCwd, fuse->In("f"), static_cast<uid_t>(-1),
                          static_cast<gid_t>(-1), 0);
      syscalls::_exit(changed.ok() ? 0 : 1);
    }
    return syscalls::waitpid(pid, &status, 0).status();
  }),
              IsOk());
  EXPECT_TRUE(WIFSIGNALED(status));
  ASSERT_THAT(look.seen(), IsOk());
  EXPECT_EQ(look.seen()->call.number, SYS_fchownat);
}

// The wait is over at the first switch after the event was opened, of a thread
// that was preempted too: on one CPU, whoever reads /proc has preempted it.
// So it is for a server of a real-time priority, which a loop that only looked
// again would keep the thread from ever running.
TEST(CallerSyscallFactsTest, ARunningThreadIsShownOnceItSleeps) {
  for (int policy : {SCHED_OTHER, SCHED_FIFO}) {
    SCOPED_TRACE(policy);
    ASSERT_OK_AND_ASSIGN(auto sockets,
                         syscalls::socketpair(AF_UNIX, SOCK_STREAM, 0));
    std::atomic<bool> may_sleep = false;
    std::atomic<pid_t> tid = 0;
    std::thread spinning([&] {
      tid.store(syscalls::gettid());
      tid.notify_one();
      while (!may_sleep) {
      }
      EXPECT_THAT(syscalls::poll(sockets.first, POLLIN, -1),
                  IsOkAndHolds(POLLIN));
    });
    tid.wait(0);
    ASSERT_THAT(
        syscalls::sched_setscheduler(0, policy, policy == SCHED_FIFO ? 1 : 0),
        IsOk());
    EXPECT_THAT(SyscallLine(tid), IsOkAndHolds("running"));
    may_sleep = true;
    absl::StatusOr<ProcSyscall> call = CallOf(tid);
    EXPECT_THAT(syscalls::sched_setscheduler(0, SCHED_OTHER, 0), IsOk());
    EXPECT_THAT(syscalls::send(sockets.second, "x", 1, 0), IsOkAndHolds(1u));
    spinning.join();
    ASSERT_THAT(call, IsOk());
    EXPECT_EQ(call->number, SYS_poll);
  }
}

// A thread that exits without a sleep ends the wait for one.
TEST(CallerSyscallFactsTest, AnExitEndsTheWaitForASwitch) {
  ASSERT_OK_AND_ASSIGN(pid_t pid, StartSpinning());
  ASSERT_OK_AND_ASSIGN(ContextSwitches switches, ContextSwitches::Open(pid));
  EXPECT_THAT(SyscallLine(pid), IsOkAndHolds("running"));
  EXPECT_THAT(KillAndReap(pid), IsOk());
  // The switches until the exit first, perhaps.
  absl::StatusOr<bool> lives = switches.Await();
  while (lives.ok() && *lives) lives = switches.Await();
  EXPECT_THAT(lives, IsOkAndHolds(false));
}

}  // namespace
}  // namespace dcfs
