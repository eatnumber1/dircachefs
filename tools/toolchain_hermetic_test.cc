// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Nothing a C/C++ action takes from outside the Bazel workspace
// comes from the host but glibc's runtime (third_party/llvm/README.md). The
// probe is tools/cc_toolchain_probe.txt (PROBE), which the genrule of that
// name makes with the toolchain's $(CC); PROBE_TOOLS are the tools it must
// have run (tools/toolchain_probe.bzl). toolchain_hermetic_self_check_test
// runs the checks over probes that must fail.
#include "tools/toolchain_hermetic.h"

#include <string>
#include <vector>

#include "absl/strings/str_split.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs::toolchain {
namespace {

using ::testing::IsEmpty;

TEST(ToolchainHermeticTest, TheProbeOfTheToolchainIsHermetic) {
  std::vector<std::string> tools =
      absl::StrSplit(EnvOrEmpty("PROBE_TOOLS"), ' ');
  std::string probe = ReadFileOrEmpty(EnvOrEmpty("PROBE"));
  ASSERT_FALSE(probe.empty());
  EXPECT_THAT(CheckProbe(probe, tools), IsEmpty());
}

}  // namespace
}  // namespace dcfs::toolchain
