// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The form of the checked-in table observed_shapes.txt
// (fusewire/testonly/observed.h). The kernels' own requests are checked in
// guest/kernel_facts_fuse_requests_test.cc.
#include <string>

#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "fusewire/testonly/observed.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/test_environment_value.h"

namespace dcfs {
namespace {

using ::testing::IsEmpty;

// The checked-in table: the form of it, and, for information, where the
// kernels differ. It does not judge what a kernel sent: the guest test does.
TEST(ObservedShapesFileTest, HasTheThreePinnedKernelsInSortedForm) {
  ASSERT_OK_AND_ASSIGN(
      std::string text,
      ReadFileToString(absl::StrCat(TestEnvironmentValue("TEST_SRCDIR"),
                                    "/_main/test/qemu/observed_shapes.txt")));
  ASSERT_OK_AND_ASSIGN(ShapeTable table, ParseShapeTable(text));
  EXPECT_THAT(MissingReleases(table), IsEmpty());
  EXPECT_THAT(UnpinnedReleases(table), IsEmpty());
  for (const auto &[release, keys] : table) {
    EXPECT_FALSE(keys.empty()) << release;
  }
  absl::PrintF("keys the kernels do not all send:\n%s\n",
               KernelDifferences(table));
}

}  // namespace
}  // namespace dcfs
