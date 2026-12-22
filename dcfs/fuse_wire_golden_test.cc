// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// //dcfs:fuse_wire encodes every golden case as dcfs/fuse_wire_golden.txt
// records libfuse 3.18.2's encoding (but the INIT reply's protocol minor:
// dcfs/testonly/fuse_wire_cases.h, kLibfuseMinor). The file outlives
// libfuse in the build; while libfuse is linked,
// //dcfs/testonly:fuse_wire_differential_test compares the two encoders
// directly. Likewise //dcfs:fuse_wire decodes every request of
// dcfs/fuse_wire_request_golden.txt as libfuse 3.18.2 decoded it: one or
// more per opcode dcfs serves.
#include "dcfs/fuse_wire_golden.h"

#include <cstddef>
#include <span>
#include <string_view>
#include <vector>

#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/escaping.h"
#include "absl/strings/str_split.h"
#include "dcfs/fuse_lifecycle_golden.h"
#include "dcfs/fuse_wire.h"
#include "dcfs/fuse_wire_request_golden.h"
#include "dcfs/testonly/fuse_lifecycle.h"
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

// The requests were sent after INIT, in a session whose INIT was the newest
// tested kernel's (fuse_wire_libfuse.h, LibfuseDecodings).
TEST(FuseWireGoldenTest, FuseWireDecodesAsTheRequestGoldensRecord) {
  absl::StatusOr<std::vector<DecodeCase>> cases =
      ParseRequestGoldens(kFuseWireRequestGoldens);
  ASSERT_THAT(cases, absl_testing::IsOk());
  ASSERT_FALSE(cases->empty());
  for (const DecodeCase &c : *cases) {
    SCOPED_TRACE(c.name);
    absl::StatusOr<DecodedRequest> decoded =
        DecodeDeviceMessage(std::span(c.message.data(), c.message.size()),
                            SessionState::kInitialized);
    ASSERT_THAT(decoded, absl_testing::IsOk());
    EXPECT_EQ(Describe(*decoded), c.libfuse);
  }
}

// SessionLoop answers INIT and DESTROY and runs Destroy as the lifecycle
// goldens record libfuse's session doing, for every short sequence of them
// (dcfs/testonly/fuse_lifecycle.h).
TEST(FuseWireGoldenTest, SessionLoopLivesAsTheLifecycleGoldensRecord) {
  std::vector<std::string_view> lines;
  for (std::string_view line :
       absl::StrSplit(kFuseLifecycleGoldens, '\n', absl::SkipEmpty())) {
    if (!line.starts_with('#')) lines.push_back(line);
  }
  std::vector<std::vector<LifecycleMessage>> sequences =
      EverySequence(kLifecycleLongest);
  ASSERT_EQ(lines.size(), sequences.size())
      << "run //dcfs/testonly:fuse_wire_golden_gen -- lifecycle";
  for (size_t i = 0; i < sequences.size(); ++i) {
    absl::StatusOr<LifecycleOutcome> outcome =
        SessionLoopLifecycle(sequences[i]);
    ASSERT_THAT(outcome, absl_testing::IsOk());
    EXPECT_EQ(LifecycleLine(sequences[i], *outcome), lines[i]);
  }
}

}  // namespace
}  // namespace dcfs
