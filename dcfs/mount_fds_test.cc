// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/mount_fds.h"

#include <fcntl.h>

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/log/check.h"
#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "dcfs/backing_syscalls.h"
#include "dcfs/device_id.h"
#include "dcfs/fd.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::StatusIs;
using ::testing::HasSubstr;

DeviceId MakeId(uint8_t seed, uint64_t subvol_id = 0) {
  DeviceId id;
  id.uuid.fill(seed);
  id.subvol_id = subvol_id;
  return id;
}

// Any valid, harmless fd works: MountFds never dereferences it.
FileDescriptor OpenPlaceholderFd() {
  absl::StatusOr<FileDescriptor> opened =
      BackingOpenat(DirFd::Cwd(), "/", O_PATH);
  CHECK_OK(opened);
  return *std::move(opened);
}

TEST(MountFdsTest, InsertGetErase) {
  MountFds fds;
  DeviceId id = MakeId(1);
  FileDescriptor fd = OpenPlaceholderFd();
  ASSERT_TRUE(fd.valid());
  std::string path = ProcFdPath(fd);

  ASSERT_THAT(fds.Insert(id, std::move(fd)), IsOk());
  EXPECT_EQ(fds.size(), 1u);

  absl::StatusOr<const FileDescriptor *absl_nonnull> got = fds.Get(id);
  ASSERT_THAT(got, IsOk());
  EXPECT_EQ(ProcFdPath(**got), path);

  fds.Erase(id);
  EXPECT_EQ(fds.size(), 0u);
  EXPECT_THAT(fds.Get(id), StatusIs(absl::StatusCode::kNotFound));
}

TEST(MountFdsTest, InsertDuplicateFails) {
  MountFds fds;
  DeviceId id = MakeId(2);

  ASSERT_THAT(fds.Insert(id, OpenPlaceholderFd()), IsOk());
  EXPECT_THAT(fds.Insert(id, OpenPlaceholderFd()),
              StatusIs(absl::StatusCode::kAlreadyExists));
  EXPECT_EQ(fds.size(), 1u);
}

TEST(MountFdsTest, GetNotFoundIncludesDeviceId) {
  MountFds fds;
  DeviceId id = MakeId(3, 42);
  EXPECT_THAT(fds.Get(id),
              StatusIs(absl::StatusCode::kNotFound, HasSubstr(id.ToString())));
}

TEST(MountFdsTest, EraseNotPresentIsNoop) {
  MountFds fds;
  DeviceId id = MakeId(4);
  fds.Erase(id);
  EXPECT_EQ(fds.size(), 0u);
}

// Fds() is the order the syncfs calls of a sync point go in, so it is the
// order of the DeviceIds (their uuid bytes, then the subvolume id), not that
// of a hash table, which an absl hash seeds with an address. Thirty ids
// inserted from the highest down: a hash order equal to the id order by
// chance is one in 30!.
TEST(MountFdsTest, FdsAreInDeviceIdOrder) {
  constexpr int kMounts = 30;
  MountFds fds;
  std::vector<std::string> path_of_id(kMounts);
  std::vector<FileDescriptor> opened;
  for (int i = 0; i < kMounts; ++i) {
    opened.push_back(OpenPlaceholderFd());
    path_of_id[i] = ProcFdPath(opened.back());
  }
  for (int i = kMounts - 1; i >= 0; --i) {
    ASSERT_THAT(
        fds.Insert(MakeId(static_cast<uint8_t>(i), static_cast<uint64_t>(i)),
                   std::move(opened[i])),
        IsOk());
  }
  std::vector<std::string> in_order;
  for (const FileDescriptor *fd : fds.Fds()) {
    in_order.push_back(ProcFdPath(*fd));
  }
  EXPECT_EQ(in_order, path_of_id);
}

}  // namespace
}  // namespace dcfs
