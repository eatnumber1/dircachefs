// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The guest's kernel is quiet: guest/init took its spontaneous activity away
// before any test, and a test has one vCPU, so what a test does and covers
// depends on nothing but the test. This reads the settings back and shows what
// they buy. Under DCFS_NOISY=1 it fails, by design: the noisy run leaves it out
// (tag quiet-only), and noisy_kernel_test.cc is its inverse.
#include <cstdint>
#include <ctime>
#include <string>
#include <string_view>

#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "re2/re2.h"
#include "test/qemu/guest/guest.h"
#include "test/qemu/guest/kernel_mode.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::testing::Ge;
using ::testing::Le;
using ::testing::Lt;

// The number that `pattern` captures in the file `path`.
absl::StatusOr<int64_t> NumberIn(const std::string &path,
                                 const std::string &pattern) {
  ASSIGN_OR_RETURN(std::string text, ReadFileToString(path));
  int64_t number = 0;
  if (!RE2::PartialMatch(text, pattern, &number)) {
    return NotFoundErrorBuilder() << "no " << pattern << " in " << path;
  }
  return number;
}

// The pages that are dirty and not being written; a tmpfs has none of them.
absl::StatusOr<int64_t> DirtyPages() {
  return NumberIn("/proc/vmstat", R"((?m)^nr_dirty (\d+)$)");
}

// The dentries that nothing uses, which are cached.
absl::StatusOr<int64_t> UnusedDentries() {
  return NumberIn("/proc/sys/fs/dentry-state", R"(^\d+\s+(\d+))");
}

TEST(QuietKernelTest, TheKernelIsQuiet) {
  EXPECT_THAT(KernelModeProblems(KernelMode::kQuiet), testing::IsEmpty());
}

TEST(QuietKernelTest, ADirtyPageIsWrittenByASyncAndNotBefore) {
  constexpr size_t kPages = 256;
  constexpr size_t kPageSize = 4096;
  // chosen: what else in the guest may dirty or clean in the meantime.
  constexpr int64_t kSlack = 20;
  // Two wakeups of a flusher with the kernel's defaults, every 5 s. That
  // nothing happens has no event to wait for.
  constexpr struct timespec kIdle = {.tv_sec = 10, .tv_nsec = 0};

  syscalls::sync();
  ASSERT_OK_AND_ASSIGN(int64_t before, DirtyPages());
  ASSERT_THAT(WriteStringToFile(absl::StrCat(TestTmp(), "/dirty"),
                                std::string(kPages * kPageSize, '\0')),
              IsOk());
  ASSERT_OK_AND_ASSIGN(int64_t dirtied, DirtyPages());
  ASSERT_THAT(dirtied, Ge(before + 200))
      << "the counter does not show the dirty pages";
  ASSERT_THAT(syscalls::nanosleep(kIdle), IsOk());
  ASSERT_OK_AND_ASSIGN(int64_t after, DirtyPages());
  EXPECT_THAT(after, Ge(dirtied - kSlack))
      << "the kernel wrote pages back on its own";
  syscalls::sync();
  ASSERT_OK_AND_ASSIGN(int64_t synced, DirtyPages());
  EXPECT_THAT(synced, Le(before + kSlack));
}

// The tests' own trigger for the reclaim that is taken away. Its shrinkers
// scale their counts by vfs_cache_pressure: at 1 it dropped almost nothing.
TEST(QuietKernelTest, DropCachesDropsUnusedDentries) {
  constexpr int kFiles = 300;
  for (int i = 0; i < kFiles; ++i) {
    ASSERT_THAT(WriteFile(absl::StrCat(TestTmp(), "/", i)), IsOk());
  }
  syscalls::sync();
  ASSERT_OK_AND_ASSIGN(int64_t before, UnusedDentries());
  ASSERT_THAT(before, Ge(kFiles));
  ASSERT_THAT(WriteFile("/proc/sys/vm/drop_caches", "3"), IsOk());
  EXPECT_THAT(UnusedDentries(), absl_testing::IsOkAndHolds(Lt(before / 2)));
}

}  // namespace
}  // namespace dcfs
