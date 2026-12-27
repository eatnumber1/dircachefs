// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "test/qemu/guest/disk_requests.h"

#include <cstddef>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "bedrock/status.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;

// The texts of one read after the other.
class Readings {
 public:
  explicit Readings(std::vector<std::string> texts)
      : texts_(std::move(texts)) {}

  absl::StatusOr<std::string> operator()() { return texts_.at(next_++); }

 private:
  std::vector<std::string> texts_;
  size_t next_ = 0;
};

constexpr std::string_view kDiskstats =
    "   8       0 ubda 10 0 100 5 20 0 200 7 0 3 3\n"
    "   8      17 ubdb1 99 0 1 2 98 0 3 4 0 5 6\n"
    "   8      16 ubdb 47 0 1 2 210 0 3 4 0 5 6\n";

absl::StatusOr<std::string> Canned() { return std::string(kDiskstats); }

TEST(DiskRequestsTest, TheDiskOfTheWholeNameIsRead) {
  EXPECT_THAT(RequestsOfQuietDisk("ubdb", Canned),
              IsOkAndHolds(DiskRequests{.reads = 47, .writes = 210}));
}

TEST(DiskRequestsTest, ADiskThatIsNotThereIsAnError) {
  EXPECT_THAT(RequestsOfQuietDisk("ubdz", Canned),
              StatusIs(absl::StatusCode::kNotFound));
}

TEST(DiskRequestsTest, ACounterThatIsNoNumberIsAnError) {
  Readings readings({"8 0 a x 0 0 0 0 0 0 0 0 0 0"});
  EXPECT_THAT(RequestsOfQuietDisk("a", readings),
              StatusIs(absl::StatusCode::kInvalidArgument));
}

TEST(DiskRequestsTest, AFileThatCannotBeReadIsAnError) {
  EXPECT_THAT(RequestsOfQuietDisk("a",
                                  []() -> absl::StatusOr<std::string> {
                                    return FailedPreconditionErrorBuilder()
                                           << "gone";
                                  }),
              StatusIs(absl::StatusCode::kFailedPrecondition));
}

TEST(DiskRequestsTest, ARequestInFlightIsWaitedFor) {
  Readings readings({"8 16 ubdb 47 0 1 2 210 0 3 4 1 5 6",
                     "8 16 ubdb 48 0 1 2 211 0 3 4 0 5 6"});
  EXPECT_THAT(RequestsOfQuietDisk("ubdb", readings),
              IsOkAndHolds(DiskRequests{.reads = 48, .writes = 211}));
}

TEST(DiskRequestsTest, TheDiskOfAMountIsNamedByItsDevice) {
  constexpr std::string_view kMounts =
      "none / rootfs rw 0 0\n/dev/vdb /tmp/test btrfs rw 0 0\n";
  EXPECT_THAT(DiskMountedAt(kMounts, "/tmp/test"), IsOkAndHolds("vdb"));
  EXPECT_THAT(DiskMountedAt(kMounts, "/tmp"),
              StatusIs(absl::StatusCode::kNotFound));
}

}  // namespace
}  // namespace dcfs
