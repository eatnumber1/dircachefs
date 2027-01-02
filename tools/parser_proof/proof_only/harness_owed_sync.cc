// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The sync that a fresh database owes (dcfs/backing.cc:SyncIfOwed, as it is,
// in the start that calls it, InitRoot), for crux-llvm, over the stubs of the
// calls that make changes durable (durable_stubs.cc) and of what a start reads
// and records (first_start_stubs.cc).
//
// Proved, whatever fails, and though the filesystem may stop, go read-only or
// be remounted before any call:
// - nothing is recorded of the source while the database owes the sync;
// - the debt goes only once all that the source held is on its disk, but for
//   the cases below, and by a commit that is synced itself;
// - a start whose sync failed fails, and leaves the debt; one that succeeds has
//   none left;
// - a start that owes nothing makes no sync;
// - a new cache is read again after the next boot if its filesystem said that a
//   write may have failed before, and only then (cache_state.made_on_boot);
// - a start fails whose source is a directory that dcfs was told it cannot keep
//   the names of (WhyNamesCannotBeKept).
//
// The debt goes with less on the disk for a source that is read-only as the
// run starts (row F3163); and for one that failed with no call saying so, or
// where an earlier sync was told of a block that could not be written. Of these
// two the cache is read again after the next boot, but on a filesystem that has
// no way to say so (tells_of_failed_writes) or gave no answer.
//
// Not covered: what else the start reads of the source before (Probe); a source
// directory whose flags cannot be read (dcfs/backing_fault_test.cc); and that
// the sync goes to the source's own mount, because while a start runs the stubs
// take any descriptor for the root's (CheckRoot, RootStatx).

#include <type_traits>

#include "absl/random/random.h"
#include "absl/status/status.h"
#include "bedrock/fd.h"
#include "bedrock/sqlite.h"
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

void Prove() {
  AssertMayWaitForDisk();
  // Its first call was made: the time of that is not asked for again.
  Request state{.first_backing_call = "first"};
  DurableGhost &g = g_durable;
  FileDescriptor root;
  AnySource(root);
  g.starting = true;
  g.owed = Either("owed");
  g.attributes = Any64("attributes");
  g.flags = static_cast<int>(Any32("inode-flags"));
  g.has_casefold_directories = Either("has-casefold-directories");
  g.tells_of_failed_writes = Either("tells-of-failed-writes");
  // As AskHowToSync has them.
  Assume(g.tells_of_failed_writes ||
         g.scheme != SyncScheme::kOneCommitProvedLater);
  bool owed = g.owed;
  // StartRun's, of each cache that owes the sync.
  g.doubted = owed;
  bool data_error = g.data_error;

  Storage<sqlite3::Connection> db;
  Storage<std::remove_reference_t<decltype(Context::mounts)>> mounts;
  new (&mounts.value) std::remove_reference_t<decltype(Context::mounts)>();
  Storage<absl::BitGen> numbers;
  Storage<Context> ctx;
  new (&ctx.value)
      Context{.db = db.value, .mounts = mounts.value, .rng = numbers.value};
  // Startup finds it out before.
  ctx.value.source_read_only_at_start = Either("read-only-at-start");

  absl::Status answer = InitRoot(ctx.value, state, FileDescriptor());

  if (owed && !g.owed) {
    Check(!data_error, "data-error-unheard");
    bool untold = !g.tells_of_failed_writes || !g.answered;
    Check(g.debt_cleared_as_durable ||
              ((g.silent || g.told_before) && (g.doubted || untold)) ||
              ctx.value.source_read_only_at_start,
          "debt-cleared-not-durable");
    Check(g.doubted == g.failed_before, "doubted-otherwise");
  }
  if (g.syncfs_failed) {
    Check(g.owed, "debt-cleared-though-failed");
    Check(!answer.ok(), "started-though-failed");
  }
  if (!owed) Check(!g.syncfs_asked, "a-sync-not-owed");
  if (answer.ok()) Check(!g.owed && g.recorded, "started-with-the-debt");
  if (g.told_of_unkept_names) Check(!answer.ok(), "started-with-unkept-names");
#ifdef VACUITY_ACCEPT
  if (answer.ok() && owed) Check(false, "vacuity-accept");
#endif
#ifdef VACUITY_REFUSE
  if (!answer.ok() && owed && !g.owed) Check(false, "vacuity-refuse");
#endif
}

}  // namespace
}  // namespace dcfs

int main() {
  dcfs::Prove();
  return 0;
}
