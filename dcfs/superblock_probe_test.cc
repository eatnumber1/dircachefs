// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/superblock_probe.h"

#include <fcntl.h>
#include <linux/capability.h>
#include <sys/mount.h>  // IWYU pragma: keep (MNT_DETACH)
#include <sys/sysmacros.h>

#include <cstdint>
#include <string>
#include <string_view>

#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;

// A mount of a ramfs at a directory of its own, whose superblock, as a FUSE
// mount's, has an anonymous device number and no quota operations. The
// question of a real dcfs mount is asked in test/qemu/guest/
// stop_proof_test.cc and kernel_facts_fusectl_test.cc.
absl::StatusOr<uint32_t> MountRamfs(const std::string &dir) {
  RETURN_IF_ERROR(syscalls::mkdir(dir, 0700));
  RETURN_IF_ERROR(BackingMount("none", dir, "ramfs", 0, nullptr));
  ASSIGN_OR_RETURN(struct stat st, syscalls::stat(dir));
  return minor(st.st_dev);
}

std::string Dir(std::string_view name) {
  return absl::StrCat(testing::TempDir(), "/", name);
}

// Alive while anything of the mount is left, an open file on the detached
// mount included; gone with the last.
TEST(SuperblockProbeTest, GoneWithTheLastHolderOfTheMount) {
  std::string dir = Dir("last");
  ASSERT_OK_AND_ASSIGN(uint32_t number, MountRamfs(dir));
  ASSERT_THAT(WriteStringToFile(absl::StrCat(dir, "/f"), "x"), IsOk());
  SuperblockProbe probe = SuperblockProbe::Of(number);
  EXPECT_FALSE(probe.Gone());
  {
    ASSERT_OK_AND_ASSIGN(FileDescriptor holder,
                         syscalls::open(absl::StrCat(dir, "/f"), O_RDONLY));
    ASSERT_THAT(BackingUmount2(dir, MNT_DETACH), IsOk());
    EXPECT_FALSE(probe.Gone()) << "an open file holds the detached mount";
  }
  EXPECT_TRUE(probe.Gone());
}

// A probe whose first question did not find the mount alive proves nothing
// later: here the number is no mount's (the largest minor; the kernel gives
// out the lowest free one), so the answer is ENODEV both times, as a kernel
// without a block layer gives, or Linux 6.12 and 6.18 with a stale dying
// superblock of the same number.
TEST(SuperblockProbeTest, ANumberNotSeenAliveIsNeverProvenGone) {
  constexpr uint32_t kNoMounts = (1U << 20) - 1;
  EXPECT_FALSE(SuperblockProbe::Of(kNoMounts).Gone());
}

// Nor does one whose special file could not be made (here the thread lacks
// the capability for its tmpfs, or for the file), and the start that made it
// goes on.
TEST(SuperblockProbeTest, AProbeThatCannotBeMadeProvesNothing) {
  ASSERT_OK_AND_ASSIGN(syscalls::CapabilitySets whole, syscalls::capget());
  for (int missing : {CAP_SYS_ADMIN, CAP_MKNOD}) {
    SCOPED_TRACE(missing);
    std::string dir = Dir(absl::StrCat("without", missing));
    ASSERT_OK_AND_ASSIGN(uint32_t number, MountRamfs(dir));
    syscalls::CapabilitySets lowered = whole;
    lowered.effective.Remove(missing);
    ASSERT_THAT(syscalls::capset(lowered), IsOk());
    SuperblockProbe probe = SuperblockProbe::Of(number);
    ASSERT_THAT(syscalls::capset(whole), IsOk());
    ASSERT_THAT(BackingUmount2(dir, 0), IsOk());
    EXPECT_FALSE(probe.Gone());
  }
}

}  // namespace
}  // namespace dcfs
