// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The dirty table that a sync point walks, and its looks at one row, for the
// proof of the walks (harness_sync_walks.cc). Each stub is the contract of the
// function it is linked over, answered from the ghost (sync_table_ghost.h); of
// the looks it is the one that harness_sync_directory.cc and
// harness_sync_file.cc prove.
#include <sys/stat.h>

#include <cstddef>
#include <cstdint>
#include <limits>
#include <span>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "dcfs/backing.h"
#include "dcfs/context.h"
#include "dcfs/metadata_cache.h"
#include "dcfs/sync_point.h"
#include "tools/parser_proof/io_ghost.h"
#include "tools/parser_proof/sync_table_ghost.h"

namespace dcfs {

SyncTableGhost g_table;

namespace {

// The private members of SyncPoint that a look changes, and what it answers: an
// explicit instantiation may name them ([temp.spec.general]/6), and its friend
// hands them out.
template <typename Tag, auto member>
struct Exposed {
  friend constexpr auto Of(Tag) { return member; }
};
struct LookTag {};
constexpr auto Of(LookTag);
template struct Exposed<LookTag, &SyncPoint::LookAtOther>;
struct AfterTag {};
constexpr auto Of(AfterTag);
template struct Exposed<AfterTag, &SyncPoint::after_>;
struct CoveredTag {};
constexpr auto Of(CoveredTag);
template struct Exposed<CoveredTag, &SyncPoint::covered_>;

template <typename T>
struct AnswerOf;
template <typename Answer>
struct AnswerOf<Answer (SyncPoint::*)(Context &, Request &, const DirtyRow &)> {
  using Type = Answer;
};
using Answer = AnswerOf<decltype(Of(LookTag()))>::Type;
using Looked = Answer::value_type;

bool IsDirectory(const GhostRow &one) { return S_ISDIR(one.row.mode); }

bool IsIn(const DirtyStretch &stretch, const GhostRow &one) {
  return one.there && stretch.after < one.row.id && one.row.id <= stretch.last;
}

bool IsOfKind(const DirtyRow &row, DirtyKind kind) {
  switch (kind) {
    case DirtyKind::kChangedDirectories:
      return S_ISDIR(row.mode) && row.needs != DirtyNeeds::kCreated;
    case DirtyKind::kDirectories:
      return S_ISDIR(row.mode);
    case DirtyKind::kOthers:
      return !S_ISDIR(row.mode) && row.needs != DirtyNeeds::kFailed;
    case DirtyKind::kWritten:
    case DirtyKind::kAll:
      break;
  }
  Check(false, "a-walk-of-another-scheme");
  return false;
}

GhostRow &Find(InodeId id) {
  for (GhostRow &one : g_table.rows) {
    if (one.row.id == id) return one;
  }
  Check(false, "no-such-row");
  return g_table.rows[0];
}

void Goes(GhostRow &one) {
  Check(one.there, "cleared-twice");
  one.there = false;
  ++g_table.gone;
}

// The changed directories come first, all of them, and the new objects after
// that: only then are those covered whose directory has been synced.
void CheckChangedDirectoriesDone() {
  for (const GhostRow &one : g_table.rows) {
    Check(!one.there || !IsDirectory(one) ||
              one.row.needs == DirtyNeeds::kCreated || one.passed > 0,
          "a-changed-directory-left-for-later");
  }
}

void CheckNewObjectsBegin() {
  CheckChangedDirectoriesDone();
  Check(g_table.any_new, "no-new-object-to-walk-for");
  g_table.new_objects = true;
}

}  // namespace

ObjectSnapshot BeginObjectSync(const Context &) {
  return {.fills = {.seq = 0}, .seq = g_table.began};
}
bool LookForHeldTimes(Context &) { return false; }
absl::Status RecordFailures(Context &) { return absl::OkStatus(); }

// kSqlStretchEnd.
absl::StatusOr<DirtyStretch> StretchPast(Context &, InodeId after, int most) {
  Check(most > 0, "an-empty-stretch");
  DirtyStretch stretch = {.after = after,
                          .last = std::numeric_limits<InodeId>::max(),
                          .is_the_rest = true};
  int left = most;
  for (const GhostRow &one : g_table.rows) {
    if (!one.there || one.row.id <= after || --left != 0) continue;
    stretch.last = one.row.id;
    stretch.is_the_rest = false;
  }
  return stretch;
}

absl::StatusOr<std::vector<DirtyRow>> NextDirty(Context &,
                                                const DirtyStretch &stretch,
                                                DirtyKind kind) {
  // (The one walk of every directory.)
  if (kind == DirtyKind::kDirectories) CheckNewObjectsBegin();
  std::vector<DirtyRow> rows;
  for (const GhostRow &one : g_table.rows) {
    if (IsIn(stretch, one) && IsOfKind(one.row, kind)) rows.push_back(one.row);
  }
  return rows;
}

absl::StatusOr<bool> HasNewObject(Context &, const DirtyStretch &stretch) {
  bool any = false;
  for (const GhostRow &one : g_table.rows) {
    any = any || (IsIn(stretch, one) && one.row.needs == DirtyNeeds::kCreated);
  }
  return any;
}

// Those of the stretch that are covered now.
absl::StatusOr<std::vector<InodeId>> ListCoveredNew(Context &,
                                                    const DirtyStretch &stretch,
                                                    uint64_t before) {
  Check(before == g_table.began, "new-objects-since-when");
  Check(!g_table.others, "new-objects-after-the-others");
  Check(g_table.name_brings_object, "a-name-that-brings-nothing");
  CheckNewObjectsBegin();
  std::vector<InodeId> ids;
  for (size_t i = 0; i < kTableRows; ++i) {
    const GhostRow &one = g_table.rows[i];
    g_table.found[i] = IsIn(stretch, one) && one.fate == Fate::kCoveredNew;
    if (g_table.found[i]) ids.push_back(one.row.id);
  }
  g_table.found_any = true;
  return ids;
}
absl::Status ClearCoveredNew(Context &, const DirtyStretch &stretch,
                             uint64_t before, std::span<const InodeId> found) {
  Check(before == g_table.began, "new-objects-since-when");
  Check(g_table.found_any, "cleared-with-no-list");
  g_table.found_any = false;
  size_t listed = 0;
  for (size_t i = 0; i < kTableRows; ++i) {
    GhostRow &one = g_table.rows[i];
    bool goes = IsIn(stretch, one) && one.fate == Fate::kCoveredNew;
    Check(goes == g_table.found[i], "cleared-another-stretch");
    if (!goes) continue;
    Check(listed < found.size() && found[listed] == one.row.id,
          "cleared-others");
    ++listed;
    Goes(one);
  }
  Check(listed == found.size(), "cleared-others");
  return absl::OkStatus();
}

absl::Status ClearCovered(Context &, std::span<const InodeId> ids) {
  Check(!ids.empty(), "cleared-nothing");
  for (InodeId id : ids) {
    GhostRow &one = Find(id);
    Check(one.fate == Fate::kOutlived && one.passed > 0, "cleared-unlooked");
    Goes(one);
  }
  return absl::OkStatus();
}

// NOLINTBEGIN(misc-use-internal-linkage): the linker resolves these names.

// A directory that is synced is not passed: the walk comes to it again.
Answer
LookDirectory(SyncPoint &point, void *absl_nonnull, void *absl_nonnull, const DirtyRow &row) __asm__(
    "_ZN4dcfs9SyncPoint15LookAtDirectoryERNS_7ContextERNS_7RequestERKNS_"
    "8DirtyRowE");
Answer LookDirectory(SyncPoint &point, void *absl_nonnull, void *absl_nonnull,
                     const DirtyRow &row) {
  GhostRow &one = Find(row.id);
  Check(one.there && IsDirectory(one), "looked-at-what-is-no-directory");
  Check(!g_table.others, "a-directory-after-the-others");
  if (!one.synced &&
      (one.fate == Fate::kSynced || one.fate == Fate::kSyncedAndStays)) {
    one.synced = true;
    if (one.fate == Fate::kSynced) Goes(one);
    return Looked::kSynced;
  }
  Check(g_table.new_objects ? !one.passed_as_new : one.passed == 0,
        "a-directory-passed-twice");
  ++one.passed;
  one.passed_as_new = g_table.new_objects;
  point.*Of(AfterTag()) = row.id;
  return Looked::kPassedOne;
}

// One that is synced is passed too.
Answer
LookOther(SyncPoint &point, void *absl_nonnull, void *absl_nonnull, const DirtyRow &row) __asm__(
    "_ZN4dcfs9SyncPoint11LookAtOtherERNS_7ContextERNS_7RequestERKNS_"
    "8DirtyRowE");
Answer LookOther(SyncPoint &point, void *absl_nonnull, void *absl_nonnull,
                 const DirtyRow &row) {
  GhostRow &one = Find(row.id);
  Check(one.there && !IsDirectory(one), "looked-at-a-directory");
  Check(row.needs != DirtyNeeds::kFailed, "looked-at-a-failed-one");
  CheckChangedDirectoriesDone();
  for (const GhostRow &other : g_table.rows) {
    Check(!other.there || other.row.needs != DirtyNeeds::kCreated ||
              !IsDirectory(other) || other.passed_as_new,
          "a-new-directory-left-for-later");
    Check(!other.there || other.fate != Fate::kCoveredNew,
          "a-covered-one-left-for-later");
  }
  g_table.others = true;
  ++one.passed;
  Check(one.passed == 1, "looked-at-twice");
  point.*Of(AfterTag()) = row.id;
  switch (one.fate) {
    case Fate::kOutlived:
      (point.*Of(CoveredTag())).push_back(row.id);
      return Looked::kSynced;
    case Fate::kSynced:
      Goes(one);
      return Looked::kSynced;
    case Fate::kSyncedAndStays:
      return Looked::kSynced;
    case Fate::kPassed:
    case Fate::kCoveredNew:
      break;
  }
  return Looked::kPassedOne;
}

// What a point of one commit does, and this one never.
Answer
LookToWriteOut(SyncPoint &point, void *absl_nonnull, void *absl_nonnull, const SyncPoint *absl_nullable unproved, const DirtyRow &row) __asm__(
    "_ZN4dcfs9SyncPoint8WriteOutERNS_7ContextERNS_7RequestEPKS0_RKNS_"
    "8DirtyRowE");
Answer LookToWriteOut(SyncPoint &, void *absl_nonnull, void *absl_nonnull,
                      const SyncPoint *absl_nullable, const DirtyRow &) {
  Check(false, "another-scheme");
  return Looked::kPassedOne;
}
Answer
LookAtWritten(SyncPoint &point, void *absl_nonnull, void *absl_nonnull, const DirtyRow &row) __asm__(
    "_ZN4dcfs9SyncPoint11SyncWrittenERNS_7ContextERNS_7RequestERKNS_"
    "8DirtyRowE");
Answer LookAtWritten(SyncPoint &, void *absl_nonnull, void *absl_nonnull,
                     const DirtyRow &) {
  Check(false, "another-scheme");
  return Looked::kPassedOne;
}

// The start of a function's own static object, once.
int GuardAcquire(const uint8_t *absl_nonnull guard) __asm__(
    "__cxa_guard_acquire");
int GuardAcquire(const uint8_t *absl_nonnull guard) {
  return *guard == 0 ? 1 : 0;
}
void GuardRelease(uint8_t *absl_nonnull guard) __asm__("__cxa_guard_release");
void GuardRelease(uint8_t *absl_nonnull guard) { *guard = 1; }
// NOLINTEND(misc-use-internal-linkage)

absl::Status CommitAll(Context &, Request &) {
  Check(false, "another-scheme");
  return absl::OkStatus();
}
absl::Status FilesystemHasNotFailed(Context &, Request &) {
  Check(false, "another-scheme");
  return absl::OkStatus();
}

}  // namespace dcfs
