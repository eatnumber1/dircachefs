// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What a change that was made behind dcfs does to the cache
// (dcfs/backing.cc:ReconcileAttrs, as it is, with WriteAttrs and
// MayStoreUnseen), for crux-llvm, over the stubs of the metadata cache
// (cache_stubs.cc) and of the warning's text (reconcile_stubs.cc).
//
// Proved, for every inode id, any attributes that the row has, any mask, mode,
// owners, link count, size and times of the fresh statx, those that are no
// times included, and every failure of a statement or of the begin or commit of
// a transaction:
// - nothing changes and nothing is told if the row's attributes are not
//   current, if a mutation of the inode may explain the difference, or if no
//   field that the statx has and that is compared differs, the access time
//   being compared only with what a time may be;
// - otherwise the row has the statx's attributes, and is taken for current only
//   if its times are times, the file has a link and the kernel cannot store to
//   it unseen;
// - a directory loses its negative dentries exactly if its modification or
//   change time differs, and the extended attributes are unknown exactly if the
//   change time does, in the one transaction that records the attributes;
// - of a directory that a mount covers the attributes alone are recorded;
// - the change is told once, if it was recorded and no mount covers it;
// - an error leaves everything as it was, and tells nothing.
//
// Not covered: a file on NFS whose last name became one of the client's own
// (Context::hidden_files); the warning; a time whose seconds do not fit 32
// bits; a caller's own transaction (RecordChild), whose rollback may follow
// after the change was told; that each stub is what its function does.

#include <linux/stat.h>
#include <sys/stat.h>

#include <cstdint>
#include <memory>
#include <type_traits>

#include "absl/container/flat_hash_set.h"
#include "absl/random/random.h"
#include "absl/status/status.h"
#include "absl/time/time.h"
#include "bedrock/sqlite.h"
#include "dcfs/backing.h"
#include "dcfs/change_clock.h"
#include "dcfs/context.h"
#include "dcfs/lifetime.h"
#include "dcfs/metadata_cache.h"
#include "dcfs/protocol_events.h"
#include "dcfs/written_files.h"
#include "tools/parser_proof/cache_ghost.h"
#include "tools/parser_proof/cleared.h"
#include "tools/parser_proof/io_ghost.h"

namespace dcfs {
namespace {

constexpr uint32_t kNanoseconds = 1'000'000'000;

// A T that is never constructed, for a reference that nothing looks behind, or
// never destroyed, for one whose destructor is no part of the proof.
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

class Events : public ProtocolEvents {
 public:
  void OutOfBandChange(Context &, Ino id) override {
    Check(id == g_cache.id, "event-inode");
    ++told;
  }
  int told = 0;
};

// A time of the row: any that is one.
struct RowTime {
  int64_t seconds = 0;
  uint32_t nanoseconds = 0;
};
RowTime AnyTime() {
  RowTime time = {.seconds = static_cast<int32_t>(Any32("row-seconds")),
                  .nanoseconds = Any32("row-nanoseconds")};
  Assume(time.nanoseconds < kNanoseconds);
  return time;
}
absl::Time TimeOf(const RowTime &time) {
  return absl::TimeFromTimespec(
      {.tv_sec = time.seconds, .tv_nsec = time.nanoseconds});
}

bool IsTime(const struct statx_timestamp &time) {
  return time.tv_nsec < kNanoseconds;
}

struct statx_timestamp AnyStatxTime() {
  struct statx_timestamp time = {};
  time.tv_sec = static_cast<int32_t>(Any32("seconds"));
  time.tv_nsec = Any32("nanoseconds");
  return time;
}

void AnyFreshStatx() {
  struct statx &stx = g_cache.stx;
  stx.stx_mask = Any32("mask");
  stx.stx_mode = static_cast<uint16_t>(Any32("mode"));
  stx.stx_uid = Any32("uid");
  stx.stx_gid = Any32("gid");
  stx.stx_nlink = Any32("nlink");
  stx.stx_size = Any64("size");
  stx.stx_atime = AnyStatxTime();
  stx.stx_mtime = AnyStatxTime();
  stx.stx_ctime = AnyStatxTime();
  g_cache.times_are_times =
      IsTime(stx.stx_atime) && IsTime(stx.stx_mtime) && IsTime(stx.stx_ctime);
}

// What differs, by the row's attributes and the statx's.
struct Differs {
  bool mtime = false;
  bool ctime = false;
  bool any = false;
};

bool Has(unsigned int mask) { return (g_cache.stx.stx_mask & mask) == mask; }

bool TimeDiffers(unsigned int mask, const RowTime &row,
                 const struct statx_timestamp &fresh) {
  return Has(mask) && (!IsTime(fresh) || row.seconds != fresh.tv_sec ||
                       row.nanoseconds != fresh.tv_nsec);
}

// The row, and what of the statx differs from it.
Differs AnyRow(CachedAttr &cached) {
  const struct statx &stx = g_cache.stx;
  cached.valid = Either("row-valid");
  cached.st.st_mode = Any32("row-mode");
  cached.st.st_uid = Any32("row-uid");
  cached.st.st_gid = Any32("row-gid");
  cached.st.st_nlink = Any32("row-nlink");
  cached.st.st_size = static_cast<int64_t>(Any64("row-size"));
  RowTime atime = AnyTime();
  RowTime mtime = AnyTime();
  RowTime ctime = AnyTime();
  if (Either("row-has-times")) {
    cached.times = {
        .atime = TimeOf(atime), .mtime = TimeOf(mtime), .ctime = TimeOf(ctime)};
  }
  Differs differs = {.mtime = TimeDiffers(STATX_MTIME, mtime, stx.stx_mtime),
                     .ctime = TimeDiffers(STATX_CTIME, ctime, stx.stx_ctime)};
  bool mode = Has(STATX_TYPE | STATX_MODE) && cached.st.st_mode != stx.stx_mode;
  bool owner = (Has(STATX_UID) && cached.st.st_uid != stx.stx_uid) ||
               (Has(STATX_GID) && cached.st.st_gid != stx.stx_gid);
  bool links = Has(STATX_NLINK) && cached.st.st_nlink != stx.stx_nlink;
  bool size = Has(STATX_SIZE) &&
              static_cast<uint64_t>(cached.st.st_size) != stx.stx_size;
  bool atime_is_none = Has(STATX_ATIME) && !IsTime(stx.stx_atime);
  differs.any = mode || owner || links || size || differs.mtime ||
                differs.ctime || atime_is_none;
  return differs;
}

void CheckRecorded(const Differs &differs, bool covered) {
  Check(g_cache.row.recorded == g_cache.times_are_times, "recorded");
  Check(g_cache.row.known == (g_cache.times_are_times && !g_cache.unseen &&
                              g_cache.stx.stx_nlink != 0),
        "taken-for-current");
  bool relist = !covered && S_ISDIR(g_cache.stx.stx_mode) &&
                (differs.mtime || differs.ctime);
  Check(g_cache.row.negatives_kept == !relist, "negative-dentries");
  Check(g_cache.row.xattrs_kept == (covered || !differs.ctime), "xattrs");
}

void Prove() {
  g_cache.id = static_cast<InodeId>(Any64("id"));
  g_cache.row.known = true;
  g_cache.fill_allowed = Either("fill-allowed");
  g_cache.no_read_since_the_fill = true;
  AnyFreshStatx();

  Storage<sqlite3::Connection> db;
  Storage<std::remove_reference_t<decltype(Context::mounts)>> mounts;
  Storage<absl::BitGen> numbers;
  Events events;
  // Each set holds one id, any: the inode's or another's.
  auto any_id = [] { return static_cast<int64_t>(Any64("held")); };
  Storage<absl::flat_hash_set<int64_t>> writable;
  Storage<absl::flat_hash_set<int64_t>> open;
  Storage<WrittenFiles> written;
  Storage<RemovedIdentities> removed;
  std::construct_at(&writable.value);
  std::construct_at(&open.value);
  std::construct_at(&written.value);
  std::construct_at(&removed.value);
  int64_t writable_id = any_id();
  int64_t open_id = any_id();
  int64_t dead_id = any_id();
  int64_t written_id = any_id();
  int64_t reinstated_id = any_id();
  int64_t covered_id = any_id();
  writable.value.insert(writable_id);
  open.value.insert(open_id);
  Storage<Context> ctx;
  // In place: a move would read what the map of another leaves unset.
  new (Cleared(ctx.value))
      Context{.db = db.value, .mounts = mounts.value, .rng = numbers.value};
  ctx.value.open_for_write = &writable.value;
  ctx.value.open_files = &open.value;
  ctx.value.written = &written.value;
  ctx.value.removed = &removed.value;
  written.value.Add(AnswerMark(ctx.value.answers, written_id), written_id);
  removed.value.NoteReinstated(AnswerMark(ctx.value.answers, reinstated_id),
                               reinstated_id);
  ctx.value.events = &events;
  ctx.value.dead_held.insert(dead_id);
  ctx.value.files_unseen = Either("files-unseen");
  ctx.value.mountpoints.ids.emplace(covered_id, "");
  g_cache.unseen = writable_id == g_cache.id || open_id == g_cache.id ||
                   dead_id == g_cache.id || written_id == g_cache.id ||
                   reinstated_id == g_cache.id ||
                   (ctx.value.files_unseen && S_ISREG(g_cache.stx.stx_mode));
  bool covered = covered_id == g_cache.id;

  CachedAttr cached;
  Differs differs = AnyRow(cached);
  CacheFill snapshot = BeginFill(ctx.value);
  absl::Status answer =
      ReconcileAttrs(ctx.value, snapshot, g_cache.id, cached, g_cache.stx);

  Check(g_cache.transactions == 0, "transaction-left-open");
  bool changed = cached.valid && cached.times.has_value() &&
                 g_cache.fill_allowed && differs.any;
  if (answer.ok() && changed) {
    CheckRecorded(differs, covered);
    Check(events.told == (covered ? 0 : 1), "told");
  } else {
    Check(answer.ok() || changed, "error-of-nothing");
    Check(g_cache.row.known && !g_cache.row.recorded &&
              g_cache.row.negatives_kept && g_cache.row.xattrs_kept,
          "nothing-changes");
    Check(events.told == 0, "told-of-nothing");
  }
#ifdef VACUITY_ACCEPT
  // A directory's change, with all that goes with it.
  bool found_accept =
      answer.ok() && !g_cache.row.negatives_kept && g_cache.row.known;
  Check(!found_accept, "vacuity-accept");
#endif
#ifdef VACUITY_REFUSE
  Check(answer.ok(), "vacuity-refuse");
#endif
}

}  // namespace
}  // namespace dcfs

int main() {
  dcfs::Prove();
  return 0;
}
