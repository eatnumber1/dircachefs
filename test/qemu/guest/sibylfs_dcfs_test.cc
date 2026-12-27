// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// SibylFS (guest/sibylfs.h) on dcfs, against what it says of the file system
// under dcfs, the guest's disk. The specification is from 2015 and rejects some
// of what each file system does today: guest/sibylfs.<type>.backing_divergences
// lists those scripts, and no difference in them is dcfs's fault. A script it
// allows there and rejects through dcfs fails the test, unless
// guest/sibylfs.<type>.expected_divergences lists it with the reason.
//
// Arguments: the scripts (SibylfsScripts), and `native` for the run without
// dcfs that keeps the first list true: it passes if exactly the listed scripts
// are rejected.
#include <cstddef>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/base/no_destructor.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "bedrock/span_of.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/dcfs_mount.h"
#include "test/qemu/guest/guest.h"
#include "test/qemu/guest/sibylfs.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::Not;

std::vector<std::string> &Arguments() {
  static absl::NoDestructor<std::vector<std::string>> arguments;
  return *arguments;
}

// The scripts in the list `kind` of the disk's file system.
absl::StatusOr<std::vector<std::string>> Listed(std::string_view kind) {
  // As guest/init mounted it: "vdb:ext4".
  ASSIGN_OR_RETURN(std::string disk, ReadFileToString("/test/disk0"));
  ASSIGN_OR_RETURN(std::string list, ReadFileToString(absl::StrCat(
                                         "/test/data/guest/sibylfs.",
                                         disk.substr(disk.find(':') + 1), ".",
                                         kind, "_divergences")));
  return SibylfsListed(list);
}

TEST(SibylfsTest, OnlyTheListedScriptsAreRejected) {
  ASSERT_FALSE(Arguments().empty()) << "no scripts are named";
  const std::string &selection = Arguments()[0];
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> below, Listed("backing"));
  if (Arguments().size() > 1) {
    ASSERT_EQ(Arguments()[1], "native");
    ASSERT_OK_AND_ASSIGN(SibylfsResults results,
                         RunSibylfs(SibylfsInGuest(), selection, TestTmp()));
    EXPECT_EQ(absl::StrJoin(SibylfsUnexpected(results, below, {}), "\n"), "");
    EXPECT_THAT(SibylfsNowAllowed(results, below), IsEmpty());
    return;
  }
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> expected, Listed("expected"));
  MountSpec spec = {.source = absl::StrCat(TestTmp(), "/source"),
                    .mountpoint = "/tmp/mount",
                    .cache_db = "/tmp/cache/db"};
  for (std::string_view directory :
       {std::string_view(spec.source), std::string_view(spec.mountpoint),
        std::string_view("/tmp/cache")}) {
    ASSERT_THAT(Mkdir(directory), IsOk());
  }
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<DaemonMount> mount,
                       StartDcfsMount(spec));
  ASSERT_OK_AND_ASSIGN(
      SibylfsResults results,
      RunSibylfs(SibylfsInGuest(), selection, spec.mountpoint));
  EXPECT_EQ(absl::StrJoin(SibylfsUnexpected(results, below, expected), "\n"),
            "");
  EXPECT_THAT(SibylfsNowAllowed(results, expected), IsEmpty());
  // Nothing reached the source but through the mount.
  EXPECT_THAT(mount->Log(), IsOkAndHolds(Not(HasSubstr("out-of-band"))));
  EXPECT_THAT(mount->Unmount(), IsOk());
}

}  // namespace
}  // namespace dcfs

int main(int argc, char *argv[]) {
  testing::InitGoogleTest(&argc, argv);
  std::span<char *> left =
      dcfs::SpanOf(argv, static_cast<size_t>(argc)).subspan(1);
  dcfs::Arguments().assign(left.begin(), left.end());
  return RUN_ALL_TESTS();
}
