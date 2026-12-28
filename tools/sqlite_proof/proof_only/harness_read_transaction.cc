// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
//
// sqlite3::Connection::ReadTransaction (bedrock/sqlite.cc) over the real
// SQLite: of a body that leaves a statement in the middle of its rows, reads a
// row, and may pass over what fails. Whatever fails, the transaction has ended
// and no statement is in the middle. OK is of a transaction that lasted until
// the body's end; each read that succeeded was right; an error is of a call
// that failed. The body, now passing over nothing, can be run again and is OK,
// unless the call that failed left a mark of SQLite's locked. With
// A_BODY_WRITES the body changes a row: that is an error, and undone.
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "bedrock/proof/crucible.h"
#include "dcfs/context.h"
#include "dcfs/metadata_cache.h"
#include "sqlite3.h"
#include "tools/sqlite_proof/proof_only/cache_world.h"
#include "tools/sqlite_proof/proof_only/os_ghost.h"

namespace dcfs {
namespace {

constexpr WorldRow kRead = kWorldRows.back();

// What a body is to do, and what it saw.
struct Body {
  bool passes_over = false;
  bool writes = false;
  bool ran = false;
  bool ended = false;  // the transaction, by a read of the body
};

absl::Status ReadRow(Context &ctx) {
  RETURN_IF_ERROR(ReadFirstOfRows(ctx));
  ASSIGN_OR_RETURN(CachedAttr attr, GetAttr(ctx, kRead.id));
  Check(Is(attr, kRead, /*marked=*/false), "what-it-read");
  return absl::OkStatus();
}

absl::Status Run(Context &ctx, Body &body) {
  return ctx.db.ReadTransaction([&]() -> absl::Status {
    body.ran = true;
    absl::Status read = ReadRow(ctx);
    body.ended = !ctx.db.InTransaction();
    if (body.writes) return MarkAttrsUnknown(ctx, kRead.id);
    return body.passes_over ? absl::OkStatus() : read;
  });
}

void CheckEnded(Context &ctx) {
  Check(!ctx.db.InTransaction(), "left-open");
  for (sqlite3_stmt *stmt = sqlite3_next_stmt(ctx.db.Get(), nullptr);
       stmt != nullptr; stmt = sqlite3_next_stmt(ctx.db.Get(), stmt)) {
    Check(sqlite3_stmt_busy(stmt) == 0, "a-statement-in-the-middle");
  }
}

// Its connection has read nothing since the last change, so that its statements
// read the files. Not covered: what harness_get_row.cc does not; more than one
// call that fails; memory that SQLite does not get; a writer beside it; a body
// that writes after a failure; and the code of an error, its line in the log
// and StorageFailure(), as the status is a stand-in's.
void Prove() {
  Context &ctx = BehindWorld();
  Body body;
#ifdef A_BODY_WRITES
  body.writes = CrucibleInt8("the body writes") != 0;
#else
  body.passes_over = CrucibleInt8("the body passes over a failure") != 0;
  g_os.fail_at = CrucibleInt64("the call that fails");
  // For EAGAIN SQLite ends the transaction, for EIO it does not.
#ifndef WITH_EIO
  g_os.not_now = true;
#endif
  g_os.armed = true;
#endif
  absl::Status done = Run(ctx, body);
  g_os.armed = false;
  CheckEnded(ctx);
  Check(done.ok() || g_os.failed || body.writes, "an-error-with-no-failure");
  Check(!done.ok() || (body.ran && !body.ended), "ok-though-it-ended");
  Check(!done.ok() || !body.writes, "ok-though-it-wrote");
#ifdef WITH_EIO
  Check(!body.ended, "ended-by-eio");
#endif
#ifdef VACUITY_ENDS
  Check(!body.ended, "vacuity-ends");
#endif
#ifdef VACUITY_REFUSE
  Check(done.ok(), "vacuity-refuse");
#endif
#ifdef VACUITY_ACCEPT
  Check(!done.ok(), "vacuity-accept");
#endif
  Check(Says(ctx, kRead, /*marked=*/false) &&
            Says(Reader(), kRead, /*marked=*/false),
        "as-it-was");
  Body again;
  Check(Run(ctx, again).ok() || g_os.mark_kept_locked, "not-again");
  CheckEnded(ctx);
}

}  // namespace
}  // namespace dcfs

int main() {
  dcfs::Prove();
  return 0;
}
