// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The switch to the caller and back (as_caller.h) over every outcome of every
// system call it makes: whatever runs in it runs as the caller or not at all,
// and afterwards the thread is root's again or the process has ended. The calls
// are fakes (-Wl,--wrap) of one thread's credentials that refuse what the
// kernel refuses, or what the test tells them to.
#include "dcfs/as_caller.h"

#include <linux/capability.h>
#include <sys/types.h>

#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/base/no_destructor.h"
#include "absl/base/nullability.h"
#include "absl/container/btree_set.h"
#include "absl/log/log.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_join.h"
#include "bedrock/capability_set.h"
#include "bedrock/credentials.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/syscalls_process.h"
#include "bedrock/testonly/wrapper_calls.h"
#include "dcfs/exit_status.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::testing::ElementsAre;
using ::testing::ExitedWithCode;

// Three numbers, so that none is taken for another.
constexpr uid_t kCallersUid = 1000;
constexpr gid_t kCallersGid = 2000;
constexpr gid_t kCallersGroup = 3000;

// A thread's credentials, which start as the daemon's.
struct Thread {
  uid_t fsuid = 0;
  gid_t fsgid = 0;
  std::vector<gid_t> groups = {4, 5};
  mode_t umask = 07;
  uint64_t effective = kEveryCapability.ToKernel();
  uint64_t permitted = kEveryCapability.ToKernel();
  uint64_t inheritable = uint64_t{1} << CAP_KILL;

  bool Holds(int capability) const {
    return CapabilitySet::FromKernel(effective).Has(capability);
  }
  bool operator==(const Thread &) const = default;
  template <typename Sink>
  friend void AbslStringify(Sink &sink, const Thread &thread) {
    absl::Format(&sink, "%d:%d(%s) umask %o effective %x permitted %x inh %x",
                 thread.fsuid, thread.fsgid, absl::StrJoin(thread.groups, ","),
                 thread.umask, thread.effective, thread.permitted,
                 thread.inheritable);
  }
};

// A call that can fail.
struct Step {
  std::string_view name;
  // On the way back to root.
  bool back = false;
};

struct OneRun {
  Thread thread;
  // Which of the steps fail, by their place in `steps`.
  std::vector<size_t> failing;
  std::vector<Step> steps;
  // What a step on the way to the caller failed with.
  absl::Status refused;
  int bodies = 0;
  // A step back failed: the process has to end with no other call.
  bool ending = false;
};

OneRun &TheRun() {
  static absl::NoDestructor<OneRun> run;
  return *run;
}

// The status of a process that made a call after a step back had failed.
constexpr int kWentOn = 42;

void ExpectNotEnding() {
  if (TheRun().ending) syscalls::_exit(kWentOn);
}

// The next step's answer: `error`, if it is one that fails.
absl::Status NextStep(std::string_view name, int error) {
  ExpectNotEnding();
  OneRun &run = TheRun();
  bool back = run.bodies != 0 || !run.refused.ok();
  bool fails = absl::c_linear_search(run.failing, run.steps.size());
  run.steps.push_back({.name = name, .back = back});
  if (!fails) return absl::OkStatus();
  absl::Status failed = ErrnoToStatus(error, absl::StrCat("fake ", name));
  if (back) {
    run.ending = true;
  } else {
    run.refused = failed;
  }
  return failed;
}

bool Within(CapabilitySet some, uint64_t all) {
  return (some.ToKernel() & ~all) == 0;
}

}  // namespace

// The wrappers of dcfs::syscalls, by their mangled names.
// NOLINTBEGIN(misc-use-internal-linkage): the linker resolves these names, so
// they must be external
uid_t WrapFsuid() asm("__wrap__ZN7bedrock8syscalls5fsuidEv");
gid_t WrapFsgid() asm("__wrap__ZN7bedrock8syscalls5fsgidEv");
absl::Status WrapSetfsuid(uid_t uid) asm(
    "__wrap__ZN7bedrock8syscalls8setfsuidEj");
absl::Status WrapSetfsgid(gid_t gid) asm(
    "__wrap__ZN7bedrock8syscalls8setfsgidEj");
absl::Status WrapSetgroups(std::span<const gid_t> groups) asm(
    "__wrap__ZN7bedrock8syscalls9setgroupsENSt"
    "3__14spanIKjLm18446744073709551615EEE");
absl::StatusOr<int> WrapGetgroups(int size, gid_t *absl_nullable list) asm(
    "__wrap__ZN7bedrock8syscalls9getgroupsEiPj");
mode_t WrapUmask(mode_t mask) asm("__wrap__ZN7bedrock8syscalls5umaskEj");
absl::StatusOr<syscalls::CapabilitySets> WrapCapget() asm(
    "__wrap__ZN7bedrock8syscalls6capgetEv");
absl::Status WrapCapset(const syscalls::CapabilitySets &sets) asm(
    "__wrap__ZN7bedrock8syscalls6capsetERKNS0_14CapabilitySetsE");

uid_t WrapFsuid() {
  [[gnu::section("dcfs_wrappers"), gnu::used]] static constinit WrapperCalls
      calls asm(
          "__dcfs_wrapper_calls_"
          "_ZN7bedrock8syscalls5fsuidEv"){WrapperScope::kSuite, ""};
  calls.Fired();
  ExpectNotEnding();
  return TheRun().thread.fsuid;
}

gid_t WrapFsgid() {
  [[gnu::section("dcfs_wrappers"), gnu::used]] static constinit WrapperCalls
      calls asm(
          "__dcfs_wrapper_calls_"
          "_ZN7bedrock8syscalls5fsgidEv"){WrapperScope::kSuite, ""};
  calls.Fired();
  ExpectNotEnding();
  return TheRun().thread.fsgid;
}

absl::Status WrapSetfsuid(uid_t uid) {
  [[gnu::section("dcfs_wrappers"), gnu::used]] static constinit WrapperCalls
      calls asm(
          "__dcfs_wrapper_calls_"
          "_ZN7bedrock8syscalls8setfsuidEj"){WrapperScope::kSuite, ""};
  calls.Fired();
  RETURN_IF_ERROR(NextStep("setfsuid", EPERM));
  Thread &thread = TheRun().thread;
  // The thread's other ids are root's (kernel/sys.c:__sys_setfsuid, Linux v6.12
  // and v6.18; setfsgid likewise).
  if (uid != 0 && !thread.Holds(CAP_SETUID)) {
    return ErrnoToStatus(EPERM, "setfsuid");
  }
  // security/commoncap.c:cap_task_fix_setuid (Linux v6.12 and v6.18).
  constexpr uint64_t kFilesystem = kFilesystemCapabilities.ToKernel();
  if (thread.fsuid == 0 && uid != 0) thread.effective &= ~kFilesystem;
  if (thread.fsuid != 0 && uid == 0) {
    thread.effective |= kFilesystem & thread.permitted;
  }
  thread.fsuid = uid;
  return absl::OkStatus();
}

absl::Status WrapSetfsgid(gid_t gid) {
  [[gnu::section("dcfs_wrappers"), gnu::used]] static constinit WrapperCalls
      calls asm(
          "__dcfs_wrapper_calls_"
          "_ZN7bedrock8syscalls8setfsgidEj"){WrapperScope::kSuite, ""};
  calls.Fired();
  RETURN_IF_ERROR(NextStep("setfsgid", EPERM));
  Thread &thread = TheRun().thread;
  if (gid != 0 && !thread.Holds(CAP_SETGID)) {
    return ErrnoToStatus(EPERM, "setfsgid");
  }
  thread.fsgid = gid;
  return absl::OkStatus();
}

absl::Status WrapSetgroups(std::span<const gid_t> groups) {
  [[gnu::section("dcfs_wrappers"), gnu::used]] static constinit WrapperCalls
      calls asm(
          "__dcfs_wrapper_calls_"
          "_ZN7bedrock8syscalls9setgroupsENSt"
          "3__14spanIKjLm18446744073709551615EEE"){WrapperScope::kSuite, ""};
  calls.Fired();
  RETURN_IF_ERROR(NextStep("setgroups", ENOMEM));
  Thread &thread = TheRun().thread;
  // kernel/groups.c:may_setgroups (Linux v6.12 and v6.18).
  if (!thread.Holds(CAP_SETGID)) return ErrnoToStatus(EPERM, "setgroups");
  thread.groups.assign(groups.begin(), groups.end());
  return absl::OkStatus();
}

absl::StatusOr<int> WrapGetgroups(int size, gid_t *absl_nullable list) {
  [[gnu::section("dcfs_wrappers"), gnu::used]] static constinit WrapperCalls
      calls asm(
          "__dcfs_wrapper_calls_"
          "_ZN7bedrock8syscalls9getgroupsEiPj"){WrapperScope::kSuite, ""};
  calls.Fired();
  RETURN_IF_ERROR(NextStep("getgroups", EINVAL));
  const std::vector<gid_t> &groups = TheRun().thread.groups;
  if (size != 0) absl::c_copy(groups, list);
  return static_cast<int>(groups.size());
}

mode_t WrapUmask(mode_t mask) {
  [[gnu::section("dcfs_wrappers"), gnu::used]] static constinit WrapperCalls
      calls asm(
          "__dcfs_wrapper_calls_"
          "_ZN7bedrock8syscalls5umaskEj"){WrapperScope::kSuite, ""};
  calls.Fired();
  ExpectNotEnding();
  return std::exchange(TheRun().thread.umask, mask);
}

absl::StatusOr<syscalls::CapabilitySets> WrapCapget() {
  [[gnu::section("dcfs_wrappers"), gnu::used]] static constinit WrapperCalls
      calls asm(
          "__dcfs_wrapper_calls_"
          "_ZN7bedrock8syscalls6capgetEv"){WrapperScope::kSuite, ""};
  calls.Fired();
  RETURN_IF_ERROR(NextStep("capget", EACCES));
  const Thread &thread = TheRun().thread;
  return syscalls::CapabilitySets{
      .effective = CapabilitySet::FromKernel(thread.effective),
      .permitted = CapabilitySet::FromKernel(thread.permitted),
      .inheritable = CapabilitySet::FromKernel(thread.inheritable)};
}

absl::Status WrapCapset(const syscalls::CapabilitySets &sets) {
  [[gnu::section("dcfs_wrappers"), gnu::used]] static constinit WrapperCalls
      calls asm(
          "__dcfs_wrapper_calls_"
          "_ZN7bedrock8syscalls6capsetERKNS0_14CapabilitySetsE"){
          WrapperScope::kSuite, ""};
  calls.Fired();
  RETURN_IF_ERROR(NextStep("capset", EPERM));
  Thread &thread = TheRun().thread;
  // security/commoncap.c:cap_capset (Linux v6.12 and v6.18): a permitted
  // capability never comes back, and none is effective that is not permitted.
  if (!Within(sets.permitted, thread.permitted) ||
      !Within(sets.effective, sets.permitted.ToKernel())) {
    return ErrnoToStatus(EPERM, "capset");
  }
  thread.effective = sets.effective.ToKernel();
  thread.permitted = sets.permitted.ToKernel();
  thread.inheritable = sets.inheritable.ToKernel();
  return absl::OkStatus();
}
// NOLINTEND(misc-use-internal-linkage)

namespace {

struct Request {
  Credentials caller;
  CapabilitySet required;
  RootCapabilities root = RootCapabilities::kTheDaemons;
};

// The capabilities `request`'s call has to be made with.
CapabilitySet EffectiveOf(const Request &request) {
  const Credentials &caller = request.caller;
  CapabilitySet its_own = caller.capabilities;
  if (request.required.Has(CAP_FSETID)) its_own.Add(CAP_FSETID);
  its_own.Add(CAP_SETFCAP);
  if (caller.uid != 0) return its_own;
  CapabilitySet daemons = kEveryCapability;
  if (caller.lacks_cap_fowner) daemons.Remove(CAP_FOWNER);
  if (caller.lacks_cap_sys_resource) daemons.Remove(CAP_SYS_RESOURCE);
  switch (request.root) {
    case RootCapabilities::kTheDaemons:
      return daemons;
    case RootCapabilities::kItsOwn:
      return its_own;
    case RootCapabilities::kTheDaemonsButItsOwnSysResource:
      if (!caller.capabilities.Has(CAP_SYS_RESOURCE)) {
        daemons.Remove(CAP_SYS_RESOURCE);
      }
      return daemons;
    case RootCapabilities::kTheDaemonsButCapFsetid:
      daemons.Remove(CAP_FSETID);
      return daemons;
  }
}

Thread AsTheCaller(const Request &request) {
  return {.fsuid = request.caller.uid,
          .fsgid = request.caller.gid,
          .groups = request.caller.groups,
          .umask = request.caller.umask,
          .effective = EffectiveOf(request).ToKernel()};
}

void Start(std::vector<size_t> failing) {
  TheRun() = OneRun();
  TheRun().failing = std::move(failing);
}

absl::Status Run(const Request &request, std::vector<size_t> failing) {
  Start(std::move(failing));
  return RunAsCaller(request.caller, request.required, request.root, [&] {
    ExpectNotEnding();
    ++TheRun().bodies;
    EXPECT_EQ(TheRun().thread, AsTheCaller(request));
  });
}

// `request` with the steps `failing` refused, all of them on the way to the
// caller, and then with each of its steps back failing as well, whose names go
// into `steps_back`.
void ExpectAsTheCallerOrNotAtAll(
    const Request &request, const std::vector<size_t> &failing,
    absl::btree_set<std::string_view> &steps_back) {
  absl::Status answer = Run(request, failing);
  OneRun run = TheRun();
  EXPECT_EQ(StatusToErrno(answer), StatusToErrno(run.refused));
  EXPECT_EQ(run.bodies, answer.ok() ? 1 : 0);
  EXPECT_EQ(answer.ok(), failing.empty());
  EXPECT_EQ(run.thread, Thread());
  for (size_t step = 0; step < run.steps.size(); ++step) {
    if (!run.steps[step].back) continue;
    std::vector<size_t> and_this = failing;
    and_this.push_back(step);
    // gtest's EXPECT_EXIT expands to an unbraced if.
    // NOLINTNEXTLINE(readability-inconsistent-ifelse-braces)
    EXPECT_EXIT(LOG(ERROR) << "came back: " << Run(request, and_this),
                ExitedWithCode(kMountExitFailure),
                absl::StrCat("cannot restore root's filesystem credentials.*",
                             run.steps[step].name));
    steps_back.insert(run.steps[step].name);
  }
}

// Root, and another caller, that holds no capability, one of each kind (one
// that the switch to another uid takes out, and one that it leaves), or every
// one.
std::vector<Credentials> Callers() {
  constexpr mode_t kUmask = 022;
  CapabilitySet two;
  two.Add(CAP_CHOWN);
  two.Add(CAP_SYS_RESOURCE);
  std::vector<Credentials> callers;
  for (uid_t uid : {uid_t{0}, kCallersUid}) {
    for (CapabilitySet held : {CapabilitySet(), two, kEveryCapability}) {
      callers.push_back({.uid = uid,
                         .gid = kCallersGid,
                         .groups = {kCallersGroup},
                         .umask = kUmask,
                         .capabilities = held});
    }
  }
  callers.push_back({.uid = 0,
                     .gid = kCallersGid,
                     .groups = {kCallersGroup},
                     .umask = kUmask,
                     .lacks_cap_fowner = true,
                     .capabilities = {}});
  callers.push_back({.uid = 0,
                     .gid = kCallersGid,
                     .groups = {kCallersGroup},
                     .umask = kUmask,
                     .lacks_cap_sys_resource = true,
                     .capabilities = {}});
  return callers;
}

std::vector<Request> Requests() {
  CapabilitySet fsetid;
  fsetid.Add(CAP_FSETID);
  std::vector<Request> requests;
  for (const Credentials &caller : Callers()) {
    // What a write needs (AsCallerKeepingCapFsetid).
    requests.push_back({.caller = caller, .required = fsetid});
    for (RootCapabilities root :
         {RootCapabilities::kTheDaemons, RootCapabilities::kItsOwn,
          RootCapabilities::kTheDaemonsButItsOwnSysResource,
          RootCapabilities::kTheDaemonsButCapFsetid}) {
      requests.push_back({.caller = caller, .required = {}, .root = root});
    }
  }
  return requests;
}

TEST(RunAsCallerDeathTest, WhateverTheCallsAnswerAsTheCallerOrNotAtAll) {
  absl::btree_set<std::string_view> steps_back;
  for (const Request &request : Requests()) {
    SCOPED_TRACE(absl::StrCat(AsTheCaller(request)));
    ExpectAsTheCallerOrNotAtAll(request, {}, steps_back);
    std::vector<Step> steps = TheRun().steps;
    for (size_t step = 0; step < steps.size() && !steps[step].back; ++step) {
      SCOPED_TRACE(absl::StrCat("refused: ", steps[step].name));
      ExpectAsTheCallerOrNotAtAll(request, {step}, steps_back);
    }
  }
  EXPECT_THAT(steps_back,
              ElementsAre("capset", "setfsgid", "setfsuid", "setgroups"));
}

TEST(RunAsCallerTest, AThreadThatIsNotRootsSwitchesNothing) {
  for (const Thread &already :
       {Thread{.fsuid = kCallersUid}, Thread{.fsgid = kCallersGid}}) {
    Start({});
    TheRun().thread = already;
    EXPECT_FALSE(
        RunAsCaller(Callers().front(), {}, RootCapabilities::kTheDaemons, [] {
          ++TheRun().bodies;
        }).ok());
    EXPECT_EQ(TheRun().bodies, 0);
    EXPECT_EQ(TheRun().thread, already);
  }
}

TEST(AsCallerTest, TheAnswerIsTheCallsOwn) {
  Credentials caller = Callers().front();
  Start({});
  EXPECT_THAT(AsCaller(caller, [] { return absl::StatusOr<int>(3); }),
              IsOkAndHolds(3));
  EXPECT_THAT(AsCaller(caller, [] { return absl::OkStatus(); }), IsOk());
  EXPECT_EQ(StatusToErrno(AsCaller(
                caller, [] { return ErrnoToStatus(ENOSPC, "the call"); })),
            ENOSPC);
  Start({0});
  EXPECT_EQ(StatusToErrno(AsCaller(caller, [] { return absl::OkStatus(); })),
            EINVAL);
}

// Whether a call as `caller`, made through `as_caller`, has CAP_FSETID.
template <typename AsCallerFunction>
absl::StatusOr<bool> HasFsetid(const Credentials &caller,
                               AsCallerFunction as_caller) {
  Start({});
  return as_caller(caller, []() -> absl::StatusOr<bool> {
    return TheRun().thread.Holds(CAP_FSETID);
  });
}

TEST(AsCallerTest, CapFsetidIsThereWhereItIsKeptOrHeldOverTheInode) {
  for (uid_t uid : {uid_t{0}, kCallersUid}) {
    Credentials caller = Callers().front();
    caller.uid = uid;
    EXPECT_THAT(HasFsetid(caller,
                          [](const Credentials &as, auto op) {
                            return AsCallerKeepingCapFsetid(as, op);
                          }),
                IsOkAndHolds(true));
    for (bool held : {false, true}) {
      caller.cap_fsetid_wrt_inode = held;
      EXPECT_THAT(HasFsetid(caller,
                            [](const Credentials &as, auto op) {
                              return AsCallerWithCapFsetidOf(as, op);
                            }),
                  IsOkAndHolds(held));
    }
  }
}

}  // namespace
}  // namespace dcfs
