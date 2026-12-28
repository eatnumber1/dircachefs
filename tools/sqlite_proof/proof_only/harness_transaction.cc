// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
//
// What the stand-ins of //tools/parser_proof say of Connection::Transaction
// (bedrock/sqlite.cc), over the real SQLite: of one that marks a row, and has
// another in it that marks a second row and may fail. OK is of all that the
// bodies did, but nothing of an inner one that failed; an error is of a body or
// of a call that failed, and leaves both rows as they were. Three runs: a
// statement of the inner body may fail, and the outer body refuse; and, with
// A_CALL_FAILS, any one system call of SQLite's fails, with EIO, or, with
// ENDS_IT, with ENOMEM.
#include "absl/status/status.h"
#include "bedrock/proof/crucible.h"
#include "dcfs/context.h"
#include "dcfs/metadata_cache.h"
#include "tools/sqlite_proof/proof_only/cache_world.h"
#include "tools/sqlite_proof/proof_only/os_ghost.h"

namespace dcfs {
namespace {

// The rows that the bodies mark.
constexpr WorldRow kOuter = kWorldRows.back();
constexpr WorldRow kInner = kWorldRows[2];

// What the bodies are to do, and what they saw.
struct Bodies {
  bool inner_fails = false;
  bool outer_refuses = false;
  bool ran = false;
  bool first = false;   // its row is marked
  bool second = false;  // and the inner one's
  bool ended = false;   // the transaction, by a statement of either
};

// Its connection has read nothing since the last change, so that its statements
// read the files.
absl::Status Run(Context &ctx, Bodies &bodies) {
  return ctx.db.Transaction([&]() -> absl::Status {
    bodies.ran = true;
    bodies.first = MarkAttrsUnknown(ctx, kOuter.id).ok();
    bool ended = !ctx.db.InTransaction();
    absl::Status inner = ctx.db.Transaction([&]() -> absl::Status {
      absl::Status marked = MarkAttrsUnknown(ctx, kInner.id);
      if (!marked.ok() || !bodies.inner_fails) return marked;
      return ctx.db.Exec(kSqlOfARowThatIs);
    });
    bodies.second = inner.ok();
    Check(!ended || !bodies.second, "a-statement-after-the-end");
    bodies.ended = !ctx.db.InTransaction();
    Check(!ended || bodies.ended, "another-transaction-after-the-end");
    return bodies.outer_refuses ? absl::Status(absl::StatusCode::kAborted, "")
                                : absl::OkStatus();
  });
}

// Not covered: what harness_get_row.cc does not; what GetAttr does not read;
// Durability::kSync; more than one transaction within another; and a failed
// call in one of which a body refuses.
void Prove() {
  Context &ctx = BehindWorld();
  Bodies bodies;
#ifdef A_CALL_FAILS
  g_os.fail_at = CrucibleInt64("the call that fails");
#ifdef ENDS_IT
  g_os.no_memory = true;
#endif
  g_os.armed = true;
#else
  bodies.inner_fails = CrucibleInt8("the inner one fails") != 0;
  bodies.outer_refuses = CrucibleInt8("the outer one refuses") != 0;
#endif
  absl::Status done = Run(ctx, bodies);
  g_os.armed = false;
  Check(!ctx.db.InTransaction(), "left-open");
#ifndef ENDS_IT
  // A row that is there already, or a read that says EIO, fails the statement
  // alone. A read that says ENOMEM ends the transaction.
  Check(!bodies.ended, "ended-by-a-statement-that-fails-alone");
#endif
  // After an EIO SQLite takes the file for corrupt, and refuses every later
  // change of the transaction and its COMMIT.
  Check(bodies.first || (!bodies.second && !done.ok()),
        "a-change-after-a-failed-read");
  if (!done.ok()) {
    if (bodies.outer_refuses) {
      Check(done.code() == absl::StatusCode::kAborted, "another-error");
    } else {
      Check(g_os.failed, "an-error-with-no-failure");
    }
    Check(Says(ctx, kOuter, /*marked=*/false) &&
              Says(Reader(), kOuter, /*marked=*/false) &&
              Says(ctx, kInner, /*marked=*/false) &&
              Says(Reader(), kInner, /*marked=*/false),
          "nothing-after-an-error");
#ifdef VACUITY_REFUSE
    Check(false, "vacuity-refuse");
#endif
#ifdef VACUITY_GOES_ON
    Check(!bodies.ran || bodies.first, "vacuity-goes_on");
#endif
#ifdef VACUITY_ENDS
    Check(!bodies.ended, "vacuity-ends");
#endif
    return;
  }
  Check(bodies.ran && !bodies.outer_refuses && !bodies.ended, "ok-of-no-body");
  Check(bodies.second != bodies.inner_fails || g_os.failed, "the-inner-one");
  Check(Says(ctx, kOuter, bodies.first) && Says(Reader(), kOuter, bodies.first),
        "the-outer-row");
  Check(
      Says(ctx, kInner, bodies.second) && Says(Reader(), kInner, bodies.second),
      "the-inner-row");
#ifdef VACUITY_ACCEPT
  Check(false, "vacuity-accept");
#endif
}

}  // namespace
}  // namespace dcfs

int main() {
  dcfs::Prove();
  return 0;
}
