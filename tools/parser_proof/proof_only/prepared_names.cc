// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/parser_proof/prepared_names.h"

#include <cstddef>
#include <cstdint>
#include <limits>
#include <span>
#include <string_view>

#include "absl/base/nullability.h"
#include "absl/status/status.h"
#include "bedrock/span_of.h"
#include "bedrock/status.h"
#include "dcfs/metadata_cache.h"
#include "tools/parser_proof/cache_invariant.h"
#include "tools/parser_proof/io_ghost.h"
#include "tools/parser_proof/names_ghost.h"
#include "tools/parser_proof/nfs_names_ghost.h"

namespace dcfs {
namespace {

using Kind = LookupResult::Kind;

// What dcfs has in memory of an object, of which `row` is known or not.
void EachClauseOfTheObject(const Object &object, const Row &row, bool late,
                           ClauseSink says) {
  bool known_late = object.known_though_late;
  says(Any(!known_late, All(object.suspect, late, !object.unseen)),
       "known-late-but-unseen");
  says(Any(!object.suspect, known_late, object.unseen), "suspect-but-seen");
  says(Any(!late, object.suspect), "late-but-not-suspect");
  says(Any(!object.is_dir, !object.unseen, object.suspect),
       "directory-stored-to");
  says(Any(!object.open, object.unseen), "open-but-seen");
  says(Any(!object.written, object.unseen), "written-but-seen");
  says(Any(!object.unrecorded, All(object.unseen, !object.written)),
       "unrecorded-but-seen");
  says(Any(!row.known, !object.unseen, object.unrecorded), "known-but-unseen");
  says(Any(!row.known, !object.suspect, known_late), "known-but-suspect");
  says(row.present == !object.forgotten, "row-gone-but-not-forgotten");
  says(Any(row.present, object.is_dir), "file-forgotten");
}

// Of a row that no change after the request began has written.
void EachClauseOfTheRow(const Row &row, const DirtyMark &dirty,
                        ClauseSink says) {
  says(!Any(row.fresh, row.without_times, row.born, row.overlapped),
       "row-of-the-request");
  says(row.links <= std::numeric_limits<uint32_t>::max(), "too-many-links");
  says(Any(!dirty.store_row, !dirty.dirty), "two-marks");
}

void EachClauseOfTheName(size_t name, ClauseSink says) {
  const Dentry &cached = g_names.db.dentries[name];
  InodeId holds = g_names.holds[name];
  bool unknown = cached.kind == Kind::kUnknown;
  bool absent = cached.kind == Kind::kNegative;
  bool found = cached.kind == Kind::kFound;
  says(Any(unknown, absent, found), "another-kind");
  says(cached.id == (found ? holds : 0), "another-object");
  says(Any(!found, holds != 0), "nothing-found");
  says(Any(!absent, holds == 0), "something-absent");
  says(Any(unknown, g_names.db.rows[g_names.directory[name]].present),
       "name-of-no-directory");
  size_t at = PlaceOf(holds);
  says(Any(!found,
           at == kObjects || g_names.db.rows[at == kObjects ? 0 : at].present),
       "name-of-no-object");
  // (What was on the disk may name another object.)
  const Dentry &kept = g_names.on_disk.dentries[name];
  says(Any(kept.kind == Kind::kUnknown, kept.kind == Kind::kNegative,
           kept.kind == Kind::kFound),
       "another-kind-on-disk");
  says(kept.kind == Kind::kFound ? Any(kept.id == holds, kept.id == kUnseen)
                                 : kept.id == 0,
       "another-object-on-disk");
}

void CheckClause(bool holds, std::string_view name) {
  Check(holds, name.data());
}

// Puts what the function left.
struct WhatIsThere {
  static void Flag(bool &to, bool now) { to = now; }
  static void NotForgotten(bool &to, bool now, bool /*forgotten*/) { to = now; }
  static void Links(uint64_t &to, uint64_t now) { to = now; }
  static void Name(Dentry &to, const Dentry &now, InodeId /*holds*/,
                   bool /*may_be_another*/) {
    to = now;
  }
  static void Errno(int &to, int now) { to = now; }
};

}  // namespace

// NOLINTBEGIN(misc-use-internal-linkage): the linker resolves the name that is
// given by `__asm__`.
using Byte = unsigned char;
// 0 if the bytes are the same, else not. (The == of a std::array of flags calls
// it, and crux has none.)
int SameBytes(const Byte *absl_nonnull one, const Byte *absl_nonnull other,
              size_t n) __asm__("bcmp");
int SameBytes(const Byte *absl_nonnull one, const Byte *absl_nonnull other,
              size_t n) {
  std::span<const Byte> left = SpanOf(one, n);
  std::span<const Byte> right = SpanOf(other, n);
  Byte differ = 0;
#pragma clang loop vectorize(disable) interleave(disable) unroll(disable)
  for (size_t i = 0; i < n; ++i) differ |= left[i] ^ right[i];
  return differ;
}
// NOLINTEND(misc-use-internal-linkage)

void EachClauseOfThePrepared(ClauseSink says) {
  for (size_t at = 0; at < kObjects; ++at) {
    const Row &row = g_names.db.rows[at];
    EachClauseOfTheObject(g_names.objects[at], row, g_nfs_names.late[at], says);
    EachClauseOfTheRow(row, g_names.db.dirty_rows[at], says);
    EachClauseOfTheRow(g_names.on_disk.rows[at], g_names.on_disk.dirty_rows[at],
                       says);
  }
  for (size_t name = 0; name < kNames; ++name) EachClauseOfTheName(name, says);
  EachClauseOfTheNames(says);
}

void EachClauseOfTheAnswer(const Names &before, const absl::Status &answer,
                           ClauseSink says) {
  bool ok = answer.ok();
  for (size_t name = 0; name < kNames; ++name) {
    EachClauseOfTheReady(name, [&](bool holds, std::string_view clause) {
      says(Any(!ok, holds), clause);
    });
  }
  says(Any(!ok, !g_names.row_unread), "row-unread-but-ok");
  says(Any(ok, g_names.failed, before.objects[kOldDirectory].forgotten,
           g_names.objects[kOldDirectory].forgotten,
           g_names.objects[kNewDirectory].forgotten),
       "refused-for-nothing");
  int error = ok ? 0 : StatusToErrno(answer);
  says(Any(ok, error == g_names.error), "another-errno");
  // (A row that is not there is told as ESTALE.)
  bool has_an_errno = !ok && CarriedErrno(answer) != 0;
  says(Any(has_an_errno, !absl::IsNotFound(answer)), "told-as-not-found");
}

void CheckIsPrepared(const NamesState &before, const absl::Status &answer) {
  EachClauseOfThePrepared(CheckClause);
  EachClauseOfTheAnswer(before.names, answer, CheckClause);
  Check(All(g_names.transactions == 0, !g_names.ended, !g_names.begun,
            !g_names.in_flight, !g_names.asked, !g_names.replied),
        "request-begun");
  NamesState now = {.names = g_names, .nfs = g_nfs_names};
  NamesState as_it_may_be = before;
  EachThatMayChange(as_it_may_be, now, WhatIsThere());
  Check(as_it_may_be == now, "changed-besides");
}

}  // namespace dcfs
