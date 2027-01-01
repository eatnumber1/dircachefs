// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The edge of dcfs for the proof of the end of a run (harness_finish_run.cc):
// the cache's database. Each stub is the contract of the function it is linked
// over: any answer that it may give, failures included.

#include <cstdint>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/functional/function_ref.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/sqlite.h"
#include "dcfs/context.h"
#include "dcfs/metadata_cache.h"
#include "dcfs/migrate.h"
#include "tools/parser_proof/io_ghost.h"
#include "tools/parser_proof/proof_only/finish_ghost.h"

namespace dcfs {

FinishGhost g_finish;

namespace {

bool Fails(const void *absl_nonnull name) {
  if (!Either(name)) return false;
  g_finish.failed = true;
  return true;
}

}  // namespace

absl::Status RecordFailures(Context &) {
  if (Fails("record-failures")) return AnyErrno();
  g_finish.failures_recorded = true;
  return absl::OkStatus();
}

absl::StatusOr<std::vector<InodeId>> ListHeldMutationRows(Context &) {
  if (Fails("list-held")) return AnyErrno();
  constexpr InodeId kHeld = 7;  // chosen: any file
  return g_finish.held_mutation_row ? std::vector<InodeId>{kHeld}
                                    : std::vector<InodeId>();
}

absl::Status SetCleanShutdown(sqlite3::Connection &, bool clean) {
  Check(g_finish.transactions == 1, "statement-outside");
  if (Fails("set-clean")) return AnyErrno();
  g_finish.rows.clean = clean;
  return absl::OkStatus();
}

absl::Status RemoveHeldMount(sqlite3::Connection &, uint32_t connection) {
  Check(g_finish.transactions == 1, "statement-outside");
  Check(connection == g_finish.connection, "another-mounts-row");
  if (Fails("remove-held-mount")) return AnyErrno();
  g_finish.rows.held_mount = false;
  return absl::OkStatus();
}

// NOLINTBEGIN(misc-use-internal-linkage): the linker resolves the names that
// are given by `__asm__`.

absl::Status SyncTheLog(sqlite3::Connection &) __asm__(
    "_ZN7bedrock7sqlite310Connection11MakeDurableEv");
absl::Status SyncTheLog(sqlite3::Connection &) {
  Check(g_finish.failures_recorded, "synced-before-the-failures");
  if (Fails("sync")) return AnyErrno();
  g_finish.synced = true;
  return absl::OkStatus();
}

// BEGIN, `body`, and COMMIT, which leaves all of it or nothing; one that fails
// may still leave all of it (RunTransaction).
absl::Status
Commit(sqlite3::Connection &, absl::FunctionRef<absl::Status()> body, sqlite3::Durability) __asm__(
    "_ZN7bedrock7sqlite310Connection11TransactionEN4absl12lts_2026081711"
    "FunctionRefIFNS3_6StatusEvEEENS0_10DurabilityE");
absl::Status Commit(sqlite3::Connection &,
                    absl::FunctionRef<absl::Status()> body,
                    sqlite3::Durability durability) {
  Check(g_finish.failures_recorded, "synced-before-the-failures");
  Check(durability == sqlite3::Durability::kSync, "commit-not-synced");
  if (Fails("begin")) return AnyErrno();
  FinishRows before = g_finish.rows;
  ++g_finish.transactions;
  absl::Status status = body();
  --g_finish.transactions;
  if (!status.ok()) {
    g_finish.rows = before;
    return status;
  }
  if (!Fails("commit")) {
    g_finish.synced = true;
    return status;
  }
  if (!Either("durable-though-it-failed")) g_finish.rows = before;
  return AnyErrno();
}

// NOLINTEND(misc-use-internal-linkage)

}  // namespace dcfs
