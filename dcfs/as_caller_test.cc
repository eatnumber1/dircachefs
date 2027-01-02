// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The switch to the caller and back (as_caller.h), on a real kernel. The
// PROVED_TEST (bedrock/proof/proved_test.h) is also proved, for every
// value and every call that the kernel may refuse, over stand-ins for the
// kernel's calls (//tools/parser_proof:run_as_caller_proof_test). The proof
// assumes of the thread what tools/kernel_proof/credential_calls.h says, so one
// supplementary group on either side and no inheritable capability. The exit
// status and the log line of a failed step back are the death test's, for
// setgroups and capset.
#include "dcfs/as_caller.h"

#include <linux/capability.h>
#include <sys/types.h>

#include <array>
#include <cerrno>
#include <cstdint>
#include <thread>

#include "absl/log/log.h"
#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "bedrock/capability_set.h"
#include "bedrock/credentials.h"
#include "bedrock/proof/proved_test.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "dcfs/disk_wait.h"
#include "dcfs/exit_status.h"
#include "dcfs/testonly/assert_may_wait_for_disk.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/kernel_proof/credential_calls.h"
#include "tools/parser_proof/real_thread.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::testing::ElementsAreArray;
using ::testing::ExitedWithCode;

constexpr uint32_t kNoId = UINT32_MAX;
constexpr mode_t kPermissions = 0777;
constexpr uint64_t kAll = kEveryCapability.ToKernel();

// The capabilities that a call as `caller` has to be made with
// (RootCapabilities says a root caller's).
CapabilitySet EffectiveOf(const Credentials &caller, CapabilitySet required,
                          RootCapabilities root) {
  if (caller.uid != 0 || root == RootCapabilities::kItsOwn) {
    CapabilitySet its_own = CapabilitySet::FromKernel(
        (caller.capabilities.ToKernel() | required.ToKernel()) & kAll);
    its_own.Add(CAP_SETFCAP);
    return its_own;
  }
  CapabilitySet daemons = kEveryCapability;
  if (root == RootCapabilities::kTheDaemonsButCapFsetid) {
    daemons.Remove(CAP_FSETID);
  }
  if (root == RootCapabilities::kTheDaemonsButItsOwnSysResource &&
      !caller.capabilities.Has(CAP_SYS_RESOURCE)) {
    daemons.Remove(CAP_SYS_RESOURCE);
  }
  if (caller.lacks_cap_fowner) daemons.Remove(CAP_FOWNER);
  if (caller.lacks_cap_sys_resource) daemons.Remove(CAP_SYS_RESOURCE);
  return daemons;
}

PROVED_TEST(RunAsCallerTest, TheBodyRunsAsTheCallerOrNotAtAllAndRootIsBack) {
  AssertMayWaitForDisk();
  CredentialThread daemon = {.fsuid = 0,
                             .fsgid = 0,
                             .group = Any32UpTo("daemon's group", kNoId - 1),
                             .umask = Any32UpTo("daemon's umask", kPermissions),
                             .effective = kAll,
                             .permitted = kAll};
  SetThread(daemon);

  gid_t group = Any32("group");
  Credentials caller = {
      .uid = Any32("uid"),
      .gid = Any32("gid"),
      .groups = {group},
      .umask = Any32UpTo("umask", kPermissions),
      .lacks_cap_fowner = Either("lacks CAP_FOWNER"),
      .lacks_cap_sys_resource = Either("lacks CAP_SYS_RESOURCE"),
      .capabilities = CapabilitySet::FromKernel(Any64("capabilities"))};
  auto required = CapabilitySet::FromKernel(Any64("required"));
  auto root = static_cast<RootCapabilities>(Any32UpTo(
      "root",
      static_cast<uint32_t>(RootCapabilities::kTheDaemonsButCapFsetid)));

  uint64_t effective = EffectiveOf(caller, required, root).ToKernel();
  struct {
    int runs = 0;
  } bodies;
  absl::Status answer =
      RunAsCaller(caller, required, root, DiskRef<void()>([&] {
                    ++bodies.runs;
                    CredentialThread body = ThreadNow();
                    EXPECT_EQ(body.fsuid, caller.uid);
                    EXPECT_EQ(body.fsgid, caller.gid);
                    EXPECT_EQ(body.group, group);
                    EXPECT_EQ(body.umask, caller.umask);
                    EXPECT_EQ(body.effective, effective);
                    EXPECT_EQ(body.permitted, kAll);
                  }));

  // It fails only for an id that is none, or as the first call that the kernel
  // refused.
  bool valid = caller.uid != kNoId && caller.gid != kNoId && group != kNoId;
  EXPECT_TRUE(valid || !answer.ok());
  int error = StatusToErrno(answer);
  EXPECT_EQ(error == 0, answer.ok());
  EXPECT_TRUE(answer.ok() || !valid || error == FirstRefusal());
  EXPECT_EQ(bodies.runs, answer.ok() ? 1 : 0);

  CredentialThread after = ThreadNow();
  EXPECT_EQ(after.fsuid, daemon.fsuid);
  EXPECT_EQ(after.fsgid, daemon.fsgid);
  EXPECT_EQ(after.group, daemon.group);
  EXPECT_EQ(after.umask, daemon.umask);
  EXPECT_EQ(after.effective, daemon.effective);
  EXPECT_EQ(after.permitted, daemon.permitted);

  SOMETIMES(answer.ok());
  SOMETIMES(!answer.ok());
}

// Three numbers, so that none is taken for another.
constexpr uid_t kCallersUid = 1000;
constexpr gid_t kCallersGid = 2000;
constexpr gid_t kCallersGroup = 3000;

Credentials CallerOf(uid_t uid) {
  constexpr mode_t kUmask = 022;
  return {.uid = uid,
          .gid = kCallersGid,
          .groups = {kCallersGroup},
          .umask = kUmask,
          .capabilities = {}};
}

// Takes `capability` from the thread: out of its effective set, or for good.
void Lose(int capability, bool for_good) {
  ASSERT_OK_AND_ASSIGN(syscalls::CapabilitySets sets, syscalls::capget());
  sets.effective.Remove(capability);
  if (for_good) sets.permitted.Remove(capability);
  ASSERT_THAT(syscalls::capset(sets), IsOk());
}

// Runs a body that loses CAP_SETGID, which a step back then needs.
void LoseSetgid(uid_t uid, bool for_good) {
  AssertMayWaitForDisk();
  LOG(ERROR) << "came back: "
             << RunAsCaller(
                    CallerOf(uid), {}, RootCapabilities::kTheDaemons,
                    DiskRef<void()>([&] { Lose(CAP_SETGID, for_good); }));
}

TEST(RunAsCallerDeathTest, AStepBackThatTheKernelRefusesEndsTheProcess) {
  // gtest's EXPECT_EXIT expands to an unbraced if.
  // NOLINTBEGIN(readability-inconsistent-ifelse-braces)
  EXPECT_EXIT(LoseSetgid(0, /*for_good=*/false),
              ExitedWithCode(kMountExitFailure),
              "cannot restore root's filesystem credentials.*setgroups");
  EXPECT_EXIT(LoseSetgid(kCallersUid, /*for_good=*/true),
              ExitedWithCode(kMountExitFailure),
              "cannot restore root's filesystem credentials.*capset");
  // NOLINTEND(readability-inconsistent-ifelse-braces)
}

// The answer of a RunAsCaller that has to fail and leave the thread as it is.
absl::Status Refused() {
  AssertMayWaitForDisk();
  CredentialThread before = ThreadNow();
  absl::Status answer =
      RunAsCaller(CallerOf(kCallersUid), {}, RootCapabilities::kTheDaemons,
                  DiskRef<void()>([] { ADD_FAILURE() << "the body ran"; }));
  CredentialThread after = ThreadNow();
  EXPECT_EQ(after.fsuid, before.fsuid);
  EXPECT_EQ(after.fsgid, before.fsgid);
  EXPECT_EQ(after.group, before.group);
  EXPECT_EQ(after.umask, before.umask);
  EXPECT_EQ(after.effective, before.effective);
  EXPECT_EQ(after.permitted, before.permitted);
  return answer;
}

// The tests that change the thread for good have one of their own.
TEST(RunAsCallerTest, AStepThatTheKernelRefusesIsTheAnswer) {
  std::thread([] {
    AssertMayWaitForDisk();
    Lose(CAP_SETUID, /*for_good=*/false);
    EXPECT_EQ(StatusToErrno(Refused()), EPERM);
    EXPECT_EQ(StatusToErrno(AsCaller(CallerOf(kCallersUid),
                                     [] { return absl::OkStatus(); })),
              EPERM);
  }).join();
}

TEST(RunAsCallerTest, AThreadThatIsNotRootsSwitchesNothing) {
  std::thread([] {
    ASSERT_THAT(syscalls::setfsuid(kCallersUid), IsOk());
    EXPECT_FALSE(Refused().ok());
  }).join();
  std::thread([] {
    ASSERT_THAT(syscalls::setfsgid(kCallersGid), IsOk());
    EXPECT_FALSE(Refused().ok());
  }).join();
}

TEST(RunAsCallerTest, EveryGroupIsTakenAndGivenBack) {
  std::thread([] {
    AssertMayWaitForDisk();
    constexpr std::array<gid_t, 2> kDaemons = {4, 5};
    ASSERT_THAT(syscalls::setgroups(kDaemons), IsOk());
    Credentials caller = CallerOf(kCallersUid);
    caller.groups = {kCallersGroup, kCallersGroup + 1, kCallersGroup + 2};
    EXPECT_THAT(AsCaller(caller, GetGroups),
                IsOkAndHolds(ElementsAreArray(caller.groups)));
    EXPECT_THAT(GetGroups(), IsOkAndHolds(ElementsAreArray(kDaemons)));
  }).join();
}

TEST(RunAsCallerTest, AnInheritableCapabilityStays) {
  std::thread([] {
    AssertMayWaitForDisk();
    ASSERT_OK_AND_ASSIGN(syscalls::CapabilitySets sets, syscalls::capget());
    sets.inheritable.Add(CAP_KILL);
    ASSERT_THAT(syscalls::capset(sets), IsOk());
    ASSERT_OK_AND_ASSIGN(
        syscalls::CapabilitySets body,
        AsCaller(CallerOf(kCallersUid), [] { return syscalls::capget(); }));
    ASSERT_OK_AND_ASSIGN(syscalls::CapabilitySets after, syscalls::capget());
    EXPECT_TRUE(body.inheritable.Has(CAP_KILL));
    EXPECT_TRUE(after.inheritable.Has(CAP_KILL));
  }).join();
}

TEST(AsCallerTest, TheAnswerIsTheCallsOwn) {
  AssertMayWaitForDisk();
  Credentials caller = CallerOf(kCallersUid);
  EXPECT_THAT(AsCaller(caller, [] { return absl::StatusOr<int>(3); }),
              IsOkAndHolds(3));
  EXPECT_THAT(AsCaller(caller, [] { return absl::OkStatus(); }), IsOk());
  EXPECT_EQ(StatusToErrno(AsCaller(
                caller, [] { return ErrnoToStatus(ENOSPC, "the call"); })),
            ENOSPC);
}

absl::StatusOr<bool> HasFsetid() {
  return CapabilitySet::FromKernel(ThreadNow().effective).Has(CAP_FSETID);
}

TEST(AsCallerTest, CapFsetidIsThereWhereItIsKeptOrHeldOverTheInode) {
  AssertMayWaitForDisk();
  for (uid_t uid : {uid_t{0}, kCallersUid}) {
    Credentials caller = CallerOf(uid);
    EXPECT_THAT(AsCallerKeepingCapFsetid(caller, HasFsetid),
                IsOkAndHolds(true));
    for (bool held : {false, true}) {
      caller.cap_fsetid_wrt_inode = held;
      EXPECT_THAT(AsCallerWithCapFsetidOf(caller, HasFsetid),
                  IsOkAndHolds(held));
    }
  }
}

}  // namespace
}  // namespace dcfs
