// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// SibylFS's scripts that were written by hand (test/qemu/guest/sibylfs.h), run
// on the loopback file system over ext4: the specification rejects no script
// that it allows on ext4 itself, but for those in sibylfs.rejected.

#include "test/qemu/guest/sibylfs.h"

#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/daemon_mount.h"

namespace loopback {
namespace {

using ::absl_testing::IsOk;
using ::dcfs::DaemonMount;
using ::testing::IsEmpty;

constexpr std::string_view kData = "/test/data/";

absl::StatusOr<std::vector<std::string>> Listed(std::string_view file) {
  ASSIGN_OR_RETURN(std::string list,
                   dcfs::ReadFileToString(absl::StrCat(kData, file)));
  return dcfs::SibylfsListed(list);
}

TEST(LoopbackSibylfsTest, OnlyTheListedScriptsAreRejected) {
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> by_ext4,
                       Listed("guest/sibylfs.ext4.backing_divergences"));
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> rejected,
                       Listed("sibylfs.rejected"));
  std::string source = absl::StrCat(dcfs::TestTmp(), "/source");
  std::string mount = absl::StrCat(dcfs::TestTmp(), "/mount");
  ASSERT_THAT(dcfs::Mkdir(source), IsOk());
  ASSERT_THAT(dcfs::Mkdir(mount), IsOk());
  ASSERT_OK_AND_ASSIGN(
      std::unique_ptr<DaemonMount> daemon,
      DaemonMount::Start({.program = absl::StrCat(kData, "loopback"),
                          .argv = {"loopback", source, mount},
                          .type = "fuse.loopback",
                          .mountpoint = mount}));

  ASSERT_OK_AND_ASSIGN(
      dcfs::SibylfsResults results,
      dcfs::RunSibylfs(dcfs::SibylfsInGuest(), "adhoc", mount));
  EXPECT_EQ(
      absl::StrJoin(dcfs::SibylfsUnexpected(results, by_ext4, rejected), "\n"),
      "");
  EXPECT_THAT(dcfs::SibylfsNowAllowed(results, rejected), IsEmpty());
  EXPECT_THAT(daemon->Unmount(), IsOk());
}

}  // namespace
}  // namespace loopback
