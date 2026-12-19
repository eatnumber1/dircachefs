// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The golden file is libfuse 3.18.2's encoding, and //dcfs:fuse_wire decodes
// every request as libfuse does (docs/plan/notes/own-fuse-protocol-
// 2026-12-19.md, section 4.1). That fuse_wire encodes as the golden file
// records is fuse_wire_golden_test's. A guest test only because it links
// libfuse (tools/host_tests_kernel_layer.txt); it needs no kernel.
#include <cstddef>
#include <span>
#include <string>
#include <vector>

#include "absl/container/flat_hash_set.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/escaping.h"
#include "dcfs/fuse_wire.h"
#include "dcfs/fuse_wire_golden.h"
#include "dcfs/testonly/fuse_wire_cases.h"
#include "dcfs/testonly/fuse_wire_libfuse.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::testing::UnorderedElementsAreArray;

TEST(FuseWireDifferentialTest, TheGoldenFileIsLibfusesEncoding) {
  absl::StatusOr<GoldenSet> goldens = ParseGoldens(kFuseWireGoldens);
  ASSERT_THAT(goldens, IsOk());
  absl::StatusOr<GoldenSet> libfuse = LibfuseEncodings();
  ASSERT_THAT(libfuse, IsOk());
  ASSERT_EQ(goldens->size(), libfuse->size())
      << "run //dcfs/testonly:fuse_wire_golden_gen";
  for (size_t i = 0; i < goldens->size(); ++i) {
    SCOPED_TRACE((*goldens)[i].first);
    EXPECT_EQ((*goldens)[i].first, (*libfuse)[i].first);
    EXPECT_EQ(absl::BytesToHexString((*goldens)[i].second),
              absl::BytesToHexString((*libfuse)[i].second));
  }
}

// The decode differential records exactly the ops dcfs fills, and forges a
// message for each, so an op MakeFuseOps gains (flock, statx) fails here
// until fuse_wire decodes it as libfuse does.
TEST(FuseWireDifferentialTest, TheDifferentialCoversEveryOpDcfsFills) {
  EXPECT_THAT(RecordedOps(), UnorderedElementsAreArray(MakeFuseOpsMembers()));
  absl::StatusOr<std::vector<DecodeCase>> cases = LibfuseDecodings();
  ASSERT_THAT(cases, IsOk());
  // The session's own INIT exercises init; a record's first word names
  // its op, batch_forget being libfuse's forget_multi.
  absl::flat_hash_set<std::string> exercised = {"init"};
  for (const DecodeCase &c : *cases) {
    std::string op(c.libfuse.substr(0, c.libfuse.find(' ')));
    exercised.insert(op == "batch_forget" ? "forget_multi" : op);
  }
  for (const std::string &op : RecordedOps()) {
    EXPECT_TRUE(exercised.contains(op)) << op << " has no forged message";
  }
}

TEST(FuseWireDifferentialTest, FuseWireDecodesAsLibfuseDoes) {
  absl::StatusOr<std::vector<DecodeCase>> cases = LibfuseDecodings();
  ASSERT_THAT(cases, IsOk());
  for (const DecodeCase &c : *cases) {
    SCOPED_TRACE(c.name);
    absl::StatusOr<DecodedRequest> decoded =
        DecodeDeviceMessage(std::span(c.message.data(), c.message.size()),
                            SessionState::kInitialized);
    ASSERT_THAT(decoded, IsOk());
    EXPECT_EQ(Describe(*decoded), c.libfuse);
  }
}

}  // namespace
}  // namespace dcfs
