// SPDX-License-Identifier: MIT
#include "tools/stress_phase.h"

#include <fcntl.h>

#include <string>
#include <string_view>

#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/strings/str_cat.h"
#include "dcfs/backing_syscalls.h"
#include "dcfs/fd.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

int CompareFiles(std::string_view left, std::string_view right) {
  return CompareStressFiles(left.data(), left.size(), right.data(),
                            right.size());
}

absl::Status WriteFile(const std::string &path, std::string_view bytes) {
  // chosen: owner-only fixture files; the verdict does not depend on mode.
  ASSIGN_OR_RETURN(
      FileDescriptor fd,
      backing::Openat(DirFd::Cwd(), path, O_WRONLY | O_CREAT | O_TRUNC, 0600));
  return backing::Write(fd, bytes.data(), bytes.size()).status();
}

TEST(StressFilesTest, RequiresBothSuccessfulReadsAndIdenticalBytes) {
  std::string a = absl::StrCat(testing::TempDir(), "/a");
  std::string b = absl::StrCat(testing::TempDir(), "/b");
  EXPECT_NE(CompareFiles(a, b), 0);
  ASSERT_THAT(WriteFile(a, "hello"), absl_testing::IsOk());
  EXPECT_NE(CompareFiles(a, b), 0);
  EXPECT_NE(CompareFiles(b, a), 0);
  ASSERT_THAT(WriteFile(b, "hello"), absl_testing::IsOk());
  EXPECT_EQ(CompareFiles(a, b), 0);
  ASSERT_THAT(WriteFile(b, "hellp"), absl_testing::IsOk());
  EXPECT_NE(CompareFiles(a, b), 0);
  ASSERT_THAT(WriteFile(b, "hello!"), absl_testing::IsOk());
  EXPECT_NE(CompareFiles(a, b), 0);
  ASSERT_THAT(WriteFile(a, ""), absl_testing::IsOk());
  ASSERT_THAT(WriteFile(b, ""), absl_testing::IsOk());
  EXPECT_EQ(CompareFiles(a, b), 0);
  EXPECT_NE(CompareFiles(testing::TempDir(), testing::TempDir()), 0);
}

}  // namespace
}  // namespace dcfs
