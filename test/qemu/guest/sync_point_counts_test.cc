// SPDX-License-Identifier: MIT
#include "test/qemu/guest/sync_point_counts.h"

#include <string>
#include <string_view>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs::testonly {
namespace {
using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::HasSubstr;

// docs/plan/notes/sync-point-counts-2026-11-07.md, S1.4 and S4.1.
constexpr int kPages = 1024;
constexpr int kDirectories = 100;
constexpr int kLargeDirectories = 10000;
constexpr int kPid = 100;  // The synthetic trace's run-100 task.
constexpr int kDataSectors = 8192;
constexpr int kPageSectors = 8;
constexpr int kMaxExt4Preflush = 3;
constexpr int kOutsideExt4Bound = 4;
constexpr int kTransactionStates = 6;
constexpr int kChangedMetadata = 200;  // Arbitrary unequal reported value.

SyncCase Case(SyncFilesystem filesystem, int directories = 1,
              bool syncfs = false, bool unlink_rename = false) {
  return {.filesystem = filesystem,
          .directories = directories,
          .client_pages = kPages,
          .syncfs = syncfs,
          .unlink_rename = unlink_rename};
}

TEST(SyncBioTest, SeparatesDataMetadataAndBothBarrierFlags) {
  EXPECT_THAT(ParseSyncBio("254,16 FWFSMA 4096 + 8 [jbd2/vdb-8]"),
              IsOkAndHolds(SyncBio{.meta_sectors = kPageSectors,
                                   .meta_bios = 1,
                                   .preflush = 1,
                                   .fua = 1}));
  EXPECT_THAT(ParseSyncBio("254,16 WS 0 + 8192 [kworker/u2:0]"),
              IsOkAndHolds(SyncBio{.data_sectors = kDataSectors}));
  EXPECT_THAT(ParseSyncBio("254,16 FWS 0 + 0 [run]"),
              IsOkAndHolds(SyncBio{.preflush = 1}));
  EXPECT_THAT(ParseSyncBio("254,16 R 0 + 8 [run]"), IsOkAndHolds(SyncBio{}));
}

TEST(SyncBioTest, RejectsTruncatedAndInvalidPayloads) {
  for (std::string_view text : {"", "254,16 WS 0 +", "254,16 WS 0 + -8 [run]",
                                "254,16 WS 0 + 8", "254,16 WS bad + 8 [run]"}) {
    EXPECT_THAT(ParseSyncBio(text),
                StatusIs(absl::StatusCode::kInvalidArgument, HasSubstr("bio")));
  }
}

TEST(SyncTraceTest, RejectsMissingWindowAndPreSyncLeakage) {
  auto spec = Case(SyncFilesystem::kExt4);
  EXPECT_THAT(
      ParseSyncTrace("", spec, "254:16", kPid),
      StatusIs(absl::StatusCode::kInvalidArgument, HasSubstr("window")));
  EXPECT_THAT(
      ParseSyncTrace(
          "run-100 [000] .... 1: block_bio_queue: 254,16 W 0 + 8 [run]\n"
          "run-100 [000] .... 2: tracing_mark_write: sync_begin\n"
          "run-100 [000] .... 3: tracing_mark_write: sync_end\n",
          spec, "254:16", kPid),
      StatusIs(absl::StatusCode::kFailedPrecondition, HasSubstr("pre-sync")));
}

TEST(SyncTraceTest, RejectsBackgroundWorkAtItsLine) {
  auto spec = Case(SyncFilesystem::kExt4);
  EXPECT_THAT(
      ParseSyncTrace(
          "run-100 [000] .... 1: tracing_mark_write: sync_begin\n"
          "worker-20 [000] .... 2: workqueue_execute_start: work struct "
          "0: function ext4_discard_work\n"
          "run-100 [000] .... 3: tracing_mark_write: sync_end\n",
          spec, "254:16", kPid),
      StatusIs(absl::StatusCode::kFailedPrecondition, HasSubstr("line 2")));
}

TEST(SyncCountsTest, Ext4BoundAndTailRelationshipFailClosed) {
  auto spec = Case(SyncFilesystem::kExt4, kDirectories, true);
  SyncCounts counts{.bios = {.data_sectors = kDataSectors,
                             .preflush = kMaxExt4Preflush,
                             .fua = 1},
                    .pages = kPages,
                    .commits = 1};
  EXPECT_THAT(CheckSyncCounts(spec, counts), IsOk());
  counts.bios.preflush = kOutsideExt4Bound;
  EXPECT_THAT(CheckSyncCounts(spec, counts),
              StatusIs(absl::StatusCode::kFailedPrecondition,
                       HasSubstr("ext4 preflush")));
  counts.bios.preflush = 1;
  counts.tails = 1;
  EXPECT_THAT(
      CheckSyncCounts(spec, counts),
      StatusIs(absl::StatusCode::kFailedPrecondition, HasSubstr("FUA")));
}

TEST(SyncTraceTest, RequiresFirstDirectoryBoundaryToVerifyRemainingCalls) {
  auto spec = Case(SyncFilesystem::kExt4, kDirectories);
  EXPECT_THAT(
      ParseSyncTrace(
          "run-100 [000] .... 1: tracing_mark_write: sync_begin\n"
          "run-100 [000] .... 2: jbd2_start_commit: dev 254,16\n"
          "run-100 [000] .... 3: block_bio_queue: 254,16 FWFM 0 + 8 [run]\n"
          "run-100 [000] .... 4: tracing_mark_write: sync_end\n",
          spec, "254:16", kPid),
      StatusIs(absl::StatusCode::kInvalidArgument,
               HasSubstr("first directory boundary")));
}

TEST(SyncTraceTest, EveryForbiddenWorkerAndKthreadFailsAtItsLine) {
  auto spec = Case(SyncFilesystem::kExt4);
  for (std::string_view worker :
       {"ext4_discard_work", "update_super_work", "xfs_log_worker",
        "xfs_reclaim_worker", "xfs_blockgc_worker", "xfs_inodegc_worker",
        "btrfs_discard_workfn", "btrfs_async_reclaim_metadata_space",
        "btrfs_async_reclaim_data_space",
        "btrfs_preempt_reclaim_metadata_space", "ext4_end_io_rsv_work",
        "xfs_end_io"}) {
    std::string trace = absl::StrCat(
        "run-100 [000] .... 1: tracing_mark_write: sync_begin\n",
        "worker-20 [000] .... 2: workqueue_execute_start: work struct 0: "
        "function ",
        worker, "\nrun-100 [000] .... 3: tracing_mark_write: sync_end\n");
    EXPECT_THAT(
        ParseSyncTrace(trace, spec, "254:16", kPid),
        StatusIs(absl::StatusCode::kFailedPrecondition, HasSubstr("line 2")))
        << worker;
  }
  for (std::string_view thread :
       {"ext4lazyinit", "xfsaild/vdb", "btrfs-transacti", "btrfs-cleaner"}) {
    std::string trace = absl::StrCat(
        "run-100 [000] .... 1: tracing_mark_write: sync_begin\n",
        "worker-20 [000] .... 2: block_bio_queue: 254,16 WM 0 + 8 [", thread,
        "]\nrun-100 [000] .... 3: tracing_mark_write: sync_end\n");
    EXPECT_THAT(ParseSyncTrace(trace, spec, "254:16", kPid),
                StatusIs(absl::StatusCode::kFailedPrecondition,
                         HasSubstr("background kthread at trace line 2")));
  }
}

TEST(SyncTraceTest, RejectsEveryPreSyncLeakageSource) {
  auto spec = Case(SyncFilesystem::kExt4, 1, true);
  for (std::string_view event :
       {"jbd2_start_commit: dev 254,16", "xlog_iclog_write: dev 254:16",
        "btrfs_transaction_commit: state=0",
        "writeback_single_inode: bdi 254:16: ino=1 wrote=1"}) {
    std::string trace =
        absl::StrCat("worker-20 [000] .... 1: ", event,
                     "\nrun-100 [000] .... 2: tracing_mark_write: sync_begin\n",
                     "run-100 [000] .... 3: tracing_mark_write: sync_end\n");
    EXPECT_THAT(ParseSyncTrace(trace, spec, "254:16", kPid),
                StatusIs(absl::StatusCode::kFailedPrecondition,
                         HasSubstr("pre-sync leakage at trace line 1")));
  }
}

TEST(SyncTraceTest, RejectsWritebackAndIoAfterFirstDirectory) {
  auto spec = Case(SyncFilesystem::kExt4, kDirectories);
  for (std::string_view event :
       {"writeback_start: bdi 254:16: reason=sync cgroup_ino=1",
        "writeback_single_inode: bdi 254:16: ino=1 wrote=1",
        "block_bio_queue: 254,16 WM 0 + 8 [run]"}) {
    std::string trace =
        absl::StrCat("run-100 [000] .... 1: tracing_mark_write: sync_begin\n",
                     "run-100 [000] .... 2: tracing_mark_write: first_done\n",
                     "worker-20 [000] .... 3: ", event,
                     "\nrun-100 [000] .... 4: tracing_mark_write: sync_end\n");
    EXPECT_THAT(
        ParseSyncTrace(trace, spec, "254:16", kPid),
        StatusIs(absl::StatusCode::kFailedPrecondition, HasSubstr("line 3")));
  }
}

TEST(SyncTraceTest, ParsesCompleteWindowAndScopesWritebackToBackingBdi) {
  auto spec = Case(SyncFilesystem::kExt4, kDirectories);
  auto result = ParseSyncTrace(
      "run-100 [000] .... 1: tracing_mark_write: sync_begin\n"
      "run-100 [000] .... 2: jbd2_start_commit: dev 254,16\n"
      "worker-20 [000] .... 3: writeback_single_inode: bdi 254:32: wrote=7\n"
      "run-100 [000] .... 4: block_bio_queue: 254,16 FWFM 0 + 8 [run]\n"
      "run-100 [000] .... 5: tracing_mark_write: first_done\n"
      "run-100 [000] .... 6: tracing_mark_write: sync_end\n",
      spec, "254:16", kPid);
  EXPECT_THAT(result, IsOk());
  if (!result.ok()) return;
  EXPECT_EQ(result->commits, 1);
  EXPECT_EQ(result->pages, 0);
  EXPECT_EQ(result->bios.fua, 1);
}

TEST(SyncTraceTest, RejectsNonSyncWritebackAndMalformedWrote) {
  auto spec = Case(SyncFilesystem::kExt4, 1, true);
  for (std::string_view reason : {"background", "periodic"}) {
    std::string trace = absl::StrCat(
        "run-100 [000] .... 1: tracing_mark_write: sync_begin\n",
        "worker-20 [000] .... 2: writeback_start: bdi 254:16: reason=", reason,
        " cgroup_ino=1\nrun-100 [000] .... 3: tracing_mark_write: sync_end\n");
    EXPECT_THAT(
        ParseSyncTrace(trace, spec, "254:16", kPid),
        StatusIs(
            absl::StatusCode::kFailedPrecondition,
            HasSubstr("unexpected backing writeback_start at trace line 2")));
  }
  EXPECT_THAT(
      ParseSyncTrace("run-100 [000] .... 1: tracing_mark_write: sync_begin\n"
                     "worker-20 [000] .... 2: writeback_single_inode: bdi "
                     "254:16: wrote=bad\n",
                     spec, "254:16", kPid),
      StatusIs(absl::StatusCode::kInvalidArgument, HasSubstr("wrote")));
}

TEST(SyncTraceTest, RejectsBtrfsUnownedCommitOrderedCompletionAndGcEvents) {
  auto spec = Case(SyncFilesystem::kBtrfs, kDirectories, false, true);
  for (std::string_view event :
       {"btrfs_transaction_commit: state=6(COMPLETED)",
        "btrfs_work_sched: fsid func=finish_ordered_fn",
        "xfs_inodegc_worker: dev 254:16", "xfs_blockgc_worker: dev 254:16"}) {
    std::string trace =
        absl::StrCat("run-100 [000] .... 1: tracing_mark_write: sync_begin\n",
                     "worker-20 [000] .... 2: ", event,
                     "\nrun-100 [000] .... 3: tracing_mark_write: sync_end\n");
    EXPECT_THAT(
        ParseSyncTrace(trace, spec, "254:16", kPid),
        StatusIs(absl::StatusCode::kFailedPrecondition, HasSubstr("line 2")));
  }
  spec.unlink_rename = false;
  EXPECT_THAT(
      ParseSyncTrace("run-100 [000] .... 1: tracing_mark_write: sync_begin\n"
                     "run-100 [000] .... 2: btrfs_transaction_commit: "
                     "state=6(COMPLETED)\n",
                     spec, "254:16", kPid),
      StatusIs(absl::StatusCode::kFailedPrecondition,
               HasSubstr("creates-only full transaction at trace line 2")));
}

TEST(SyncCountsTest, RejectsSplitCommitAndClientWriteback) {
  auto spec = Case(SyncFilesystem::kExt4);
  SyncCounts counts{.bios = {.preflush = 1, .fua = 1}, .commits = 1};
  EXPECT_THAT(CheckSyncCounts(spec, counts), IsOk());
  counts.commits = 2;
  EXPECT_THAT(
      CheckSyncCounts(spec, counts),
      StatusIs(absl::StatusCode::kFailedPrecondition, HasSubstr("commit")));
  counts.commits = 1;
  counts.pages = 1;
  EXPECT_THAT(
      CheckSyncCounts(spec, counts),
      StatusIs(absl::StatusCode::kFailedPrecondition, HasSubstr("client")));
}

TEST(SyncCountsTest, BtrfsCreatesAndUnlinkUseDifferentPaths) {
  auto spec = Case(SyncFilesystem::kBtrfs, kLargeDirectories);
  SyncCounts counts{
      .bios = {.preflush = kLargeDirectories, .fua = kLargeDirectories},
      .log_syncs = kLargeDirectories};
  EXPECT_THAT(CheckSyncCounts(spec, counts), IsOk());
  counts.full_commits = 1;
  EXPECT_THAT(
      CheckSyncCounts(spec, counts),
      StatusIs(absl::StatusCode::kFailedPrecondition, HasSubstr("btrfs")));
  spec.unlink_rename = true;
  counts = {.bios = {.preflush = 1, .fua = 1},
            .transaction_events = kTransactionStates,
            .full_commits = 1};
  EXPECT_THAT(CheckSyncCounts(spec, counts), IsOk());
}

TEST(SyncCountsTest, EqualityExcludesReportedCountsButIncludesExactCounts) {
  auto spec = Case(SyncFilesystem::kExt4, 1, true);
  SyncCounts a;
  SyncCounts b;
  b.bios.preflush = 2;
  b.bios.meta_sectors = kChangedMetadata;
  EXPECT_THAT(EqualExactSyncCounts(spec, a, b), IsOk());
  b.pages = 1;
  EXPECT_THAT(
      EqualExactSyncCounts(spec, a, b),
      StatusIs(absl::StatusCode::kFailedPrecondition, HasSubstr("two-run")));
}

TEST(SyncCountsTest, XfsForceAndBarrierRulesRejectWrongCounts) {
  auto spec = Case(SyncFilesystem::kXfs, kDirectories);
  SyncCounts counts{.bios = {.preflush = 2, .fua = 1}, .forces = 2};
  EXPECT_THAT(CheckSyncCounts(spec, counts), IsOk());
  counts.forces = 1;
  EXPECT_THAT(CheckSyncCounts(spec, counts),
              StatusIs(absl::StatusCode::kFailedPrecondition,
                       HasSubstr("xfs force/barrier")));
  counts.forces = 2;
  counts.bios.preflush = kMaxExt4Preflush;
  EXPECT_THAT(CheckSyncCounts(spec, counts),
              StatusIs(absl::StatusCode::kFailedPrecondition,
                       HasSubstr("xfs force/barrier")));
}

TEST(SyncTraceTest, RejectsMalformedHeadersAndOutOfOrderMarkers) {
  auto spec = Case(SyncFilesystem::kExt4);
  EXPECT_THAT(
      ParseSyncTrace("broken", spec, "254:16", kPid),
      StatusIs(absl::StatusCode::kInvalidArgument, HasSubstr("trace header")));
  EXPECT_THAT(
      ParseSyncTrace("run-100 [000] .... 1: broken", spec, "254:16", kPid),
      StatusIs(absl::StatusCode::kInvalidArgument, HasSubstr("trace event")));
  for (std::string_view marker : {"first_done", "sync_end", "unknown"}) {
    EXPECT_THAT(
        ParseSyncTrace(
            absl::StrCat("run-100 [000] .... 1: tracing_mark_write: ", marker),
            spec, "254:16", kPid),
        StatusIs(absl::StatusCode::kFailedPrecondition,
                 HasSubstr("invalid window marker at trace line 1")));
  }
}
}  // namespace
}  // namespace dcfs::testonly
