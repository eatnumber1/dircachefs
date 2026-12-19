// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// //dcfs:fuse_wire encodes every golden case as dcfs/fuse_wire_golden.txt
// records libfuse 3.18.2's encoding (but the INIT reply's protocol minor:
// dcfs/testonly/fuse_wire_cases.h, kLibfuseMinor). The file outlives
// libfuse in the build; while libfuse is linked,
// //dcfs/testonly:fuse_wire_differential_test compares the two encoders
// directly.
#include "dcfs/fuse_wire_golden.h"

#include <cstddef>

#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/escaping.h"
#include "dcfs/testonly/fuse_wire_cases.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

TEST(FuseWireGoldenTest, FuseWireEncodesAsTheGoldensRecord) {
  absl::StatusOr<GoldenSet> goldens = ParseGoldens(kFuseWireGoldens);
  ASSERT_THAT(goldens, absl_testing::IsOk());
  GoldenSet fuse_wire = FuseWireEncodings();
  ASSERT_EQ(fuse_wire.size(), goldens->size())
      << "the cases and the goldens differ: run "
         "//dcfs/testonly:fuse_wire_golden_gen";
  for (size_t i = 0; i < fuse_wire.size(); ++i) {
    SCOPED_TRACE(fuse_wire[i].first);
    EXPECT_EQ(fuse_wire[i].first, (*goldens)[i].first);
    EXPECT_EQ(absl::BytesToHexString(fuse_wire[i].second),
              absl::BytesToHexString((*goldens)[i].second));
  }
}

}  // namespace
}  // namespace dcfs
