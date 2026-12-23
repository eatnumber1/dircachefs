// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Self-check of //tools:toolchain_hermetic_test: the checks
// must pass a probe of the pinned toolchain and fail each of the host's
// leaks: a host include directory, a host C library file, a library loaded by
// the compiler from the host or from anywhere but glibc's directories and the
// repository's lib/ (/nix/store, /app), a library that looks like the
// repository's and resolves to the host's (a symlink), and a configuration file
// of the host's; and a tool the probe ran without a zero exit or without a
// record. The fixtures are in tools/toolchain_fixtures/ (probe_*.txt),
// FIXTURES.
#include <string>
#include <string_view>
#include <vector>

#include "absl/base/no_destructor.h"
#include "absl/strings/str_cat.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/toolchain_hermetic.h"

namespace dcfs {
namespace {

using ::testing::Each;
using ::testing::IsEmpty;
using ::testing::Not;

// A short list: the probe's real one is in tools/toolchain_probe.bzl.
const std::vector<std::string> &Tools() {
  static const absl::NoDestructor<std::vector<std::string>> kTools(
      {"clang", "ld.lld", "llvm-ar"});
  return *kTools;
}

// The fixture `name`; an empty one is not a fixture, so a test that reads one
// is made to fail by the empty text it gets.
std::string Fixture(const std::string &name) {
  std::string text = ToolchainReadFileOrEmpty(
      absl::StrCat(ToolchainEnvOrEmpty("FIXTURES"), "/", name));
  EXPECT_FALSE(text.empty()) << name;
  return text;
}

// The filter drops the wrapper's shell and coreutils of a recorded LD_DEBUG
// sample and keeps every other process, the image's /usr/bin/ld.lld too.
TEST(ToolchainHermeticSelfCheckTest, TheFilterKeepsEveryProcessButTheWrappers) {
  std::string sample = Fixture("ld_debug_sample.txt");
  std::string expected = Fixture("ld_debug_expected.txt");
  EXPECT_EQ(FilterToolchainProcesses(sample), expected);
}

// A line with no pid in front of it belongs to no process, so none of the
// wrappers' pids names it and it stays.
TEST(ToolchainHermeticSelfCheckTest, ALineWithNoPidIsKept) {
  EXPECT_EQ(FilterToolchainProcesses(
                "noise without a pid\n  5:\tinitialize program: /usr/bin/sh\n"
                "  5:\tthe shell's own line\n  6:\tanother process\n"),
            "noise without a pid\n  6:\tanother process\n");
}

// Each library and program line is followed by what the resolver says of its
// path, and a path that does not resolve by an empty `real:`.
TEST(ToolchainHermeticSelfCheckTest, TheRealPathFollowsEachFileLine) {
  std::string filtered =
      "  5:\tcalling init: /a/../lib/x.so\n  5:\tinitialize program: /a/p\n"
      "  5:\tsomething else\n";
  std::string with_real = AddRealPaths(filtered, [](std::string_view path) {
    return path == "/a/p" ? std::string() : absl::StrCat("/r", path);
  });
  EXPECT_EQ(with_real,
            "  5:\tcalling init: /a/../lib/x.so\nreal: /r/a/../lib/x.so\n"
            "  5:\tinitialize program: /a/p\nreal: \n"
            "  5:\tsomething else\n");
}

TEST(ToolchainHermeticSelfCheckTest, TheGoodProbeIsAccepted) {
  std::string probe = Fixture("probe_good.txt");
  EXPECT_THAT(CheckToolchainProbe(probe, Tools()), IsEmpty());
}

// On a GitHub runner the toolchain runs from the output base's external/,
// and its libraries resolve there too.
TEST(ToolchainHermeticSelfCheckTest, AToolchainLoadedFromTheOutputBaseIsOwn) {
  std::string probe = Fixture("probe_good_output_base.txt");
  EXPECT_THAT(CheckToolchainProbe(probe, Tools()), IsEmpty());
}

// A local run (a GitHub runner's) probes from a sandbox: its exec root is
// OUTPUT_BASE/sandbox/linux-sandbox/N/execroot/_main, and the toolchain's
// libraries resolve into OUTPUT_BASE/external.
TEST(ToolchainHermeticSelfCheckTest, AToolchainLoadedFromASandboxsBaseIsOwn) {
  std::string probe = Fixture("probe_good_sandbox.txt");
  EXPECT_THAT(CheckToolchainProbe(probe, Tools()), IsEmpty());
}

class BadProbeTest : public ::testing::TestWithParam<std::string> {};

// NOLINTNEXTLINE(misc-override-with-different-visibility): gtest macro code
TEST_P(BadProbeTest, IsRejectedWithAReason) {
  std::string probe = Fixture(absl::StrCat("probe_bad_", GetParam(), ".txt"));
  std::vector<std::string> found = CheckToolchainProbe(probe, Tools());
  EXPECT_THAT(found, Not(IsEmpty()));
  EXPECT_THAT(found, Each(Not(IsEmpty())));
}

// NOLINTNEXTLINE(modernize-type-traits): gtest macro expansion.
INSTANTIATE_TEST_SUITE_P(
    EveryLeak, BadProbeTest,
    ::testing::Values("include", "files", "loaded", "loaded_nix", "loaded_app",
                      "loaded_lookalike", "loaded_relative", "linker_host",
                      "config", "tool_missing", "tool_rc", "tool_unrecorded",
                      "output_base_other", "output_base_depth",
                      "loaded_root_lib", "linker_host_only", "loaded_symlink"));

}  // namespace
}  // namespace dcfs
