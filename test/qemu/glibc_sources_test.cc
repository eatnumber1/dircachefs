// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The initramfs gets glibc from two places: the toolchain's sysroot (for the
// test binaries, copy_deps of make_guest_image) and the Debian trees
// (for the Debian programs). Both land at the same path of the archive, where
// the first copy wins, so the two must be one libc6: the same files, byte for
// byte (the sysroot is trixie's libc6, MODULE.bazel).
#include <string>
#include <string_view>

#include "absl/strings/str_cat.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/case_name.h"
#include "gtest/gtest.h"
#include "tools/script_test.h"

namespace dcfs {
namespace {

using ::dcfs::ScriptPathFromEnv;
using ::dcfs::ScriptReadFile;

// The glibc files every dynamic guest program gets: the C library, the math
// library and the loader.
constexpr std::string_view kGlibcFiles[] = {
    "libc.so.6",
    "libm.so.6",
    "ld-linux-x86-64.so.2",
};

void ExpectTheSysrootsGlibc(std::string_view tree_variable) {
  std::string sysroot = ScriptPathFromEnv("DCFS_SYSROOT");
  std::string tree = ScriptPathFromEnv(tree_variable);
  ASSERT_FALSE(sysroot.empty());
  ASSERT_FALSE(tree.empty()) << tree_variable;
  for (std::string_view file : kGlibcFiles) {
    ASSERT_OK_AND_ASSIGN(
        std::string from_sysroot,
        ScriptReadFile(absl::StrCat(sysroot, "/lib/x86_64-linux-gnu/", file)));
    ASSERT_OK_AND_ASSIGN(
        std::string from_tree,
        ScriptReadFile(absl::StrCat(tree, "/usr/lib/x86_64-linux-gnu/", file)));
    EXPECT_TRUE(from_sysroot == from_tree)
        << file << " of the sysroot and of " << tree_variable
        << " are not the same libc6";
  }
}

class GuestTreeGlibcTest
    : public testing::TestWithParam<bedrock::NamedInput<std::string_view>> {};

// NOLINTNEXTLINE(misc-override-with-different-visibility): gtest macro code
TEST_P(GuestTreeGlibcTest, IsTheSysroots) {
  ExpectTheSysrootsGlibc(GetParam().input);
}

// NOLINTNEXTLINE(modernize-type-traits): gtest macro expansion.
INSTANTIATE_TEST_SUITE_P(
    Cases, GuestTreeGlibcTest,
    testing::Values(bedrock::NamedInput<std::string_view>{"OfTheGuestTree",
                                                          "GUEST_TREE"},
                    bedrock::NamedInput<std::string_view>{"OfTheXfstestsTree",
                                                          "XFSTESTS_TREE"}),
    bedrock::CaseName());

}  // namespace
}  // namespace dcfs
