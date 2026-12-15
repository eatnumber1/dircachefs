// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What a guest target is given as --expected-skips (test/qemu/qemu_test.bzl),
// read from the rules themselves: a matrix target carries the names of its
// own file system and the common ones, sorted, and not another's; and under
// ASan the flag holds the ASan list as well (a select()). The `args` of a
// rule is a select, which the environment holds whole.
#include <cstddef>
#include <string>
#include <string_view>

#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "gtest/gtest.h"
#include "test/qemu/environment.h"
#include "test/qemu/environment_of_this_process.h"

namespace dcfs::testonly {
namespace {

std::string Args(std::string_view variable) {
  absl::StatusOr<Environment> environment = EnvironmentOfThisProcess();
  EXPECT_TRUE(environment.ok()) << environment.status();
  return environment.ok() ? environment->Get(variable).value_or("") : "";
}

TEST(ExpectedSkipsArgsTest, AMatrixTargetCarriesItsOwnFileSystemsNamesSorted) {
  std::string ext4 = Args("ARGS_EXT4");
  EXPECT_TRUE(absl::StrContains(
      ext4,
      "--expected-skips=?dead-setattr,?error-io-setattr,?error-reads-data-open,"
      "?error-reads-setattr,?error-reads-setxattr,?window-data-fsync-fails,"
      "?window-data-open,?window-setattr,?window-setxattr"))
      << ext4;
  EXPECT_FALSE(absl::StrContains(ext4, "window-recovered-by-itself")) << ext4;
}

TEST(ExpectedSkipsArgsTest, AnotherFileSystemHasItsOwnNotThatOne) {
  std::string xfs = Args("ARGS_XFS");
  EXPECT_TRUE(
      absl::StrContains(xfs, "--expected-skips=window-recovered-by-itself\""))
      << xfs;
  EXPECT_FALSE(absl::StrContains(xfs, "dead-setattr")) << xfs;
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
  std::string memory = Args("ARGS_MEMORY");
  EXPECT_EQ(LabelOf(memory, "\"--expected-skips=bytes-per-inode,second-tree\""),
            "Label(\"//test/qemu:asan_build\")")
      << memory;
  EXPECT_EQ(LabelOf(memory, "\"--expected-skips=\""),
            "Label(\"//conditions:default\")")
      << memory;
}

}  // namespace
}  // namespace dcfs::testonly
