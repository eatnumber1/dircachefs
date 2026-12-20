// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Bytes the kernel writes through a call MemorySanitizer does not intercept
// are initialised for it only if the syscall layer says so (dcfs/msan.h).
// Under --config=msan the test reads what the kernel wrote in a branch, so
// a missing annotation is a report and a failed test; in every other build
// the tests check the same results.
#include <fcntl.h>
#include <sys/types.h>

#include <cstddef>
#include <string>
#include <vector>

#include "absl/status/status_matchers.h"
#include "dcfs/syscalls.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::testing::Contains;

constexpr size_t kBufferSize = 4096;
constexpr size_t kRecordAlignment = 8;

TEST(KernelWrittenTest, Getdents64FillsTheRecordsItReturns) {
  auto dir = syscalls::open("/proc/self", O_RDONLY | O_DIRECTORY);
  ASSERT_THAT(dir, IsOk());
  alignas(kRecordAlignment) char buffer[kBufferSize];
  auto nb = syscalls::getdents64(*dir, buffer, sizeof(buffer));
  ASSERT_THAT(nb, IsOk());
  ASSERT_GT(*nb, 0);
  std::vector<std::string> names;
  for (ssize_t at = 0; at < *nb;) {
    const auto *record =
        reinterpret_cast<const syscalls::linux_dirent64 *>(buffer + at);
    names.emplace_back(record->d_name);
    ASSERT_GT(record->d_reclen, 0);
    at += record->d_reclen;
  }
  EXPECT_THAT(names, Contains("status"));
}

}  // namespace
}  // namespace dcfs
