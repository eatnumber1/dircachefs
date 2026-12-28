// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "test/qemu/guest/sync_point_counts.h"

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

#include "absl/cleanup/cleanup.h"
#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/testonly/case_name.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/guest.h"

namespace dcfs {
namespace {
using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::HasSubstr;

// docs/plan/notes/sync-point-counts-2026-11-07.md, S1.4 and S4.1.
constexpr int kPages = 1024;
constexpr int kDirectories = 100;
constexpr int kLargeDirectories = 10000;
constexpr int kDataSectors = 8192;
constexpr int kPageSectors = 8;
// One page per new file, as many files as kDirectories.
constexpr uint64_t kFilePages = kDirectories;
constexpr int kMaxExt4Preflush = 3;
constexpr int kOutsideExt4Bound = 4;
constexpr int kChangedMetadata = 200;  // Arbitrary unequal reported value.

SyncCase Case(SyncFilesystem filesystem, size_t directories = 1,
              SyncArm arm = SyncArm::kFsync, bool unlink_rename = false) {
  return {.filesystem = filesystem,
          .directories = directories,
          .client_pages = kPages,
          .arm = arm,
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
  // A read is counted as a read, and carries no write or barrier.
  EXPECT_THAT(ParseSyncBio("254,16 R 0 + 8 [run]"),
              IsOkAndHolds(SyncBio{.read_bios = 1, .read_sectors = 8}));
  EXPECT_THAT(ParseSyncBio("254,16 RM 0 + 16 [run]"),
              IsOkAndHolds(SyncBio{.read_bios = 1, .read_sectors = 16}));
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
      ParseSyncTrace("", spec, "254:16"),
      StatusIs(absl::StatusCode::kInvalidArgument, HasSubstr("window")));
  EXPECT_THAT(
      ParseSyncTrace(
          "run-100 [000] .... 1: block_bio_queue: 254,16 W 0 + 8 [run]\n"
          "run-100 [000] .... 2: tracing_mark_write: sync_begin\n"
          "run-100 [000] .... 3: tracing_mark_write: sync_end\n",
          spec, "254:16"),
      StatusIs(absl::StatusCode::kFailedPrecondition, HasSubstr("pre-sync")));
}

class SyncTraceBackgroundWorkTest
    : public testing::TestWithParam<bedrock::NamedInput<std::string_view>> {};

// NOLINTNEXTLINE(misc-override-with-different-visibility): gtest macro code
TEST_P(SyncTraceBackgroundWorkTest, IsRejectedAtItsLine) {
  auto spec = Case(SyncFilesystem::kExt4);
  EXPECT_THAT(
      ParseSyncTrace(GetParam().input, spec, "254:16"),
      StatusIs(absl::StatusCode::kFailedPrecondition, HasSubstr("line 2")));
}

// NOLINTNEXTLINE(modernize-type-traits): gtest macro expansion.
INSTANTIATE_TEST_SUITE_P(
    Cases, SyncTraceBackgroundWorkTest,
    testing::Values(
        bedrock::NamedInput<std::string_view>{
            "RejectsBackgroundWorkAtItsLine",
            "run-100 [000] .... 1: tracing_mark_write: sync_begin\n"
            "worker-20 [000] .... 2: workqueue_execute_start: work struct "
            "0: function ext4_discard_work\n"
            "run-100 [000] .... 3: tracing_mark_write: sync_end\n"},
        bedrock::NamedInput<std::string_view>{
            "TheDirectoryShapeStillForbidsTheEndIoWorker",
            "run-100 [000] .... 1: tracing_mark_write: sync_begin\n"
            "worker-20 [000] .... 2: workqueue_execute_start: work struct 0: "
            "function ext4_end_io_rsv_work\n"
            "run-100 [000] .... 3: tracing_mark_write: sync_end\n"}),
    bedrock::CaseName());

TEST(SyncCountsTest, Ext4BoundAndTailRelationshipFailClosed) {
  auto spec = Case(SyncFilesystem::kExt4, kDirectories, SyncArm::kSyncfs);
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
          spec, "254:16"),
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
        ParseSyncTrace(trace, spec, "254:16"),
        StatusIs(absl::StatusCode::kFailedPrecondition, HasSubstr("line 2")))
        << worker;
  }
  for (std::string_view thread :
       {"ext4lazyinit", "xfsaild/vdb", "btrfs-transacti", "btrfs-cleaner"}) {
    std::string trace = absl::StrCat(
        "run-100 [000] .... 1: tracing_mark_write: sync_begin\n",
        "worker-20 [000] .... 2: block_bio_queue: 254,16 WM 0 + 8 [", thread,
        "]\nrun-100 [000] .... 3: tracing_mark_write: sync_end\n");
    EXPECT_THAT(ParseSyncTrace(trace, spec, "254:16"),
                StatusIs(absl::StatusCode::kFailedPrecondition,
                         HasSubstr("background kthread at trace line 2")));
  }
}

TEST(SyncTraceTest, RejectsEveryPreSyncLeakageSource) {
  auto spec = Case(SyncFilesystem::kExt4, 1, SyncArm::kSyncfs);
  for (std::string_view event :
       {"jbd2_start_commit: dev 254,16", "xlog_iclog_write: dev 254:16",
        "btrfs_transaction_commit: state=0",
        "writeback_single_inode: bdi 254:16: ino=1 wrote=1"}) {
    std::string trace =
        absl::StrCat("worker-20 [000] .... 1: ", event,
                     "\nrun-100 [000] .... 2: tracing_mark_write: sync_begin\n",
                     "run-100 [000] .... 3: tracing_mark_write: sync_end\n");
    EXPECT_THAT(ParseSyncTrace(trace, spec, "254:16"),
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
        ParseSyncTrace(trace, spec, "254:16"),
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
      spec, "254:16");
  EXPECT_THAT(result, IsOk());
  if (!result.ok()) return;
  EXPECT_EQ(result->commits, 1);
  EXPECT_EQ(result->pages, 0);
  EXPECT_EQ(result->bios.fua, 1);
}

// The window ends at the sync_end marker: tracing is stopped by a write of
// its own after it, whose delay (microseconds under KVM, milliseconds
// emulated) has no bound, so what lands in that gap is whatever a timer
// happened to run (KFENCE's allocation gate, writeback's bandwidth estimate,
// a filesystem's periodic worker) and says nothing about the sync, whose
// calls return only once their I/O is done. An event after the marker is
// neither judged nor counted, whatever it is.
TEST(SyncTraceTest, EventsAfterTheWindowAreNeitherJudgedNorCounted) {
  auto spec = Case(SyncFilesystem::kExt4, kDirectories);
  std::string window =
      "run-100 [000] .... 1: tracing_mark_write: sync_begin\n"
      "run-100 [000] .... 2: jbd2_start_commit: dev 254,16\n"
      "run-100 [000] .... 3: block_bio_queue: 254,16 FWFM 0 + 8 [run]\n"
      "run-100 [000] .... 4: tracing_mark_write: first_done\n"
      "run-100 [000] .... 5: tracing_mark_write: sync_end\n";
  auto alone = ParseSyncTrace(window, spec, "254:16");
  ASSERT_THAT(alone, IsOk());
  for (std::string_view event :
       {"run-100 [000] .... 6: block_bio_queue: 254,16 W 0 + 8 [run]",
        "run-100 [000] .... 6: jbd2_start_commit: dev 254,16",
        "kworker/u4:8-381 [000] ..... 6: workqueue_execute_start: work "
        "struct 0000: function toggle_allocation_gate",
        "kworker/u4:8-381 [000] ..... 6: workqueue_execute_start: work "
        "struct 0000: function wb_update_bandwidth_workfn",
        "kworker/u4:8-381 [000] ..... 6: workqueue_execute_start: work "
        "struct 0000: function ext4_discard_work",
        "worker-20 [000] .... 6: writeback_single_inode: bdi 254:16: "
        "ino=12 wrote=7"}) {
    auto result =
        ParseSyncTrace(absl::StrCat(window, event, "\n"), spec, "254:16");
    EXPECT_THAT(result, IsOk()) << event;
    if (result.ok() && alone.ok()) {
      EXPECT_EQ(result->commits, alone->commits) << event;
      EXPECT_EQ(result->pages, alone->pages) << event;
      EXPECT_EQ(result->bios, alone->bios) << event;
    }
  }
}

TEST(SyncTraceTest, RejectsNonSyncWritebackAndMalformedWrote) {
  auto spec = Case(SyncFilesystem::kExt4, 1, SyncArm::kSyncfs);
  for (std::string_view reason : {"background", "periodic"}) {
    std::string trace = absl::StrCat(
        "run-100 [000] .... 1: tracing_mark_write: sync_begin\n",
        "worker-20 [000] .... 2: writeback_start: bdi 254:16: reason=", reason,
        " cgroup_ino=1\nrun-100 [000] .... 3: tracing_mark_write: sync_end\n");
    EXPECT_THAT(
        ParseSyncTrace(trace, spec, "254:16"),
        StatusIs(
            absl::StatusCode::kFailedPrecondition,
            HasSubstr("unexpected backing writeback_start at trace line 2")));
  }
  EXPECT_THAT(
      ParseSyncTrace("run-100 [000] .... 1: tracing_mark_write: sync_begin\n"
                     "worker-20 [000] .... 2: writeback_single_inode: bdi "
                     "254:16: ino=257 wrote=bad\n",
                     spec, "254:16"),
      StatusIs(absl::StatusCode::kInvalidArgument,
               HasSubstr("missing/invalid wrote")));
}

// Arm A (per-directory fsync): a btrfs_transaction_commit event means a full
// transaction was committed. The protocol's unlink/rename is intra-directory,
// so the caller's own fsync cannot force one (fs/btrfs/tree-log.c:7810,
// btrfs_record_unlink_dir; fs/btrfs/tree-log.c:7813-7814,
// btrfs_record_unlink_dir; fs/btrfs/inode.c:8548-8550, btrfs_rename,
// Linux v6.18); any such event, from any task, violates the protocol.
TEST(SyncTraceTest, RejectsAnyFullTransactionCommitInArmA) {
  for (bool unlink : {false, true}) {
    for (std::string_view owner : {"run-100", "worker-20"}) {
      auto spec =
          Case(SyncFilesystem::kBtrfs, kDirectories, SyncArm::kFsync, unlink);
      std::string trace = absl::StrCat(
          "run-100 [000] .... 1: tracing_mark_write: sync_begin\n", owner,
          " [000] .... 2: btrfs_transaction_commit: "
          "state=6(COMPLETED)\n",
          "run-100 [000] .... 3: tracing_mark_write: sync_end\n");
      EXPECT_THAT(
          ParseSyncTrace(trace, spec, "254:16"),
          StatusIs(absl::StatusCode::kFailedPrecondition,
                   HasSubstr("full transaction in arm A at trace line 2")))
          << "unlink_rename=" << unlink << " owner=" << owner;
    }
  }
}

TEST(SyncTraceTest, RejectsBtrfsOrderedCompletionAndGcEvents) {
  auto spec = Case(SyncFilesystem::kBtrfs, kDirectories, SyncArm::kFsync, true);
  for (std::string_view event :
       {"btrfs_work_sched: fsid func=finish_ordered_fn",
        "xfs_inodegc_worker: dev 254:16", "xfs_blockgc_worker: dev 254:16"}) {
    std::string trace =
        absl::StrCat("run-100 [000] .... 1: tracing_mark_write: sync_begin\n",
                     "worker-20 [000] .... 2: ", event,
                     "\nrun-100 [000] .... 3: tracing_mark_write: sync_end\n");
    EXPECT_THAT(
        ParseSyncTrace(trace, spec, "254:16"),
        StatusIs(absl::StatusCode::kFailedPrecondition, HasSubstr("line 2")));
  }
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

TEST(SyncCountsTest, BtrfsArmAAndArmBUseDifferentPaths) {
  auto spec_a =
      Case(SyncFilesystem::kBtrfs, kLargeDirectories, SyncArm::kFsync);
  SyncCounts counts_a{
      .bios = {.preflush = kLargeDirectories, .fua = kLargeDirectories},
      .log_syncs = kLargeDirectories};
  EXPECT_THAT(CheckSyncCounts(spec_a, counts_a), IsOk());
  counts_a.full_commits = 1;
  EXPECT_THAT(
      CheckSyncCounts(spec_a, counts_a),
      StatusIs(absl::StatusCode::kFailedPrecondition, HasSubstr("btrfs")));

  auto spec_b = Case(SyncFilesystem::kBtrfs, 1, SyncArm::kSyncfs);
  SyncCounts counts_b{
      .bios = {.data_sectors = kDataSectors, .preflush = 1, .fua = 1},
      .pages = kPages,
      .transaction_events = 1,
      .full_commits = 1};
  EXPECT_THAT(CheckSyncCounts(spec_b, counts_b), IsOk());
}

// The completed-commit count is read from the dynamic return probe; the
// static tracepoint (include/trace/events/btrfs.h:183,
// btrfs_transaction_commit, Linux v6.18) fires on the same completed path
// (fs/btrfs/transaction.c:2585, btrfs_commit_transaction) and on the abort
// path (fs/btrfs/transaction.c:2070, cleanup_transaction), so the two counts
// must agree: a probe that missed (an inlined or unregistered probe) or an
// extra commit fails the run.
TEST(SyncCountsTest, BtrfsCommitTraceAndProbeCountsMustAgree) {
  auto spec = Case(SyncFilesystem::kBtrfs, 1, SyncArm::kSyncfs);
  SyncCounts counts{
      .bios = {.data_sectors = kDataSectors, .preflush = 1, .fua = 1},
      .pages = kPages,
      .transaction_events = 1,
      .full_commits = 1};
  EXPECT_THAT(CheckSyncCounts(spec, counts), IsOk());
  counts.full_commits = 0;
  EXPECT_THAT(CheckSyncCounts(spec, counts),
              StatusIs(absl::StatusCode::kFailedPrecondition,
                       HasSubstr("btrfs commit trace/probe")));
  counts.full_commits = 2;
  EXPECT_THAT(CheckSyncCounts(spec, counts),
              StatusIs(absl::StatusCode::kFailedPrecondition,
                       HasSubstr("btrfs commit trace/probe")));
}

// Arm C commits the backing's running transaction from BTRFS_IOC_START_SYNC
// and BTRFS_IOC_WAIT_SYNC (fs/btrfs/ioctl.c:3090, btrfs_ioctl_start_sync,
// Linux v6.18): the commit runs in the btrfs-transacti kthread
// (fs/btrfs/disk-io.c:1592, transaction_kthread), so its bios carry that
// comm, it fires the completed-path tracepoint and the zero-return probe
// exactly once, it syncs no log tree, and it writes back no client pages
// (without flushoncommit, fs/btrfs/transaction.c:2133,
// btrfs_start_delalloc_flush, runs no VFS writeback).
TEST(SyncTraceTest, ParsesBtrfsCommitArmWindowFromProbeAndTracepoint) {
  auto spec = Case(SyncFilesystem::kBtrfs, kDirectories, SyncArm::kCommit);
  std::string trace =
      "run-100 [000] .... 1: tracing_mark_write: sync_begin\n"
      "btrfs-trans [000] .... 2: block_bio_queue: 254,16 WM 0 + 40 "
      "[btrfs-transacti]\n"
      "btrfs-trans [000] .... 3: block_bio_queue: 254,16 FWS 0 + 0 "
      "[btrfs-transacti]\n"
      "btrfs-trans [000] .... 4: block_bio_queue: 254,16 WFSM 0 + 8 "
      "[btrfs-transacti]\n"
      "btrfs-trans [000] .... 5: btrfs_transaction_commit: "
      "root=5(ROOT_TREE) gen=9\n"
      "btrfs-trans [000] .... 6: sp_commit: (0xffffffffc0083f24 <- "
      "btrfs_commit_transaction+0x0/0xd5e) ret=0\n"
      "run-100 [000] .... 7: tracing_mark_write: sync_end\n";
  auto result = ParseSyncTrace(trace, spec, "254:16");
  EXPECT_THAT(result, IsOk());
  if (!result.ok()) return;
  EXPECT_EQ(result->full_commits, 1);
  EXPECT_EQ(result->transaction_events, 1);
  EXPECT_EQ(result->log_syncs, 0);
  EXPECT_EQ(result->bios.preflush, 1);
  EXPECT_EQ(result->bios.fua, 1);
  EXPECT_EQ(result->pages, 0);
}

TEST(SyncCountsTest, BtrfsCommitArmIsOneFullCommitWithoutClientWriteback) {
  auto spec = Case(SyncFilesystem::kBtrfs, kDirectories, SyncArm::kCommit);
  SyncCounts counts{.bios = {.preflush = 1, .fua = 1},
                    .transaction_events = 1,
                    .full_commits = 1};
  EXPECT_THAT(CheckSyncCounts(spec, counts), IsOk());
  counts.log_syncs = 1;
  EXPECT_THAT(
      CheckSyncCounts(spec, counts),
      StatusIs(absl::StatusCode::kFailedPrecondition, HasSubstr("btrfs")));
  counts.log_syncs = 0;
  counts.full_commits = 2;
  counts.transaction_events = 2;
  EXPECT_THAT(
      CheckSyncCounts(spec, counts),
      StatusIs(absl::StatusCode::kFailedPrecondition, HasSubstr("btrfs")));
  counts.full_commits = 1;
  counts.transaction_events = 1;
  counts.bios.data_sectors = kDataSectors;
  counts.pages = kPages;
  EXPECT_THAT(
      CheckSyncCounts(spec, counts),
      StatusIs(absl::StatusCode::kFailedPrecondition, HasSubstr("client")));
}

// The commit arm makes no directory fsync call, so a log-tree sync in its
// window means the trace captured work the arm did not issue: fail closed.
TEST(SyncCountsTest, RejectsLogSyncsInTheBtrfsCommitArm) {
  auto spec = Case(SyncFilesystem::kBtrfs, kDirectories, SyncArm::kCommit);
  SyncCounts counts{.bios = {.preflush = 1, .fua = 1},
                    .log_syncs = 1,
                    .transaction_events = 1,
                    .full_commits = 1};
  EXPECT_THAT(
      CheckSyncCounts(spec, counts),
      StatusIs(absl::StatusCode::kFailedPrecondition, HasSubstr("btrfs")));
}

// Only the syncfs arm may write back client data: in the commit arm a
// writeback of the backing BDI or of a client inode means unrelated data was
// written, the thing arm C must not do.
TEST(SyncTraceTest, RejectsClientWritebackInBtrfsCommitArm) {
  auto spec = Case(SyncFilesystem::kBtrfs, kDirectories, SyncArm::kCommit);
  EXPECT_THAT(
      ParseSyncTrace(
          "run-100 [000] .... 1: tracing_mark_write: sync_begin\n"
          "worker-20 [000] .... 2: writeback_start: bdi 254:16: reason=sync "
          "cgroup_ino=1\nrun-100 [000] .... 3: tracing_mark_write: "
          "sync_end\n",
          spec, "254:16"),
      StatusIs(absl::StatusCode::kFailedPrecondition,
               HasSubstr("unexpected backing writeback_start at trace line "
                         "2")));
  EXPECT_THAT(ParseSyncTrace(
                  "run-100 [000] .... 1: tracing_mark_write: sync_begin\n"
                  "worker-20 [000] .... 2: writeback_single_inode: bdi 254:16: "
                  "ino=257 wrote=1\nrun-100 [000] .... 3: tracing_mark_write: "
                  "sync_end\n",
                  spec, "254:16"),
              StatusIs(absl::StatusCode::kFailedPrecondition,
                       HasSubstr("client writeback at trace line 2")));
}

// The commit arm issues btrfs ioctls (fs/btrfs/ioctl.c:3090,
// btrfs_ioctl_start_sync, Linux v6.18): on ext4 or xfs it is a caller bug,
// and the count rules refuse it before judging any count.
TEST(SyncCountsTest, CommitArmIsBtrfsOnly) {
  SyncCounts ext4{.bios = {.preflush = 1, .fua = 1}, .commits = 1};
  EXPECT_THAT(
      CheckSyncCounts(
          Case(SyncFilesystem::kExt4, kDirectories, SyncArm::kCommit), ext4),
      StatusIs(absl::StatusCode::kFailedPrecondition,
               HasSubstr("commit arm is btrfs-only")));
  SyncCounts xfs{.bios = {.preflush = 1, .fua = 1}, .forces = 2};
  EXPECT_THAT(
      CheckSyncCounts(
          Case(SyncFilesystem::kXfs, kDirectories, SyncArm::kCommit), xfs),
      StatusIs(absl::StatusCode::kFailedPrecondition,
               HasSubstr("commit arm is btrfs-only")));
}

// The btrfs-transacti kthread exists only on btrfs: a bio carrying its comm
// in another filesystem's window is background work, commit arm or not.
TEST(SyncTraceTest, RejectsBtrfsTransactiBiosOutsideBtrfs) {
  for (auto filesystem : {SyncFilesystem::kExt4, SyncFilesystem::kXfs}) {
    auto spec = Case(filesystem, kDirectories, SyncArm::kCommit);
    EXPECT_THAT(
        ParseSyncTrace(
            "run-100 [000] .... 1: tracing_mark_write: sync_begin\n"
            "btrfs-trans [000] .... 2: block_bio_queue: 254,16 WM 0 + 8 "
            "[btrfs-transacti]\n"
            "run-100 [000] .... 3: tracing_mark_write: sync_end\n",
            spec, "254:16"),
        StatusIs(absl::StatusCode::kFailedPrecondition,
                 HasSubstr("background kthread at trace line 2")));
  }
}

TEST(SyncTraceTest, CountsBtrfsLogSyncsFromTheDynamicProbe) {
  auto spec = Case(SyncFilesystem::kBtrfs, 2);
  std::string trace =
      "run-100 [000] .... 1: tracing_mark_write: sync_begin\n"
      "run-100 [000] .... 2: sp_sync_log: (btrfs_sync_log+0x0/0xb67)\n"
      "run-100 [000] .... 3: block_bio_queue: 254,16 FWS 0 + 0 [run]\n"
      "run-100 [000] .... 4: block_bio_queue: 254,16 WFSM 0 + 8 [run]\n"
      "run-100 [000] .... 5: tracing_mark_write: first_done\n"
      "run-100 [000] .... 6: sp_sync_log: (btrfs_sync_log+0x0/0xb67)\n"
      "run-100 [000] .... 7: block_bio_queue: 254,16 FWS 0 + 0 [run]\n"
      "run-100 [000] .... 8: block_bio_queue: 254,16 WFSM 0 + 8 [run]\n"
      "run-100 [000] .... 9: tracing_mark_write: sync_end\n";
  auto result = ParseSyncTrace(trace, spec, "254:16");
  EXPECT_THAT(result, IsOk());
  if (!result.ok()) return;
  EXPECT_EQ(result->log_syncs, 2);
  EXPECT_EQ(result->bios.preflush, 2);
  EXPECT_EQ(result->bios.fua, 2);
  EXPECT_EQ(result->full_commits, 0);
  EXPECT_EQ(result->transaction_events, 0);
}

// A nonzero return of btrfs_commit_transaction is an aborted commit
// (fs/btrfs/transaction.c:2611, btrfs_commit_transaction, Linux v6.18;
// cleanup_transaction call); a run
// reporting a count across one must fail.
TEST(SyncTraceTest, RejectsAnAbortedBtrfsCommitAtItsLine) {
  auto spec = Case(SyncFilesystem::kBtrfs, 2);
  std::string trace =
      "run-100 [000] .... 1: tracing_mark_write: sync_begin\n"
      "run-100 [000] .... 2: sp_sync_log: (btrfs_sync_log+0x0/0xb67)\n"
      "run-100 [000] .... 3: sp_commit: (0xffffffffc0083f24 <- "
      "btrfs_commit_transaction+0x0/0xd5e) ret=-5\n";
  EXPECT_THAT(ParseSyncTrace(trace, spec, "254:16"),
              StatusIs(absl::StatusCode::kFailedPrecondition,
                       HasSubstr("aborted at trace line 3")));
}

// One completed commit of the syncfs arm: the static tracepoint and a
// zero-return probe, one barrier pair, the client pages written back.
TEST(SyncTraceTest, ParsesBtrfsSyncfsCommitFromProbeAndTracepoint) {
  auto spec = Case(SyncFilesystem::kBtrfs, 1, SyncArm::kSyncfs);
  std::string trace =
      "run-100 [000] .... 1: tracing_mark_write: sync_begin\n"
      "worker-20 [000] .... 2: writeback_single_inode: bdi 254:16: ino=99 "
      "wrote=1024\n"
      "run-100 [000] .... 3: block_bio_queue: 254,16 WS 0 + 8192 "
      "[kworker/u2:0]\n"
      "run-100 [000] .... 4: btrfs_transaction_commit: "
      "5a3f95c7-0000-0000-0000-000000000000: root=5(ROOT_TREE) gen=9\n"
      "run-100 [000] .... 5: sp_commit: (0xffffffffc0083f24 <- "
      "btrfs_commit_transaction+0x0/0xd5e) ret=0\n"
      "run-100 [000] .... 6: block_bio_queue: 254,16 FWS 0 + 0 [run]\n"
      "run-100 [000] .... 7: block_bio_queue: 254,16 WFSM 0 + 8 [run]\n"
      "run-100 [000] .... 8: tracing_mark_write: sync_end\n";
  auto result = ParseSyncTrace(trace, spec, "254:16");
  EXPECT_THAT(result, IsOk());
  if (!result.ok()) return;
  EXPECT_EQ(result->full_commits, 1);
  EXPECT_EQ(result->transaction_events, 1);
  EXPECT_EQ(result->log_syncs, 0);
  EXPECT_EQ(result->bios.preflush, 1);
  EXPECT_EQ(result->bios.fua, 1);
  EXPECT_EQ(result->pages, kPages);
}

// Intra-directory unlink and rename: fsync(dir_fd) logs the directory to the
// tree-log rather than forcing a full commit (fs/btrfs/tree-log.c:7813-7814,
// btrfs_record_unlink_dir, Linux v6.18).
TEST(SyncTraceTest, ParsesBtrfsUnlinkRenameLogSyncs) {
  auto spec = Case(SyncFilesystem::kBtrfs, 2, SyncArm::kFsync, true);
  std::string trace =
      "run-100 [000] .... 1: tracing_mark_write: sync_begin\n"
      "run-100 [000] .... 2: sp_sync_log: (btrfs_sync_log+0x0/0xb67)\n"
      "run-100 [000] .... 3: block_bio_queue: 254,16 FWS 0 + 0 [run]\n"
      "run-100 [000] .... 4: block_bio_queue: 254,16 WFSM 0 + 8 [run]\n"
      "run-100 [000] .... 5: tracing_mark_write: first_done\n"
      "run-100 [000] .... 6: sp_sync_log: (btrfs_sync_log+0x0/0xb67)\n"
      "run-100 [000] .... 7: block_bio_queue: 254,16 FWS 0 + 0 [run]\n"
      "run-100 [000] .... 8: block_bio_queue: 254,16 WFSM 0 + 8 [run]\n"
      "run-100 [000] .... 9: tracing_mark_write: sync_end\n";
  auto result = ParseSyncTrace(trace, spec, "254:16");
  EXPECT_THAT(result, IsOk());
  if (!result.ok()) return;
  EXPECT_EQ(result->full_commits, 0);
  EXPECT_EQ(result->transaction_events, 0);
  EXPECT_EQ(result->log_syncs, 2);
  EXPECT_EQ(result->bios.preflush, 2);
  EXPECT_EQ(result->bios.fua, 2);
}

TEST(SyncTraceTest, RejectsDynamicBtrfsEventsBeforeTheWindow) {
  auto spec = Case(SyncFilesystem::kBtrfs);
  for (std::string_view event :
       {"sp_sync_log: (btrfs_sync_log+0x0/0xb67)",
        "sp_commit: (0xffffffffc0083f24 <- btrfs_commit_transaction+0x0/0xd5e)"
        " ret=0"}) {
    std::string trace =
        absl::StrCat("worker-20 [000] .... 1: ", event,
                     "\nrun-100 [000] .... 2: tracing_mark_write: sync_begin\n",
                     "run-100 [000] .... 3: tracing_mark_write: sync_end\n");
    EXPECT_THAT(ParseSyncTrace(trace, spec, "254:16"),
                StatusIs(absl::StatusCode::kFailedPrecondition,
                         HasSubstr("pre-sync leakage at trace line 1")))
        << event;
  }
}

TEST(SyncTraceTest, RejectsAMalformedCommitProbePayload) {
  auto spec = Case(SyncFilesystem::kBtrfs, 1, SyncArm::kSyncfs);
  EXPECT_THAT(
      ParseSyncTrace("run-100 [000] .... 1: tracing_mark_write: sync_begin\n"
                     "run-100 [000] .... 2: sp_commit: (0x0 <- "
                     "btrfs_commit_transaction+0x0/0xd5e) ret=oops\n",
                     spec, "254:16"),
      StatusIs(absl::StatusCode::kInvalidArgument, HasSubstr("ret")));
  EXPECT_THAT(
      ParseSyncTrace("run-100 [000] .... 1: tracing_mark_write: sync_begin\n"
                     "run-100 [000] .... 2: sp_commit: (0x0 <- "
                     "btrfs_commit_transaction+0x0/0xd5e)\n",
                     spec, "254:16"),
      StatusIs(absl::StatusCode::kInvalidArgument, HasSubstr("ret")));
}

// Btrfs btree_inode (ino=1) writes metadata extent buffers during syncfs; only
// user file inodes (ino >= 256) count towards client writeback.
TEST(SyncTraceTest, IgnoresBtrfsBtreeInodeWritebackInClientPageCount) {
  auto spec = Case(SyncFilesystem::kBtrfs, 1, SyncArm::kSyncfs);
  std::string trace =
      "run-100 [000] .... 1: tracing_mark_write: sync_begin\n"
      "worker-20 [000] .... 2: writeback_single_inode: bdi btrfs-3: ino=1 "
      "wrote=4\n"
      "worker-20 [000] .... 3: writeback_single_inode: bdi btrfs-3: ino=257 "
      "wrote=1024\n"
      "run-100 [000] .... 4: block_bio_queue: 254,16 WS 0 + 8192 [run]\n"
      "run-100 [000] .... 5: btrfs_transaction_commit: root=1 gen=10\n"
      "run-100 [000] .... 6: sp_commit: (sync_filesystem+0x7d <- "
      "btrfs_commit_transaction) ret=0\n"
      "run-100 [000] .... 7: block_bio_queue: 254,16 FWS 0 + 0 [run]\n"
      "run-100 [000] .... 8: block_bio_queue: 254,16 WFSM 0 + 8 [run]\n"
      "run-100 [000] .... 9: tracing_mark_write: sync_end\n";
  auto result = ParseSyncTrace(trace, spec, "btrfs-3");
  EXPECT_THAT(result, IsOk());
  if (result.ok()) {
    EXPECT_EQ(result->pages, kPages);
    EXPECT_EQ(result->full_commits, 1);
  }
}

TEST(SyncCountsTest, EqualityExcludesReportedCountsButIncludesExactCounts) {
  auto spec = Case(SyncFilesystem::kExt4, 1, SyncArm::kSyncfs);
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
      ParseSyncTrace("broken", spec, "254:16"),
      StatusIs(absl::StatusCode::kInvalidArgument, HasSubstr("trace header")));
  EXPECT_THAT(
      ParseSyncTrace("run-100 [000] .... 1: broken", spec, "254:16"),
      StatusIs(absl::StatusCode::kInvalidArgument, HasSubstr("trace event")));
  for (std::string_view marker : {"first_done", "sync_end", "unknown"}) {
    EXPECT_THAT(
        ParseSyncTrace(
            absl::StrCat("run-100 [000] .... 1: tracing_mark_write: ", marker),
            spec, "254:16"),
        StatusIs(absl::StatusCode::kFailedPrecondition,
                 HasSubstr("invalid window marker at trace line 1")));
  }
}

// BdiName: non-btrfs is the disk's major:minor; btrfs is the basename of
// /sys/fs/btrfs/<uuid>/bdi (fs/btrfs/sysfs.c:2375, btrfs_sysfs_add_mounted,
// Linux v6.18), and a btrfs disk with no such BDI fails closed.
TEST(BdiNameTest, NonBtrfsIsMajorMinor) {
  EXPECT_THAT(BdiName(SyncFilesystem::kExt4, 253, 16), IsOkAndHolds("253:16"));
  EXPECT_THAT(BdiName(SyncFilesystem::kXfs, 254, 32), IsOkAndHolds("254:32"));
}

TEST(BdiNameTest, BtrfsReadsTheBdiSymlinkAndFailsClosedWithoutOne) {
  std::string sysfs = absl::StrCat(TestTmp(), "/btrfs_sysfs");
  absl::Cleanup cleanup = [sysfs] { RemoveAll(sysfs); };
  EXPECT_THAT(BackingMkdirat(DirFd::kCwd, sysfs, 0755), IsOk());
  EXPECT_THAT(
      BdiName(SyncFilesystem::kBtrfs, 253, 16, sysfs),
      StatusIs(absl::StatusCode::kFailedPrecondition, HasSubstr("BDI")));
  EXPECT_THAT(
      BdiName(SyncFilesystem::kBtrfs, 253, 16, absl::StrCat(sysfs, "/missing")),
      StatusIs(absl::StatusCode::kFailedPrecondition, HasSubstr("BDI")));
  // features is a plain directory, not a filesystem
  // (fs/btrfs/sysfs.c:2707, btrfs_init_sysfs, Linux v6.18).
  EXPECT_THAT(
      BackingMkdirat(DirFd::kCwd, absl::StrCat(sysfs, "/features"), 0755),
      IsOk());
  std::string uuid = "5a3f95c7-0000-0000-0000-000000000000";
  EXPECT_THAT(BackingMkdirat(DirFd::kCwd, absl::StrCat(sysfs, "/", uuid), 0755),
              IsOk());
  EXPECT_THAT(
      BdiName(SyncFilesystem::kBtrfs, 253, 16, sysfs),
      StatusIs(absl::StatusCode::kFailedPrecondition, HasSubstr("BDI")));
  EXPECT_THAT(BackingSymlinkat("/sys/class/bdi/btrfs-3", DirFd::kCwd,
                               absl::StrCat(sysfs, "/", uuid, "/bdi")),
              IsOk());
  EXPECT_THAT(BdiName(SyncFilesystem::kBtrfs, 253, 16, sysfs),
              IsOkAndHolds("btrfs-3"));
}

SyncCase FileCase(SyncShape shape, SyncState state, size_t files,
                  SyncArm arm = SyncArm::kFsync,
                  SyncFilesystem filesystem = SyncFilesystem::kExt4) {
  return {.filesystem = filesystem,
          .directories = 0,
          .client_pages = 0,
          .arm = arm,
          .unlink_rename = false,
          .shape = shape,
          .state = state,
          .files = files};
}

TEST(TraceLineTest, SplitsTheNameFromThePayloadAndReadsNumbers) {
  auto line = ParseTraceLine(
      "kjournald2-80 [000] ..... 12: jbd2_end_commit: dev 254,16 "
      "transaction 7 sync 0 head 5");
  ASSERT_THAT(line, IsOk());
  EXPECT_EQ(line->name, "jbd2_end_commit");
  EXPECT_THAT(TraceNumber(line->payload, "transaction"), IsOkAndHolds(7));
  EXPECT_THAT(TraceNumber(line->payload, "head"), IsOkAndHolds(5));
  EXPECT_THAT(TraceNumber(line->payload, "tid"),
              StatusIs(absl::StatusCode::kInvalidArgument, HasSubstr("tid")));
  EXPECT_THAT(ParseTraceLine("no header"),
              StatusIs(absl::StatusCode::kInvalidArgument));
}

TEST(SyncTraceTest, FileShapesAllowIoAfterTheFirstFsyncAndItsWorkers) {
  auto spec = FileCase(SyncShape::kNewFiles, SyncState::kRightAfter, 2);
  auto result = ParseSyncTrace(
      "run-100 [000] .... 1: tracing_mark_write: sync_begin\n"
      "run-100 [000] .... 2: block_bio_queue: 254,16 WS 0 + 8 [run]\n"
      "worker-20 [000] .... 3: workqueue_execute_start: work struct 0: "
      "function ext4_end_io_rsv_work\n"
      "run-100 [000] .... 4: block_bio_queue: 254,16 FWFSM 8 + 8 [run]\n"
      "run-100 [000] .... 5: block_bio_queue: 254,16 R 64 + 8 [run]\n"
      "run-100 [000] .... 6: block_bio_queue: 254,16 RM 72 + 16 [run]\n"
      "run-100 [000] .... 7: tracing_mark_write: sync_end\n",
      spec, "254:16");
  ASSERT_THAT(result, IsOk());
  EXPECT_EQ(result->bios.data_sectors, 8);
  EXPECT_EQ(result->bios.meta_sectors, 8);
  EXPECT_EQ(result->bios.read_bios, 2);
  EXPECT_EQ(result->bios.read_sectors, 24);
}

TEST(SyncCountsTest, NewFilesWriteTheirPagesRightAfterAndNothingAfterward) {
  auto spec =
      FileCase(SyncShape::kNewFiles, SyncState::kRightAfter, kDirectories);
  SyncCounts counts{.bios = {.data_sectors = kFilePages * kPageSectors}};
  EXPECT_THAT(CheckSyncCounts(spec, counts), IsOk());
  counts.bios.data_sectors += 1;
  EXPECT_THAT(
      CheckSyncCounts(spec, counts),
      StatusIs(absl::StatusCode::kFailedPrecondition, HasSubstr("data")));
  // Written back: the window writes no page.
  spec.state = SyncState::kWrittenBack;
  EXPECT_THAT(
      CheckSyncCounts(spec, counts),
      StatusIs(absl::StatusCode::kFailedPrecondition, HasSubstr("data")));
  counts.bios.data_sectors = 0;
  EXPECT_THAT(CheckSyncCounts(spec, counts), IsOk());
  counts.pages = 1;
  EXPECT_THAT(
      CheckSyncCounts(spec, counts),
      StatusIs(absl::StatusCode::kFailedPrecondition, HasSubstr("pages")));
}

TEST(SyncCountsTest, SyncfsWritesBackNewFilesThroughWritebackPages) {
  auto spec = FileCase(SyncShape::kNewFiles, SyncState::kRightAfter,
                       kDirectories, SyncArm::kSyncfs);
  SyncCounts counts{.bios = {.data_sectors = kFilePages * kPageSectors},
                    .pages = kFilePages};
  EXPECT_THAT(CheckSyncCounts(spec, counts), IsOk());
  counts.pages = 0;
  EXPECT_THAT(
      CheckSyncCounts(spec, counts),
      StatusIs(absl::StatusCode::kFailedPrecondition, HasSubstr("pages")));
}

TEST(SyncCountsTest, AChmodDirtiesNoPageInEitherState) {
  for (SyncState state : {SyncState::kRightAfter, SyncState::kWrittenBack}) {
    auto spec = FileCase(SyncShape::kChmodFiles, state, kDirectories);
    EXPECT_THAT(CheckSyncCounts(spec, {}), IsOk());
    EXPECT_THAT(
        CheckSyncCounts(spec, {.bios = {.data_sectors = kPageSectors}}),
        StatusIs(absl::StatusCode::kFailedPrecondition, HasSubstr("data")));
  }
}

TEST(SyncCountsTest, DirectoriesWrittenBackOwnNoClientPage) {
  auto spec = Case(SyncFilesystem::kExt4, kDirectories, SyncArm::kSyncfs);
  spec.state = SyncState::kWrittenBack;
  EXPECT_THAT(CheckSyncCounts(spec, {}), IsOk());
  EXPECT_THAT(
      CheckSyncCounts(
          spec, {.bios = {.data_sectors = kDataSectors}, .pages = kPages}),
      StatusIs(absl::StatusCode::kFailedPrecondition, HasSubstr("data")));
}

TEST(SyncTraceTest, TheCommitThreadsBiosBelongToEveryBtrfsCommitArm) {
  for (SyncArm arm : {SyncArm::kCommit, SyncArm::kRangeCommitFsyncCommit,
                      SyncArm::kFsyncThenCommit}) {
    auto spec = FileCase(SyncShape::kNewFiles, SyncState::kRightAfter, 1, arm,
                         SyncFilesystem::kBtrfs);
    EXPECT_THAT(
        ParseSyncTrace("run-100 [000] .... 1: tracing_mark_write: sync_begin\n"
                       "t-20 [000] .... 2: block_bio_queue: 254,16 WSM 0 + 8 "
                       "[btrfs-transacti]\n"
                       "run-100 [000] .... 3: tracing_mark_write: sync_end\n",
                       spec, "btrfs"),
        IsOk())
        << static_cast<int>(arm);
  }
  // And no other arm may see it.
  for (SyncArm arm :
       {SyncArm::kFsync, SyncArm::kSyncfs, SyncArm::kRangeThenRoot}) {
    auto spec = FileCase(SyncShape::kNewFiles, SyncState::kRightAfter, 1, arm,
                         SyncFilesystem::kBtrfs);
    EXPECT_THAT(
        ParseSyncTrace("run-100 [000] .... 1: tracing_mark_write: sync_begin\n"
                       "t-20 [000] .... 2: block_bio_queue: 254,16 WSM 0 + 8 "
                       "[btrfs-transacti]\n"
                       "run-100 [000] .... 3: tracing_mark_write: sync_end\n",
                       spec, "btrfs"),
        StatusIs(absl::StatusCode::kFailedPrecondition,
                 HasSubstr("background kthread")))
        << static_cast<int>(arm);
  }
}

TEST(SyncCountsTest, TheCommitPairArmsAreBtrfsOnly) {
  for (SyncArm arm : {SyncArm::kCommit, SyncArm::kRangeCommitFsyncCommit,
                      SyncArm::kFsyncThenCommit}) {
    EXPECT_THAT(
        CheckSyncCounts(
            FileCase(SyncShape::kNewFiles, SyncState::kRightAfter, 1, arm), {}),
        StatusIs(absl::StatusCode::kFailedPrecondition,
                 HasSubstr("btrfs-only")))
        << static_cast<int>(arm);
  }
}

TEST(SyncTraceTest, WhatFollowsTheLastStartIsCountedApart) {
  auto spec = FileCase(SyncShape::kNewFiles, SyncState::kRightAfter, 1,
                       SyncArm::kFsyncThenCommit, SyncFilesystem::kBtrfs);
  auto result = ParseSyncTrace(
      "run-100 [000] .... 1: tracing_mark_write: sync_begin\n"
      "t-20 [000] .... 2: block_bio_queue: 254,16 WS 0 + 8 [run]\n"
      "run-100 [000] .... 3: tracing_mark_write: sync_last_start\n"
      "t-20 [000] .... 4: block_bio_queue: 254,16 FWFSM 8 + 16 "
      "[btrfs-transacti]\n"
      "t-20 [000] .... 5: block_bio_queue: 254,16 R 64 + 8 [run]\n"
      "run-100 [000] .... 6: tracing_mark_write: sync_end\n",
      spec, "btrfs");
  ASSERT_THAT(result, IsOk());
  EXPECT_EQ(result->bios.data_sectors, 8);
  EXPECT_EQ(result->bios.meta_sectors, 0);
  EXPECT_EQ(result->bios.preflush, 0);
  EXPECT_EQ(result->after.meta_sectors, 16);
  EXPECT_EQ(result->after.preflush, 1);
  EXPECT_EQ(result->after.fua, 1);
  EXPECT_EQ(result->after.read_bios, 1);
  // A second marker, or one outside the window, is refused.
  EXPECT_THAT(ParseSyncTrace(
                  "run-100 [000] .... 1: tracing_mark_write: sync_begin\n"
                  "run-100 [000] .... 2: tracing_mark_write: sync_last_start\n"
                  "run-100 [000] .... 3: tracing_mark_write: sync_last_start\n"
                  "run-100 [000] .... 4: tracing_mark_write: sync_end\n",
                  spec, "btrfs"),
              StatusIs(absl::StatusCode::kFailedPrecondition,
                       HasSubstr("invalid window marker")));
}

TEST(SyncCountsTest, TheCommitAloneIsNotJudgedOnTheDataOfNewFiles) {
  auto spec = FileCase(SyncShape::kNewFiles, SyncState::kRightAfter,
                       kDirectories, SyncArm::kCommit, SyncFilesystem::kBtrfs);
  EXPECT_THAT(CheckSyncCounts(spec, {}), IsOk());
  spec.arm = SyncArm::kFsyncThenCommit;
  EXPECT_THAT(
      CheckSyncCounts(spec, {}),
      StatusIs(absl::StatusCode::kFailedPrecondition, HasSubstr("data")));
}

TEST(SyncTraceTest, AFileShapeAllowsOrderedCompletionAndWritebackWork) {
  // What a directory shape refuses (btrfs's ordered completion, a flusher
  // page count) a file's own fsync does: the page is written through the
  // filesystem's writeback and completed by its worker.
  auto spec = FileCase(SyncShape::kNewFiles, SyncState::kRightAfter, 1,
                       SyncArm::kFsync, SyncFilesystem::kBtrfs);
  std::string trace =
      "run-100 [000] .... 1: tracing_mark_write: sync_begin\n"
      "w-20 [000] .... 2: btrfs_work_sched: work=0 finish_ordered_fn\n"
      "w-20 [000] .... 3: writeback_single_inode: bdi btrfs-1: ino=300 "
      "wrote=3\n"
      "run-100 [000] .... 4: tracing_mark_write: sync_end\n";
  auto result = ParseSyncTrace(trace, spec, "btrfs-1");
  ASSERT_THAT(result, IsOk());
  EXPECT_EQ(result->pages, 3);
  spec.shape = SyncShape::kDirectories;
  spec.directories = 1;
  EXPECT_THAT(
      ParseSyncTrace(trace, spec, "btrfs-1"),
      StatusIs(absl::StatusCode::kFailedPrecondition, HasSubstr("line 2")));
}

TEST(SyncTraceTest, AFileShapesFsyncMayFallBackToAFullCommit) {
  std::string trace =
      "run-100 [000] .... 1: tracing_mark_write: sync_begin\n"
      "run-100 [000] .... 2: btrfs_transaction_commit: gen=7\n"
      "run-100 [000] .... 3: tracing_mark_write: sync_end\n";
  auto spec = FileCase(SyncShape::kNewFiles, SyncState::kRightAfter, 1,
                       SyncArm::kFsync, SyncFilesystem::kBtrfs);
  auto result = ParseSyncTrace(trace, spec, "btrfs-1");
  ASSERT_THAT(result, IsOk());
  EXPECT_EQ(result->transaction_events, 1);
  // A directory's fsync of arm A may not (CheckTransaction).
  spec.shape = SyncShape::kDirectories;
  spec.directories = 1;
  EXPECT_THAT(
      ParseSyncTrace(trace, spec, "btrfs-1"),
      StatusIs(absl::StatusCode::kFailedPrecondition, HasSubstr("line 2")));
}

TEST(SyncTraceTest, TheCountRulesOfADirectoryAreForRightAfterOnly) {
  // No commit at all: refused right after the change, fine after writeback
  // (an fsync of a clean directory commits nothing).
  std::string trace =
      "run-100 [000] .... 1: tracing_mark_write: sync_begin\n"
      "run-100 [000] .... 2: tracing_mark_write: first_done\n"
      "run-100 [000] .... 3: tracing_mark_write: sync_end\n";
  auto spec = Case(SyncFilesystem::kExt4);
  EXPECT_THAT(ParseSyncTrace(trace, spec, "254:16"),
              StatusIs(absl::StatusCode::kFailedPrecondition,
                       HasSubstr("ext4 commit")));
  spec.state = SyncState::kWrittenBack;
  EXPECT_THAT(ParseSyncTrace(trace, spec, "254:16"), IsOk());
}

TEST(AilItemsTest, AnItemIsThereFromItsInsertOrMoveToItsDelete) {
  AilItems items;
  auto event = [&](std::string_view line) {
    auto parsed = ParseTraceLine(line);
    ASSERT_THAT(parsed, IsOk());
    items.Consume(*parsed);
  };
  event(
      "k-1 [000] ..... 1: xfs_ail_insert: dev 254:16 lip 00000000aa old lsn "
      "0/0 new lsn 1/2 type XFS_LI_INODE flags IN_AIL");
  // One that was there before the trace began.
  event(
      "k-1 [000] ..... 2: xfs_ail_move: dev 254:16 lip 00000000bb old lsn 1/1 "
      "new lsn 1/2 type XFS_LI_BUF flags IN_AIL");
  event(
      "k-1 [000] ..... 3: xfs_ail_move: dev 254:16 lip 00000000aa old lsn 1/2 "
      "new lsn 1/3 type XFS_LI_INODE flags IN_AIL");
  EXPECT_EQ(items.Count(), 2);
  // To be pushed is not to be written.
  event(
      "k-1 [000] ..... 4: xfs_ail_push: dev 254:16 lip 00000000aa lsn 1/3 "
      "type XFS_LI_INODE flags IN_AIL");
  event("k-1 [000] ..... 5: block_bio_queue: 254,16 W 8 + 8 [xfsaild/vdb]");
  EXPECT_EQ(items.Count(), 2);
  event(
      "k-1 [000] ..... 6: xfs_ail_delete: dev 254:16 lip 00000000aa old lsn "
      "1/2 new lsn 1/3 type XFS_LI_INODE flags IN_AIL");
  EXPECT_EQ(items.Count(), 1);
  event(
      "k-1 [000] ..... 7: xfs_ail_delete: dev 254:16 lip 00000000bb old lsn "
      "1/2 new lsn 1/2 type XFS_LI_BUF flags IN_AIL");
  EXPECT_EQ(items.Count(), 0);
}

TEST(QueuedWorkTest, BtrfsWorkIsPendingFromItsQueueingToItsEnd) {
  QueuedWork work;
  auto event = [&](std::string_view line) {
    auto parsed = ParseTraceLine(line);
    ASSERT_THAT(parsed, IsOk());
    work.Consume(*parsed);
  };
  EXPECT_TRUE(work.Empty());
  event(
      "k-1 [000] d.h.. 1: workqueue_queue_work: work struct=00000000aa "
      "function=simple_end_io_work workqueue=btrfs-endio req_cpu=2 cpu=-1");
  // Another subsystem's work is not btrfs's.
  event(
      "k-1 [000] d.h.. 2: workqueue_queue_work: work struct=00000000bb "
      "function=wb_workfn workqueue=writeback req_cpu=2 cpu=-1");
  EXPECT_FALSE(work.Empty());
  // Starting it is not ending it: the ordered completion it queues in turn
  // is pending too.
  event(
      "k-1 [000] ..... 3: workqueue_execute_start: work struct 00000000aa: "
      "function simple_end_io_work");
  event(
      "k-1 [000] d.... 4: workqueue_queue_work: work struct=00000000cc "
      "function=btrfs_work_helper workqueue=btrfs-endio-write req_cpu=2 "
      "cpu=-1");
  event(
      "k-1 [000] ..... 5: workqueue_execute_end: work struct 00000000aa: "
      "function simple_end_io_work");
  EXPECT_FALSE(work.Empty());
  event(
      "k-1 [000] ..... 6: workqueue_execute_end: work struct 00000000cc: "
      "function btrfs_work_helper");
  EXPECT_TRUE(work.Empty());
}

TEST(DropTest, ADropFreesAtLeastAnInodePerFile) {
  EXPECT_THAT(CheckDropFell(1000, 900, 100), IsOk());
  EXPECT_THAT(CheckDropFell(1000, 100, 100), IsOk());
  // One freed inode does not prove that every file's was dropped.
  EXPECT_THAT(CheckDropFell(1000, 999, 100),
              StatusIs(absl::StatusCode::kFailedPrecondition,
                       HasSubstr("freed 1 inodes")));
  EXPECT_THAT(CheckDropFell(1000, 1001, 1),
              StatusIs(absl::StatusCode::kFailedPrecondition,
                       HasSubstr("freed 0 inodes")));
}

TEST(IdenticalWordTest, YesAndNoNeedAllTheRuns) {
  EXPECT_EQ(IdenticalWord(3, 3, true), "yes");
  EXPECT_EQ(IdenticalWord(3, 3, false), "no");
  EXPECT_EQ(IdenticalWord(1, 3, true), "1 of 3 runs");
  EXPECT_EQ(IdenticalWord(2, 3, false), "2 of 3 runs");
  EXPECT_EQ(IdenticalWord(0, 3, true), "no-run");
}

TEST(SyncCountsTest, ATimerCommitInAWrittenBackExt4WindowIsRefused) {
  auto spec = FileCase(SyncShape::kNewFiles, SyncState::kWrittenBack,
                       kDirectories, SyncArm::kRangeThenRoot);
  EXPECT_THAT(CheckSyncCounts(spec, {}), IsOk());
  EXPECT_THAT(CheckSyncCounts(spec, {.commits = 1}),
              StatusIs(absl::StatusCode::kFailedPrecondition,
                       HasSubstr("jbd2 commit")));
  // Right after the change a commit is the arm's own.
  spec.state = SyncState::kRightAfter;
  EXPECT_THAT(
      CheckSyncCounts(spec, {.bios = {.data_sectors = 800}, .commits = 1}),
      IsOk());
}

}  // namespace
}  // namespace dcfs
