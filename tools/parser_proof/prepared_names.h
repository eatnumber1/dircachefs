// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The contract of DirCacheFS::PrepareNames for a request of two names on NFS.
// prepare_names_* (harness_rename.cc, PREPARES) prove it, and
// prepare_names_stub.cc has it in place of the function, with the same clauses.
#ifndef TOOLS_PARSER_PROOF_PREPARED_NAMES_H_
#define TOOLS_PARSER_PROOF_PREPARED_NAMES_H_

#include <cstddef>
#include <initializer_list>
#include <string_view>

#include "absl/base/nullability.h"
#include "absl/status/status.h"
#include "dcfs/context.h"
#include "dcfs/metadata_cache.h"
#include "tools/parser_proof/cache_invariant.h"
#include "tools/parser_proof/names_ghost.h"
#include "tools/parser_proof/nfs_names_ghost.h"

namespace dcfs {

// DirCacheFS::PrepareNames of the DirCacheFS `fs`. It is private, and so is
// NameToChange, of which this has what it holds.
struct NameToPrepare {
  InodeId directory;
  std::string_view name;
};
absl::Status
PrepareNames(void *absl_nonnull fs, Request &request, std::initializer_list<NameToPrepare> names) __asm__(
    "_ZN4dcfs10DirCacheFS12PrepareNamesERNS_7RequestESt16initializer_listINS0_"
    "12NameToChangeEE");

// What is so of each object and name after each commit that it makes, also
// after one that failed and may be on the disk all the same. The cache's
// invariant is among it, of the database and of what a power cut may leave.
void EachClauseOfThePrepared(ClauseSink says);

// What is so of `answer`, which one that began at `before` gives: both names
// are ready for their change; or it has the errno that the request ends with,
// as something failed or a directory's row is gone.
void EachClauseOfTheAnswer(const Names &before, const absl::Status &answer,
                           ClauseSink says);

// All that the stubs of such a request keep.
struct NamesState {
  Names names;
  NfsNamesGhost nfs;

  bool operator==(const NamesState &) const = default;
};

// Each part of it that PrepareNames may change: `each` puts into `to` what is
// to be there, which `now` has. All else is as it was. (The stand-in puts any
// value there, and the proof the one that the function left, before it compares
// all. So the two can't be of different parts. An object that the request is
// not of is among them: a commit puts its row on the disk too.)
template <typename Each>
void EachThatMayChange(NamesState &to, const NamesState &now, Each each) {
  auto marks = [&each](DirtyMark &mark, const DirtyMark &is) {
    each.Flag(mark.dirty, is.dirty);
    each.Flag(mark.store_row, is.store_row);
  };
  for (size_t at = 0; at < kObjects; ++at) {
    Object &object = to.names.objects[at];
    const Object &is = now.names.objects[at];
    each.Flag(object.suspect, is.suspect);
    each.Flag(object.unseen, is.unseen);
    each.Flag(object.known_though_late, is.known_though_late);
    each.Flag(object.change_unsynced, is.change_unsynced);
    each.Flag(object.forgotten, is.forgotten);
    Row &row = to.names.db.rows[at];
    each.NotForgotten(row.present, now.names.db.rows[at].present,
                      object.forgotten);
    each.Flag(row.known, now.names.db.rows[at].known);
    marks(to.names.db.dirty_rows[at], now.names.db.dirty_rows[at]);

    Row &kept = to.names.on_disk.rows[at];
    const Row &kept_is = now.names.on_disk.rows[at];
    each.Flag(kept.present, kept_is.present);
    each.Flag(kept.known, kept_is.known);
    each.Links(kept.links, kept_is.links);
    each.Flag(kept.held, kept_is.held);
    each.Flag(kept.held_written, kept_is.held_written);
    marks(to.names.on_disk.dirty_rows[at], now.names.on_disk.dirty_rows[at]);
  }
  for (size_t name = 0; name < kNames; ++name) {
    InodeId holds = now.names.holds[name];
    each.Name(to.names.db.dentries[name], now.names.db.dentries[name], holds,
              /*may_be_another=*/false);
    each.Name(to.names.on_disk.dentries[name], now.names.on_disk.dentries[name],
              holds, /*may_be_another=*/true);
    size_t at = now.names.directory[name];
    NfsDirectory &directory = to.nfs.directories[at];
    const NfsDirectory &is = now.nfs.directories[at];
    each.Flag(directory.settled, is.settled);
    each.Flag(directory.waiting_tried, is.waiting_tried);
    each.Flag(directory.time_kept, is.time_kept);
    each.Flag(to.nfs.way_given[name], now.nfs.way_given[name]);
  }
  each.Flag(to.names.disk_has_a_failed_one, now.names.disk_has_a_failed_one);
  each.Flag(to.names.failed, now.names.failed);
  each.Flag(to.names.row_unread, now.names.row_unread);
  each.Errno(to.names.error, now.names.error);
}

// After a PrepareNames that began at `before` and said `answer`: the clauses of
// both, and that nothing changed but what may.
void CheckIsPrepared(const NamesState &before, const absl::Status &answer);

}  // namespace dcfs

#endif  // TOOLS_PARSER_PROOF_PREPARED_NAMES_H_
