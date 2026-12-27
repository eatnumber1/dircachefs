// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The guest of a sanitizer build says so on its kernel command line
// (dcfs_sanitizer=asan, =ubsan, =msan or =tsan), which guest/init exports as
// DCFS_SANITIZER for the guest's scripts (guest/strace_lib.sh's syscall
// expectations read it). A guest that lacks the word is judged as a plain
// build. Only built under a sanitizer's configuration (see BUILD.bazel).
#include <string>
#include <string_view>
#include <vector>

#include "absl/strings/ascii.h"
#include "absl/strings/str_split.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace {

using ::testing::Contains;

#if __has_feature(address_sanitizer)
constexpr std::string_view kBuiltWith = "dcfs_sanitizer=asan";
#elif __has_feature(undefined_behavior_sanitizer)
constexpr std::string_view kBuiltWith = "dcfs_sanitizer=ubsan";
#elif __has_feature(memory_sanitizer)
constexpr std::string_view kBuiltWith = "dcfs_sanitizer=msan";
#elif __has_feature(thread_sanitizer)
constexpr std::string_view kBuiltWith = "dcfs_sanitizer=tsan";
#else
#error "built without a sanitizer (see target_compatible_with)"
#endif

TEST(SanitizerCmdlineTest, TheGuestNamesTheSanitizerTheBinaryWasBuiltWith) {
  ASSERT_OK_AND_ASSIGN(std::string cmdline,
                       dcfs::ReadFileToString("/proc/cmdline"));
  std::vector<std::string_view> words =
      absl::StrSplit(absl::StripAsciiWhitespace(cmdline), ' ');
  EXPECT_THAT(words, Contains(kBuiltWith)) << cmdline;
}

}  // namespace
