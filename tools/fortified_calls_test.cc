// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Each `_chk` function of glibc that the released dcfs (--binary) calls is
// either counted by the checking daemon of a release (--wrapped,
// dcfs/testonly/io_counts_wraps.bzl) or listed here with the reason it need not
// be. _FORTIFY_SOURCE puts such a call in the place of a plain one, which the
// counters then miss: they said 0 reads of a daemon that read.
#include <string>
#include <string_view>
#include <vector>

#include "absl/container/btree_set.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/str_split.h"
#include "bedrock/testonly/test_argument.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "weakens/command_runner.h"
#include "weakens/process_runner.h"

namespace dcfs {
namespace {

using ::testing::ContainerEq;

constexpr std::string_view kNotCounted[] = {
    // They touch memory alone.
    "__memcpy_chk",
    "__memset_chk",
    "__vsnprintf_chk",
    // It waits.
    "__poll_chk",
    // The counters leave out a plain read too: it serves the FUSE device,
    // procfs, and the inotify and signal descriptors
    // (dcfs/io_counts_wraps_test.cc).
    "__read_chk",
    // It reads a name.
    "__readlink_chk",
};

absl::btree_set<std::string> FortifiedCalls() {
  ProcessRunner runner("");
  absl::StatusOr<CommandResult> result = runner.Run(
      std::vector<std::string>{TestArgument("nm"), "-P", "--dynamic",
                               "--undefined-only", TestArgument("binary")});
  if (!result.ok() || result->exit_code != 0) {
    ADD_FAILURE() << "llvm-nm failed: "
                  << (result.ok() ? result->output
                                  : result.status().ToString());
    return {};
  }
  absl::btree_set<std::string> calls;
  for (std::string_view line : absl::StrSplit(result->output, '\n')) {
    // "__pread64_chk@GLIBC_2.4 U".
    std::string_view name =
        *absl::StrSplit(line, absl::ByAnyChar("@ ")).begin();
    if (absl::EndsWith(name, "_chk")) calls.emplace(name);
  }
  return calls;
}

// No proof: none was tried, because what the compiler and glibc's headers made
// of the program shows only in the program.
// Planted by hand and caught: no wrap at all (RELEASED_WRAPS = []), which fails
// with __pread64_chk as the call that nobody judged.
TEST(FortifiedCallsTest, EachIsCountedOrNeedNotBe) {
  absl::btree_set<std::string> judged =
      absl::StrSplit(TestArgument("wrapped"), ',', absl::SkipEmpty());
  for (std::string_view name : kNotCounted) judged.emplace(name);
  EXPECT_THAT(FortifiedCalls(), ContainerEq(judged))
      << "fix: wrap a new one that reads, writes, syncs or resizes a backing "
         "file (RELEASED_WRAPS), and list another here with its reason";
}

}  // namespace
}  // namespace dcfs
