// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The golden files are libfuse 3.18.2's encoding of the replies and its
// decoding of the requests (docs/plan/notes/own-fuse-protocol-2026-12-19.md,
// section 4.1). That fuse_wire encodes and decodes as they record is
// fuse_wire_golden_test's. A guest test only because it links libfuse
// (tools/host_tests_kernel_layer.txt); it needs no kernel. And the lifecycle
// goldens are libfuse's session's, for every short sequence of INIT and
// DESTROY.
#include <algorithm>
#include <cstddef>
#include <span>
#include <utility>
#include <variant>
#include <vector>

#include "absl/container/flat_hash_set.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/escaping.h"
#include "absl/strings/strip.h"
#include "dcfs/fuse_lifecycle_golden.h"
#include "dcfs/fuse_wire.h"
#include "dcfs/fuse_wire_golden.h"
#include "dcfs/fuse_wire_request_golden.h"
#include "dcfs/testonly/assert_ok_and_assign.h"
#include "dcfs/testonly/fuse_lifecycle.h"
#include "dcfs/testonly/fuse_wire_cases.h"
#include "dcfs/testonly/fuse_wire_libfuse.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;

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

// The decode differential forges a message of every request dcfs serves (a
// type of fuse_wire's RequestBody), so a type fuse_wire gains (flock,
// statx) fails here until a message of it is decoded as libfuse does. Not
// INIT, which the session's own INIT exercises; not INTERRUPT, which
// libfuse hands no op; not the opcodes answered ENOSYS (UnsupportedRequest).
TEST(FuseWireDifferentialTest, TheDifferentialCoversEveryRequestDcfsServes) {
  absl::StatusOr<std::vector<DecodeCase>> cases = LibfuseDecodings();
  ASSERT_THAT(cases, IsOk());
  absl::flat_hash_set<size_t> decoded;
  for (const DecodeCase &c : *cases) {
    absl::StatusOr<DecodedRequest> request =
        DecodeDeviceMessage(std::span(c.message.data(), c.message.size()),
                            SessionState::kInitialized);
    ASSERT_THAT(request, IsOk()) << c.name;
    decoded.insert(request->body.index());
  }
  for (size_t index = 0; index < std::variant_size_v<RequestBody>; ++index) {
    if (index == RequestIndex<InitRequest>() ||
        index == RequestIndex<InterruptRequest>() ||
        index == RequestIndex<UnsupportedRequest>()) {
      continue;
    }
    EXPECT_TRUE(decoded.contains(index))
        << "request type " << index << " of RequestBody has no forged message";
  }
}

// The request golden file is libfuse's decoding: what fuse_wire_golden_test
// holds fuse_wire's to once libfuse leaves.
TEST(FuseWireDifferentialTest, TheRequestGoldenFileIsLibfusesDecoding) {
  absl::StatusOr<std::vector<DecodeCase>> goldens =
      ParseRequestGoldens(kFuseWireRequestGoldens);
  ASSERT_THAT(goldens, IsOk());
  absl::StatusOr<std::vector<DecodeCase>> libfuse = LibfuseDecodings();
  ASSERT_THAT(libfuse, IsOk());
  ASSERT_EQ(goldens->size(), libfuse->size())
      << "run //dcfs/testonly:fuse_wire_golden_gen -- requests";
  for (size_t i = 0; i < goldens->size(); ++i) {
    SCOPED_TRACE((*goldens)[i].name);
    EXPECT_EQ((*goldens)[i].name, (*libfuse)[i].name);
    EXPECT_EQ(absl::BytesToHexString((*goldens)[i].message),
              absl::BytesToHexString((*libfuse)[i].message));
    EXPECT_EQ((*goldens)[i].libfuse, (*libfuse)[i].libfuse);
  }
}

// --- INIT, DESTROY and the session's end ----------------------------------

// The lifecycle goldens are libfuse's session's: each message's replies
// are libfuse's, and Destroy runs when libfuse's destroy does, but at most
// once (docs/plan/notes/own-fuse-protocol-2026-12-19.md, section 2.6, item
// 6; the reason is in LifecycleLine's comment). That SessionLoop does as
// they record is fuse_wire_golden_test's.
TEST(FuseWireDifferentialTest, TheLifecycleGoldenFileIsLibfusesSession) {
  std::vector<std::vector<LifecycleMessage>> sequences =
      EverySequence(kLifecycleLongest);
  std::vector<LifecycleOutcome> outcomes;
  for (const std::vector<LifecycleMessage> &sequence : sequences) {
    ASSERT_OK_AND_ASSIGN(LifecycleOutcome libfuse, LibfuseLifecycle(sequence));
    libfuse.destroys = std::min(libfuse.destroys, 1);
    outcomes.push_back(std::move(libfuse));
  }
  // The generated header's raw string starts on the line after its opening.
  EXPECT_EQ(LifecycleGoldenText(outcomes),
            absl::StripPrefix(kFuseLifecycleGoldens, "\n"))
      << "run //dcfs/testonly:fuse_wire_golden_gen -- lifecycle";
}

}  // namespace
}  // namespace dcfs
