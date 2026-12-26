// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The disk image of a seeded `time-travel=ext` guest (row F1540): uml_runner
// pins an ext4's UUID to the seed and the disk's letter (uml_images.h,
// UmlSeededUuid), so the file system the guest mounted on vda has that UUID,
// whichever run made the image. FS_IOC_GETFSUUID is asked of the mount
// root and compared with the UUID of the seed on the kernel's command line.
#include <fcntl.h>
#include <linux/fs.h>

#include <algorithm>
#include <array>
#include <string>
#include <string_view>

#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/escaping.h"
#include "absl/strings/match.h"
#include "absl/strings/str_replace.h"
#include "absl/strings/str_split.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/ioctl_requests.h"  // IWYU pragma: keep
#include "bedrock/proc_file.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gtest/gtest.h"
#include "test/qemu/seeded_uuid.h"

namespace dcfs {
namespace {

constexpr std::string_view kSeedWord = "dcfs_seed=";
constexpr std::string_view kRoot = "/tmp/test_tmpdir";
// The first disk (vda) is the one the test mounts.
constexpr char kFirstDiskLetter = 'a';

// The value of the kernel command line's dcfs_seed= word.
absl::StatusOr<std::string> SeedOfTheCommandLine() {
  ASSIGN_OR_RETURN(std::string command_line, ReadProcFile("/proc/cmdline"));
  for (std::string_view word : absl::StrSplit(
           command_line, absl::ByAnyChar(" \n"), absl::SkipEmpty())) {
    if (absl::StartsWith(word, kSeedWord)) {
      return std::string(word.substr(kSeedWord.size()));
    }
  }
  return absl::NotFoundError("no dcfs_seed= word on the command line");
}

// The digits of the UUID of the file system `fd` is on: lower case hex, no
// dashes, two for each byte the kernel gives.
absl::StatusOr<std::string> UuidDigits(const FileDescriptor &fd) {
  struct fsuuid2 uuid = {};
  RETURN_IF_ERROR(BackingIoctl<FS_IOC_GETFSUUID>(fd, &uuid).status());
  std::array<char, sizeof(uuid.uuid)> bytes{};
  std::ranges::copy(uuid.uuid, bytes.begin());
  return absl::BytesToHexString(
      std::string_view(bytes.data(), bytes.size()).substr(0, uuid.len));
}

TEST(TimeTravelImageTest, ASeededExt4HasTheUuidOfItsSeed) {
  ASSERT_OK_AND_ASSIGN(std::string seed, SeedOfTheCommandLine());
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor root,
      BackingOpenat(DirFd::kCwd, kRoot, O_RDONLY | O_DIRECTORY));
  ASSERT_OK_AND_ASSIGN(std::string digits, UuidDigits(root));
  EXPECT_EQ(digits,
            absl::StrReplaceAll(UmlSeededUuid(seed, kFirstDiskLetter, "uuid"),
                                {{"-", ""}}));
}

}  // namespace
}  // namespace dcfs

int main(int argc, char **argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
