// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What a guest target is given as --expected-skips (test/qemu/qemu_test.bzl),
// read from the rules themselves: a matrix target carries the names of its
// own file system and the common ones, sorted, and not another's; and under
// ASan the flag holds the ASan list as well (a select()). The `args` of a
// rule is a select, which the environment holds whole.
#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

#include "absl/strings/match.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/test_environment_value.h"

namespace dcfs {
namespace {

using ::testing::ElementsAre;

TEST(ExpectedSkipsArgsTest, AMatrixTargetCarriesItsOwnFileSystemsNamesSorted) {
  std::string ext4 = TestEnvironmentValue("ARGS_EXT4");
  EXPECT_TRUE(absl::StrContains(ext4,
                                "--expected-skips=?error-reads-setattr,"
                                "?error-reads-setxattr,"
                                "fsynced-then-error-reads-data-fsync-fails,"
                                "?fsynced-then-error-reads-setattr,"
                                "?fsynced-then-error-reads-setxattr"))
      << ext4;
}

TEST(ExpectedSkipsArgsTest, AnotherFileSystemHasItsOwnNotThatOne) {
  std::string xfs = TestEnvironmentValue("ARGS_XFS");
  EXPECT_TRUE(absl::StrContains(xfs, "--expected-skips=\"")) << xfs;
  EXPECT_FALSE(absl::StrContains(xfs, "error-reads-setattr")) << xfs;
}

// The label of the select() branch that holds `needle`: the last `Label("...")`
// before it.
std::string LabelOf(const std::string &args, const std::string &needle) {
  size_t at = args.find(needle);
  size_t label = args.rfind("Label(\"", at);
  if (at == std::string::npos || label == std::string::npos) return "";
  return args.substr(label, args.find(')', label) - label + 1);
}

TEST(ExpectedSkipsArgsTest, UnderAsanTheListHoldsTheAsanNamesToo) {
  std::string memory = TestEnvironmentValue("ARGS_MEMORY");
  EXPECT_EQ(LabelOf(memory,
                    "\"--expected-skips=MemoryTest."
                    "AFileThatTheKernelReferencesCostsLittle,"
                    "MemoryTest.TheMemoryOfForgottenFilesIsUsedAgain\""),
            "Label(\"@@bedrock+//tools/build_settings:asan_build\")")
      << memory;
  EXPECT_EQ(LabelOf(memory, "\"--expected-skips=\""),
            "Label(\"//conditions:default\")")
      << memory;
}

// A UML target always has the flag, as a QEMU one does, so that uml_runner
// holds its guest to a list (empty here) and a skip cannot pass unseen.
TEST(ExpectedSkipsArgsTest, AUmlTargetAlwaysPassesTheFlag) {
  std::string uml = TestEnvironmentValue("ARGS_UML");
  EXPECT_TRUE(absl::StrContains(uml, "\"--expected-skips=\"")) << uml;
}

// The `--expected-skips=` arguments of `args`, in order: the ASan branch of the
// select, the MSan branch, the TSan branch, then the default.
std::vector<std::string> SkipsFlags(const std::string &args) {
  std::vector<std::string> flags;
  constexpr std::string_view flag = "\"--expected-skips=";
  for (size_t at = args.find(flag); at != std::string::npos;
       at = args.find(flag, at + 1)) {
    flags.push_back(args.substr(at, args.find('"', at + 1) + 1 - at));
  }
  return flags;
}

// A UML twin is held to its QEMU target's list, plain, under ASan, under MSan
// and under TSan (which have no names of their own here).
void ExpectTwinHasTheSameSkips(const std::string &qemu,
                               const std::string &uml) {
  EXPECT_THAT(SkipsFlags(qemu),
              ElementsAre("\"--expected-skips=alpha,?beta,gamma\"",
                          "\"--expected-skips=alpha,?beta\"",
                          "\"--expected-skips=alpha,?beta\"",
                          "\"--expected-skips=alpha,?beta\""))
      << qemu;
  EXPECT_EQ(SkipsFlags(uml), SkipsFlags(qemu)) << uml;
  EXPECT_EQ(LabelOf(uml, "gamma"),
            "Label(\"@@bedrock+//tools/build_settings:asan_build\")")
      << uml;
}

TEST(ExpectedSkipsArgsTest, ACcTestsUmlTwinHasItsQemuTargetsSkips) {
  ExpectTwinHasTheSameSkips(TestEnvironmentValue("ARGS_FIXTURE_CC"),
                            TestEnvironmentValue("ARGS_FIXTURE_CC_UML"));
}

TEST(ExpectedSkipsArgsTest, AShellTestsUmlTwinHasItsQemuTargetsSkips) {
  ExpectTwinHasTheSameSkips(TestEnvironmentValue("ARGS_FIXTURE_SH"),
                            TestEnvironmentValue("ARGS_FIXTURE_SH_UML"));
}

// The fixtures above are test targets that must never run: their skips are
// made up. Each, and each twin, is compatible with no platform, so Bazel
// skips it and no list has to keep it out of a suite.
TEST(ExpectedSkipsArgsTest, EachFixtureIsCompatibleWithNoPlatform) {
  EXPECT_TRUE(absl::StrContains(TestEnvironmentValue("NEVER_COMPAT"),
                                "platforms//:incompatible"));
  std::string initramfs = TestEnvironmentValue("CC_INITRAMFS_SRCS");
  EXPECT_TRUE(absl::StrContains(initramfs, ":expected_skips_fixture_never"))
      << initramfs;
  for (std::string_view name : {"SH_COMPAT", "SH_UML_COMPAT"}) {
    std::string compat = TestEnvironmentValue(name);
    EXPECT_TRUE(absl::StrContains(compat, "platforms//:incompatible"))
        << name << ": " << compat;
  }
}

}  // namespace
}  // namespace dcfs
