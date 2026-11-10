// SPDX-License-Identifier: MIT
#include "test/qemu/guest/sync_point_counts.h"

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs::testonly {
namespace {
using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::HasSubstr;

TEST(SyncBioTest, SeparatesDataMetadataAndBothBarrierFlags) {
  EXPECT_THAT(ParseSyncBio("254,16 FWFSMA 4096 + 8 [jbd2/vdb-8]"),
              IsOkAndHolds(SyncBio{.meta_sectors = 8, .meta_bios = 1,
                                   .preflush = 1, .fua = 1}));
  EXPECT_THAT(ParseSyncBio("254,16 WS 0 + 8192 [kworker/u2:0]"),
              IsOkAndHolds(SyncBio{.data_sectors = 8192}));
  EXPECT_THAT(ParseSyncBio("254,16 FWS 0 + 0 [run]"),
              IsOkAndHolds(SyncBio{.preflush = 1}));
  EXPECT_THAT(ParseSyncBio("254,16 R 0 + 8 [run]"),
              IsOkAndHolds(SyncBio{}));
}

TEST(SyncBioTest, RejectsTruncatedAndInvalidPayloads) {
  for (auto text : {"", "254,16 WS 0 +", "254,16 WS 0 + -8 [run]",
                    "254,16 WS 0 + 8", "254,16 WS bad + 8 [run]"}) {
    EXPECT_THAT(ParseSyncBio(text),
                StatusIs(absl::StatusCode::kInvalidArgument, HasSubstr("bio")));
  }
}

TEST(SyncTraceTest, RejectsMissingWindowAndPreSyncLeakage) {
  SyncCase spec{SyncFilesystem::kExt4, 1, 1024, false, false};
  EXPECT_THAT(ParseSyncTrace("", spec, "254:16", 100),
              StatusIs(absl::StatusCode::kInvalidArgument,
                       HasSubstr("window")));
  EXPECT_THAT(ParseSyncTrace(
                  "run-100 [000] .... 1: block_bio_queue: 254,16 W 0 + 8 [run]\n"
                  "run-100 [000] .... 2: tracing_mark_write: sync_begin\n"
                  "run-100 [000] .... 3: tracing_mark_write: sync_end\n",
                  spec, "254:16", 100),
              StatusIs(absl::StatusCode::kFailedPrecondition,
                       HasSubstr("pre-sync")));
}

TEST(SyncTraceTest, RejectsBackgroundWorkAtItsLine) {
  SyncCase spec{SyncFilesystem::kExt4, 1, 1024, false, false};
  EXPECT_THAT(ParseSyncTrace(
                  "run-100 [000] .... 1: tracing_mark_write: sync_begin\n"
                  "worker-20 [000] .... 2: workqueue_execute_start: work struct "
                  "0: function ext4_discard_work\n"
                  "run-100 [000] .... 3: tracing_mark_write: sync_end\n",
                  spec, "254:16", 100),
              StatusIs(absl::StatusCode::kFailedPrecondition,
                       HasSubstr("line 2")));
}

TEST(SyncCountsTest, Ext4BoundAndTailRelationshipFailClosed) {
  SyncCase spec{SyncFilesystem::kExt4, 100, 1024, true, false};
  SyncCounts counts{.bios = {.data_sectors = 8192, .preflush = 3, .fua = 1},
                    .pages = 1024, .commits = 1};
  EXPECT_THAT(CheckSyncCounts(spec, counts), IsOk());
  counts.bios.preflush = 4;
  EXPECT_THAT(CheckSyncCounts(spec, counts),
              StatusIs(absl::StatusCode::kFailedPrecondition,
                       HasSubstr("ext4 preflush")));
  counts.bios.preflush = 1;
  counts.tails = 1;
  EXPECT_THAT(CheckSyncCounts(spec, counts),
              StatusIs(absl::StatusCode::kFailedPrecondition, HasSubstr("FUA")));
}

TEST(SyncCountsTest, RejectsSplitCommitAndClientWriteback) {
  SyncCase spec{SyncFilesystem::kExt4, 1, 1024, false, false};
  SyncCounts counts{.bios = {.preflush = 1, .fua = 1}, .commits = 1};
  EXPECT_THAT(CheckSyncCounts(spec, counts), IsOk());
  counts.commits = 2;
  EXPECT_THAT(CheckSyncCounts(spec, counts),
              StatusIs(absl::StatusCode::kFailedPrecondition,
                       HasSubstr("commit")));
  counts.commits = 1;
  counts.pages = 1;
  EXPECT_THAT(CheckSyncCounts(spec, counts),
              StatusIs(absl::StatusCode::kFailedPrecondition,
                       HasSubstr("client")));
}

TEST(SyncCountsTest, BtrfsCreatesAndUnlinkUseDifferentPaths) {
  SyncCase spec{SyncFilesystem::kBtrfs, 10000, 1024, false, false};
  SyncCounts counts{.bios = {.preflush = 10000, .fua = 10000},
                    .log_syncs = 10000};
  EXPECT_THAT(CheckSyncCounts(spec, counts), IsOk());
  counts.full_commits = 1;
  EXPECT_THAT(CheckSyncCounts(spec, counts),
              StatusIs(absl::StatusCode::kFailedPrecondition,
                       HasSubstr("btrfs")));
  spec.unlink_rename = true;
  counts = {.bios = {.preflush = 1, .fua = 1},
            .transaction_events = 6, .full_commits = 1};
  EXPECT_THAT(CheckSyncCounts(spec, counts), IsOk());
}

TEST(SyncCountsTest, EqualityExcludesReportedCountsButIncludesExactCounts) {
  SyncCase spec{SyncFilesystem::kExt4, 1, 1024, true, false};
  SyncCounts a;
  SyncCounts b;
  b.bios.preflush = 2;
  b.bios.meta_sectors = 200;
  EXPECT_THAT(EqualExactSyncCounts(spec, a, b), IsOk());
  b.pages = 1;
  EXPECT_THAT(EqualExactSyncCounts(spec, a, b),
              StatusIs(absl::StatusCode::kFailedPrecondition,
                       HasSubstr("two-run")));
}
}  // namespace
}  // namespace dcfs::testonly
