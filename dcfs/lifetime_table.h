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
// (DirCacheFS::Destroy). DirCacheFS counts its lookups through it
// (DirCacheFS::lookups_); the written files and removed records are still
// its own written_ and removed_ (row F2004, slices 1.3b and 1.4). The
// table's own checks are dcfs/lifetime_table_test.cc and the walk against
// the lifetime model (dcfs/testonly/lifetime_walk.h).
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
#include "bedrock/status.h"
#include "dcfs/lifetime.h"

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
    if (pending_.has_value() && !std::holds_alternative<HoldResult>(input)) {
      return FailedPreconditionErrorBuilder()
             << "nodeid " << pending_->id << "'s hold was asked for and not "
             << "answered";
    }
    Effects effects;
    RETURN_IF_ERROR(std::visit(
        absl::Overload{
            [&](EntryReplied &in) { return Apply(in, effects); },
            [&](WritableOpenBegan &in) { return Apply(in, effects); },
            [&](RowGivenBack &in) { return Apply(in, effects); },
            [&](RecordNamed &in) { return Apply(in, effects); },
            [&](LastReleased &in) { return Apply(in, effects); },
            [&](HoldResult &in) { return Apply(in, effects); },
            [&](Retired &in) { return Apply(in, effects); },
            [&](Forgot &in) { return Apply(in, effects); },
            [&](ForgotBatch &in) { return Apply(in, effects); },
            [&](TmpfileUndone &in) { return Apply(in, effects); },
            [&](Destroyed &in) { return Apply(in, effects); },
        },
        input));
    return effects;
  }

  // The kernel's lookups of `id` counted; nullopt: none.
  std::optional<uint64_t> Counted(Ino id) const {
    auto it = lookups_.find(id);
    if (it == lookups_.end()) return std::nullopt;
    return it->second;
  }
  // Every nodeid the kernel holds, with its count (the bookkeeping's
  // LookupEntries and ForEachLookup). A hash table, for O(1) counting at
  // every entry reply: a walk of it takes a sorted copy (SortedKeys), never
  // its own order (tools/unordered_walk_sites.txt).
  const absl::flat_hash_map<Ino, uint64_t> &Counts() const { return lookups_; }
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
  // Which input asked for the hold being opened.
  enum class HoldFor { kRelease, kRowBack };
  struct Pending {
    Ino id;
    HoldFor hold_for;
  };

  absl::Status Apply(EntryReplied &in, Effects &) {
    ++lookups_[in.id];
    return absl::OkStatus();
  }

  absl::Status Apply(WritableOpenBegan &in, Effects &) {
    // A removed object gets no entry (BeginWriting): it has no row whose
    // attributes a mapping could leave stale.
    if (!records_.contains(in.id)) written_.try_emplace(in.id);
    return absl::OkStatus();
  }

  absl::Status Apply(RowGivenBack &in, Effects &effects) {
    if (!records_.contains(in.id)) {
      return FailedPreconditionErrorBuilder()
             << "nodeid " << in.id << " got its row back with no removed "
             << "record";
    }
    // A relinked object is a written file (NoteRowBack). It had no entry:
    // Retired took it, and WritableOpenBegan adds none to a removed object.
    written_.try_emplace(in.id);
    if (held_ < max_held_) {
      // The record's descriptor is what the hold is opened from, so the
      // record goes once it is answered.
      pending_ = Pending{.id = in.id, .hold_for = HoldFor::kRowBack};
      effects.emplace_back(OpenHold{.id = in.id});
      return absl::OkStatus();
    }
    DropRecordOf(in.id, /*give_row_back=*/false, effects);
    return absl::OkStatus();
  }

  absl::Status Apply(RecordNamed &in, Effects &) {
    auto it = records_.find(in.id);
    if (it == records_.end()) {
      return FailedPreconditionErrorBuilder()
             << "nodeid " << in.id << " was named with no removed record";
    }
    it->second.named = true;
    return absl::OkStatus();
  }

  absl::Status Apply(LastReleased &in, Effects &effects) {
    auto it = written_.find(in.id);
    // A retired row's entry goes with it (Retired); one held since an
    // earlier close stays.
    if (in.row_goes || it == written_.end() || it->second.has_value()) {
      return absl::OkStatus();
    }
    if (held_ < max_held_) {
      pending_ = Pending{.id = in.id, .hold_for = HoldFor::kRelease};
      effects.emplace_back(OpenHold{.id = in.id});
    } else {
      effects.emplace_back(HoldCapReached{});
    }
    return absl::OkStatus();
  }

  absl::Status Apply(HoldResult &in, Effects &effects) {
    if (!pending_.has_value() || pending_->id != in.id) {
      return FailedPreconditionErrorBuilder()
             << "a hold of nodeid " << in.id << " that was not asked for";
    }
    HoldFor hold_for = pending_->hold_for;
    pending_.reset();
    // OpenHold was asked for only for an entry holding none, with room,
    // and nothing came between.
    if (in.fd.has_value()) {
      written_[in.id] = std::move(in.fd);
      ++held_;
    }
    if (hold_for == HoldFor::kRowBack) {
      DropRecordOf(in.id, /*give_row_back=*/false, effects);
    }
    return absl::OkStatus();
  }

  absl::Status Apply(Retired &in, Effects &effects) {
    // Its held descriptor would keep the unlinked file's space allocated;
    // the removed record, if any, holds one (RetiredInMemory).
    TakeWritten(in.id, [&](std::optional<Fd> fd) {
      if (fd.has_value()) effects.emplace_back(CloseFd{.fd = *std::move(fd)});
    });
    // A row already gone leaves nothing to answer from; a nodeid the kernel
    // does not hold, nothing to answer.
    if (in.held.has_value() && in.row.has_value() && lookups_.contains(in.id)) {
      // In place of any record it had (RemovedRecords::Keep).
      if (records_.contains(in.id)) {
        DropRecordOf(in.id, /*give_row_back=*/false, effects);
      }
      records_.emplace(
          in.id, Record{.fd = *std::move(in.held), .row = *std::move(in.row)});
      effects.emplace_back(KeepRecord{.id = in.id});
    } else if (in.held.has_value()) {
      effects.emplace_back(CloseFd{.fd = *std::move(in.held)});
    }
    return absl::OkStatus();
  }

  absl::Status Apply(Forgot &in, Effects &effects) {
    std::vector<Reconciled> reconcile;
    bool last = Drop(in.forget, effects, reconcile);
    if (!reconcile.empty()) {
      effects.emplace_back(Reconcile{.files = std::move(reconcile)});
    }
    if (last) effects.emplace_back(ForgetWarnings{.id = in.forget.id});
    effects.emplace_back(Noted{.id = in.forget.id,
                               .step = LifetimeStep::kForgot,
                               .arg = in.forget.n,
                               .after = Of(in.forget.id)});
    return absl::OkStatus();
  }

  absl::Status Apply(ForgotBatch &in, Effects &effects) {
    // The batch's written files are reconciled together, after every entry
    // (one phase 1 for all: ReconcileWritten). An entry's state is final at
    // its own drop (the reconciliation changes nothing Of shows), so each
    // is noted there: the kernel may name a nodeid twice in one batch
    // (formal/lifetime.tla's ForgetMulti says how; row F3027).
    std::vector<Reconciled> reconcile;
    std::vector<Ino> dropped;
    for (const Forgetting &forget : in.forgets) {
      if (Drop(forget, effects, reconcile)) dropped.push_back(forget.id);
      effects.emplace_back(Noted{.id = forget.id,
                                 .step = LifetimeStep::kForgotInBatch,
                                 .arg = forget.n,
                                 .after = Of(forget.id)});
    }
    if (!reconcile.empty()) {
      effects.emplace_back(Reconcile{.files = std::move(reconcile)});
    }
    for (Ino id : dropped) effects.emplace_back(ForgetWarnings{.id = id});
    return absl::OkStatus();
  }

  absl::Status Apply(TmpfileUndone &in, Effects &effects) {
    TakeWritten(in.id, [&](std::optional<Fd> fd) {
      if (fd.has_value()) effects.emplace_back(CloseFd{.fd = *std::move(fd)});
    });
    return absl::OkStatus();
  }

  absl::Status Apply(Destroyed &, Effects &effects) {
    // The written files the kernel still held, in nodeid order, in batches;
    // then every removed record, as at its last FORGET, in nodeid order
    // (EraseInOrder's: a close may evict an unlinked file, which is I/O).
    // The nodeids are listed first: TakeWritten erases as it goes.
    std::vector<Ino> written;
    written.reserve(written_.size());
    for (const auto &[id, fd] : written_) written.push_back(id);
    for (size_t i = 0; i < written.size(); i += kDestroyBatch) {
      std::vector<Reconciled> batch;
      for (size_t j = i; j < written.size() && j < i + kDestroyBatch; ++j) {
        TakeWritten(written[j], [&](std::optional<Fd> fd) {
          batch.push_back(Reconciled{.id = written[j], .held = std::move(fd)});
        });
      }
      effects.emplace_back(Reconcile{.files = std::move(batch)});
    }
    while (!records_.empty()) {
      DropRecordOf(records_.begin()->first, records_.begin()->second.named,
                   effects);
    }
    lookups_.clear();
    return absl::OkStatus();
  }

  // Takes `forget.n` of `forget.id`'s lookups off; whether that was its
  // last (DropLookups). At the last: its record goes, and its written_
  // entry into `reconcile`.
  bool Drop(const Forgetting &forget, Effects &effects,
            std::vector<Reconciled> &reconcile) {
    auto it = lookups_.find(forget.id);
    bool last = true;
    if (it == lookups_.end() || it->second < forget.n) {
      // Some reply that handed out the nodeid was not counted. A removed
      // record for it may then go too early (its last references get
      // ESTALE), never too late.
      effects.emplace_back(
          LogUndercount{.id = forget.id,
                        .n = forget.n,
                        .counted = it == lookups_.end() ? 0 : it->second});
      if (it != lookups_.end()) lookups_.erase(it);
    } else {
      it->second -= forget.n;
      last = it->second == 0;
      if (last) lookups_.erase(it);
    }
    if (!last) return false;
    // A named record's object gets its row back first, so that an NFS
    // handle of it still reaches the object (ForgetRecord).
    if (auto record = records_.find(forget.id); record != records_.end()) {
      DropRecordOf(forget.id, record->second.named, effects);
    }
    effects.emplace_back(LastLookupGone{.id = forget.id});
    TakeWritten(forget.id, [&](std::optional<Fd> fd) {
      reconcile.push_back(Reconciled{.id = forget.id, .held = std::move(fd)});
    });
    return true;
  }

  // Removes `id`'s written_ entry, if it has one, giving its descriptor
  // (if it held one) to `taken`.
  template <typename Taken>
  void TakeWritten(Ino id, Taken taken) {
    auto it = written_.find(id);
    if (it == written_.end()) return;
    std::optional<Fd> fd = std::move(it->second);
    written_.erase(it);
    if (fd.has_value()) --held_;
    taken(std::move(fd));
  }

  void DropRecordOf(Ino id, bool give_row_back, Effects &effects) {
    auto it = records_.find(id);
    effects.emplace_back(DropRecord{.id = id,
                                    .fd = std::move(it->second.fd),
                                    .row = std::move(it->second.row),
                                    .give_row_back = give_row_back});
    records_.erase(it);
  }

  const size_t max_held_;
  // The kernel's lookup count (FUSE's nlookup) of every nodeid it holds
  // (DirCacheFS::lookups_).
  absl::flat_hash_map<Ino, uint64_t> lookups_;
  // The written files, each with its held descriptor if it has one
  // (DirCacheFS::written_), and how many hold one. Ordered, as records_ is,
  // because DESTROY goes through them in nodeid order.
  absl::btree_map<Ino, std::optional<Fd>> written_;
  size_t held_ = 0;
  // The removed records (DirCacheFS::removed_).
  absl::btree_map<Ino, Record> records_;
  // The hold an OpenHold asked for, until its HoldResult.
  std::optional<Pending> pending_;
};

}  // namespace dcfs

#endif  // DCFS_LIFETIME_TABLE_H_
