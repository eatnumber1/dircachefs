// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The Debian root file system IMAGE belongs to root and keeps its setuid
// program, whoever ran the build action that made it, and was made with the
// checked-in mke2fs.conf (README.md, "Ownership"). DEBUGFS reads the inodes
// without a mount. rootfs_invariant_test compares every path with the tar.
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "bedrock/status.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/script_test.h"

namespace dcfs {
namespace {

using ::testing::ContainsRegex;
using ::testing::IsSupersetOf;

// What debugfs prints for `request`.
absl::StatusOr<std::string> Debugfs(std::string_view request) {
  ASSIGN_OR_RETURN(
      ScriptOutcome outcome,
      RunScript(ScriptPathFromEnv("DEBUGFS"),
                {"-R", std::string(request), ScriptPathFromEnv("IMAGE")}));
  if (outcome.exit_code != 0) {
    return InternalErrorBuilder()
           << "debugfs " << request << " exits with " << outcome.exit_code
           << ": " << outcome.output;
  }
  return outcome.output;
}

// The root directory, a plain file of a package, a program the NFS server
// guest runs as root, and the setuid one.
TEST(OwnershipTest, FilesBelongToRoot) {
  for (std::string_view path :
       {"/", "/etc/os-release", "/usr/sbin/rpc.nfsd", "/usr/bin/mount"}) {
    ASSERT_OK_AND_ASSIGN(std::string stat,
                         Debugfs(absl::StrCat("stat ", path)));
    EXPECT_THAT(stat, ContainsRegex("User:[[:space:]]*0[[:space:]]+"
                                    "Group:[[:space:]]*0[[:space:]]"))
        << path;
  }
}

TEST(OwnershipTest, MountIsSetuid) {
  ASSERT_OK_AND_ASSIGN(std::string stat, Debugfs("stat /usr/bin/mount"));
  EXPECT_THAT(stat, ContainsRegex("Mode:[[:space:]]*04[0-7][0-7][0-7]"));
}

// Two features that the profile of this machine's own mke2fs.conf lacks.
TEST(OwnershipTest, TheImageHasTheFeaturesOfTheCheckedInProfile) {
  ASSERT_OK_AND_ASSIGN(std::string superblock, Debugfs("show_super_stats -h"));
  std::vector<std::string> features;
  for (std::string_view line : absl::StrSplit(superblock, '\n')) {
    if (absl::ConsumePrefix(&line, "Filesystem features:")) {
      features = absl::StrSplit(line, ' ', absl::SkipEmpty());
    }
  }
  EXPECT_THAT(features, IsSupersetOf({"metadata_csum_seed", "orphan_file"}));
}

}  // namespace
}  // namespace dcfs
