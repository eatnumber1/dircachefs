// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The dcfs mounts of dcfs_mount.h, in a guest.

#include "test/qemu/guest/guest.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/dcfs_mount.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::AllOf;
using ::testing::ElementsAre;
using ::testing::HasSubstr;
using ::testing::IsEmpty;

// A source directory on the guest's disk, a cache database and a mount point
// (/mnt is guest/init's).
absl::StatusOr<MountSpec> NewSpec(std::string_view name) {
  MountSpec spec = {.source = absl::StrCat(TestTmp(), "/", name, "-src"),
                    .mountpoint = absl::StrCat("/mnt/", name),
                    .cache_db = absl::StrCat("/tmp/", name, "-cache/db")};
  RETURN_IF_ERROR(Mkdir(spec.source));
  RETURN_IF_ERROR(Mkdir(spec.mountpoint));
  RETURN_IF_ERROR(Mkdir(absl::StrCat("/tmp/", name, "-cache")));
  return spec;
}

TEST(DcfsMountTest, ServesTheBackingAndUnmountsCleanly) {
  ASSERT_OK_AND_ASSIGN(MountSpec spec, NewSpec("serve"));
  ASSERT_THAT(WriteFile(absl::StrCat(spec.source, "/f"), "data"), IsOk());
  absl::StatusOr<std::unique_ptr<DaemonMount>> mount = StartDcfsMount(spec);
  ASSERT_THAT(mount, IsOk());
  EXPECT_THAT(ListDirectory(spec.mountpoint), IsOkAndHolds(ElementsAre("f")));
  ASSERT_THAT(WriteFile(absl::StrCat(spec.mountpoint, "/g"), "through"),
              IsOk());
  EXPECT_THAT(CompareTrees(spec.mountpoint, spec.source), IsOk());
  EXPECT_THAT((*mount)->Unmount(), IsOk());
  EXPECT_THAT(ListDirectory(spec.mountpoint), IsOkAndHolds(IsEmpty()));
}

// The checked daemon's cost counters: each daemon of the guest writes them to a
// file of its own in the directory guest/init exports as $DCFS_COUNTERS_DIR
// (/tmp/cost-counters), which cost_report sums into the COST-DAEMON line that
// every guest prints; a restart is a daemon with a file of its own.
TEST(DcfsMountTest, EachDaemonWritesItsCostCountersToAFileOfItsOwn) {
  constexpr std::string_view kDirectory = "/tmp/cost-counters";
  ASSERT_OK_AND_ASSIGN(MountSpec spec, NewSpec("counters"));
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> before,
                       ListDirectory(kDirectory));
  for (int daemon = 0; daemon < 2; ++daemon) {
    absl::StatusOr<std::unique_ptr<DaemonMount>> mount = StartDcfsMount(spec);
    ASSERT_THAT(mount, IsOk());
    ASSERT_THAT(WriteFile(absl::StrCat(spec.mountpoint, "/f"), "x"), IsOk());
    EXPECT_THAT((*mount)->Unmount(), IsOk());
  }
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> after,
                       ListDirectory(kDirectory));
  ASSERT_EQ(after.size(), before.size() + 2);
  for (const std::string &name : after) {
    if (absl::c_linear_search(before, name)) continue;
    // Every opcode has its line from the start: it is its value, above 0, that
    // says the daemon counted (a daemon that counts nothing fails here).
    ASSERT_OK_AND_ASSIGN(std::string text,
                         ReadFileToString(absl::StrCat(kDirectory, "/", name)));
    constexpr std::string_view kLine = "request.LOOKUP ";
    size_t at = text.find(kLine);
    ASSERT_NE(at, std::string::npos) << name;
    std::string_view value = std::string_view(text).substr(at + kLine.size());
    value = value.substr(0, value.find('\n'));
    uint64_t looked_up = 0;
    ASSERT_TRUE(absl::SimpleAtoi(value, &looked_up)) << name << ": " << value;
    EXPECT_GT(looked_up, 0u) << name;
  }
}

// The helper looks at the mount point before anything is made
// (MountHelperMain).
TEST(DcfsMountTest, AMountPointThatDoesNotExistIsNamed) {
  ASSERT_OK_AND_ASSIGN(MountSpec spec, NewSpec("nowhere"));
  absl::StrAppend(&spec.mountpoint, "-missing");
  EXPECT_THAT(
      StartDcfsMount(spec),
      StatusIs(absl::StatusCode::kInternal,
               AllOf(HasSubstr(absl::StrCat("MOUNTPOINT ", spec.mountpoint)),
                     HasSubstr("No such file or directory"))));
}

}  // namespace
}  // namespace dcfs
