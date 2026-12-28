// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "bedrock/proc_status.h"

#include <linux/capability.h>
#include <sched.h>
// include-cleaner looks for the SIG* macros in <signal.h>, not <csignal>.
// NOLINTNEXTLINE(modernize-deprecated-headers): the macros' header
#include <signal.h>
#include <sys/syscall.h>
#include <sys/types.h>

#include <atomic>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <future>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "bedrock/context_switches.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/syscalls_process.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "bedrock/testonly/process.h"
#include "bedrock/testonly/process_in_call.h"
#include "bedrock/testonly/syscalls_extra.h"
#include "bedrock/testonly/thread_at_fsuid.h"
#include "fusewire/proc_dir.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::AllOf;
using ::testing::ElementsAre;
using ::testing::Field;
using ::testing::IsEmpty;
using ::testing::Not;
using ::testing::Optional;
using ::testing::UnorderedElementsAreArray;

// The lines of a status file that matter, as the kernel prints them, among
// lines that do not.
constexpr char kStatus[] =
    "Name:\tsh\n"
    "Uid:\t1000\t1001\t1002\t1003\n"
    "Gid:\t2000\t2001\t2002\t2003\n"
    "FDSize:\t64\n"
    "Groups:\t10 2000 \n"
    "CapInh:\t0000000000000000\n"
    "CapPrm:\t000001ffffffffff\n"
    "CapEff:\t0000000000000010\n";

TEST(ProcStatusTest, ParsesTheFilesystemUidGroupsAndEffectiveCapabilities) {
  ASSERT_OK_AND_ASSIGN(ProcCredentials parsed, ParseProcStatus(kStatus));
  EXPECT_EQ(parsed.fsuid, 1003u);
  EXPECT_THAT(parsed.groups, ElementsAre(10u, 2000u));
  EXPECT_EQ(parsed.cap_effective.ToKernel(), uint64_t{1} << CAP_FSETID);
}

TEST(ProcStatusTest, AnEmptyGroupsLineIsNoGroups) {
  ASSERT_OK_AND_ASSIGN(ProcCredentials parsed,
                       ParseProcStatus("Uid:\t0\t0\t0\t0\nGroups:\t\n"
                                       "CapEff:\t000001ffffffffff\n"));
  EXPECT_THAT(parsed.groups, IsEmpty());
  EXPECT_EQ(parsed.cap_effective.ToKernel(), uint64_t{0x000001ffffffffff});
}

// Whatever the kernel would never write is refused as an invalid argument,
// each line on its own.
TEST(ProcStatusTest, WhatIsNotAStatusFileIsRefused) {
  std::string uid = "Uid:\t0\t0\t0\t0\n";
  std::string groups = "Groups:\t0\n";
  std::string cap = "CapEff:\t0\n";
  for (const std::string &status : {
           absl::StrCat(groups, cap),                     // no Uid
           absl::StrCat(uid, cap),                        // no Groups
           absl::StrCat(uid, groups),                     // no CapEff
           absl::StrCat("Uid:\t0\t0\t0\n", groups, cap),  // three uids
           absl::StrCat(uid, "Groups:\twheel\n", cap),    // not a gid
           absl::StrCat(uid, groups, "CapEff:\tzz\n"),    // not hex
       }) {
    EXPECT_THAT(ParseProcStatus(status),
                StatusIs(absl::StatusCode::kInvalidArgument))
        << status;
  }
}

// The test runs as the guest's root, in the init user namespace.
TEST(ProcStatusTest, ReadsThisProcess) {
  // More groups than the guest's root has; getgroups(2) fails on fewer.
  constexpr size_t kEnoughGroups = 64;
  std::vector<gid_t> groups(kEnoughGroups);
  ASSERT_OK_AND_ASSIGN(
      int n,
      syscalls::getgroups(static_cast<int>(groups.size()), groups.data()));
  groups.resize(static_cast<size_t>(n));
  ASSERT_OK_AND_ASSIGN(ProcDir proc, ProcDir::Open());
  ASSERT_OK_AND_ASSIGN(ProcCredentials read,
                       proc.ReadCredentials(syscalls::getpid()));
  EXPECT_EQ(read.fsuid, 0u);
  EXPECT_THAT(read.groups, UnorderedElementsAreArray(groups));
  EXPECT_TRUE(read.cap_effective.Has(CAP_FSETID));
  EXPECT_THAT(proc.SharesMyUserNamespace(syscalls::getpid()),
              IsOkAndHolds(true));
  EXPECT_THAT(InInitUserNamespace(), IsOkAndHolds(true));
}

// kthreadd is thread 2 of the guest. A task's name may hold a parenthesis and
// what looks like the fields after it.
TEST(ProcStatusTest, TellsAKernelThread) {
  ASSERT_OK_AND_ASSIGN(ProcDir proc, ProcDir::Open());
  constexpr pid_t kKthreadd = 2;
  EXPECT_THAT(proc.IsKernelThread(kKthreadd), IsOkAndHolds(true));
  EXPECT_THAT(proc.IsKernelThread(syscalls::getpid()), IsOkAndHolds(false));
  EXPECT_THAT(ProcDir().IsKernelThread(kKthreadd), Not(IsOk()));
  EXPECT_THAT(IsKernelThreadStat("7 (a) S 1 1 1 0 -1 2097152) S 1 1 1 0 -1 64"),
              IsOkAndHolds(false));
  EXPECT_THAT(IsKernelThreadStat("7 (a) S 1 1 1 0 -1"), Not(IsOk()));
  EXPECT_THAT(IsKernelThreadStat("7 (a) S 1 1 1 0 -1 x"), Not(IsOk()));
  EXPECT_THAT(IsKernelThreadStat("7"), Not(IsOk()));
}

// The flags of a stat file that tell whose syscall file says nothing of it.
TEST(ProcStatusTest, AWorkersSyscallFileIsNotItsOwn) {
  auto shown = [](uint64_t flags) {
    return ShowsItsOwnSyscallStat(absl::StrCat("7 (a) S 1 1 1 0 -1 ", flags));
  };
  EXPECT_THAT(shown(0x400000), IsOkAndHolds(true));
  EXPECT_THAT(shown(0x10), IsOkAndHolds(false));      // PF_IO_WORKER
  EXPECT_THAT(shown(0x4000), IsOkAndHolds(false));    // PF_USER_WORKER
  EXPECT_THAT(shown(0x200000), IsOkAndHolds(false));  // PF_KTHREAD
  EXPECT_THAT(ShowsItsOwnSyscallStat("7"), Not(IsOk()));
}

TEST(ProcStatusTest, ReadsASyscallFile) {
  EXPECT_THAT(
      ParseProcSyscall("1 0x3 0x7ffe 0x4 0x0 0x0 0xffffffffffffffff 0x7 0x8\n"),
      IsOkAndHolds(
          Optional(AllOf(Field(&ProcSyscall::number, 1),
                         Field(&ProcSyscall::args,
                               ElementsAre(3, 0x7ffe, 4, 0, 0, UINT64_MAX))))));
  // Blocked, but in no system call.
  EXPECT_THAT(ParseProcSyscall("-1 0x7 0x8\n"),
              IsOkAndHolds(Optional(Field(&ProcSyscall::number, -1))));
  EXPECT_THAT(ParseProcSyscall("running\n"),
              IsOkAndHolds(Not(Optional(testing::_))));
  for (std::string_view text : {"", "x 0x7 0x8", "1 0x7 0x8", "-1 0x7",
                                "1 0x3 0x7 zz 0x0 0x0 0x0 0x7 0x8"}) {
    EXPECT_THAT(ParseProcSyscall(text),
                StatusIs(absl::StatusCode::kInvalidArgument))
        << text;
  }
}

// A thread that waits in a system call is asked about what it waits in, one
// that has yet to go to sleep once it has, and kthreadd never.
TEST(ProcStatusTest, TellsAChownOfNobodyNew) {
  constexpr uint64_t kSame = std::numeric_limits<uint32_t>::max();
  constexpr uint64_t kSame16 = std::numeric_limits<uint16_t>::max();
  ASSERT_OK_AND_ASSIGN(ProcDir proc, ProcDir::Open());
  struct Case {
    ProcSyscall call;
    bool want = false;
  };
  for (const Case &c : {
           Case{.call = {.number = SYS_fchown, .args = {0, kSame, kSame}},
                .want = true},
           Case{.call = {.number = SYS_fchown, .args = {0, UINT64_MAX, kSame}},
                .want = true},
           Case{.call = {.number = SYS_fchown, .args = {0, 0, kSame}},
                .want = false},
           Case{.call = {.number = SYS_fchown, .args = {0, kSame, 0}},
                .want = false},
           Case{.call = {.number = SYS_fchown, .args = {0, kSame16, kSame16}},
                .want = false},
           Case{.call = {.number = SYS_fchownat, .args = {0, 0, kSame, kSame}},
                .want = true},
           Case{.call = {.number = SYS_fchownat, .args = {kSame, kSame, 0, 0}},
                .want = false},
           Case{.call = {.number = SYS_write, .args = {0, kSame, kSame}},
                .want = false},
       }) {
    ASSERT_OK_AND_ASSIGN(ProcessInCall child, ProcessInCall::Start(c.call));
    EXPECT_THAT(proc.IsInAChownOfNobodyNew(child.pid()), IsOkAndHolds(c.want))
        << c.call.number << " " << absl::StrJoin(c.call.args, " ");
  }
  // Its stat file anyone may read; its syscall file, not this thread, which has
  // dropped its capabilities.
  auto unprivileged = [&]() -> absl::StatusOr<bool> {
    RETURN_IF_ERROR(syscalls::setfsuid(kThreadFsuid));
    return proc.IsInAChownOfNobodyNew(syscalls::getpid());
  };
  absl::StatusOr<bool> refused =
      std::async(std::launch::async, unprivileged).get();
  EXPECT_EQ(StatusToErrno(refused.status()), EACCES) << refused.status();
  constexpr pid_t kKthreadd = 2;
  EXPECT_THAT(proc.IsInAChownOfNobodyNew(kKthreadd), IsOkAndHolds(false));
  EXPECT_THAT(ProcDir().IsInAChownOfNobodyNew(kKthreadd), Not(IsOk()));
}

// What dcfs is told of a thread that runs when it looks, and then sleeps or
// exits. On the guest's one CPU nothing takes this thread, of a real-time
// priority, off it, so the other is "running" until this waits.
absl::StatusOr<bool> AskedOfARunningThread(const ProcDir &proc,
                                           bool then_exits) {
  std::atomic<bool> may_go_on = false;
  std::promise<pid_t> started;
  std::promise<void> done;
  std::thread spinning([&] {
    started.set_value(syscalls::gettid());
    while (!may_go_on) {
    }
    if (!then_exits) done.get_future().wait();
  });
  pid_t tid = started.get_future().get();
  EXPECT_THAT(syscalls::sched_setscheduler(0, SCHED_FIFO, 1), IsOk());
  may_go_on = true;
  absl::StatusOr<bool> chown = proc.IsInAChownOfNobodyNew(tid);
  EXPECT_THAT(syscalls::sched_setscheduler(0, SCHED_OTHER, 0), IsOk());
  done.set_value();
  spinning.join();
  return chown;
}

TEST(ProcStatusTest, WaitsForAThreadToGoToSleep) {
  ASSERT_OK_AND_ASSIGN(ProcDir proc, ProcDir::Open());
  EXPECT_THAT(AskedOfARunningThread(proc, /*then_exits=*/false),
              IsOkAndHolds(false));
}

TEST(ProcStatusTest, AThreadThatExitsEndsTheWaitForItsSleep) {
  ASSERT_OK_AND_ASSIGN(ProcDir proc, ProcDir::Open());
  absl::StatusOr<bool> chown = AskedOfARunningThread(proc, /*then_exits=*/true);
  EXPECT_EQ(StatusToErrno(chown.status()), ESRCH) << chown.status();
}

// Where the event cannot be opened, or not be waited for, there is no waiting
// for a running thread: the answer is that error.
TEST(ProcStatusTest, SaysThatItCannotWaitForAThread) {
  ASSERT_OK_AND_ASSIGN(ProcDir proc, ProcDir::Open());
  std::atomic<bool> may_end = false;
  std::promise<pid_t> started;
  std::thread spinning([&] {
    started.set_value(syscalls::gettid());
    while (!may_end) {
    }
  });
  pid_t tid = started.get_future().get();
  for (uint32_t refused : {uint32_t{SYS_perf_event_open}, uint32_t{SYS_poll}}) {
    // Of a thread that ends with it: the refusal is for good.
    auto asked = [&]() -> absl::StatusOr<bool> {
      EXPECT_THAT(RefuseSyscall(refused, std::nullopt, ENOSYS, 0), IsOk());
      return proc.IsInAChownOfNobodyNew(tid);
    };
    absl::StatusOr<bool> chown = std::async(std::launch::async, asked).get();
    EXPECT_EQ(StatusToErrno(chown.status()), ENOSYS) << refused;
  }
  may_end = true;
  spinning.join();
}

constinit std::atomic<bool> g_handled = false;

// A signal's handler ends no wait for a switch: the thread's exit does. The
// signal is sent once this thread, the process's first, sleeps in the wait's
// poll(2), and the other exits once this one has handled it and left the CPU
// again.
TEST(ProcStatusTest, ASignalDoesNotEndTheWaitForASwitch) {
  ASSERT_OK_AND_ASSIGN(ProcDir proc, ProcDir::Open());
  ASSERT_THAT(syscalls::sigaction(SIGUSR1, [](int) { g_handled = true; }),
              IsOk());
  std::promise<pid_t> started;
  std::promise<void> done;
  std::thread sleeping([&] {
    started.set_value(syscalls::gettid());
    done.get_future().wait();
  });
  pid_t tid = started.get_future().get();
  // It answers once the thread sleeps.
  EXPECT_THAT(proc.IsInAChownOfNobodyNew(tid), IsOkAndHolds(false));
  absl::StatusOr<ContextSwitches> switches = ContextSwitches::Open(tid);
  pid_t self = syscalls::getpid();
  auto interrupt = [self]() -> absl::Status {
    ASSIGN_OR_RETURN(ContextSwitches mine, ContextSwitches::Open(self));
    while (true) {
      ASSIGN_OR_RETURN(
          std::string text,
          ReadFileToString(absl::StrCat("/proc/self/task/", self, "/syscall")));
      ASSIGN_OR_RETURN(std::optional<ProcSyscall> call, ParseProcSyscall(text));
      if (call.has_value() && call->number == SYS_poll) break;
      RETURN_IF_ERROR(mine.Await().status());
    }
    RETURN_IF_ERROR(syscalls::kill(self, SIGUSR1));
    while (!g_handled) RETURN_IF_ERROR(mine.Await().status());
    return absl::OkStatus();
  };
  std::future<absl::Status> interrupted = std::async(std::launch::async, [&] {
    absl::Status status = interrupt();
    done.set_value();
    return status;
  });
  // On its way out the thread may switch too.
  absl::StatusOr<bool> lives = true;
  while (switches.ok() && lives.ok() && *lives) lives = switches->Await();
  sleeping.join();
  EXPECT_THAT(syscalls::sigaction(SIGUSR1, SIG_DFL), IsOk());
  EXPECT_THAT(switches, IsOk());
  EXPECT_THAT(interrupted.get(), IsOk());
  EXPECT_THAT(lives, IsOkAndHolds(false));
}

// A filesystem uid other than 0 drops the filesystem capabilities, CAP_FSETID
// among them, from the effective set (security/commoncap.c:cap_task_fix_setuid
// (Linux v7.3-rc7)), and /proc shows both, for another thread of this
// process.
TEST(ProcStatusTest, ReadsAThreadThatDroppedCapFsetid) {
  ThreadAtFsuid thread(kThreadFsuid, CapFsetid::kDropped);
  ASSERT_OK_AND_ASSIGN(ProcDir proc, ProcDir::Open());
  ASSERT_OK_AND_ASSIGN(ProcCredentials read,
                       proc.ReadCredentials(thread.tid()));
  EXPECT_EQ(read.fsuid, kThreadFsuid);
  EXPECT_FALSE(read.cap_effective.Has(CAP_FSETID));
  EXPECT_THAT(proc.SharesMyUserNamespace(thread.tid()), IsOkAndHolds(true));
}

// A thread that exited has no /proc entry. The kernel hands pids out
// cyclically (alloc_pid's idr_alloc_cyclic, kernel/pid.c:262 (Linux
// v7.3-rc7)), so the joined thread's tid names no task for the rest of the
// test.
TEST(ProcStatusTest, AThreadThatExitedIsUnreadable) {
  std::promise<pid_t> tid;
  std::thread thread([&] { tid.set_value(syscalls::gettid()); });
  pid_t gone = tid.get_future().get();
  JoinUntilGone(thread, gone);
  ASSERT_OK_AND_ASSIGN(ProcDir proc, ProcDir::Open());
  EXPECT_THAT(proc.ReadCredentials(gone), Not(IsOk()));
  EXPECT_THAT(proc.SharesMyUserNamespace(gone), Not(IsOk()));
}

// The NSpid line's pids, one per pid namespace from the reader's down; none
// at all, the line absent, is a kernel without pid namespaces. Only a line
// that starts with "NSpid:" is it: the command in Name: may hold the text.
TEST(ProcStatusTest, ParsesTheNsPidLine) {
  EXPECT_THAT(ParseNsPids("Name:\tsh\nNSpid:\t312\n"),
              IsOkAndHolds(Optional(ElementsAre(312u))));
  EXPECT_THAT(ParseNsPids("NStgid:\t1\t2\nNSpid:\t312\t312\n"),
              IsOkAndHolds(Optional(ElementsAre(312u, 312u))));
  EXPECT_THAT(ParseNsPids("Name:\tsh\nPid:\t312\n"),
              IsOkAndHolds(std::nullopt));
  EXPECT_THAT(ParseNsPids("NSpid:\n"), IsOkAndHolds(Optional(IsEmpty())));
  EXPECT_THAT(ParseNsPids("Name:\tNSpid:\t7\nNSpid:\t312\n"),
              IsOkAndHolds(Optional(ElementsAre(312u))));
  EXPECT_THAT(ParseNsPids("Name:\tNSpid:\t7\n"), IsOkAndHolds(std::nullopt));
  EXPECT_THAT(ParseNsPids("NSpid:\tthree\n"),
              StatusIs(absl::StatusCode::kInvalidArgument));
}

// The ids of a user namespace's map file that are ids of the reader's
// namespace ("inside outside count", user_namespaces(7)): the outside column.
TEST(ProcStatusTest, AnIdMapMapsTheOutsideIdsOfItsRanges) {
  constexpr char kMap[] =
      "         0          0          1\n      2000       2000          1\n";
  EXPECT_THAT(IdMapMaps(kMap, 0), IsOkAndHolds(true));
  EXPECT_THAT(IdMapMaps(kMap, 2000), IsOkAndHolds(true));
  EXPECT_THAT(IdMapMaps(kMap, 1), IsOkAndHolds(false));
  EXPECT_THAT(IdMapMaps(kMap, 2001), IsOkAndHolds(false));
  constexpr char kShifted[] = "0 100000 65536\n";
  EXPECT_THAT(IdMapMaps(kShifted, 100000), IsOkAndHolds(true));
  EXPECT_THAT(IdMapMaps(kShifted, 165535), IsOkAndHolds(true));
  EXPECT_THAT(IdMapMaps(kShifted, 165536), IsOkAndHolds(false));
  EXPECT_THAT(IdMapMaps(kShifted, 0), IsOkAndHolds(false));
  // The init namespace's own map, to the last id.
  constexpr char kInit[] = "0 0 4294967295\n";
  EXPECT_THAT(IdMapMaps(kInit, 4294967294u), IsOkAndHolds(true));
  EXPECT_THAT(IdMapMaps("", 0), IsOkAndHolds(false));
  EXPECT_THAT(IdMapMaps("0 zero 1\n", 0), Not(IsOk()));
  EXPECT_THAT(IdMapMaps("0 0\n", 0), Not(IsOk()));
}

// The line of an overlayfs with "idmapped" among its mount's own options: not
// among its superblock's, which may name a directory so, nor of another type.
TEST(ProcStatusTest, FindsAnIdmappedOverlayInAMountTable) {
  constexpr char kPlain[] =
      "22 1 0:5 / / rw,relatime - ext4 /dev/vda rw\n"
      "31 22 0:40 / /m rw,relatime shared:7 - overlay o rw,lowerdir=idmapped\n"
      "32 22 0:5 /d /idmapped rw,idmapped - ext4 /dev/vda rw\n";
  EXPECT_THAT(ListsIdmappedOverlay(kPlain), IsOkAndHolds(false));
  EXPECT_THAT(ListsIdmappedOverlay(absl::StrCat(
                  kPlain,
                  "33 22 0:40 / /n rw,relatime,idmapped shared:7 master:2 - "
                  "overlay o rw,lowerdir=/l\n")),
              IsOkAndHolds(true));
  EXPECT_THAT(ListsIdmappedOverlay(""), IsOkAndHolds(false));
  for (std::string_view cut :
       {"33 22 0:40 / /n - overlay o rw\n", "33 22 0:40 / /n rw overlay\n",
        "33 22 0:40 / /n rw -\n"}) {
    EXPECT_THAT(ListsIdmappedOverlay(cut),
                StatusIs(absl::StatusCode::kInvalidArgument))
        << cut;
  }
}

// This process's user namespace is the init one: it maps every id. A thread
// that exited has no map files.
TEST(ProcStatusTest, ATaskMapsIdsThroughItsMapFiles) {
  ASSERT_OK_AND_ASSIGN(ProcDir proc, ProcDir::Open());
  EXPECT_THAT(proc.MapsUid(syscalls::getpid(), 0), IsOkAndHolds(true));
  EXPECT_THAT(proc.MapsGid(syscalls::getpid(), 2000), IsOkAndHolds(true));
  std::promise<pid_t> tid;
  std::thread thread([&] { tid.set_value(syscalls::gettid()); });
  pid_t gone = tid.get_future().get();
  JoinUntilGone(thread, gone);
  EXPECT_THAT(proc.MapsUid(gone, 0), Not(IsOk()));
  EXPECT_THAT(proc.MapsGid(gone, 0), Not(IsOk()));
}

}  // namespace
}  // namespace dcfs
