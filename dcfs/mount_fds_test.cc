// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/mount_fds.h"

#include <fcntl.h>

#include <string>
#include <utility>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::absl_testing::StatusIs;
using ::testing::ElementsAre;
using ::testing::IsEmpty;
using ::testing::SizeIs;

// Any valid, harmless fd works: MountFds never dereferences it.
absl::StatusOr<FileDescriptor> OpenPlaceholderFd() {
  return BackingOpenat(DirFd::kCwd, "/", O_PATH);
}

// Before the start sets it there is none to open a handle through, and none
// to sync; a later one takes its place, so there is never a second.
TEST(MountFdsTest, HoldsTheOneSetLast) {
  MountFds fds;
  EXPECT_THAT(fds.Get(), StatusIs(absl::StatusCode::kNotFound));
  EXPECT_THAT(fds.GetNoAtime(), StatusIs(absl::StatusCode::kNotFound));
  EXPECT_THAT(fds.Fds(), IsEmpty());

  for (int i = 0; i < 2; ++i) {
    ASSERT_OK_AND_ASSIGN(FileDescriptor fd, OpenPlaceholderFd());
    std::string path = ProcFdPath(fd);
    fds.Set(std::move(fd));
    ASSERT_OK_AND_ASSIGN(const FileDescriptor *got, fds.Get());
    EXPECT_EQ(ProcFdPath(*got), path);
    EXPECT_THAT(fds.Fds(), ElementsAre(got));
  }

  // The other clone is no second filesystem to sync.
  ASSERT_OK_AND_ASSIGN(FileDescriptor no_atime, OpenPlaceholderFd());
  std::string path = ProcFdPath(no_atime);
  fds.SetNoAtime(std::move(no_atime), /*source_is_idmapped=*/false);
  ASSERT_OK_AND_ASSIGN(const FileDescriptor *got, fds.GetNoAtime());
  EXPECT_EQ(ProcFdPath(*got), path);
  EXPECT_FALSE(fds.source_is_idmapped());
  EXPECT_THAT(fds.Fds(), SizeIs(1));
}

}  // namespace
}  // namespace dcfs
