// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The invariant of the cache: what every request may rely on finding, and has
// to leave. A proof of a request starts from any state that has it and shows
// that the request leaves it, at each commit too; so it holds after any number
// of requests, in any order. (But links-old, for NFS, is shown yet of a
// removal, a link and the making of an object alone: F3214; and xattrs-old and
// old-xattrs-not-owed of SETATTR, SETXATTR, REMOVEXATTR and the start: F3275.)
//
// It is said of one object and of one name at a time. A request changes a few
// of each, and leaves the others as they are, or knows less of them.
#ifndef TOOLS_PARSER_PROOF_CACHE_INVARIANT_H_
#define TOOLS_PARSER_PROOF_CACHE_INVARIANT_H_

#include <concepts>
#include <cstdint>
#include <string_view>

#include "absl/functional/function_ref.h"
#include "dcfs/metadata_cache.h"

namespace dcfs {

// An object: as the backing filesystem has it, what dcfs has of it in memory,
// and its rows.
struct ObjectState {
  // Whether the server forgets a file with its last name, so that dcfs may
  // unlink one only if its row says that it has another. (It holds elsewhere
  // too, but nothing relies on it there, and it costs some proofs minutes.)
  bool on_nfs = false;
  bool is_dir = false;
  // On NFS, without those of its hidden names.
  uint64_t links = 1;
  // Whether a power cut may undo a change that a request made to it, or a store
  // of the kernel's own (a mapping's, or a write past dcfs). (Of a file with no
  // link the cut leaves nothing, so no store then counts until it has one.)
  bool change_unsynced = false;
  bool store_unsynced = false;

  // Whether a mutation of it is in flight, and whether its syscall has yet to
  // return, so that what is read now may be old soon; whether it is open,
  // whether it is a written file (WrittenFiles, or a removed object whose row a
  // link gave back: RemovedIdentities::Reinstated), and whether the kernel may
  // store to it with no request (MayStoreUnseen).
  bool in_flight = false;
  bool about_to_change = false;
  bool open = false;
  bool written = false;
  bool unseen = false;
  // Whether it is open for reading with no record of that, which the cache's
  // mark, durably gone, says of every file (dcfs/cache_mark.h), or which nobody
  // needs to know (FileHolds::HoldForReading).
  bool unrecorded = false;
  // Whether its row is to go: a delete was refused, and is tried again
  // (PendingDeletes).
  bool to_be_deleted = false;

  // Its row: whether its attributes are marked current, whether they are, and
  // the links that it counts. (`current` and `row_links` say nothing without
  // one.)
  bool row = false;
  bool known = false;
  bool current = false;
  uint64_t row_links = 1;
  // Whether the database says of one of its xattrs, or that it has none of a
  // name, what is not so. (Of the capability, which a store unseen takes away
  // too, it is not told whether that is owed.)
  bool xattrs_old = false;
  // Its dirty row, a mutation's or, if it has none of those, that of a store
  // unseen (MarkUnseenStore); and its hold's, an open's or a written one.
  bool dirty = false;
  bool store_row = false;
  bool held = false;
  bool held_written = false;
};

// A name in a directory: whether the backing filesystem has it, and what the
// database says.
struct NameState {
  bool there = false;
  // Whether what it holds is what the database says that it does.
  bool same_object = true;
  bool directory_row = true;
  bool directory_dirty = false;
  // Whether a mutation that changes the name has yet to return from its
  // syscall.
  bool about_to_change = false;
  LookupResult::Kind says = LookupResult::Kind::kUnknown;
};

// As || and &&, but of all of them at once: of those clang makes branches, and
// crux asks its solver about each branch, with all that it has checked so far.
constexpr bool Any(std::same_as<bool> auto... facts) { return (facts | ...); }
constexpr bool All(std::same_as<bool> auto... facts) { return (facts & ...); }

// Each clause is told to one of these, with its name: Check to prove it, or
// Assume. (None is told in a branch: clang would make one call of two, with a
// name that crux does not know.)
using ClauseSink = absl::FunctionRef<void(bool holds, std::string_view name)>;

// A sink that keeps whether all of them hold, but for one that a canary may
// leave out. (Crux stops at an assertion of its own with an assumption for
// each, and can't call a member function by a pointer to it.)
class AllClauses {
 public:
  explicit AllClauses(std::string_view without = "") : without_(without) {}
  void operator()(bool holds, std::string_view name) {
    hold_ = All(hold_, Any(holds, name == without_));
  }
  bool hold() const { return hold_; }

 private:
  std::string_view without_;
  bool hold_ = true;
};

// Of the database as a power cut may leave it: what a start relies on
// (CheckNothingOwedIsLost). An older state than the last commit is one too, as
// long as no durable commit came after it.
inline void EachClauseOnDisk(const ObjectState &object, ClauseSink says) {
  bool row = object.row;
  bool written_hold = All(object.held, object.held_written);
  bool recovered = Any(object.dirty, object.store_row);
  says(Any(row, !object.known), "known-without-a-row");
  says(Any(row, !object.held), "held-without-a-row");
  says(Any(!object.held_written, object.held), "written-hold-without-a-hold");
  says(Any(!object.held, !object.known), "held-but-known");
  says(Any(!object.known, object.current, recovered),
       "old-attributes-not-owed");
  says(Any(!row, object.is_dir, object.row_links >= object.links, object.dirty),
       "links-too-few-not-owed");
  says(Any(!row, !object.change_unsynced, object.dirty), "change-not-owed");
  // (By any other row a start reads the attributes again, and not these.)
  says(Any(!row, !object.xattrs_old, object.dirty), "old-xattrs-not-owed");
  // (Nothing is left to sync after the cut, so that unknown attributes owe
  // nothing.)
  says(Any(!object.known, !object.store_unsynced, recovered, written_hold),
       "store-to-a-known-one-not-owed");
}
inline void EachClauseOnDisk(const NameState &name, ClauseSink says) {
  bool found = name.says == LookupResult::Kind::kFound;
  bool absent = name.says == LookupResult::Kind::kNegative;
  says(Any(!found, All(name.there, name.same_object), name.directory_dirty),
       "old-name-not-owed");
  says(Any(!absent, !name.there, name.directory_dirty), "old-absence-not-owed");
  says(Any(name.directory_row, All(!found, !absent)),
       "name-without-a-directory");
}

// And of the database as the next request, or the start after a kill, reads it.
inline void EachClause(const ObjectState &object, ClauseSink says) {
  EachClauseOnDisk(object, says);
  bool row = object.row;
  bool known = object.known;
  // (Of a file with no link nothing outlives a power cut.)
  says(Any(!row, !object.store_unsynced, object.links == 0, object.dirty,
           object.store_row, All(object.held, object.held_written)),
       "store-not-owed");
  says(Any(!object.in_flight, object.dirty), "changes-and-not-dirty");
  says(Any(!object.about_to_change, !known), "known-while-it-changes");
  says(Any(!known, object.current), "attributes-old");
  says(Any(!object.on_nfs, !known, object.is_dir,
           object.row_links == object.links),
       "links-old");
  says(Any(!row, !object.xattrs_old), "xattrs-old");
  says(Any(!known, object.links != 0), "known-though-removed");
  says(Any(!known, !object.unseen, object.unrecorded),
       "known-though-stored-to-unseen");
  says(Any(!row, object.is_dir, object.row_links >= object.links),
       "links-too-few");
  says(Any(!row, !object.open, object.held, object.unrecorded, object.dirty),
       "open-without-a-hold");
  // (Not shown in one case: a written file that a last FORGET left with no row,
  // since the cache failed, and that is looked up again. It has no hold then,
  // but no mapping is left either that could store to it.)
  says(Any(!row, !object.written, object.held_written),
       "written-without-its-hold");
  says(Any(!object.held, object.unseen, object.to_be_deleted),
       "hold-of-nothing");
  says(Any(!object.held_written, object.written, object.to_be_deleted),
       "written-hold-of-no-written-file");
  // (A link ends the delete before its mutation ends.)
  says(Any(!object.to_be_deleted, object.links == 0, object.in_flight),
       "to-be-deleted-with-a-link");
}
inline void EachClause(const NameState &name, ClauseSink says) {
  EachClauseOnDisk(name, says);
  bool found = name.says == LookupResult::Kind::kFound;
  bool absent = name.says == LookupResult::Kind::kNegative;
  says(Any(!found, All(name.there, name.same_object)), "cached-name-is-gone");
  says(Any(!absent, !name.there), "cached-absent-exists");
  says(Any(!name.about_to_change, All(!found, !absent)),
       "name-known-while-it-changes");
}

}  // namespace dcfs

#endif  // TOOLS_PARSER_PROOF_CACHE_INVARIANT_H_
