// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// //dcfs:fuse_wire encodes every golden case as dcfs/fuse_wire_golden.txt
// records libfuse 3.18.2's encoding (but the INIT reply's protocol minor:
// dcfs/testonly/fuse_wire_cases.h, kLibfuseMinor). The file was proved to
// be libfuse's by a test that ran both encoders on every case, while
// libfuse was linked (//dcfs/testonly:fuse_wire_differential_test, in the
// commit "tests: record libfuse's lifecycle and sizes as goldens"). Likewise
// //dcfs:fuse_wire decodes every request of dcfs/fuse_wire_request_golden.txt
// as libfuse 3.18.2 decoded it: one or more per opcode dcfs serves.
#include "dcfs/fuse_wire_golden.h"

#include <cstddef>
#include <span>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include "absl/container/flat_hash_set.h"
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
      << "the cases and the goldens differ: add a golden line for each new "
         "case (the tool that wrote them left with libfuse)";
  for (size_t i = 0; i < fuse_wire.size(); ++i) {
    SCOPED_TRACE(fuse_wire[i].first);
    EXPECT_EQ(fuse_wire[i].first, (*goldens)[i].first);
    EXPECT_EQ(absl::BytesToHexString(fuse_wire[i].second),
              absl::BytesToHexString((*goldens)[i].second));
  }
}

// The cases of dcfs/fuse_wire_request_golden.txt, as recorded when libfuse
// decoded them: the file is the only source of the request messages, so a
// deleted line must fail here, not leave every test green.
constexpr std::string_view kRecordedCaseNames[] = {
    "lookup",
    "lookup_long_name",
    "forget",
    "batch_forget",
    "getattr",
    "getattr_fh",
    "setattr",
    "setattr_fh",
    "readlink",
    "symlink",
    "mknod",
    "mkdir",
    "unlink",
    "rmdir",
    "rename",
    "rename2",
    "link",
    "open",
    "read",
    "write",
    "statfs",
    "release",
    "fsync",
    "setxattr",
    "getxattr",
    "listxattr",
    "removexattr",
    "flush",
    "opendir",
    "readdir",
    "releasedir",
    "fsyncdir",
    "access",
    "create",
    "ioctl",
    "fallocate",
    "readdirplus",
    "lseek",
    "copy_file_range",
    "copy_file_range_64",
    "tmpfile",
    "setattr_kill_sgid",
    "forget_longer",
    "getattr_longer",
    "setattr_longer",
    "readlink_longer",
    "open_longer",
    "read_longer",
    "release_longer",
    "fsync_longer",
    "flush_longer",
    "access_longer",
    "listxattr_longer",
    "fallocate_longer",
    "lseek_longer",
    "copy_file_range_longer",
    "destroy",
};

void ExpectTheRecordedCaseNames(const std::vector<DecodeCase> &cases) {
  std::vector<std::string_view> names;
  names.reserve(cases.size());
  for (const DecodeCase &c : cases) names.emplace_back(c.name);
  EXPECT_THAT(names, ::testing::ElementsAreArray(kRecordedCaseNames));
}

// The requests were sent after INIT, in a session whose INIT was the newest
// tested kernel's (as libfuse's was: the differential test's LibfuseDecodings).
TEST(FuseWireGoldenTest, FuseWireDecodesAsTheRequestGoldensRecord) {
  absl::StatusOr<std::vector<DecodeCase>> cases =
      ParseRequestGoldens(kFuseWireRequestGoldens);
  ASSERT_THAT(cases, absl_testing::IsOk());
  ExpectTheRecordedCaseNames(*cases);
  for (const DecodeCase &c : *cases) {
    SCOPED_TRACE(c.name);
    absl::StatusOr<DecodedRequest> decoded =
        DecodeDeviceMessage(std::span(c.message.data(), c.message.size()),
                            SessionState::kInitialized);
    ASSERT_THAT(decoded, absl_testing::IsOk());
    EXPECT_EQ(Describe(*decoded), c.libfuse);
  }
}

// The golden requests forge a message of every request dcfs serves (a type
// of fuse_wire's RequestBody), so a type fuse_wire gains (flock, statx)
// fails here until a message of it is decoded and recorded. Not INIT, which
// the lifecycle exercises; not INTERRUPT, which libfuse handed no op; not
// the opcodes answered ENOSYS (UnsupportedRequest).
TEST(FuseWireGoldenTest, TheRequestGoldensCoverEveryRequestDcfsServes) {
  absl::StatusOr<std::vector<DecodeCase>> cases =
      ParseRequestGoldens(kFuseWireRequestGoldens);
  ASSERT_THAT(cases, absl_testing::IsOk());
  absl::flat_hash_set<size_t> decoded;
  for (const DecodeCase &c : *cases) {
    absl::StatusOr<DecodedRequest> request =
        DecodeDeviceMessage(std::span(c.message.data(), c.message.size()),
                            SessionState::kInitialized);
    ASSERT_THAT(request, absl_testing::IsOk()) << c.name;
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
      << "the sequences and the goldens differ (kLifecycleLongest)";
  for (size_t i = 0; i < sequences.size(); ++i) {
    absl::StatusOr<LifecycleOutcome> outcome =
        SessionLoopLifecycle(sequences[i]);
    ASSERT_THAT(outcome, absl_testing::IsOk());
    EXPECT_EQ(LifecycleLine(sequences[i], *outcome), lines[i]);
  }
}

}  // namespace
}  // namespace dcfs
