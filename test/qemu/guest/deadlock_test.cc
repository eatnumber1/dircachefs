// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The guest's deadlock detector (guest/deadlock.h): the decision over made-up
// snapshots, and the reader over a made-up /proc and /sys. The real hang the
// shape of RealHang follows is the dump of readonly_test_ext4: the script's
// shell in rt_sigsuspend, mount.dcfs in poll with no timeout, init in wait4.
#include "test/qemu/guest/deadlock.h"

#include <fcntl.h>
#include <linux/futex.h>
#include <sys/syscall.h>
#include <sys/types.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/base/no_destructor.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/fd.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/test_environment_value.h"

namespace dcfs {
namespace {

using ::testing::ElementsAre;
using ::testing::HasSubstr;

constexpr std::string_view kNetNs = "net:[4026531840]";
constexpr int64_t kInit = 1;
constexpr int64_t kSampler = 59;
const absl::NoDestructor<std::vector<int64_t>> kHarness(std::vector<int64_t>{
    kSampler});
constexpr int64_t kShell = 72;
constexpr int64_t kDaemon = 88;
constexpr int64_t kRecorder = 100;
constexpr int64_t kOther = 90;
constexpr mode_t kDirMode = 0755;
constexpr uint64_t kAllOnes = ~uint64_t{0};
constexpr uint64_t kMinusOneInt = 0xffffffffull;  // an int -1 in a register
constexpr uint64_t kPointer = 0x7ffc;             // an address, not null
constexpr uint64_t kSigsetBytes = 8;
constexpr uint64_t kSigterm = 1ull << 14;  // the bit of signal 15
constexpr uint64_t kFiveSeconds = 5000;
constexpr uint64_t kOneSecond = 1000;
constexpr int64_t kSwitches = 10;
constexpr int64_t kMoreSwitches = 11;
constexpr uint32_t kWnohang = 1;
constexpr uint32_t kWexited = 4;

using Args = std::array<uint64_t, kSyscallArgCount>;

SyscallFacts Call(int64_t number, Args args = {}) {
  return SyscallFacts{.number = number, .args = args};
}

TaskFacts Task(int64_t tid, std::string name, SyscallFacts call) {
  TaskFacts task;
  task.tid = tid;
  task.tgid = tid;
  task.name = std::move(name);
  task.state = 'S';
  task.syscall = call;
  task.pending = 0;
  task.shared_pending = 0;
  task.blocked = 0;
  task.net_ns = std::string(kNetNs);
  task.voluntary_switches = kSwitches;
  task.involuntary_switches = 1;
  return task;
}

SyscallFacts Wait4() { return Call(SYS_wait4, {kAllOnes, kPointer}); }
SyscallFacts PollForever() { return Call(SYS_poll, {kPointer, 1, kAllOnes}); }
SyscallFacts Suspend() {
  return Call(SYS_rt_sigsuspend, {kPointer, kSigsetBytes});
}

// The state of the hang of readonly_test_ext4, and what must hold of it.
Snapshot RealHang() {
  Snapshot snapshot;
  snapshot.tasks = {
      Task(kInit, "init", Wait4()),
      Task(kSampler, "mem_sampler", Call(SYS_clock_nanosleep)),
      Task(kShell, "sh", Suspend()),
      Task(kDaemon, "mount.dcfs", PollForever()),
  };
  snapshot.tasks[1].state = 'R';
  snapshot.blocks_in_flight = 0;
  snapshot.fuse_waiting = 0;
  snapshot.dirty_kib = 0;
  snapshot.sockets_busy = false;
  snapshot.timers = std::vector<std::string>{
      "tick_nohz_handler", "dl_task_timer", "hrtimer_wakeup", "hrtick"};
  return snapshot;
}

// The index in RealHang's tasks of the shell and of the daemon.
constexpr size_t kShellAt = 2;
constexpr size_t kDaemonAt = 3;

TEST(DeadlockDecide, TheRealHangIsADeadlock) {
  Decision decision = Decide(RealHang(), (*kHarness));
  EXPECT_TRUE(decision.deadlocked) << decision.doubt;
  ASSERT_EQ(decision.waiters.size(), 2u);
  EXPECT_EQ(decision.waiters[0].name, "sh");
  EXPECT_EQ(decision.waiters[0].wait, "rt_sigsuspend");
  EXPECT_EQ(decision.waiters[1].name, "mount.dcfs");
  EXPECT_EQ(decision.waiters[1].wait, "poll with timeout -1");
}

TEST(DeadlockDecide, AnOrphanOfInitAndTheRecorderDaemonAreHandledByIdentity) {
  Snapshot snapshot = RealHang();
  // The recorder's daemon, in a poll of its own or running, is the harness's
  // by its tgid and decides nothing; it is init's child, as the test's shell
  // is, so that init waits for more than the harness.
  snapshot.tasks.push_back(Task(kRecorder, "flight_recorder", PollForever()));
  snapshot.tasks.back().ppid = kInit;
  snapshot.tasks[kShellAt].ppid = kInit;
  // Not in the harness by tgid, it is a helper: doubt.
  EXPECT_FALSE(Decide(snapshot, (*kHarness)).deadlocked);
  std::vector<int64_t> with_recorder = {kSampler, kRecorder};
  Decision decision = Decide(snapshot, with_recorder);
  EXPECT_TRUE(decision.deadlocked) << decision.doubt;
  EXPECT_EQ(decision.waiters.size(), 2u);
  snapshot.tasks.back().state = 'R';
  EXPECT_TRUE(Decide(snapshot, with_recorder).deadlocked);
}

// guest/init's finish() runs `flight_recorder stop` then `drain` in the
// foreground: init waits for a helper, which polls for the recorder's daemon,
// which waits for the host to drain the console port. Nothing in the guest
// wakes any of them, and nothing is wrong.
TEST(DeadlockDecide, ARecorderHelperThatInitWaitsForIsDoubt) {
  Snapshot snapshot = RealHang();
  snapshot.tasks.push_back(Task(kRecorder, "flight_recorder", PollForever()));
  snapshot.tasks.back().ppid = kInit;
  EXPECT_THAT(Decide(snapshot, (*kHarness)).doubt,
              HasSubstr("flight_recorder helper"));
  // The test's orphan is in a listed wait, and the helper is the only child.
  snapshot.tasks[kShellAt].ppid = kInit;
  EXPECT_FALSE(Decide(snapshot, (*kHarness)).deadlocked);
}

TEST(DeadlockDecide, AWaitForOnlyTheHarnessIsDoubt) {
  Snapshot snapshot = RealHang();
  // The shell waits (wait4) for the recorder's daemon alone.
  snapshot.tasks[kShellAt].syscall = Wait4();
  snapshot.tasks.push_back(Task(kRecorder, "daemon", PollForever()));
  snapshot.tasks.back().ppid = snapshot.tasks[kShellAt].tgid;
  std::vector<int64_t> with_recorder = {kSampler, kRecorder};
  EXPECT_THAT(Decide(snapshot, with_recorder).doubt,
              HasSubstr("waits only for processes of the harness"));
  // With a child of the test as well, it is a wait for the test.
  snapshot.tasks[kDaemonAt].ppid = snapshot.tasks[kShellAt].tgid;
  EXPECT_TRUE(Decide(snapshot, with_recorder).deadlocked);
}

// A task merely named mem_sampler that is not the sampler is a task of the
// test: the name excludes nothing.
TEST(DeadlockDecide, ATaskNamedLikeTheSamplerIsATestTask) {
  Snapshot snapshot = RealHang();
  snapshot.tasks.push_back(
      Task(kOther, "mem_sampler", Call(SYS_clock_nanosleep)));
  EXPECT_THAT(Decide(snapshot, (*kHarness)).doubt,
              HasSubstr("not a wait with no timeout"));
  snapshot.tasks.back().syscall = PollForever();
  Decision decision = Decide(snapshot, (*kHarness));
  EXPECT_TRUE(decision.deadlocked) << decision.doubt;
  EXPECT_EQ(decision.waiters.size(), 3u);
}

// One report: two looks in a row that find a deadlock end the guest, and a
// guest that could not be ended (the end returns) is not reported again.
TEST(DeadlockWatchTest, ReportsOnceWhenTheGuestCannotBeEnded) {
  DeadlockWatch watch;
  Snapshot snapshot = RealHang();
  Decision decision = Decide(snapshot, (*kHarness));
  ASSERT_TRUE(decision.deadlocked);
  using Action = DeadlockWatch::Action;
  EXPECT_EQ(watch.Observe(snapshot, decision, (*kHarness)), Action::kNothing);
  EXPECT_EQ(watch.Observe(snapshot, decision, (*kHarness)), Action::kReport);
  EXPECT_EQ(watch.Observe(snapshot, decision, (*kHarness)), Action::kNothing);
  EXPECT_EQ(watch.Observe(snapshot, decision, (*kHarness)), Action::kNothing);
}

TEST(DeadlockWatchTest, AChangeBetweenTwoLooksReportsNothing) {
  DeadlockWatch watch;
  Snapshot snapshot = RealHang();
  Decision decision = Decide(snapshot, (*kHarness));
  using Action = DeadlockWatch::Action;
  EXPECT_EQ(watch.Observe(snapshot, decision, (*kHarness)), Action::kNothing);
  snapshot.tasks[kDaemonAt].voluntary_switches = kMoreSwitches;
  EXPECT_EQ(watch.Observe(snapshot, decision, (*kHarness)), Action::kNothing);
  EXPECT_EQ(watch.Observe(snapshot, decision, (*kHarness)), Action::kReport);
}

// The doubt that the FUSE connections are unread is only doubt: no look of
// the watch asks for a mount, whenever it lands (the sampler holds fusectl
// from its start, or its guest declared it never does).
TEST(DeadlockWatchTest, UnreadFuseConnectionsAreDoubtAndNothingElse) {
  constexpr int kLooks = 3;  // chosen: more than the once the old mount asked
  DeadlockWatch watch;
  Snapshot snapshot = RealHang();
  snapshot.fuse_waiting.reset();
  Decision decision = Decide(snapshot, (*kHarness));
  ASSERT_TRUE(decision.fuse_unread);
  ASSERT_FALSE(decision.deadlocked);
  using Action = DeadlockWatch::Action;
  for (int look = 0; look < kLooks; ++look) {
    EXPECT_EQ(watch.Observe(snapshot, decision, (*kHarness)), Action::kNothing);
  }
}

struct WaitCase {
  std::string name;
  SyscallFacts call;
  bool untimed;
};

WaitCase Case(std::string name, SyscallFacts call, bool untimed) {
  return WaitCase{.name = std::move(name), .call = call, .untimed = untimed};
}

TEST(DeadlockClassify, EachWaitByNumberAndArguments) {
  constexpr uint64_t private_wait = FUTEX_WAIT | FUTEX_PRIVATE_FLAG;
  constexpr uint64_t private_bitset = FUTEX_WAIT_BITSET | FUTEX_PRIVATE_FLAG;
  std::vector<WaitCase> cases = {
      Case("poll(-1)", Call(SYS_poll, {1, 1, kMinusOneInt}), true),
      Case("poll(-1) sign-extended", Call(SYS_poll, {1, 1, kAllOnes}), true),
      Case("poll(0)", Call(SYS_poll, {1, 1, 0}), false),
      Case("poll(5000)", Call(SYS_poll, {1, 1, kFiveSeconds}), false),
      Case("ppoll(NULL)", Call(SYS_ppoll, {1, 1, 0}), true),
      Case("ppoll(timeout)", Call(SYS_ppoll, {1, 1, kPointer}), false),
      Case("select(NULL)", Call(SYS_select, {1, 1, 0, 0, 0}), true),
      Case("select(timeout)", Call(SYS_select, {1, 1, 0, 0, kPointer}), false),
      Case("pselect6(NULL)", Call(SYS_pselect6, {1, 1, 0, 0, 0}), true),
      Case("pselect6(timeout)", Call(SYS_pselect6, {1, 1, 0, 0, kPointer}),
           false),
      Case("epoll_wait(-1)", Call(SYS_epoll_wait, {1, 1, 1, kMinusOneInt}),
           true),
      Case("epoll_wait(1000)", Call(SYS_epoll_wait, {1, 1, 1, kOneSecond}),
           false),
      Case("epoll_pwait(-1)", Call(SYS_epoll_pwait, {1, 1, 1, kMinusOneInt}),
           true),
      Case("epoll_pwait(1000)", Call(SYS_epoll_pwait, {1, 1, 1, kOneSecond}),
           false),
      Case("epoll_pwait2(NULL)", Call(SYS_epoll_pwait2, {1, 1, 1, 0}), true),
      Case("epoll_pwait2(timeout)", Call(SYS_epoll_pwait2, {1, 1, 1, kPointer}),
           false),
      Case("wait4", Call(SYS_wait4, {kAllOnes, 1, 0}), true),
      Case("wait4(WNOHANG)", Call(SYS_wait4, {kAllOnes, 1, kWnohang}), false),
      Case("waitid", Call(SYS_waitid, {0, 0, 1, kWexited}), true),
      Case("waitid(WNOHANG)", Call(SYS_waitid, {0, 0, 1, kWexited | kWnohang}),
           false),
      Case("pause", Call(SYS_pause), true),
      Case("rt_sigsuspend", Suspend(), true),
      Case("futex WAIT(NULL)", Call(SYS_futex, {1, FUTEX_WAIT, 0, 0}), true),
      Case("futex WAIT private(NULL)", Call(SYS_futex, {1, private_wait, 0, 0}),
           true),
      Case("futex WAIT_BITSET(NULL)",
           Call(SYS_futex, {1, private_bitset, 0, 0}), true),
      Case("futex WAIT(timeout)", Call(SYS_futex, {1, FUTEX_WAIT, 0, kPointer}),
           false),
      Case("futex WAIT_BITSET(timeout)",
           Call(SYS_futex, {1, FUTEX_WAIT_BITSET, 0, kPointer}), false),
      Case("futex WAKE", Call(SYS_futex, {1, FUTEX_WAKE, 1, 0}), false),
      Case("clock_nanosleep", Call(SYS_clock_nanosleep, {0, 0, kPointer}),
           false),
      Case("nanosleep", Call(SYS_nanosleep, {kPointer, 0}), false),
      Case("read", Call(SYS_read, {1, kPointer, 1}), false),
      Case("io_uring_enter", Call(SYS_io_uring_enter, {1, 0, 1, 1}), false),
  };
  for (const WaitCase &wait : cases) {
    EXPECT_EQ(ClassifyWait(wait.call).has_value(), wait.untimed) << wait.name;
  }
}

TEST(DeadlockClassify, WhichWaitsSwapTheSignalMaskOrWaitForAChild) {
  std::optional<UntimedWait> ppoll = ClassifyWait(Call(SYS_ppoll, {1, 1, 0}));
  std::optional<UntimedWait> suspend = ClassifyWait(Suspend());
  std::optional<UntimedWait> poll = ClassifyWait(PollForever());
  std::optional<UntimedWait> wait4 = ClassifyWait(Wait4());
  if (!ppoll.has_value() || !suspend.has_value() || !poll.has_value() ||
      !wait4.has_value()) {
    FAIL() << "a wait that has no timeout is not classified";
  }
  EXPECT_EQ(ppoll->text, "ppoll with no timeout");
  EXPECT_TRUE(ppoll->swaps_signal_mask);
  EXPECT_TRUE(suspend->swaps_signal_mask);
  EXPECT_FALSE(poll->swaps_signal_mask);
  EXPECT_TRUE(wait4->waits_for_child);
  EXPECT_FALSE(poll->waits_for_child);
}

// The doubt of the real hang with `change` made to it; the hang is not a
// deadlock then, and says why.
template <typename Change>
std::string Doubt(Change change) {
  Snapshot snapshot = RealHang();
  change(snapshot);
  Decision decision = Decide(snapshot, (*kHarness));
  EXPECT_FALSE(decision.deadlocked);
  EXPECT_TRUE(decision.waiters.empty());
  return decision.doubt;
}

TEST(DeadlockDecide, ATaskNotAsleepInAReadableWaitIsDoubt) {
  for (char state : {'R', 'D', 'Z', 'T'}) {
    EXPECT_THAT(
        Doubt([state](Snapshot &s) { s.tasks[kDaemonAt].state = state; }),
        HasSubstr(absl::StrCat("in state ", std::string(1, state))));
  }
  EXPECT_THAT(Doubt([](Snapshot &s) { s.tasks[kDaemonAt].syscall.reset(); }),
              HasSubstr("could be read"));
  EXPECT_THAT(Doubt([](Snapshot &s) {
                s.tasks[kDaemonAt].syscall =
                    Call(SYS_poll, {1, 1, kFiveSeconds});
              }),
              HasSubstr("not a wait with no timeout"));
  EXPECT_THAT(Doubt([](Snapshot &s) {
                s.tasks[kDaemonAt].syscall = Call(SYS_clock_nanosleep);
              }),
              HasSubstr("not a wait with no timeout"));
}

TEST(DeadlockDecide, ASignalThatCouldWakeATaskIsDoubt) {
  EXPECT_THAT(Doubt([](Snapshot &s) { s.tasks[kDaemonAt].pending = kSigterm; }),
              HasSubstr("signal pending"));
  EXPECT_THAT(
      Doubt([](Snapshot &s) { s.tasks[kDaemonAt].shared_pending = kSigterm; }),
      HasSubstr("signal pending"));
  EXPECT_THAT(Doubt([](Snapshot &s) { s.tasks[kDaemonAt].blocked.reset(); }),
              HasSubstr("signals could not be read"));
  // A signal that is pending and blocked cannot wake a poll; one that is
  // pending and blocked in a wait that swaps the mask can.
  Snapshot snapshot = RealHang();
  snapshot.tasks[kDaemonAt].pending = kSigterm;
  snapshot.tasks[kDaemonAt].blocked = kSigterm;
  EXPECT_TRUE(Decide(snapshot, (*kHarness)).deadlocked);
  snapshot.tasks[kShellAt].pending = kSigterm;
  snapshot.tasks[kShellAt].blocked = kSigterm;
  EXPECT_FALSE(Decide(snapshot, (*kHarness)).deadlocked);
}

TEST(DeadlockDecide, InitMustWaitForAChildAndTheTestMustHaveATask) {
  EXPECT_THAT(Doubt([](Snapshot &s) { s.tasks[0].syscall = PollForever(); }),
              HasSubstr("pid 1 does not wait for a child"));
  EXPECT_THAT(Doubt([](Snapshot &s) { s.tasks[0].state = 'R'; }),
              HasSubstr("in state R"));
  EXPECT_THAT(Doubt([](Snapshot &s) { s.tasks.erase(s.tasks.begin()); }),
              HasSubstr("pid 1 was not seen"));
  EXPECT_THAT(Doubt([](Snapshot &s) { s.tasks.resize(2); }),
              HasSubstr("no task"));
}

TEST(DeadlockDecide, AnythingInFlightOrUnreadIsDoubt) {
  EXPECT_THAT(Doubt([](Snapshot &s) { s.blocks_in_flight = 1; }),
              HasSubstr("block request"));
  EXPECT_THAT(Doubt([](Snapshot &s) { s.blocks_in_flight.reset(); }),
              HasSubstr("could not be read"));
  EXPECT_THAT(Doubt([](Snapshot &s) { s.fuse_waiting = 2; }),
              HasSubstr("FUSE request"));
  EXPECT_THAT(Doubt([](Snapshot &s) { s.fuse_waiting.reset(); }),
              HasSubstr("could not be read"));
  EXPECT_THAT(Doubt([](Snapshot &s) { s.sockets_busy = true; }),
              HasSubstr("TCP socket"));
  EXPECT_THAT(Doubt([](Snapshot &s) { s.sockets_busy.reset(); }),
              HasSubstr("could not be read"));
  EXPECT_THAT(Doubt([](Snapshot &s) { s.timers.reset(); }),
              HasSubstr("timer_list"));
}

// fusectl is mounted only for a look that found everything before it a
// deadlock: the task states and the block devices, then the FUSE connections.
TEST(DeadlockDecide, OnlyAnUnreadFuseConnectionAsksForTheMount) {
  Snapshot snapshot = RealHang();
  snapshot.fuse_waiting.reset();
  EXPECT_TRUE(Decide(snapshot, (*kHarness)).fuse_unread);
  snapshot.blocks_in_flight = 1;
  EXPECT_FALSE(Decide(snapshot, (*kHarness)).fuse_unread);
  // The FUSE connections are asked for last: a look that mounts fusectl has
  // met the sockets, the dirty pages and the timers first.
  snapshot = RealHang();
  snapshot.fuse_waiting.reset();
  snapshot.sockets_busy = true;
  EXPECT_FALSE(Decide(snapshot, (*kHarness)).fuse_unread);
  snapshot.sockets_busy = false;
  snapshot.dirty_kib = 1;
  EXPECT_FALSE(Decide(snapshot, (*kHarness)).fuse_unread);
  snapshot.dirty_kib = 0;
  snapshot.timers = std::vector<std::string>{"io_timeout_fn"};
  EXPECT_FALSE(Decide(snapshot, (*kHarness)).fuse_unread);
  snapshot = RealHang();
  snapshot.fuse_waiting.reset();
  snapshot.tasks[kDaemonAt].state = 'R';
  EXPECT_FALSE(Decide(snapshot, (*kHarness)).fuse_unread);
  EXPECT_FALSE(Decide(RealHang(), (*kHarness)).fuse_unread);
}

TEST(DeadlockDecide, AnyTimerNotKnownAsHousekeepingIsDoubt) {
  for (std::string_view name :
       {"it_real_fn", "posix_timer_fn", "timerfd_tmrproc", "alarmtimer_fired",
        "io_timeout_fn", "io_link_timeout_fn", "perf_swevent_hrtimer",
        "a_function_of_a_later_kernel"}) {
    std::string timer(name);
    EXPECT_THAT(Doubt([&timer](Snapshot &s) {
                  s.timers =
                      std::vector<std::string>{"tick_nohz_handler", timer};
                }),
                HasSubstr(absl::StrCat(
                    "a timer not known to be housekeeping is armed: ", timer)));
  }
}

TEST(DeadlockDecide, DirtyOrUnreadPagesAreDoubt) {
  EXPECT_THAT(Doubt([](Snapshot &s) { s.dirty_kib = 4; }),
              HasSubstr("dirty or writeback pages"));
  EXPECT_THAT(Doubt([](Snapshot &s) { s.dirty_kib.reset(); }),
              HasSubstr("could not be read"));
}

TEST(DeadlockDecide, ATaskInAnotherNetworkNamespaceIsDoubt) {
  EXPECT_THAT(Doubt([](Snapshot &s) {
                s.tasks[kDaemonAt].net_ns = "net:[4026532000]";
              }),
              HasSubstr("not in pid 1's network namespace"));
  EXPECT_THAT(Doubt([](Snapshot &s) { s.tasks[kDaemonAt].net_ns.reset(); }),
              HasSubstr("not in pid 1's network namespace"));
}

TEST(DeadlockSameState, NothingRanBetweenTwoLooks) {
  Snapshot before = RealHang();
  EXPECT_TRUE(SameState(before, RealHang(), (*kHarness)));
  auto differs = [&before](auto change) {
    Snapshot after = RealHang();
    change(after);
    return !SameState(before, after, (*kHarness));
  };
  EXPECT_TRUE(differs([](Snapshot &s) {
    s.tasks[kDaemonAt].voluntary_switches = kMoreSwitches;
  }));
  EXPECT_TRUE(differs(
      [](Snapshot &s) { s.tasks[kDaemonAt].involuntary_switches = 2; }));
  EXPECT_TRUE(
      differs([](Snapshot &s) { s.tasks[kDaemonAt].syscall = Wait4(); }));
  EXPECT_TRUE(differs(
      [](Snapshot &s) { s.tasks.push_back(Task(kOther, "x", Wait4())); }));
  EXPECT_TRUE(differs(
      [](Snapshot &s) { s.tasks[kDaemonAt].voluntary_switches.reset(); }));
  Snapshot unread = RealHang();
  unread.tasks[kDaemonAt].syscall.reset();
  EXPECT_FALSE(SameState(unread, unread, (*kHarness)));
}

TEST(DeadlockLines, TheHeaderAndOneLineForEachTask) {
  Decision decision = Decide(RealHang(), (*kHarness));
  EXPECT_EQ(DeadlockLines(decision),
            "DCFS-DEADLOCK: every task of the test waits with no timeout and "
            "nothing is in flight\n"
            "DCFS-DEADLOCK-TASK pid=72 name=sh waits=rt_sigsuspend\n"
            "DCFS-DEADLOCK-TASK pid=88 name=mount.dcfs waits=poll with "
            "timeout -1\n");
}

// The flight recorder's pid file is never removed, so its pid may be a later
// process's: the daemon is the process whose pid AND start time it records.
TEST(DeadlockHarness, ThePidFileNamesTheDaemonOnlyByPidAndStartTime) {
  absl::StatusOr<std::string> root =
      MakeTempDirectory(TestEnvironmentValue("TEST_TMPDIR"), "harness");
  ASSERT_TRUE(root.ok()) << root.status();
  std::string pid_file = absl::StrCat(*root, "/flight_recorder.pid");
  std::string proc = absl::StrCat(*root, "/proc");
  constexpr int64_t kLive = 4242;
  syscalls::mkdir(proc, kDirMode).IgnoreError();
  std::string dir = absl::StrCat(proc, "/", kLive);
  syscalls::mkdir(dir, kDirMode).IgnoreError();
  // The stat of a process whose name holds spaces and parentheses; field 22,
  // the start time, is 777.
  ASSERT_TRUE(WriteStringToFile(
                  dir + "/stat",
                  "4242 (a b) c) S 1 1 1 0 -1 4194560 0 0 0 0 0 0 0 0 20 0 1 0 "
                  "777 100 100\n")
                  .ok());
  auto write = [&pid_file](const std::string &text) {
    ASSERT_TRUE(WriteStringToFile(pid_file, text).ok());
  };
  write("4242\n777\n");
  EXPECT_THAT(HarnessTgids(kSampler, pid_file, proc),
              ElementsAre(kSampler, kLive));
  // A stale file: a live pid with another start time.
  write("4242\n776\n");
  EXPECT_THAT(HarnessTgids(kSampler, pid_file, proc), ElementsAre(kSampler));
  // No start time, a pid with none, garbage, no process, no file.
  write("4242\n");
  EXPECT_THAT(HarnessTgids(kSampler, pid_file, proc), ElementsAre(kSampler));
  write("garbage\n777\n");
  EXPECT_THAT(HarnessTgids(kSampler, pid_file, proc), ElementsAre(kSampler));
  write("4243\n777\n");
  EXPECT_THAT(HarnessTgids(kSampler, pid_file, proc), ElementsAre(kSampler));
  EXPECT_THAT(HarnessTgids(kSampler, pid_file + ".none", proc),
              ElementsAre(kSampler));
}

// --- the reader, over a made-up /proc and /sys -----------------------------

constexpr std::string_view kTcpHeader =
    "  sl  local_address rem_address   st tx_queue rx_queue tr tm->when "
    "retrnsmt   uid  timeout inode\n";
constexpr std::string_view kDaemonSyscall =
    "7 0x7ffc 0x1 0xffffffffffffffff 0x0 0x0 0x0 0x7ffc 0x51";
constexpr std::string_view kQuiet = "       0        0\n";

class DeadlockReader : public ::testing::Test {
 protected:
  void SetUp() override {
    absl::StatusOr<std::string> root =
        MakeTempDirectory(TestEnvironmentValue("TEST_TMPDIR"), "deadlock");
    ASSERT_TRUE(root.ok()) << root.status();
    proc_ = absl::StrCat(*root, "/proc");
    sys_ = absl::StrCat(*root, "/sys");
    Put(proc_ + "/net/tcp", std::string(kTcpHeader));
    Put(proc_ + "/timer_list",
        " #0: <0000000000000000>, tick_nohz_handler, S:01\n"
        " #1: <0000000000000000>, dl_task_timer, S:01\n");
    Put(sys_ + "/block/vda/inflight", std::string(kQuiet));
    Put(sys_ + "/fs/fuse/connections/42/waiting", "0\n");
    Put(proc_ + "/meminfo",
        "MemTotal:  100 kB\nDirty:   0 kB\nWriteback:   0 kB\n"
        "WritebackTmp:   0 kB\n");
    absl::StatusOr<FileDescriptor> control = syscalls::open(
        sys_ + "/fs/fuse/connections", O_RDONLY | O_DIRECTORY, 0);
    ASSERT_TRUE(control.ok()) << control.status();
    control_ = std::move(*control);
    control_type_ = FilesystemTypeOf(control_);
    ASSERT_NE(control_type_, -1);
    // The hang: init, the sampler, a shell and a daemon.
    Task(kInit, "init", 'S',
         "61 0xffffffffffffffff 0x7ffc 0x0 0x0 0x0 0x0 0x7ffc 0x51");
    Task(kSampler, "mem_sampler", 'R', "running");
    Task(kShell, "sh", 'S', "130 0x7ffc 0x8 0x0 0x0 0x0 0x0 0x7ffc 0x51");
    Task(kDaemon, "mount.dcfs", 'S', std::string(kDaemonSyscall));
    // A kernel thread, which is no task of the test.
    Put(proc_ + "/2/stat", "2 (kthreadd) S 0 0 0 0 -1 2129984 0 0 0 0 0 0\n");
  }

  // mkdir -p: each directory of `path` below the root, as far as it is not
  // there.
  static void Dir(const std::string &path) {
    for (size_t slash = path.find('/', 1); slash != std::string::npos;
         slash = path.find('/', slash + 1)) {
      syscalls::mkdir(path.substr(0, slash), kDirMode).IgnoreError();
    }
    syscalls::mkdir(path, kDirMode).IgnoreError();
  }
  static void Put(const std::string &path, const std::string &text) {
    Dir(path.substr(0, path.rfind('/')));
    ASSERT_TRUE(WriteStringToFile(path, text).ok()) << path;
  }
  // flags 4194560 is 0x400100, a user task's.
  void Task(int64_t tid, const std::string &name, char state,
            const std::string &syscall, int64_t ppid = 1) {
    std::string dir = absl::StrCat(proc_, "/", tid, "/task/", tid);
    std::string stat =
        absl::StrCat(tid, " (", name, ") ", std::string(1, state), " ", ppid,
                     " 1 1 0 -1 4194560 0 0 0 0 0 0\n");
    Put(dir + "/stat", stat);
    Dir(dir + "/ns");
    syscalls::unlink(dir + "/ns/net").IgnoreError();
    ASSERT_TRUE(syscalls::symlink(kNetNs, dir + "/ns/net").ok());
    Put(absl::StrCat(proc_, "/", tid, "/stat"), stat);
    Put(dir + "/status",
        "Name:\tx\nSigPnd:\t0000000000000000\nShdPnd:\t0000000000000000\n"
        "SigBlk:\t0000000000000000\nvoluntary_ctxt_switches:\t10\n"
        "nonvoluntary_ctxt_switches:\t1\n");
    Put(dir + "/syscall", syscall + "\n");
  }

  // The snapshot of the made-up guest, whose /sys/fs/fuse/connections counts
  // as fusectl: it has the f_type of the directory the test made it in.
  Snapshot Snap() { return Snap((*kHarness)); }
  Snapshot Snap(const std::vector<int64_t> &harness) {
    return ReadSnapshot(proc_, sys_, harness, &control_, control_type_);
  }

  bool Decided() { return Decide(Snap(), (*kHarness)).deadlocked; }

  std::string proc_;
  std::string sys_;
  FileDescriptor control_;
  int64_t control_type_ = 0;
};

TEST_F(DeadlockReader, ReadsTheRealHangAndDecidesItIsOne) {
  Snapshot snapshot = Snap();
  Decision decision = Decide(snapshot, (*kHarness));
  EXPECT_TRUE(decision.deadlocked) << decision.doubt;
  EXPECT_THAT(DeadlockLines(decision),
              HasSubstr("DCFS-DEADLOCK-TASK pid=88 name=mount.dcfs waits=poll "
                        "with timeout -1"));
  EXPECT_TRUE(SameState(snapshot, Snap(), (*kHarness)));
}

TEST_F(DeadlockReader, ANameWithSpacesAndParenthesesIsRead) {
  Task(kDaemon, "mount (dcfs) x", 'S', std::string(kDaemonSyscall));
  Decision decision = Decide(Snap(), (*kHarness));
  ASSERT_FALSE(decision.waiters.empty());
  EXPECT_EQ(decision.waiters.back().name, "mount (dcfs) x");
}

// The parent of each task is read from its stat: a shell in wait4 whose only
// child is the harness's waits for the harness, which waits for the host.
TEST_F(DeadlockReader, AShellWaitingOnlyForTheHarnessIsDoubt) {
  constexpr int64_t kRecorderDaemon = 200;
  Task(kShell, "sh", 'S',
       "61 0xffffffffffffffff 0x7ffc 0x0 0x0 0x0 0x0 0x7ffc 0x51");
  Task(kRecorderDaemon, "daemon", 'S', std::string(kDaemonSyscall), kShell);
  std::vector<int64_t> harness = {kSampler, kRecorderDaemon};
  // mount.dcfs is init's, not the shell's: the shell's one child is the
  // recorder's daemon, which is the harness's.
  Task(kDaemon, "mount.dcfs", 'S', std::string(kDaemonSyscall), 1);
  Decision decision = Decide(Snap(harness), harness);
  EXPECT_THAT(decision.doubt,
              HasSubstr("waits only for processes of the harness"));
  // With a child of the test as well, the shell waits for the test.
  Task(kDaemon, "mount.dcfs", 'S', std::string(kDaemonSyscall), kShell);
  EXPECT_TRUE(Decide(Snap(harness), harness).deadlocked);
}

TEST_F(DeadlockReader, ARunningTaskLeavesTheRestUnread) {
  Task(kDaemon, "mount.dcfs", 'R', "running");
  Snapshot snapshot = Snap();
  EXPECT_FALSE(snapshot.blocks_in_flight.has_value());
  EXPECT_FALSE(snapshot.timers.has_value());
  EXPECT_FALSE(Decide(snapshot, (*kHarness)).deadlocked);
}

TEST_F(DeadlockReader, WhatIsNotAsDescribedIsDoubt) {
  std::string syscall_file =
      absl::StrCat(proc_, "/", kDaemon, "/task/", kDaemon, "/syscall");
  Put(syscall_file, "-1 0x7ffc 0x51\n");
  EXPECT_FALSE(Decided());
  Put(syscall_file, "running\n");
  EXPECT_FALSE(Decided());
  Put(syscall_file, "7 0x1 0x1 zzz 0x0 0x0 0x0 0x7ffc 0x51\n");
  EXPECT_FALSE(Decided());
  Put(syscall_file, absl::StrCat(kDaemonSyscall, "\n"));
  EXPECT_TRUE(Decided());
  Put(absl::StrCat(proc_, "/", kDaemon, "/task/", kDaemon, "/status"),
      "Name:\tx\n");
  EXPECT_FALSE(Decided());
}

TEST_F(DeadlockReader, BlockAndFuseRequestsAreRead) {
  Put(sys_ + "/block/dm-0/inflight", "       0        2\n");
  EXPECT_FALSE(Decided());
  Put(sys_ + "/block/dm-0/inflight", std::string(kQuiet));
  EXPECT_TRUE(Decided());
  Put(sys_ + "/fs/fuse/connections/43/waiting", "3\n");
  EXPECT_FALSE(Decided());
  Put(sys_ + "/fs/fuse/connections/43/waiting", "0\n");
  EXPECT_TRUE(Decided());
}

TEST_F(DeadlockReader, TcpQueuesAndTimersAreRead) {
  std::string tcp = proc_ + "/net/tcp";
  // An idle established socket has nothing in flight.
  Put(tcp, absl::StrCat(kTcpHeader,
                        "   0: 0100007F:0801 0100007F:9C40 01 "
                        "00000000:00000000 00:00000000 00000000     0 "
                        "       0 12345\n"));
  EXPECT_TRUE(Decided());
  Put(tcp, absl::StrCat(kTcpHeader,
                        "   0: 0100007F:0801 0100007F:9C40 01 "
                        "00000010:00000000 00:00000000 00000000     0 "
                        "       0 12345\n"));
  EXPECT_FALSE(Decided());
  // A TIME_WAIT timer.
  Put(tcp, absl::StrCat(kTcpHeader,
                        "   0: 0100007F:0801 0100007F:9C40 06 "
                        "00000000:00000000 03:0000EA60 00000000     0 "
                        "       0 0\n"));
  EXPECT_FALSE(Decided());
  Put(tcp, "garbage\n");
  EXPECT_FALSE(Decided());
  Put(tcp, std::string(kTcpHeader));
  EXPECT_TRUE(Decided());
}

// /sys/fs/fuse/connections is an empty sysfs directory until fusectl is
// mounted on it: not a guest with no request waiting.
TEST_F(DeadlockReader, AnEmptyConnectionsDirectoryThatIsNotFusectlIsDoubt) {
  // The directory as the sampler finds it (no fusectl: the type is not
  // fusectl's), and no mount at all.
  Snapshot snapshot = ReadSnapshot(proc_, sys_, (*kHarness), &control_);
  EXPECT_FALSE(snapshot.fuse_waiting.has_value());
  EXPECT_FALSE(ReadSnapshot(proc_, sys_, (*kHarness)).fuse_waiting.has_value());
  Decision decision = Decide(snapshot, (*kHarness));
  EXPECT_FALSE(decision.deadlocked);
  EXPECT_TRUE(decision.fuse_unread);
  EXPECT_TRUE(Decided());
}

TEST_F(DeadlockReader, DirtyPagesAndAnotherNetworkNamespaceAreRead) {
  Put(proc_ + "/meminfo", "Dirty:  4 kB\nWriteback:  0 kB\n");
  EXPECT_FALSE(Decided());
  Put(proc_ + "/meminfo",
      "Dirty:  0 kB\nWriteback:  8 kB\nWritebackTmp:  0 kB\n");
  EXPECT_FALSE(Decided());
  Put(proc_ + "/meminfo", "Dirty:  0 kB\n");
  EXPECT_FALSE(Decided());
  Put(proc_ + "/meminfo", "Dirty:  0 kB\nWriteback:  0 kB\n");
  EXPECT_TRUE(Decided());
  std::string link =
      absl::StrCat(proc_, "/", kDaemon, "/task/", kDaemon, "/ns/net");
  syscalls::unlink(link).IgnoreError();
  ASSERT_TRUE(syscalls::symlink("net:[4026532000]", link).ok());
  EXPECT_FALSE(Decided());
}

TEST_F(DeadlockReader, AnArmedUserTimerOrAnUnreadableListIsDoubt) {
  Put(proc_ + "/timer_list", " #0: <0000000000000000>, it_real_fn, S:01\n");
  EXPECT_FALSE(Decided());
  Put(proc_ + "/timer_list", "");
  EXPECT_FALSE(Decided());
}

}  // namespace
}  // namespace dcfs
