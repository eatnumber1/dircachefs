// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The end of a run (dcfs/backing.cc: FinishRun, as it is, with
// WriterOutlivesTheStop), for crux-llvm, over the stubs of the cache's database
// (finish_stubs.cc).
//
// Proved, whatever fails:
// - the run is recorded as cleanly ended only if nothing can write any more
//   what a dirty row stands for: no file is open for writing, every hold has
//   its row, none is kept for a dead connection, and no hold has a mutation's
//   row beside it; also if the rows could not be read;
// - only after the failures that were heard are in their rows, by a commit that
//   is synced;
// - every commit of the run is on the disk then, also where a writer is left
//   and the record is not made, unless a call failed;
// - the row of the connection of a mount that is gone goes in that commit, so
//   with the record or not at all, and no other row does;
// - it answers with no error only if the run is recorded so, and with an error
//   then only if a call failed (a commit that fails may still be durable);
// - it is recorded so unless a call failed or a writer is left; and where it
//   answers with no error, no dirty row counts as known to be durable any more.
//
// Assumed: the run is not recorded as cleanly ended when the stop begins
// (StartRun's part).
//
// Not covered: what each statement does, which rows are listed among them; that
// a stop calls it last (dcfs/main.cc); the observer's calls; that no backing
// call is made, which nothing here has a stub for.

#include <cstdint>
#include <optional>
#include <type_traits>

#include "absl/container/flat_hash_set.h"
#include "absl/random/random.h"
#include "absl/status/status.h"
#include "bedrock/sqlite.h"
#include "dcfs/backing.h"
#include "dcfs/context.h"
#include "dcfs/metadata_cache.h"
#include "dcfs/testonly/assert_may_wait_for_disk.h"
#include "tools/parser_proof/cleared.h"
#include "tools/parser_proof/io_ghost.h"
#include "tools/parser_proof/proof_only/finish_ghost.h"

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

// chosen: concrete, since crux cannot follow a table's hash of any id.
constexpr InodeId kFile = 7;

// `finished` against what is recorded, after a stop where `writer_left`: dcfs
// knows of a file that may still be written.
void CheckEnd(const Context &ctx, const absl::Status &finished,
              bool writer_left) {
  writer_left = writer_left || g_finish.held_mutation_row;
  bool clean = g_finish.rows.clean;
  Check(!clean || !writer_left, "clean-with-a-writer");
  Check(clean ? finished.ok() || g_finish.failed : !finished.ok(), "answer");
  Check(clean || writer_left || g_finish.failed, "not-clean-for-nothing");
  Check(!finished.ok() || ctx.dirty.durable.empty(), "still-known-durable");
  Check(g_finish.synced || g_finish.failed, "left-unsynced");
}

void Prove() {
  AssertMayWaitForDisk();
  Storage<sqlite3::Connection> db;
  Storage<std::remove_reference_t<decltype(Context::mounts)>> mounts;
  Storage<absl::BitGen> numbers;
  Storage<Context> storage;
  new (Cleared(storage.value))
      Context{.db = db.value, .mounts = mounts.value, .rng = numbers.value};
  Context &ctx = storage.value;

  absl::flat_hash_set<int64_t> writers;
  absl::flat_hash_set<int64_t> unmarked;
  bool writer = Either("a-writer");
  bool unmarked_hold = Either("an-unmarked-hold");
  bool dead = Either("a-dead-connection");
  if (writer) writers.insert(kFile);
  if (unmarked_hold) unmarked.insert(kFile);
  if (dead) ctx.dead_held.insert(kFile);
  // (Neither is there in a program that serves nothing.)
  if (writer || Either("serves-writers")) ctx.open_for_write = &writers;
  if (unmarked_hold || Either("serves-holds")) ctx.unmarked_holds = &unmarked;
  if (Either("durable")) ctx.dirty.durable.emplace(kFile, DirtyNeeds::kWritten);

  g_finish.held_mutation_row = Either("held-mutation-row");
  g_finish.connection = Any32("connection");
  g_finish.rows.held_mount = Either("held-mount");
  bool held_mount = g_finish.rows.held_mount;
  std::optional<uint32_t> gone;
  if (Either("mount-gone")) gone = g_finish.connection;

  absl::Status finished = FinishRun(ctx, gone);

  CheckEnd(ctx, finished, /*writer_left=*/writer || unmarked_hold || dead);
  Check(g_finish.rows.held_mount ==
            (held_mount && !(g_finish.rows.clean && gone.has_value())),
        "held-mounts-row");
#ifdef VACUITY_ACCEPT
  if (finished.ok()) Check(false, "vacuity-accept");
#endif
#ifdef VACUITY_REFUSE
  if (!finished.ok() && !g_finish.failed) Check(false, "vacuity-refuse");
#endif
}

}  // namespace
}  // namespace dcfs

int main() {
  dcfs::Prove();
  return 0;
}
