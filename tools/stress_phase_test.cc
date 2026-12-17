// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/stress_phase.h"

#include <fcntl.h>
#include <sys/resource.h>

#include <cstddef>
#include <string>
#include <string_view>

#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/strings/str_cat.h"
#include "dcfs/backing_syscalls.h"
#include "dcfs/fd.h"
#include "dcfs/status.h"
#include "dcfs/syscalls.h"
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
  ASSIGN_OR_RETURN(FileDescriptor fd,
                   backing::BackingOpenat(DirFd::Cwd(), path,
                                          O_WRONLY | O_CREAT | O_TRUNC, 0600));
  ASSIGN_OR_RETURN(size_t written,
                   backing::BackingWrite(fd, bytes.data(), bytes.size()));
  if (written != bytes.size()) {
    return InternalErrorBuilder() << "short fixture write to " << path << ": "
                                  << written << " of " << bytes.size();
  }
  return absl::OkStatus();
}

TEST(StressFilesTest, RejectsShortFixtureWrites) {
  auto saved = syscalls::getrlimit(RLIMIT_FSIZE);
  ASSERT_THAT(saved, absl_testing::IsOk());
  struct rlimit tight = *saved;
  // chosen: below the five-byte fixture, so write(2) reaches RLIMIT_FSIZE
  // partway through the request and reports a successful short write.
  tight.rlim_cur = 2;
  std::string path = absl::StrCat(testing::TempDir(), "/short");
  ASSERT_THAT(syscalls::setrlimit(RLIMIT_FSIZE, tight), absl_testing::IsOk());
  absl::Status got = WriteFile(path, "hello");
  // Restore before the asserts: an abort with the limit still at 2 bytes
  // would fail every later test that writes more.
  absl::Status restored = syscalls::setrlimit(RLIMIT_FSIZE, *saved);
  EXPECT_THAT(got, absl_testing::StatusIs(absl::StatusCode::kInternal));
  auto st = backing::BackingFstatat(DirFd::Cwd(), path);
  ASSERT_THAT(st, absl_testing::IsOk());
  EXPECT_EQ(st->st_size, tight.rlim_cur);
  EXPECT_THAT(restored, absl_testing::IsOk());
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
