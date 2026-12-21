// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef DCFS_LIFETIME_TABLE_H_
#define DCFS_LIFETIME_TABLE_H_

// The lifetime table: what dcfs keeps for each nodeid the kernel may hold
// (formal/lifetime.tla), as a value that changes only by Step. It is the
// first slice of a core with no I/O (docs/plan/notes/
// pure-core-trace-validation-2026-12-21.md, "Slice 1"): Step makes no
// system call, touches no database, reads no clock and logs nothing; what
// must then be done is returned as effects, in the order the shell must do
// them, and an effect that needs an answer (OpenHold) is answered by the
// next input (HoldResult).
//
// It decides what DirCacheFS decides today in lookups_, written_ and
// removed_ (dcfs/dir_cache_fs.h): the kernel's lookups counted
// (DirCacheFS::ReplyEntry and the other ++lookups_), their FORGET
// (DropLookups, DirCacheFS::Forget, DirCacheFS::ForgetMulti), the written
// files and their held descriptors (DirCacheFS::BeginWriting,
// DirCacheFS::Release's hold, DirCacheFS::NoteRowBack), the removed
// records (DirCacheFS::RetiredInMemory, DirCacheFS::LinkRemoved,
// DirCacheFS::SettleReinstated, DirCacheFS::ForgetRecord) and DESTROY's
// (DirCacheFS::Destroy). DirCacheFS does not use it yet: its own checks
// are dcfs/lifetime_table_test.cc and the walk against the lifetime model
// (dcfs/testonly/lifetime_walk.h).
//
// `Fd` is the descriptor type: FileDescriptor for the daemon, a token in
// the checks (a template parameter chosen where the table is made, never a
// setter: russ, 2026-12-21). The table never closes one: each Fd it was
// given leaves it in an effect (CloseFd, DropRecord, Reconcile), or with
// the table itself, or, only for an input Step refuses, with that input.
// `Row` is a removed record's deleted row (CachedAttr for the daemon),
// which the table keeps and hands back without reading.

#include <cstddef>
#include <cstdint>
#include <optional>
#include <utility>
#include <variant>
#include <vector>

#include "absl/container/btree_map.h"
#include "absl/container/flat_hash_map.h"
#include "absl/functional/overload.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "dcfs/lifetime.h"
#include "dcfs/status.h"

namespace dcfs {

template <typename Fd, typename Row>
class LifetimeTable {
 public:
  // --- Inputs: what the shell did or learned --------------------------

  // An entry reply that hands `id` to the kernel reached it (ReplyEntry,
  // a READDIRPLUS entry other than "." and "..", CREATE, TMPFILE).
  struct EntryReplied {
    Ino id;
  };
  // A writable open of `id` begins (BeginWriting).
  struct WritableOpenBegan {
    Ino id;
  };
  // The row of `id`, a removed object, is back in the cache (a LINK's
  // record, or a resolve that reinstated it: NoteRowBack's callers).
  struct RowGivenBack {
    Ino id;
  };
  // A LINK named removed object `id` again but could not record it
  // (LinkRemoved; Removed::named).
  struct RecordNamed {
    Ino id;
  };
  // The last release of `id`; `row_goes` if its row is being retired (its
  // last link is gone: Release's delete_row).
  struct LastReleased {
    Ino id;
    bool row_goes;
  };
  // The answer to OpenHold: the O_PATH descriptor opened, or none (it
  // could not be opened).
  struct HoldResult {
    Ino id;
    std::optional<Fd> fd;
  };
  // `id`'s row was deleted (RetireRemoved, a removal's phase 3): `held`,
  // the descriptor taken for it, if any; `row`, the row it had, if it had
  // one.
  struct Retired {
    Ino id;
    std::optional<Fd> held;
    std::optional<Row> row;
  };
  // A FORGET of `n` lookups of `id`, or each entry of a FORGET_MULTI.
  struct Forgetting {
    Ino id;
    uint64_t n;
  };
  struct Forgot {
    Forgetting forget;
  };
  struct ForgotBatch {
    std::vector<Forgetting> forgets;
  };
  // A TMPFILE that was never replied is undone (Tmpfile's undo).
  struct TmpfileUndone {
    Ino id;
  };
  // DESTROY: the kernel let go of every nodeid.
  struct Destroyed {};
  using Input = std::variant<EntryReplied, WritableOpenBegan, RowGivenBack,
                             RecordNamed, LastReleased, HoldResult, Retired,
                             Forgot, ForgotBatch, TmpfileUndone, Destroyed>;

  // --- Effects: what the shell does next, in order ---------------------

  // Close `fd` (by dropping it).
  struct CloseFd {
    Fd fd;
  };
  // `id` now has a removed record (RemovedRecords::Keep's identities).
  struct KeepRecord {
    Ino id;
  };
  // `id`'s removed record goes: if `give_row_back`, its object has a name
  // and gets its row back first (RecordNamedRow); then `fd` closes.
  struct DropRecord {
    Ino id;
    Fd fd;
    Row row;
    bool give_row_back;
  };
  // Open an O_PATH descriptor on `id` to hold until its last FORGET (from
  // its open file, or its removed record's descriptor), and answer
  // HoldResult.
  struct OpenHold {
    Ino id;
  };
  // A written file's last release found the cap of held descriptors
  // reached (Release's warning).
  struct HoldCapReached {};
  // A FORGET of more lookups than were counted (DropLookups's error): it
  // is taken as the last.
  struct LogUndercount {
    Ino id;
    uint64_t n;
    uint64_t counted;
  };
  // `id`'s last lookup is gone (Forget's placeholders_.erase).
  struct LastLookupGone {
    Ino id;
  };
  // Reconcile these written files, each with its held descriptor if it
  // had one (ReconcileWritten).
  struct Reconciled {
    Ino id;
    std::optional<Fd> held;
  };
  struct Reconcile {
    std::vector<Reconciled> files;
  };
  // After the reconciliation: `id`'s warnings may be given again
  // (bad_time_warned_.erase).
  struct ForgetWarnings {
    Ino id;
  };
  // A step of `id`'s lifetime ended (the LifetimeChanged event): `after`
  // is what the table keeps for it (refs, which the table does not keep,
  // is 0).
  struct Noted {
    Ino id = 0;
    LifetimeStep step = LifetimeStep::kLookup;
    uint64_t arg = 0;
    Lifetime after;
  };
  using Effect = std::variant<CloseFd, KeepRecord, DropRecord, OpenHold,
                              HoldCapReached, LogUndercount, LastLookupGone,
                              Reconcile, ForgetWarnings, Noted>;
  using Effects = std::vector<Effect>;

  // The most descriptors held at once on written files: DirCacheFS's
  // MaxHeldFds (design.md, "mmap after close"; review M-1).
  explicit LifetimeTable(size_t max_held) : max_held_(max_held) {}
  // Neither copied nor moved: the held count and the entries are one thing.
  LifetimeTable(const LifetimeTable &) = delete;
  LifetimeTable &operator=(const LifetimeTable &) = delete;
  LifetimeTable(LifetimeTable &&) = delete;
  LifetimeTable &operator=(LifetimeTable &&) = delete;
  ~LifetimeTable() = default;

  // Applies `input`. Fails, changing nothing, on an input out of order: one
  // other than the HoldResult an OpenHold asked for, a HoldResult nothing
  // asked for, or a RowGivenBack or RecordNamed of a nodeid with no
  // removed record. A refused input's Fd goes with it.
  absl::StatusOr<Effects> Step(Input input) {
    return UnimplementedErrorBuilder()
           << "LifetimeTable::Step of input " << input.index() << " (cap "
           << max_held_ << ")";
  }

  // The kernel's lookups of `id` counted; nullopt: none.
  std::optional<uint64_t> Counted(Ino id) const {
    auto it = lookups_.find(id);
    if (it == lookups_.end()) return std::nullopt;
    return it->second;
  }
  // Whether a removed record answers for `id`.
  bool HasRecord(Ino id) const { return records_.contains(id); }
  // What the table keeps for `id`, as the lifetime traces carry it (refs is
  // the shell's: 0 here). The one projection of the table onto the model's
  // nodeid state: lk, rec, wr (formal/LifetimeTrace.tla, Matches).
  Lifetime Of(Ino id) const {
    Lifetime kept;
    kept.lookups = Counted(id).value_or(0);
    kept.removed = HasRecord(id);
    if (auto it = written_.find(id); it != written_.end()) {
      kept.written = it->second.has_value() ? Lifetime::Written::kHeld
                                            : Lifetime::Written::kNoFd;
    }
    return kept;
  }

 private:
  // DirCacheFS::Destroy's batch: each one phase 1 (ReconcileWritten).
  static constexpr size_t kDestroyBatch = 4096;

  // A removed object whose nodeid the kernel holds (DirCacheFS::Removed).
  struct Record {
    Fd fd;
    Row row;
    bool named = false;
  };

  const size_t max_held_;
  // The kernel's lookup count (FUSE's nlookup) of every nodeid it holds
  // (DirCacheFS::lookups_).
  absl::flat_hash_map<Ino, uint64_t> lookups_;
  // The written files, each with its held descriptor if it has one
  // (DirCacheFS::written_), and how many hold one. Ordered, as records_ is,
  // because DESTROY goes through them in nodeid order.
  absl::btree_map<Ino, std::optional<Fd>> written_;
  // The removed records (DirCacheFS::removed_).
  absl::btree_map<Ino, Record> records_;
};

}  // namespace dcfs

#endif  // DCFS_LIFETIME_TABLE_H_
