// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Which rows a sync point of one commit leaves to a later one
// (dcfs/sync_point.cc, as it is: NoteLeft and Left), for crux-llvm, over the
// stub of the table (sync_left_stubs.cc).

// Proved, for any three rows that the walk met and did not sync, and any rows
// made since it began. The seq that is to drive the next point is the oldest of
// those left, of a mutation and of an access time apart, or 0 if none is left.
// Left are the rows made since; a file that needs a call of its own, which no
// commit replaces; and any other only if the point made no commit. An unseen
// store's row drives none (dcfs/schema.sql, dirty.reason).

// That the walk tells NoteLeft of a row that it leaves is proved in
// harness_sync_commit.cc.

// Not covered: what its caller makes of the answer (PeriodicSync::CountLeft),
// which also counts the rows that a request has changed since the walk began. A
// point that had to commit (due_) is taken for one that did: CountLeft asks
// only once the point has ended without an error, and a failed commit is one.
#include <sys/stat.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <type_traits>

#include "absl/random/random.h"
#include "absl/status/statusor.h"
#include "bedrock/sqlite.h"
#include "dcfs/context.h"
#include "dcfs/metadata_cache.h"
#include "dcfs/sync_point.h"
#include "tools/parser_proof/io_ghost.h"
#include "tools/parser_proof/sync_left_ghost.h"

namespace dcfs {
namespace {

// The private members of SyncPoint: an explicit instantiation may name them
// ([temp.spec.general]/6), and its friend hands them out.
template <typename Tag, auto member>
struct Exposed {
  friend constexpr auto Of(Tag) { return member; }
};
struct NoteLeftTag {};
constexpr auto Of(NoteLeftTag);
template struct Exposed<NoteLeftTag, &SyncPoint::NoteLeft>;
struct BeganTag {};
constexpr auto Of(BeganTag);
template struct Exposed<BeganTag, &SyncPoint::began_>;
struct WalkedFromTag {};
constexpr auto Of(WalkedFromTag);
template struct Exposed<WalkedFromTag, &SyncPoint::walked_from_>;
struct TimesHeldBackTag {};
constexpr auto Of(TimesHeldBackTag);
template struct Exposed<TimesHeldBackTag, &SyncPoint::times_held_back_>;
struct DueTag {};
constexpr auto Of(DueTag);
template struct Exposed<DueTag, &SyncPoint::due_>;

// A T that is never constructed, for a reference that nothing looks behind.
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

constexpr size_t kRows = 3;
using Rows = std::array<DirtyRow, kRows>;

// Any row there may be in the table: the clock gives no row a seq of 0.
DirtyRow AnyRow(InodeId id) {
  DirtyRow row = {.id = id,
                  .mode = Any32("mode"),
                  .needs = static_cast<DirtyNeeds>(Any32("needs")),
                  .seq = Any64("seq"),
                  .reason = static_cast<DirtyReason>(Any32("reason"))};
  Assume(row.needs >= DirtyNeeds::kCreated && row.needs <= DirtyNeeds::kFailed);
  Assume(row.reason >= DirtyReason::kMutation &&
         row.reason <= DirtyReason::kStore);
  Assume(row.seq != 0 && row.seq != kFailedDirectory);
  return row;
}

// What the point did besides.
struct Walked {
  bool committed = false;
  bool times_held_back = false;
};

// Whether the point has left `row`, which it met and did not sync.
bool IsLeft(const DirtyRow &row, const Walked &walked) {
  bool own_call = S_ISREG(row.mode) &&
                  (row.needs == DirtyNeeds::kWritten || walked.times_held_back);
  return own_call || !walked.committed;
}

// `told`: the seq that is to drive the next point for rows of `reason`, and
// `newer` the oldest one's made since the walk began, 0 for none. That it is
// one's that is left:
void CheckWhose(uint64_t told, DirtyReason reason, uint64_t newer,
                const Rows &rows, const Walked &walked) {
  bool there = newer != 0 && told == newer;
  bool store = false;
  bool covered = false;
  for (const DirtyRow &row : rows) {
    bool of_reason = row.reason == reason;
    bool left = IsLeft(row, walked);
    there = there || (of_reason && left && told == row.seq);
    covered = covered || (of_reason && !left && told == row.seq);
    store = store || (row.reason == DirtyReason::kStore && told == row.seq);
  }
  if (told != 0 && !there) {
    Check(!store, "an-unseen-store-drives");
    Check(!covered, "a-covered-row-drives");
    Check(false, "nobodys-seq");
  }
}

// And the oldest one's.
void CheckTold(uint64_t told, DirtyReason reason, uint64_t newer,
               const Rows &rows, const Walked &walked) {
  CheckWhose(told, reason, newer, rows, walked);
  Check(newer == 0 || (told != 0 && told <= newer), "a-newer-row-forgotten");
  for (const DirtyRow &row : rows) {
    if (row.reason != reason || !IsLeft(row, walked)) continue;
    Check(told != 0 && told <= row.seq, "a-left-row-forgotten");
  }
}

void Prove() {
  SyncPoint point(
      DirtyBounds{.mutation = Any64("old"), .atime = Any64("old-atime")});
  g_left.walk_clock = Any64("walk-clock");
  g_left.newer = {.mutation = Any64("newer"), .atime = Any64("newer-atime")};
  g_left.refused = Either("refused");
  point.*Of(WalkedFromTag()) = {.fills = {}, .seq = g_left.walk_clock};
  point.*Of(BeganTag()) = {.fills = {}, .seq = Any64("clock")};
  Walked walked = {.committed = Either("committed"),
                   .times_held_back = Either("times-held-back")};
  point.*Of(DueTag()) = walked.committed;
  point.*Of(TimesHeldBackTag()) = walked.times_held_back;

  Rows rows;
  for (size_t i = 0; i < kRows; ++i) {
    rows[i] = AnyRow(static_cast<InodeId>(i) + 2);
    (point.*Of(NoteLeftTag()))(rows[i]);
  }

  Storage<sqlite3::Connection> db;
  Storage<std::remove_reference_t<decltype(Context::mounts)>> mounts;
  Storage<absl::BitGen> numbers;
  Storage<Context> ctx;
  new (&ctx.value)
      Context{.db = db.value, .mounts = mounts.value, .rng = numbers.value};
  absl::StatusOr<OldestDirty> left = point.Left(ctx.value);
  Check(left.ok() == !g_left.refused, "a-statements-failure");
  if (left.ok()) {
    CheckTold(left->mutation, DirtyReason::kMutation, g_left.newer.mutation,
              rows, walked);
    CheckTold(left->atime, DirtyReason::kAtime, g_left.newer.atime, rows,
              walked);
  }
#ifdef VACUITY_ACCEPT
  // After a commit, a written file older than what is newer.
  bool found_accept = left.ok() && walked.committed &&
                      g_left.newer.mutation != 0 && left->mutation != 0 &&
                      left->mutation < g_left.newer.mutation;
  Check(!found_accept, "vacuity-accept");
#endif
#ifdef VACUITY_REFUSE
  Check(left.ok(), "vacuity-refuse");
#endif
}

}  // namespace
}  // namespace dcfs

int main() {
  dcfs::Prove();
  return 0;
}
