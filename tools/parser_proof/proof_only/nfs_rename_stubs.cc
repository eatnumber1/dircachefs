// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The edge of dcfs for the proof of a rename on NFS (harness_rename.cc with
// NFS), beside names_stubs.cc and nfs_names_stubs.cc: what dcfs does for the
// object that loses the new name, and what it finds out after a rename that
// failed. Each step's own proof is hidden_step_*, hidden_change_*,
// hidden_files_* or hidden_memory_*.
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/credentials.h"
#include "bedrock/fd.h"
#include "dcfs/backing.h"
#include "dcfs/change_clock.h"
#include "dcfs/context.h"
#include "dcfs/file_handle.h"
#include "dcfs/hidden_files.h"
#include "dcfs/hidden_name_notes.h"
#include "dcfs/interrupted_readings.h"
#include "dcfs/metadata_cache.h"
#include "dcfs/silly_renames.h"
#include "tools/parser_proof/cache_invariant.h"
#include "tools/parser_proof/io_ghost.h"
#include "tools/parser_proof/names_ghost.h"
#include "tools/parser_proof/nfs_names_ghost.h"
#include "tools/parser_proof/proof_only/raw_answer.h"

namespace dcfs {

namespace {

// Chosen: longer than what a string holds in itself, of which crux moves none.
constexpr std::string_view kHiddenName = ".a-hidden-name-of-the-replaced-file";

InodeId NewDirectory() { return kIds[g_names.directory[1]]; }

// Whether the request is in its phase 2, after the call or before it.
void CheckIsPhase2(bool asked) {
  Check(g_names.in_flight && g_names.transactions == 0, "not-in-phase-2");
  Check(g_names.asked == asked, "not-in-phase-2");
}

// Of the object that the new name held.
void CheckIsReplaced(InodeId id) {
  Check(id == kIds[kDestination] && g_names.flags == 0, "other-replaced");
}

// The file had a hidden name for a moment, or was without its own: its time of
// change moved, and the times of the directory.
void MayMoveTimes() {
  bool moves = Either("hidden-in-vain");
  for (size_t at : {g_names.directory[1], kDestination}) {
    bool changed = g_names.objects[at].changed;
    Changes(at);
    g_names.objects[at].changed = Any(changed, moves);
  }
}

}  // namespace

// The rename, and the replaced file keeps a hidden name, unless it has another
// name or the server refuses that. An error is that of the rename, and says
// that it was not made, or that this could not be asked. After one the file may
// be without the name that dcfs took from it, which is noted. Even if it is
// not, the times may have moved.
absl::Status ReplaceAt(Context &ctx, Request &request, const Mutation &mutation,
                       HiddenFiles &hidden_files, const Credentials &caller,
                       const RenamedNames &names, const FileLosingName &file) {
  Object &replaced = g_names.objects[kDestination];
  CheckIsUnder(mutation, {names.parent, names.newparent, file.id});
  Check(hidden_files.Changing(), "hidden-unannounced");
  CheckIsReplaced(file.id);
  Check(!replaced.is_dir && file.is_open == replaced.open, "hides-another");
  g_nfs_names.hides = true;
  absl::Status renamed =
      RenameAt(ctx, request, mutation, caller, names.parent, names.name,
               names.newparent, names.newname, 0);
  if (!g_nfs_names.hides_as_chosen) {
    g_nfs_names.hidden = Any(g_nfs_names.hidden, Either("hidden"));
  }
  g_nfs_names.directories[g_names.directory[1]].time_kept = true;
  g_nfs_names.was_hidden = g_nfs_names.hidden;
  if (!g_names.done && g_names.holds[0] == 0 && Either("found-out")) {
    g_names.done = true;
    return absl::OkStatus();
  }
  if (renamed.ok()) return renamed;
  MayMoveTimes();
  if (Either("name-left-taken")) {
    g_nfs_names.left_taken = true;
    hidden_files.Resume({.name = {.directory = names.newparent,
                                  .name = std::string(names.newname)},
                         .hidden_name = std::string(kHiddenName),
                         .ino = file.before.backing_ino});
  }
  return renamed;
}

absl::StatusOr<FileDescriptor> OpenHidden(Context &, Request &,
                                          const NameInDirectory &) {
  Object &replaced = g_names.objects[kDestination];
  CheckIsPhase2(true);
  Check(g_nfs_names.hidden && replaced.counted, "held-by-no-name");
  if (replaced.hold_fails) {
    g_names.failed = true;
    replaced.hold_refused = true;
    MayForget(NewDirectory());
    return AnyErrno();
  }
  replaced.held = true;
  return FileDescriptor();
}

absl::Status MarkDirComplete(Context &, InodeId dir, bool complete) {
  Check(dir == NewDirectory() && !complete, "listed-again");
  g_nfs_names.listed_again = true;
  if (Fails("mark-listing")) return AnyDatabaseError();
  return absl::OkStatus();
}

absl::StatusOr<AttrAndHandle> GetAttrAndHandle(Context &, InodeId id) {
  CheckIsReplaced(id);
  g_nfs_names.note_unread =
      !g_names.db.rows[kDestination].present || Fails("row-and-handle");
  if (g_nfs_names.note_unread) return AnyDatabaseError();
  return AttrAndHandle{};
}

// The product's classes declare these as members that are not static.
// NOLINTBEGIN(readability-convert-member-functions-to-static)
bool SillyRenames::MayHaveMadeOne() {
  // Only a call on the server makes one.
  CheckIsPhase2(true);
  g_nfs_names.client_asked = true;
  g_nfs_names.client_made = Either("client-made-a-name");
  return g_nfs_names.client_made;
}

void InterruptedReadings::Drop(int64_t directory) {
  Check(directory == NewDirectory(), "dropped-another-reading");
  g_nfs_names.reading_dropped = true;
}

absl::Status HiddenNameNotes::Forget(const FileHandle &) {
  Check(g_names.objects[kDestination].is_dir && g_names.done, "note-lost");
  g_nfs_names.note_forgotten = true;
  if (Fails("forget-note")) return AnyDatabaseError();
  return absl::OkStatus();
}

std::vector<NameInDirectory> HiddenFiles::NamesOf(uint64_t ino) const {
  Check(ino == uint64_t{kIds[kDestination]}, "names-of-another");
  std::vector<NameInDirectory> names;
  if (g_nfs_names.hidden) {
    names.push_back(
        {.directory = NewDirectory(), .name = std::string(kHiddenName)});
  }
  return names;
}
void HiddenFiles::Suspect(const AnswerMark &mark, int64_t directory,
                          std::span<const int64_t> files) {
  Check(mark.Names(directory), "not-marked");
  for (int64_t file : files) Check(mark.Names(file), "not-marked");
  Check(directory == NewDirectory(), "suspects-another");
  Check(files.size() == 1 && files[0] == kIds[kDestination],
        "suspects-another");
  g_nfs_names.suspected = true;
  for (size_t at : {g_names.directory[1], kDestination}) {
    g_names.objects[at].suspect = g_names.objects[at].unseen = true;
  }
}
AnswerMark HiddenFiles::MarkSuspected(ChangeClock &answers,
                                      int64_t directory) const {
  return {answers, directory};
}
std::vector<int64_t> HiddenFiles::EndSuspicion(const AnswerMark &mark,
                                               int64_t directory) {
  Check(mark.Names(directory), "not-marked");
  CheckIsReplaced(directory);
  Check(g_names.done, "suspicion-lost");
  g_nfs_names.suspicion_ended = true;
  g_names.objects[kDestination].suspect = false;
  return {};
}
// Of the files whose suspicion ended. (Which ones: SuspicionChangeTest.)
// Or of the number of the directory that goes.
Mutation BeginGuardsOnly(Context &ctx, std::span<const InodeId> ids) {
  if (!ids.empty()) {
    Check(ids.size() == 1 &&
              ids.front() == GuardOfNumber(uint64_t{kIds[kDestination]}),
          "names-another");
    g_names.number_named = true;
    Mutation mutation(&ctx);
    mutation.ids_.emplace_back(ids.front(), 1);
    return mutation;
  }
  g_nfs_names.fills_refused = g_nfs_names.suspicion_ended;
  g_names.guards_only = true;
  return Mutation(&ctx);
}
// (What is noted of an open file by its name goes with the name.)
// NOLINTBEGIN(performance-unnecessary-value-param): hidden_files.h has it so.
void HiddenFiles::Renamed(int64_t id, const NameInDirectory &from,
                          NameInDirectory to) {
  Check(g_names.done && id == kIds[kSource] && g_names.holds[0] != id,
        "another-renamed");
  Check(from.directory == kIds[g_names.directory[0]] && from.name == "a" &&
            to.directory == NewDirectory() && to.name == "b",
        "renamed-elsewhere");
  g_nfs_names.opens_follow = true;
}
// NOLINTEND(performance-unnecessary-value-param)
// NOLINTEND(readability-convert-member-functions-to-static)

// NOLINTBEGIN(misc-use-internal-linkage): the linker resolves the names that
// are given by `__asm__`.

// Whether the name holds on the server what it held before the request. An
// error, if the server cannot be asked. Unless it does, the caller is told
// EINTR: any other error says that nothing was done.
Raw<bool>
HasAsBefore(Context &, Request &, InodeId dir, std::string_view, const LookupResult &before) __asm__(
    "_ZN4dcfs17ServerHasAsBeforeERNS_7ContextERNS_7RequestElNSt3__117basi"
    "c_string_viewIcNS4_11char_traitsIcEEEERKNS_12LookupResultE");
Raw<bool> HasAsBefore(Context &, Request &, InodeId dir, std::string_view text,
                      const LookupResult &before) {
  size_t name = text == "a" ? 0 : 1;
  Check(g_names.asked && !g_names.in_flight, "asked-early");
  Check(dir == kIds[g_names.directory[name]], "asked-of-another");
  bool fails = Fails("ask-again");
  bool same = g_names.holds[name] == before.id;
  if (fails || !same) g_names.error = EINTR;
  if (fails) MayForget(dir);
  return {Inlined(fails ? AnyErrno() : absl::OkStatus()), same};
}

// Two private members of DirCacheFS: `fs` is its `this`.
//
// The hidden name of the file that was replaced goes, if it has one, once
// nobody needs the file.
void RemoveHiddenNames(void *absl_nonnull fs, Request &, uint64_t ino) __asm__(
    "_ZN4dcfs10DirCacheFS17RemoveHiddenNamesERNS_7RequestEm");
void RemoveHiddenNames(void *absl_nonnull, Request &, uint64_t ino) {
  const Object &file = g_names.objects[kDestination];
  Check(ino == uint64_t{kIds[kDestination]}, "removed-another");
  Check(!g_names.in_flight && g_names.transactions == 0, "removed-early");
  Check(!file.open && !file.kept, "needed-file-lost");
  Check(!g_names.db.rows[kDestination].present, "file-lost-with-a-row");
  if (!g_nfs_names.hidden) return;
  // It is gone, or waits.
  g_nfs_names.hidden = false;
  static_cast<void>(ChangedByDcfs(NewDirectory(), std::nullopt));
  // What was read of the directory before is old.
  g_names.objects[g_names.directory[1]].unread = true;
}

// The hidden names in the directory that is to be replaced went, or moved to
// its parent; or it has another name, or something failed.
Raw<bool>
EmptyOfHiddenNames(void *absl_nonnull fs, Request &, HiddenFiles &, InodeId parent, const FileLosingName &directory) __asm__(
    "_ZN4dcfs10DirCacheFS18EmptyOfHiddenNamesERNS_7RequestERNS_11HiddenFiles"
    "ElRKNS_14FileLosingNameE");
Raw<bool> EmptyOfHiddenNames(void *absl_nonnull, Request &, HiddenFiles &,
                             InodeId parent, const FileLosingName &directory) {
  CheckIsPhase2(true);
  CheckIsReplaced(directory.id);
  Check(g_names.objects[kDestination].is_dir && parent == NewDirectory(),
        "emptied-another");
  Check(!g_nfs_names.emptied && !g_names.done, "emptied-in-vain");
  // (An open is not refused with ENOTEMPTY.)
  Assume(!g_names.open_refused);
  OnceEmptied then = g_nfs_names.once_emptied;
  if (then == OnceEmptied::kNever && Fails("empty")) {
    // It lists the one and moves names to the other.
    MayForget(directory.id);
    MayForget(parent);
    return {Inlined(AnyErrno()), false};
  }
  g_nfs_names.directories[g_names.directory[1]].time_kept = true;
  g_nfs_names.directories[kDestination].time_kept = true;
  if (then == OnceEmptied::kNever) return {Inlined(0), false};
  Check(g_names.holds[1] == directory.id, "emptied-though-replaced");
  // The rename is asked for again.
  g_nfs_names.emptied = true;
  g_names.asked = false;
  g_names.fails = then != OnceEmptied::kDone;
  g_names.changes_though_it_fails = then == OnceEmptied::kFailsButChanges;
  return {Inlined(0), true};
}

// NOLINTEND(misc-use-internal-linkage)

}  // namespace dcfs
