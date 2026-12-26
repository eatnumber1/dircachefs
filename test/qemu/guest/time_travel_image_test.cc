// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The disk image of a seeded `time-travel=ext` guest (row F1540): uml_runner
// pins an ext4's UUID to the seed and the disk's letter (uml_images.h,
// UmlSeededUuid), so the file system the guest mounted on vda has that UUID,
// whichever run made the image. FS_IOC_GETFSUUID (through IdentifySource) is
// asked of the mount root and compared with the UUID of the seed on the
// kernel's command line.
#include <fcntl.h>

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
#include "bedrock/proc_file.h"
#include "dcfs/device_id.h"
#include "dcfs/testonly/assert_ok_and_assign.h"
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

// The UUID's digits: lower case hex, no dashes.
std::string UuidDigits(const SourceIdentity &id) {
  return absl::BytesToHexString(std::string_view(
      reinterpret_cast<const char *>(id.uuid.data()), id.uuid.size()));
}

TEST(TimeTravelImageTest, ASeededExt4HasTheUuidOfItsSeed) {
  ASSERT_OK_AND_ASSIGN(std::string seed, SeedOfTheCommandLine());
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor root,
      BackingOpenat(DirFd::kCwd, kRoot, O_RDONLY | O_DIRECTORY));
  ASSERT_OK_AND_ASSIGN(IdentifiedSource source, IdentifySource(root));
  EXPECT_EQ(UuidDigits(source.identity),
            absl::StrReplaceAll(UmlSeededUuid(seed, kFirstDiskLetter, "uuid"),
                                {{"-", ""}}));
}

}  // namespace
}  // namespace dcfs

int main(int argc, char **argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
