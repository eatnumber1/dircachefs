// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What a sync point decides of one dirty row (dcfs/sync_point.cc, as it is:
// Due, OldChange, Committed, NameDurable and FileNameDurable), for crux-llvm,
// over the stubs of the fill guards and of the names (sync_point_stubs.cc).

// Proved, for a row of any seq, need and reason, any bounds and any moment at
// which the point began or committed. A row is due exactly if its seq is within
// its reason's bound and it has not failed. A row goes with a commit only if it
// was made before the commit began, no change of its object began or ended
// since, the kernel is not writing to it, and its own fsync did not fail. Where
// its own call comes before the commit (ext4), none since the walk began.

// A directory's row that is no old change leaves no name undurable that the
// directory had as the point began. A file's names are found durable exactly if
// that is known: each directory known to hold it has no row, or had none at
// some moment since the point began and the file has not changed since; with
// none known, no directory's old change is left.

// Not covered: which rows the point meets, that the calls it makes on them
// succeeded, and what it leaves to a later point (harness_sync_left.cc).
// Committed says yes to a failed row too. A walk of one commit meets none: what
// its two statements read of each small table is compared with that
// (dcfs/testonly/sql_entries.cc, NextDirtyAll and NextDirtyWritten).
#include <sys/stat.h>

#include <cstdint>
#include <type_traits>

#include "absl/random/random.h"
#include "absl/status/statusor.h"
#include "bedrock/sqlite.h"
#include "dcfs/backing_filesystem.h"
#include "dcfs/context.h"
#include "dcfs/metadata_cache.h"
#include "dcfs/sync_point.h"
#include "tools/parser_proof/io_ghost.h"
#include "tools/parser_proof/sync_point_ghost.h"

namespace dcfs {
namespace {

// The private members of SyncPoint: an explicit instantiation may name them
// ([temp.spec.general]/6), and its friend hands them out.
template <typename Tag, auto member>
struct Exposed {
  friend constexpr auto Of(Tag) { return member; }
};
struct DueTag {};
constexpr auto Of(DueTag);
template struct Exposed<DueTag, &SyncPoint::Due>;
struct OldChangeTag {};
constexpr auto Of(OldChangeTag);
template struct Exposed<OldChangeTag, &SyncPoint::OldChange>;
struct CommittedTag {};
constexpr auto Of(CommittedTag);
template struct Exposed<CommittedTag, &SyncPoint::Committed>;
struct FileNameDurableTag {};
constexpr auto Of(FileNameDurableTag);
template struct Exposed<FileNameDurableTag, &SyncPoint::FileNameDurable>;
struct BeganTag {};
constexpr auto Of(BeganTag);
template struct Exposed<BeganTag, &SyncPoint::began_>;
struct WalkedFromTag {};
constexpr auto Of(WalkedFromTag);
template struct Exposed<WalkedFromTag, &SyncPoint::walked_from_>;
struct TimesHeldBackTag {};
constexpr auto Of(TimesHeldBackTag);
template struct Exposed<TimesHeldBackTag, &SyncPoint::times_held_back_>;
struct TriedTag {};
constexpr auto Of(TriedTag);
template struct Exposed<TriedTag, &SyncPoint::tried_>;
struct DirectoryLeftTag {};
constexpr auto Of(DirectoryLeftTag);
template struct Exposed<DirectoryLeftTag, &SyncPoint::directory_left_>;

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

// Any row there may be in the table: the clock gives no row a seq of 0.
DirtyRow AnyRow() {
  DirtyRow row = {.id = kSyncedObject,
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

void ProveDue(const SyncPoint &point, const DirtyBounds &old,
              const DirtyRow &row) {
  bool due = (point.*Of(DueTag()))(row);
  if (due) Check(row.needs != DirtyNeeds::kFailed, "due-though-failed");
  bool is_old = row.reason == DirtyReason::kAtime ? row.seq <= old.atime
                                                  : row.seq <= old.mutation;
  Check(due == (is_old && row.needs != DirtyNeeds::kFailed), "due");
}

// Of a directory. A row with a seq past the clock's as the point began was made
// after that: just before, the directory had none, and its names were durable.
void ProveOldChange(const SyncPoint &point, uint64_t began,
                    const DirtyRow &row) {
  bool made_since = row.seq > began;
  bool names_undurable = row.reason == DirtyReason::kMutation &&
                         (!made_since || row.needs == DirtyNeeds::kFailed);
  bool told = (point.*Of(OldChangeTag()))(row);
  if (names_undurable) Check(told, "undurable-names-forgotten");
  if (told) Check(names_undurable, "old-change");
}

void ProveCommitted(const Context &ctx, const SyncPoint &point, uint64_t began,
                    bool failed, const DirtyRow &row) {
  bool committed = (point.*Of(CommittedTag()))(ctx, row);
  // A file whose data, or whose times, no commit takes by itself; on ext4 the
  // call that sees to them comes first, and requests are served between.
  bool own_call_first =
      ctx.filesystem.sync_scheme == SyncScheme::kOneCommitProvedLater &&
      S_ISREG(row.mode) &&
      (row.needs == DirtyNeeds::kWritten || point.*Of(TimesHeldBackTag()));
  if (committed) {
    Check(row.seq <= began, "committed-made-after");
    Check(!g_sync.kept, "committed-though-kept");
    Check(!failed, "committed-though-failed");
    Check(!g_sync.changed, "committed-though-changed");
    Check(!own_call_first || !g_sync.changed_since_walk,
          "committed-though-written-between");
  }
  Check(committed || row.seq > began || g_sync.kept || failed ||
            g_sync.changed || g_sync.pruned ||
            (own_call_first && g_sync.changed_since_walk),
        "covered-but-left");
}

// Whether every name the object has in `holder` is durable.
bool NamesDurable(const GhostHolder &holder, uint64_t began) {
  if (!holder.row) return true;
  // Those it had at the moment since the point began at which there was no row,
  // if it has got none since.
  return !holder.failed && holder.seq > began && !g_sync.changed;
}

// What the directories known to hold the object say together.
struct KnownNames {
  bool any = false;
  bool any_row = false;
  bool all_durable = true;
};
KnownNames NamesOf(uint64_t began) {
  KnownNames names;
  for (const GhostHolder &holder : g_sync.holders) {
    if (!holder.known) continue;
    names.any = true;
    names.any_row = names.any_row || holder.row;
    names.all_durable = names.all_durable && NamesDurable(holder, began);
  }
  return names;
}

// `durable`: what the point found.
void CheckKnownNames(bool durable, const KnownNames &names) {
  if (durable) {
    for (const GhostHolder &holder : g_sync.holders) {
      Check(!holder.known || !holder.row || !holder.failed,
            "name-in-a-failed-directory");
    }
    Check(names.all_durable, "name-not-durable");
  }
  Check(durable || !names.all_durable || (names.any_row && g_sync.pruned),
        "durable-but-left");
#ifdef VACUITY_ACCEPT
  // The rarest: in a directory that has a row again.
  if (durable && names.any_row) Check(false, "vacuity-accept");
#endif
}

void CheckUnknownNames(bool durable, bool directory_left) {
  bool all_were = !directory_left && !g_sync.changed;
  if (durable) Check(all_were, "unknown-name-not-durable");
  Check(durable || !all_were || g_sync.pruned, "unknown-but-left");
}

void ProveNameDurable(Context &ctx, const SyncPoint &point, uint64_t began,
                      bool directory_left) {
  absl::StatusOr<bool> durable =
      (point.*Of(FileNameDurableTag()))(ctx, kSyncedObject);
  Check(durable.ok() == !g_sync.holders_refused, "names-answer");
#ifdef VACUITY_REFUSE
  if (!durable.ok()) Check(false, "vacuity-refuse");
#endif
  KnownNames names = NamesOf(began);
  if (durable.ok() && names.any) CheckKnownNames(*durable, names);
  if (durable.ok() && !names.any) CheckUnknownNames(*durable, directory_left);
}

void Prove() {
  DirtyBounds old = {.mutation = Any64("old"), .atime = Any64("old-atime")};
  SyncPoint point(old);
  ObjectSnapshot began = {.fills = {.seq = Any64("fills")},
                          .seq = Any64("clock")};
  g_sync.fills = began.fills.seq;
  g_sync.changed = Either("changed");
  g_sync.pruned = Either("pruned");
  ObjectSnapshot walked_from = {.fills = {.seq = Any64("walk-fills")},
                                .seq = Any64("walk-clock")};
  g_sync.one_commit = true;
  g_sync.walk_fills = walked_from.fills.seq;
  g_sync.changed_since_walk = Either("changed-since-walk");
  Assume(walked_from.fills.seq <= began.fills.seq);
  Assume(!g_sync.changed || g_sync.changed_since_walk);
  Assume(walked_from.fills.seq != began.fills.seq ||
         g_sync.changed == g_sync.changed_since_walk);
  g_sync.kept = Either("kept");
  g_sync.holders_refused = Either("holders-refused");
  for (GhostHolder &holder : g_sync.holders) {
    holder = {.known = Either("known"),
              .row = Either("row"),
              .failed = Either("failed-holder"),
              .seq = Any64("holder-seq")};
    Assume(holder.seq != 0 && holder.seq != kFailedDirectory);
  }
  point.*Of(BeganTag()) = began;
  point.*Of(WalkedFromTag()) = walked_from;
  point.*Of(TimesHeldBackTag()) = Either("times-held-back");
  bool failed = Either("failed");
  (point.*Of(TriedTag())).insert(failed ? kSyncedObject : kAnotherObject);
  bool directory_left = Either("directory-left");
  point.*Of(DirectoryLeftTag()) = directory_left;

  Storage<sqlite3::Connection> db;
  Storage<std::remove_reference_t<decltype(Context::mounts)>> mounts;
  Storage<absl::BitGen> numbers;
  Storage<Context> ctx;
  new (&ctx.value)
      Context{.db = db.value, .mounts = mounts.value, .rng = numbers.value};
  ctx.value.filesystem.sync_scheme = Either("proved-later")
                                         ? SyncScheme::kOneCommitProvedLater
                                         : SyncScheme::kOneCommit;

  DirtyRow row = AnyRow();
  ProveDue(point, old, row);
  ProveOldChange(point, began.seq, row);
  ProveCommitted(ctx.value, point, began.seq, failed, row);
  ProveNameDurable(ctx.value, point, began.seq, directory_left);
}

}  // namespace
}  // namespace dcfs

int main() {
  dcfs::Prove();
  return 0;
}
