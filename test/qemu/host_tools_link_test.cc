// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// HostToolsLink, in directories of this test's own: the launcher's real one,
// under /tmp, holds the links of whatever tests run meanwhile. Until
// 2026-12-24 host_sh_launcher_test emptied that one, and on GitHub's runners,
// where the tests share /tmp, run_qemu_verdict_test lost its tools twice
// (CI run 51648592101).
#include "test/qemu/host_tools_link.h"

#include <sys/types.h>

#include <string>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/strings/str_cat.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/script_test.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::HasSubstr;
using ::testing::StartsWith;

constexpr mode_t kOwnersAlone = 0700;
constexpr mode_t kGroupMayWrite = 0770;

TEST(HostToolsLinkTest, ALinkLeadsToTheDirectoryAndStays) {
  ASSERT_OK_AND_ASSIGN(std::string base, ScriptNewDirectory("made"));
  std::string parent = base + "/links";
  ASSERT_OK_AND_ASSIGN(std::string link, HostToolsLink(parent, "/some/tools"));
  EXPECT_THAT(link, StartsWith(parent + "/"));
  EXPECT_THAT(syscalls::readlink(link), IsOkAndHolds("/some/tools"));
  // Another directory has a link of its own, and the first stays as it is.
  ASSERT_OK_AND_ASSIGN(std::string other, HostToolsLink(parent, "/other"));
  EXPECT_NE(other, link);
  EXPECT_THAT(HostToolsLink(parent, "/some/tools"), IsOkAndHolds(link));
  EXPECT_THAT(syscalls::readlink(link), IsOkAndHolds("/some/tools"));
}

// A symlink where the parent should be, which would lead PATH wherever its
// maker chose, is refused, not followed.
TEST(HostToolsLinkTest, ASymlinkWhereTheParentShouldBeIsRefused) {
  ASSERT_OK_AND_ASSIGN(std::string base, ScriptNewDirectory("symlinked"));
  std::string mine = base + "/mine";
  std::string parent = base + "/links";
  ASSERT_THAT(syscalls::mkdir(mine, kOwnersAlone), IsOk());
  ASSERT_THAT(syscalls::symlink(mine, parent), IsOk());
  EXPECT_THAT(HostToolsLink(parent, "/some/tools"),
              StatusIs(absl::StatusCode::kFailedPrecondition,
                       HasSubstr(absl::StrCat(
                           "fix: remove ", parent,
                           " (another user or a stale run made it)"))));
}

TEST(HostToolsLinkTest, AParentThatOthersMayWriteIsRefused) {
  ASSERT_OK_AND_ASSIGN(std::string base, ScriptNewDirectory("shared"));
  std::string parent = base + "/links";
  ASSERT_THAT(syscalls::mkdir(parent, kOwnersAlone), IsOk());
  ASSERT_THAT(syscalls::chmod(parent, kGroupMayWrite), IsOk());
  EXPECT_THAT(HostToolsLink(parent, "/some/tools"),
              StatusIs(absl::StatusCode::kFailedPrecondition));
}

}  // namespace
}  // namespace dcfs
