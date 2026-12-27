// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The shipped dcfs binary depends dynamically on glibc and on nothing else.
//
// F1627 (russ, 2026-12-19): one dcfs binary ships, glibc linked dynamically,
// everything else static. Every shipped binary (BINARIES, generated from
// SHIPPED_BINARIES) names libc.so.6 and only glibc's libraries, whatever its
// rule says (-static-pie, -l:libc.a, a feature set in a macro); //dcfs:main
// (BINARY) requires GLIBC_ versions up to kGlibcFloor. Read with llvm-readelf.
#include "tools/shipped_glibc.h"

#include <string>
#include <string_view>
#include <vector>

#include "absl/status/statusor.h"
#include "absl/strings/str_split.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/test_environment.h"
#include "weakens/command_runner.h"
#include "weakens/process_runner.h"

namespace dcfs {
namespace {

using ::testing::Contains;
using ::testing::IsEmpty;

std::string Readelf(const std::string &option) {
  ProcessRunner runner("");
  absl::StatusOr<CommandResult> result = runner.Run(std::vector<std::string>{
      RequiredVariable("READELF"), option, RequiredVariable("BINARY")});
  if (!result.ok()) {
    ADD_FAILURE() << "cannot run llvm-readelf: " << result.status().ToString();
    return "";
  }
  EXPECT_EQ(result->exit_code, 0) << result->output;
  return result->output;
}

TEST(ShippedGlibc, TheBinaryNeedsOnlyGlibcLibraries) {
  std::vector<std::string> sonames =
      NeededLibraries(Readelf("--dynamic-table"));
  EXPECT_FALSE(sonames.empty()) << "the binary names no library: not dynamic";
  EXPECT_THAT(ForeignLibraries(sonames), IsEmpty())
      << "a dynamic dependency that is not glibc's; fix: link it statically";
}

TEST(ShippedGlibc, EveryShippedBinaryLinksGlibcDynamicallyAndNothingElse) {
  ProcessRunner runner("");
  int checked = 0;
  for (std::string_view binary :
       absl::StrSplit(RequiredVariable("BINARIES"), ' ', absl::SkipEmpty())) {
    absl::StatusOr<CommandResult> result = runner.Run(std::vector<std::string>{
        RequiredVariable("READELF"), "--dynamic-table", std::string(binary)});
    ASSERT_TRUE(result.ok()) << binary << ": " << result.status().ToString();
    ASSERT_EQ(result->exit_code, 0) << binary << ": " << result->output;
    std::vector<std::string> sonames = NeededLibraries(result->output);
    EXPECT_THAT(sonames, Contains("libc.so.6"))
        << binary << " does not name libc.so.6: it links a static libc";
    EXPECT_THAT(ForeignLibraries(sonames), IsEmpty())
        << binary << " has a dynamic dependency that is not glibc's";
    ++checked;
  }
  EXPECT_GT(checked, 0);
}

TEST(ShippedGlibc, TheHighestGlibcVersionIsTheFloor) {
  EXPECT_EQ(HighestGlibcVersion(Readelf("--dyn-syms")), kGlibcFloor);
}

}  // namespace
}  // namespace dcfs
