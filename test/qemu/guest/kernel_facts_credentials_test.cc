// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The kernel facts that the switch to a request's caller (dcfs/as_caller.cc)
// rests on, and that the proofs of it take for the kernel
// (tools/parser_proof/proof_only/io_stubs.cc), pinned: what the calls that
// change a thread's ids and capabilities do to them. Kernel citations are
// path:symbol in Linux v6.18. Each case runs in a thread of its own, whose
// credentials end with it. No dcfs is mounted.
#include <linux/capability.h>
#include <sys/types.h>

#include <array>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <thread>
#include <vector>

#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "bedrock/capability_set.h"
#include "bedrock/credentials.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using syscalls::CapabilitySets;
using ::testing::ElementsAre;

constexpr uid_t kUid = 1000;
constexpr uid_t kOtherUid = 1001;
constexpr gid_t kGid = 2000;
constexpr gid_t kGroup = 2001;

// The thread's effective and permitted sets are those of `expected`.
void ExpectSets(const CapabilitySets &expected) {
  ASSERT_OK_AND_ASSIGN(CapabilitySets sets, syscalls::capget());
  EXPECT_EQ(sets.effective.ToKernel(), expected.effective.ToKernel());
  EXPECT_EQ(sets.permitted.ToKernel(), expected.permitted.ToKernel());
}

// The thread's supplementary groups: two at most.
absl::StatusOr<std::vector<gid_t>> Groups() {
  constexpr int kMost = 2;
  std::vector<gid_t> groups(kMost);
  ASSIGN_OR_RETURN(int count, syscalls::getgroups(kMost, groups.data()));
  groups.resize(static_cast<size_t>(count));
  return groups;
}

// security/commoncap.c:cap_task_fix_setuid (LSM_SETID_FS), whose set is
// include/linux/capability.h:CAP_FS_SET.
void FsuidAndCapabilities() {
  ASSERT_OK_AND_ASSIGN(CapabilitySets root, syscalls::capget());
  constexpr uint64_t kFilesystem = kFilesystemCapabilities.ToKernel();
  // Something of each kind is missing already.
  CapabilitySets sets = root;
  sets.permitted.Remove(CAP_MKNOD);
  sets.effective.Remove(CAP_MKNOD);
  sets.effective.Remove(CAP_CHOWN);
  sets.effective.Remove(CAP_SYS_RESOURCE);
  ASSERT_THAT(syscalls::capset(sets), IsOk());

  ASSERT_THAT(syscalls::setfsuid(kUid), IsOk());
  CapabilitySets as_caller = sets;
  as_caller.effective =
      CapabilitySet::FromKernel(sets.effective.ToKernel() & ~kFilesystem);
  ExpectSets(as_caller);

  // From one caller to another nothing changes.
  as_caller.effective.Add(CAP_FOWNER);
  ASSERT_THAT(syscalls::capset(as_caller), IsOk());
  ASSERT_THAT(syscalls::setfsuid(kOtherUid), IsOk());
  ExpectSets(as_caller);

  // Back at 0 all of them that are permitted are raised, and no other.
  ASSERT_THAT(syscalls::setfsuid(0), IsOk());
  CapabilitySets back = as_caller;
  back.effective =
      CapabilitySet::FromKernel(as_caller.effective.ToKernel() |
                                (sets.permitted.ToKernel() & kFilesystem));
  ExpectSets(back);
  EXPECT_FALSE(back.effective.Has(CAP_MKNOD));
  EXPECT_FALSE(back.effective.Has(CAP_SYS_RESOURCE));
}

TEST(CredentialsFactsTest, AnFsuidMovesTheFilesystemCapabilitiesAlone) {
  std::thread(FsuidAndCapabilities).join();
}

// The filesystem ids and the groups are a thread's own (setgroups by its raw
// system call), the umask is the process's (fs_struct, shared by the threads
// that clone(2) makes with CLONE_FS).
TEST(CredentialsFactsTest, IdsAreTheThreadsOwnAndTheUmaskIsTheProcesss) {
  constexpr mode_t kUmask = 0123;
  constexpr std::array<gid_t, 1> kGroups = {kGroup};
  ASSERT_OK_AND_ASSIGN(std::vector<gid_t> groups, Groups());
  mode_t before = syscalls::umask(0);
  std::thread([&] {
    EXPECT_THAT(syscalls::setgroups(kGroups), IsOk());
    EXPECT_THAT(syscalls::setfsgid(kGid), IsOk());
    EXPECT_THAT(syscalls::setfsuid(kUid), IsOk());
    syscalls::umask(kUmask);
  }).join();
  EXPECT_EQ(syscalls::fsuid(), 0u);
  EXPECT_EQ(syscalls::fsgid(), 0u);
  EXPECT_THAT(Groups(), IsOkAndHolds(groups));
  EXPECT_EQ(syscalls::umask(before), kUmask);
}

// kernel/sys.c:__sys_setfsgid, kernel/groups.c:SYSCALL_DEFINE2(setgroups).
void GroupsAndCapabilities() {
  ASSERT_OK_AND_ASSIGN(CapabilitySets sets, syscalls::capget());
  constexpr std::array<gid_t, 1> kGroups = {kGroup};
  ASSERT_THAT(syscalls::setfsgid(kGid), IsOk());
  ASSERT_THAT(syscalls::setgroups(kGroups), IsOk());
  EXPECT_THAT(Groups(), IsOkAndHolds(ElementsAre(kGroup)));
  EXPECT_EQ(syscalls::fsgid(), kGid);
  EXPECT_EQ(syscalls::fsuid(), 0u);
  ExpectSets(sets);
}

TEST(CredentialsFactsTest, AnFsgidAndGroupsChangeNoCapability) {
  std::thread(GroupsAndCapabilities).join();
}

// kernel/sys.c:__sys_setfsuid (CAP_SETUID), __sys_setfsgid (CAP_SETGID),
// kernel/groups.c:may_setgroups (CAP_SETGID). A refused call changes nothing.
void IdsWithoutCapSetuid() {
  constexpr std::array<gid_t, 1> kGroups = {kGroup};
  ASSERT_OK_AND_ASSIGN(CapabilitySets sets, syscalls::capget());
  sets.effective.Remove(CAP_SETUID);
  ASSERT_THAT(syscalls::capset(sets), IsOk());
  EXPECT_EQ(StatusToErrno(syscalls::setfsuid(kUid)), EPERM);
  EXPECT_EQ(syscalls::fsuid(), 0u);
  EXPECT_THAT(syscalls::setfsgid(kGid), IsOk());
  EXPECT_EQ(syscalls::fsgid(), kGid);
  EXPECT_THAT(syscalls::setgroups(kGroups), IsOk());
  EXPECT_THAT(Groups(), IsOkAndHolds(ElementsAre(kGroup)));
  ExpectSets(sets);
}

TEST(CredentialsFactsTest, AnFsuidNeedsCapSetuidInTheEffectiveSet) {
  std::thread(IdsWithoutCapSetuid).join();
}

void IdsWithoutCapSetgid() {
  constexpr std::array<gid_t, 1> kGroups = {kGroup};
  ASSERT_THAT(syscalls::setgroups(kGroups), IsOk());
  ASSERT_OK_AND_ASSIGN(CapabilitySets sets, syscalls::capget());
  sets.effective.Remove(CAP_SETGID);
  ASSERT_THAT(syscalls::capset(sets), IsOk());
  EXPECT_EQ(StatusToErrno(syscalls::setfsgid(kGid)), EPERM);
  EXPECT_EQ(syscalls::fsgid(), 0u);
  EXPECT_EQ(StatusToErrno(syscalls::setgroups({})), EPERM);
  EXPECT_THAT(Groups(), IsOkAndHolds(ElementsAre(kGroup)));
  ExpectSets(sets);
  EXPECT_THAT(syscalls::setfsuid(kUid), IsOk());
  EXPECT_EQ(syscalls::fsuid(), kUid);
}

TEST(CredentialsFactsTest, AnFsgidAndGroupsNeedCapSetgidInTheEffectiveSet) {
  std::thread(IdsWithoutCapSetgid).join();
}

// security/commoncap.c:cap_capset.
void SetsOfCapabilities() {
  ASSERT_OK_AND_ASSIGN(CapabilitySets sets, syscalls::capget());
  sets.effective.Remove(CAP_FSETID);
  ASSERT_THAT(syscalls::capset(sets), IsOk());
  ExpectSets(sets);
  sets.effective.Add(CAP_FSETID);
  ASSERT_THAT(syscalls::capset(sets), IsOk());
  ExpectSets(sets);

  // Effective, but not permitted by the same call.
  CapabilitySets refused = sets;
  refused.permitted.Remove(CAP_FSETID);
  EXPECT_EQ(StatusToErrno(syscalls::capset(refused)), EPERM);
  ExpectSets(sets);

  // Permitted, but not before.
  sets.effective.Remove(CAP_FSETID);
  sets.permitted.Remove(CAP_FSETID);
  ASSERT_THAT(syscalls::capset(sets), IsOk());
  refused = sets;
  refused.permitted.Add(CAP_FSETID);
  EXPECT_EQ(StatusToErrno(syscalls::capset(refused)), EPERM);
  ExpectSets(sets);
}

TEST(CredentialsFactsTest, ACapsetTakesWhatIsPermittedAndRefusesTheRest) {
  std::thread(SetsOfCapabilities).join();
}

// kernel/capability.c:mk_kernel_cap: a bit above the kernel's last capability
// is dropped, not refused.
void UnknownCapabilities() {
  constexpr int kNoCapability = 63;
  ASSERT_OK_AND_ASSIGN(CapabilitySets sets, syscalls::capget());
  CapabilitySets more = sets;
  more.effective.Add(kNoCapability);
  more.permitted.Add(kNoCapability);
  ASSERT_THAT(syscalls::capset(more), IsOk());
  ExpectSets(sets);
}

TEST(CredentialsFactsTest, ACapsetDropsWhatIsNoCapability) {
  std::thread(UnknownCapabilities).join();
}

}  // namespace
}  // namespace dcfs
