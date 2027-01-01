// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What a sync point asks of the backing filesystem (dcfs/backing.cc:
// CheckStillRunning with RootAnswers and CanMakeDurable; CommitAll,
// StartCommit and FilesystemHasNotFailed; UnheardWriteError, each as it is),
// for crux-llvm, over the stubs of the calls that make changes durable
// (durable_stubs.cc). One run a question (the defines).
//
// Proved, whatever fails, and though the filesystem may stop, go read-only or
// be remounted before any call:
// - ASK, an object's fsync and then CheckStillRunning: where both succeed, what
//   the fsync was for is on the disk, of a filesystem that is synced object by
//   object. Of every filesystem, one that dcfs finds read-only is refused, also
//   one that has been so since the start; and a filesystem that runs, whose
//   calls all answer, is not;
// - COMMIT, CommitAll and then FilesystemHasNotFailed, of a filesystem with one
//   commit for all: where all that apply succeed, all is on the disk;
// - UNHEARD, UnheardWriteError: its answer is the descriptor's, OK only where
//   there is no error it has not heard of.
// An error is always the first failed call's.
//
// Success where not all is on the disk: a source that failed with no call
// saying so. Of an ext4 with a journal the rows wait for that reason until a
// later change proves the commit (SyncPoint::Proved); of a type that dcfs knows
// nothing of, the start warns (GenericWayWarning). And on the generic scheme
// one with a block that could not be written, of which an earlier sync was
// told: a failed fsync marks the row, which then stays (MarkSyncFailed).
//
// Not covered: that SyncPoint asks these in this order (dcfs/sync_point.cc);
// the written files of a btrfs, whose own fsync comes between the two.

#include <type_traits>

#include "absl/random/random.h"
#include "absl/status/status.h"
#include "bedrock/fd.h"
#include "bedrock/sqlite.h"
#include "bedrock/status.h"
#include "dcfs/backing.h"
#include "dcfs/backing_filesystem.h"
#include "dcfs/context.h"
#include "dcfs/testonly/assert_may_wait_for_disk.h"
#include "tools/parser_proof/durable_ghost.h"
#include "tools/parser_proof/io_ghost.h"

namespace dcfs {
namespace {

// A T that is never constructed, or never destroyed (harness_refresh_attrs.cc).
template <typename T>
union Storage {
  Storage() : none() {}
  Storage(const Storage &) = delete;
  Storage &operator=(const Storage &) = delete;
  Storage(Storage &&) = delete;
  Storage &operator=(Storage &&) = delete;
  ~Storage() {}
  char none;
  T value;
};

// The answer to the run's question.
absl::Status Ask(Context &ctx) {
  AssertMayWaitForDisk();
  // Its first call was made: the time of that is not asked for again.
  Request state{.first_backing_call = "first"};
  DurableGhost &g = g_durable;
#ifdef ASK
  if (!FsyncOfAnObject().ok()) Assume(false);
  absl::Status answer = CheckStillRunning(ctx, state);
  bool object_by_object = g.scheme == SyncScheme::kEachObject ||
                          g.scheme == SyncScheme::kEachObjectAndAsk;
  if (answer.ok()) {
    Check(!ctx.source_read_only_at_start, "running-though-read-only");
    if (object_by_object) {
      Check(g.durable || g.silent || g.told_before, "running-not-durable");
    }
  } else {
    Check(g.refused || g.found_read_only, "refused-though-running");
  }
  return answer;
#endif
#ifdef COMMIT
  Assume(g.scheme == SyncScheme::kOneCommit ||
         g.scheme == SyncScheme::kOneCommitProvedLater);
  absl::Status answer = CommitAll(ctx, state);
  if (answer.ok() && g.scheme == SyncScheme::kOneCommit) {
    answer = FilesystemHasNotFailed(ctx, state);
  }
  if (answer.ok()) Check(g.durable || g.silent, "commit-not-durable");
  return answer;
#endif
#ifdef UNHEARD
  g.unheard = Either("unheard");
  bool unheard = g.unheard;
  absl::Status answer = UnheardWriteError(ctx, state, *g.root);
  Check(answer.ok() || g.refused, "unheard-made-up");
  if (answer.ok()) Check(!unheard, "unheard-kept-quiet");
  return answer;
#endif
}

void Prove() {
  DurableGhost &g = g_durable;
  FileDescriptor root;
  AnySource(root);

  Storage<sqlite3::Connection> db;
  Storage<std::remove_reference_t<decltype(Context::mounts)>> mounts;
  Storage<absl::BitGen> numbers;
  Storage<Context> ctx;
  new (&ctx.value)
      Context{.db = db.value, .mounts = mounts.value, .rng = numbers.value};
  ctx.value.filesystem.sync_scheme = g.scheme;
  ctx.value.filesystem.syncfs_leaves_commits = g.syncfs_leaves_commits;
  ctx.value.syncfs_fails_if_stopped = g.syncfs_says_stopped;
  ctx.value.source_read_only_at_start = Either("read-only-at-start");

  absl::Status answer = Ask(ctx.value);

  if (g.refused) {
    Check(!answer.ok(), "answer-though-refused");
    Check(CarriedErrno(answer) == g.refusal, "answer-errno");
  }
#ifdef VACUITY_ACCEPT
  if (answer.ok()) Check(false, "vacuity-accept");
#endif
#ifdef VACUITY_REFUSE
  if (!answer.ok()) Check(false, "vacuity-refuse");
#endif
}

}  // namespace
}  // namespace dcfs

int main() {
  dcfs::Prove();
  return 0;
}
