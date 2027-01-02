// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What the proof of when a sync point runs (harness_periodic_sync.cc) needs:
// the steps of a point, the ages and counts of the dirty rows, the cache's
// durable point, and the text of a failure's line. Each stub is the contract of
// the function it is linked over: any answer that it may give, failures
// included.
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

#include "absl/base/nullability.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/time/time.h"
#include "bedrock/sqlite.h"
#include "dcfs/backing.h"
#include "dcfs/context.h"
#include "dcfs/dirty_ages.h"
#include "dcfs/metadata_cache.h"
#include "dcfs/sync_point.h"
#include "dcfs/tried_lock.h"
#include "tools/parser_proof/io_ghost.h"
#include "tools/parser_proof/periodic_sync_ghost.h"
#include "tools/parser_proof/proof_only/raw_answer.h"

namespace dcfs {

PeriodicSyncGhost g_periodic;

namespace {

// The private members of SyncPoint: an explicit instantiation may name them
// ([temp.spec.general]).
template <typename Tag, auto kMember>
struct Expose {
  friend constexpr auto MemberOf(Tag) { return kMember; }
};
struct PartTag {};
constexpr auto MemberOf(PartTag);
template struct Expose<PartTag, &SyncPoint::part_>;
struct ClearedTag {};
constexpr auto MemberOf(ClearedTag);
template struct Expose<ClearedTag, &SyncPoint::cleared_>;
struct ObjectFailureTag {};
constexpr auto MemberOf(ObjectFailureTag);
template struct Expose<ObjectFailureTag, &SyncPoint::object_failure_>;
struct ChangesTag {};
constexpr auto MemberOf(ChangesTag);
template struct Expose<ChangesTag, &SyncPoint::changes_>;
struct MayBeGoneTag {};
constexpr auto MemberOf(MayBeGoneTag);
template struct Expose<MayBeGoneTag, &SyncPoint::may_be_gone_>;
struct BesideTag {};
constexpr auto MemberOf(BesideTag);
template struct Expose<BesideTag, &SyncPoint::beside_unproved_>;
struct CommittedAtTag {};
constexpr auto MemberOf(CommittedAtTag);
template struct Expose<CommittedAtTag, &SyncPoint::committed_at_>;

// OK or a failure, which is kept in `told` if nothing was before.
absl::Status Any(const void *absl_nonnull name, uintptr_t &told) {
  if (!Either(name)) return absl::OkStatus();
  absl::Status failed = AnyErrno();
  if (told == 0) told = Inlined(failed);
  return failed;
}

// Whether a row drives a point now.
void AnyFlags(DirtyState &dirty) {
  dirty.any = Either("any-now");
  dirty.atime = Either("atime-now");
}

void NoteEnd(const SyncPoint &point) {
  g_periodic.awaits_proof = point.AwaitsProof();
  g_periodic.committed_at = (point.*MemberOf(CommittedAtTag())).seq;
  g_periodic.some_wait = point.SomeWait();
}

// (Of a count that failed the flags are as they were, or as they are now.)
void Counted(Context &ctx, CountedBy how) {
  AnyFlags(ctx.dirty);
  Check(g_periodic.counted_by == CountedBy::kNothing, "counted-twice");
  g_periodic.counted_by = how;
  g_periodic.counted_at = ++g_periodic.events;
}

}  // namespace

// NOLINTBEGIN(readability-convert-member-functions-to-static): the classes are
// dcfs's own, whose members these are.
absl::StatusOr<bool> SyncPoint::Step(Context &ctx, Request &,
                                     const SyncPoint *absl_nullable unproved) {
  ++g_periodic.steps;
  g_periodic.stepped_at = ++g_periodic.events;
  g_periodic.tried = Tried();
  bool &beside = this->*MemberOf(BesideTag());
  g_periodic.knew = unproved;
  g_periodic.beside = beside;
  // Rows went, or came.
  AnyFlags(ctx.dirty);
  g_periodic.more = Either("more");
  if (g_periodic.more) return true;
  ctx.dirty.changes = Any64("changes");
  uint64_t &changes_then = this->*MemberOf(ChangesTag());
  changes_then = Any64("changes-then");
  g_periodic.changed = ctx.dirty.changes != changes_then;
  // What it met before it failed, if it does.
  this->*MemberOf(ClearedTag()) = Either("cleared") ? 1 : 0;
  this->*MemberOf(ObjectFailureTag()) =
      Any("an-object-fails", g_periodic.object_failed);
  // chosen: once, and once more.
  constexpr uint32_t kMostMet = 2;
  g_periodic.met = Any32UpTo("met", kMostMet);
  for (uint32_t at = 0; at < g_periodic.met; ++at) {
    (this->*MemberOf(MayBeGoneTag())).push_back(kGoneObject);
  }
  // Its own commit covers what the earlier one waited for.
  if (Either("committed-it-all")) beside = false;
  Part &part = this->*MemberOf(PartTag());
  if (absl::Status failed = Any("step-fails", g_periodic.step_failed);
      !failed.ok()) {
    // (One that waits for its proof, or has it, may fail before it goes on.)
    if (Either("fails-as-it-waits")) {
      beside = false;
      part = Part::kProof;
      (this->*MemberOf(CommittedAtTag())).seq = Any64("had-committed-at");
    } else {
      part = Part::kCommitted;
    }
    NoteEnd(*this);
    return failed;
  }
  part = Part::kEnd;
  if (Either("awaits-proof")) {
    beside = false;
    part = Part::kProof;
    (this->*MemberOf(CommittedAtTag())).seq = Any64("commits-at");
  }
  NoteEnd(*this);
  return false;
}
absl::StatusOr<OldestDirty> SyncPoint::Left(Context &) const {
  if (absl::Status failed = Any("left", g_periodic.uncounted); !failed.ok()) {
    return failed;
  }
  g_periodic.left = {.mutation = Any64("left-mutation"),
                     .atime = Any64("left-atime")};
  return g_periodic.left;
}

}  // namespace dcfs

namespace bedrock::sqlite3 {
absl::Status Connection::StorageFailure() const {
  dcfs::g_periodic.failure_asked = true;
  return dcfs::Any("storage-failure", dcfs::g_periodic.undurable);
}
absl::StatusOr<bool> Connection::CommittedSinceDurable() const {
  if (absl::Status failed =
          dcfs::Any("data-version", dcfs::g_periodic.undurable);
      !failed.ok()) {
    return failed;
  }
  ++dcfs::g_periodic.durable_points;
  dcfs::g_periodic.durable_at = ++dcfs::g_periodic.events;
  return dcfs::g_periodic.committed;
}
absl::Status Connection::MakeDurable() {
  dcfs::Check(dcfs::g_periodic.committed, "wal-synced-for-nothing");
  absl::Status made = dcfs::Any("make-durable", dcfs::g_periodic.undurable);
  if (made.ok()) {
    dcfs::g_periodic.committed = false;
    ++dcfs::g_periodic.wal_syncs;
  }
  return made;
}
}  // namespace bedrock::sqlite3

namespace dcfs {
// NOLINTEND(readability-convert-member-functions-to-static)

void NoteDirtyAges(Context &ctx) {
  Check(ctx.dirty.moved_seq == ctx.dirty.seq, "ages-without-the-last-rows");
  g_periodic.aged = true;
}
std::optional<absl::Time> DirtyAges::FirstSeen(uint64_t) const {
  Check(g_periodic.aged, "seen-before-it-is-noted");
  const FirstSeenAt &seen =
      this == g_periodic.ages ? g_periodic.any_seen : g_periodic.atime_seen;
  if (!seen.known) return std::nullopt;
  return seen.at;
}
DirtyBounds OldEnough(const Context &, absl::Time now) {
  Check(now == g_periodic.now, "old-at-another-time");
  Check(g_periodic.aged, "ages-not-noted");
  return g_periodic.old;
}
absl::Time SyncTimerDue(Context &ctx, absl::Time now) {
  Check(now == g_periodic.now, "timer-at-another-time");
  Check(ctx.dirty.any || ctx.dirty.atime, "timer-for-no-row");
  return g_periodic.timer_due;
}

absl::Status SetDriving(Context &ctx, const OldestDirty &driving) {
  Check(driving.mutation == g_periodic.left.mutation &&
            driving.atime == g_periodic.left.atime,
        "driven-by-other-rows");
  Counted(ctx, CountedBy::kDriving);
  return Any("set-driving", g_periodic.uncounted);
}
absl::Status RecountUntried(Context &ctx, const DirtyBounds &tried) {
  Check(tried.mutation == g_periodic.tried.mutation &&
            tried.atime == g_periodic.tried.atime,
        "untried-by-other-bounds");
  Counted(ctx, CountedBy::kUntried);
  return Any("recount-untried", g_periodic.uncounted);
}
absl::Status RecountCleared(Context &ctx) {
  Counted(ctx, CountedBy::kCleared);
  return Any("recount-cleared", g_periodic.uncounted);
}
void NoteMutationRow(Context &ctx) {
  g_periodic.noted_at = ++g_periodic.events;
  ctx.dirty.any = true;
}

absl::StatusOr<int64_t> CountDirtyRows(Context &) {
  if (Either("rows-uncounted")) {
    g_periodic.rows_uncounted = true;
    return AnyErrno();
  }
  g_periodic.rows = static_cast<int64_t>(Any64("rows"));
  return g_periodic.rows;
}

absl::Status SyncBacking(Context &, Request &, SyncPointLog log) {
  Check(log == SyncPointLog::kVerbose, "a-line-for-each-success");
  ++g_periodic.syncs;
  g_periodic.stepped_at = ++g_periodic.events;
  return Any("sync-backing", g_periodic.step_failed);
}

// NOLINTBEGIN(misc-use-internal-linkage): the linker resolves these names.

// The parts of a failure's line. A text is one letter, of which it is: what it
// was made of is kept beside, and is said once the line has it.
constexpr char kKept = 'k';
constexpr char kUncounted = 'u';
constexpr char kSinceSuccess = 's';
constexpr char kSinceStart = 'n';
std::string FormatDuration(absl::Duration) __asm__(
    "_ZN4absl12lts_2026081714FormatDurationENS0_8DurationE");
std::string FormatDuration(absl::Duration duration) {
  g_periodic.duration_made = duration;
  std::string none;
  return none;
}
// The characters of a number.
using Digits = signed char;
Digits *absl_nonnull
NumberText(int64_t number, Digits *absl_nonnull buffer) __asm__(
    "_ZN4absl12lts_2026081716numbers_internal15FastIntToBufferElPc");
Digits *absl_nonnull NumberText(int64_t number, Digits *absl_nonnull buffer) {
  g_periodic.number_made = number;
  return buffer;
}
std::string Joined(
    const absl::AlphaNum &, const absl::AlphaNum &,
    const absl::AlphaNum
        &) __asm__("_ZN4absl12lts_202608176StrCatERKNS0_8AlphaNumES3_S3_");
std::string Joined(const absl::AlphaNum &first, const absl::AlphaNum &,
                   const absl::AlphaNum &) {
  // Their first letters differ: "keeping ", or "keeping the dirty rows (not
  // counted: "; "the last sync point"; "no sync point has succeeded".
  std::string_view begins = first.Piece();
  char which = kKept;
  switch (begins.front()) {
    case 'k':
      if (begins.size() > std::string_view("keeping ").size()) {
        which = kUncounted;
      }
      break;
    case 't':
      which = kSinceSuccess;
      break;
    case 'n':
      which = kSinceStart;
      break;
    default:
      Check(false, "another-text");
  }
  return {which};
}
void *absl_nonnull
SaidText(void *absl_nonnull message, const std::string &) __asm__(
    "_ZN4absl12lts_2026081712log_internal10LogMessagelsERKNSt3__"
    "112basic_stringIcNS3_11char_traitsIcEENS3_9allocatorIcEEEE");
void *absl_nonnull SaidText(void *absl_nonnull message,
                            const std::string &text) {
  if (text.empty()) return message;
  char which = text.front();
  if (which == kKept || which == kUncounted) {
    ++g_periodic.kept_said;
    g_periodic.said_uncounted = which == kUncounted;
    g_periodic.rows_said = g_periodic.number_made;
  } else {
    ++g_periodic.since_said;
    g_periodic.since_a_success = which == kSinceSuccess;
    g_periodic.age_said = g_periodic.duration_made;
  }
  return message;
}
// Whether a line that comes every so many seconds comes now: it reads a clock.
bool LogsNow(void *absl_nonnull, double seconds) __asm__(
    "_ZN4absl12lts_2026081712log_internal17LogEveryNSecState9ShouldLogEd");
bool LogsNow(void *absl_nonnull, double seconds) {
  g_periodic.log_every = static_cast<int>(seconds);
  g_periodic.logs_now = Either("logs-now");
  return g_periodic.logs_now;
}

// The lock of the steps, which another may hold. (Clang checks that nobody
// takes a step, or gives it back, without it.)
bool TriedToLock(TriedLock *absl_nonnull lock) __asm__(
    "_ZN4dcfs9TriedLock7TryLockEv");
bool TriedToLock(TriedLock *absl_nonnull) {
  Check(*g_periodic.was_held, "tried-before-it-is-said");
  g_periodic.tried_to_step = true;
  g_periodic.another_steps = Either("another-steps");
  return !g_periodic.another_steps;
}
void GaveBack(TriedLock *absl_nonnull lock) __asm__(
    "_ZN4dcfs9TriedLock6UnlockEv");
void GaveBack(TriedLock *absl_nonnull) {
  // Another finds it held at the last moment.
  if (Either("another-asks")) {
    g_periodic.another_asked = true;
    *g_periodic.was_held = true;
  }
}

// A static of a function, made once: there is one thread.
int GuardAcquire(const uint8_t *absl_nonnull guard) __asm__(
    "__cxa_guard_acquire");
int GuardAcquire(const uint8_t *absl_nonnull guard) {
  return *guard == 0 ? 1 : 0;
}
void GuardRelease(uint8_t *absl_nonnull guard) __asm__("__cxa_guard_release");
void GuardRelease(uint8_t *absl_nonnull guard) { *guard = 1; }
// NOLINTEND(misc-use-internal-linkage)

}  // namespace dcfs
