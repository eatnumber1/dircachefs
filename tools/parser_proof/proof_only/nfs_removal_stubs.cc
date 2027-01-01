// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The edge of dcfs for the proof of a removal on NFS (harness_remove_child.cc
// with NFS), beside removal_stubs.cc: what dcfs does with a hidden name, and
// what it remembers of them, each as its own proof shows it (hidden_step_*,
// hidden_files_*, hidden_memory_*).
#include <cerrno>
#include <cstdint>
#include <span>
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
#include "tools/parser_proof/nfs_removal_ghost.h"
#include "tools/parser_proof/proof_only/raw_answer.h"
#include "tools/parser_proof/removal_ghost.h"

namespace dcfs {

NfsRemovalGhost g_nfs;

namespace {

HiddenFiles::HiddenName Waiting() {
  return {.ino = kWaitingIno,
          .name = {.directory = kRemovedParent, .name = "h"}};
}

// The parent, after a change that dcfs made in it by itself, or that failed
// before it began or after. It is a mutation as BeginMutation's stub has it.
void ChangedByDcfs() {
  Check(!g_removal.in_flight && g_removal.transactions == 0,
        "hidden-name-removed-early");
  bool fails = Fails("hidden-name-stays");
  Database before = g_removal.db;
  g_removal.db.parent = {};
  g_removal.db.parent_dirty = true;
  if (fails && Either("not-begun")) {
    FailedCommit(before);
    MayForget(g_removal.parent);
    return;
  }
  Committed(!g_removal.on_disk.parent_dirty);
  g_removal.parent_unsynced = true;
  if (g_removal.backing.asked) g_nfs.changed_later = true;
  g_removal.parent_suspect =
      Any(g_removal.parent_suspect, Either("clients-name-in-the-parent"));
  if (fails) MayForget(g_removal.parent);
  CheckTheDatabaseIsTrue();
}

}  // namespace

// An error has a value here too, for clang reads it before it knows.
using RawBool = Raw<bool>;

namespace {

RawBool Answer(bool answer) { return {Inlined(0), answer}; }
RawBool Failed(const absl::Status &failed) { return {Inlined(failed), false}; }

}  // namespace

// NOLINTBEGIN(misc-use-internal-linkage): the linker resolves the names that
// are given by `__asm__`.

// Whether the server has the name. An error, if it cannot be asked.
RawBool HasName(Context &, Request &, InodeId dir, std::string_view) __asm__(
    "_ZN4dcfs13ServerHasNameERNS_7ContextERNS_7RequestElNSt3__117basic_st"
    "ring_viewIcNS4_11char_traitsIcEEEE");
RawBool HasName(Context &, Request &, InodeId dir, std::string_view) {
  Check(dir == g_removal.parent && g_removal.backing.asked, "asked-early");
  if (Fails("ask-of-the-name")) {
    MayForget(dir);
    return Failed(AnyErrno());
  }
  if (g_removal.backing.name) return Answer(true);
  // The server did it, though the client was told that it failed.
  g_removal.backing.removed = true;
  g_removal.error = 0;
  return Answer(false);
}
RawBool
HasAsBefore(Context &, Request &, InodeId dir, std::string_view, const LookupResult &before) __asm__(
    "_ZN4dcfs17ServerHasAsBeforeERNS_7ContextERNS_7RequestElNSt3__117basi"
    "c_string_viewIcNS4_11char_traitsIcEEEERKNS_12LookupResultE");
RawBool HasAsBefore(Context &, Request &, InodeId dir, std::string_view,
                    const LookupResult &before) {
  Check(dir == g_removal.parent && before.id == g_removal.child,
        "asked-of-another");
  bool fails = Fails("ask-again");
  // Whoever is told an error that is no such answer relies on the name.
  if (fails || !g_removal.backing.name) g_removal.error = EINTR;
  if (fails) {
    MayForget(dir);
    return Failed(AnyErrno());
  }
  return Answer(g_removal.backing.name);
}

absl::Status SettleNamesIn(Context &, Request &, InodeId dir) {
  Check(dir == g_removal.parent, "settled-another");
  if (Fails("settle")) {
    MayForget(dir);
    return Told(AnyErrno());
  }
  return absl::OkStatus();
}

// The name goes and the file keeps a hidden one; or neither, and that is known;
// or an error, after which either may be so.
RawBool
Hide(Context &, Request &, const Mutation &mutation, HiddenFiles &hidden_files, const Credentials &caller, InodeId parent, std::string_view, const FileLosingName &file) __asm__(
    "_ZN4dcfs6HideAtERNS_7ContextERNS_7RequestERKNS_8MutationERNS_11HiddenF"
    "ilesERKN7bedrock11CredentialsElNSt3__117basic_string_viewIcNSD_11char_"
    "traitsIcEEEERKNS_14FileLosingNameE");
RawBool Hide(Context &, Request &, const Mutation &mutation,
             HiddenFiles &hidden_files, const Credentials &caller,
             InodeId parent, std::string_view, const FileLosingName &file) {
  CheckMayRemove(mutation, caller.uid, parent);
  Check(hidden_files.Changing(), "hidden-unannounced");
  Check(!g_removal.is_dir && file.id == g_removal.child, "hides-another");
  Check(file.is_open == g_removal.open, "is-open");
  if (Fails("hiding-refused")) {
    g_nfs.hiding_refused = true;
    MayForget(parent);
    return Answer(false);
  }
  g_removal.backing.asked = true;
  bool fails = Fails("hide");
  if (fails) MayForget(parent);
  g_removal.backing.removed = !fails;
  if (!fails || Either("hidden-though-an-error")) {
    g_removal.backing.changed = true;
    g_removal.backing.name = false;
    --g_removal.backing.links;
    g_nfs.hidden = g_nfs.hidden_now = true;
    g_nfs.parent_time_kept = true;
  }
  CheckTheDatabaseIsTrue();
  if (fails) return Failed(FailedSyscall());
  return Answer(true);
}

// NOLINTEND(misc-use-internal-linkage)

absl::StatusOr<FileDescriptor> OpenHidden(Context &, Request &,
                                          const NameInDirectory &) {
  Check(g_nfs.hidden && g_removal.counted, "held-by-no-name");
  if (Fails("open-hidden")) {
    g_removal.hold_refused = true;
    MayForget(g_removal.parent);
    return AnyErrno();
  }
  g_removal.held = true;
  return FileDescriptor();
}

absl::Status MarkDirComplete(Context &, InodeId dir, bool complete) {
  Check(dir == g_removal.parent && !complete, "listed-again");
  g_nfs.listed_again = true;
  if (Fails("mark-listing")) return AnyDatabaseError();
  return absl::OkStatus();
}

absl::StatusOr<AttrAndHandle> GetAttrAndHandle(Context &, InodeId id) {
  Check(id == g_removal.child && g_removal.is_dir, "note-of-another");
  g_nfs.note_unread = !g_removal.db.child_row || Fails("row-and-handle");
  if (!g_removal.db.child_row) return NoRow();
  if (g_nfs.note_unread) return AnyDatabaseError();
  return AttrAndHandle{};
}

// The product's classes declare these as members that are not static.
// NOLINTBEGIN(readability-convert-member-functions-to-static)
bool SillyRenames::MayHaveMadeOne() {
  // Only a call on the server makes one.
  g_nfs.client_asked = g_removal.backing.asked;
  if (!Either("client-made-a-name")) return false;
  g_nfs.client_made = g_nfs.client_made || g_removal.backing.asked;
  return true;
}

void InterruptedReadings::Drop(int64_t directory) {
  Check(directory == g_removal.parent, "dropped-another-reading");
  g_nfs.reading_dropped = true;
}

absl::Status HiddenNameNotes::Forget(const FileHandle &) {
  Check(g_removal.is_dir && g_removal.backing.removed, "note-lost");
  g_nfs.note_forgotten = true;
  if (Fails("forget-note")) return AnyDatabaseError();
  return absl::OkStatus();
}

std::vector<HiddenFiles::HiddenName> HiddenFiles::WaitingIn(
    int64_t directory) const {
  Check(directory == g_removal.parent, "waiting-in-another");
  std::vector<HiddenName> names;
  if (g_nfs.waits) names.push_back(Waiting());
  return names;
}
std::vector<NameInDirectory> HiddenFiles::NamesOf(uint64_t ino) const {
  Check(ino == uint64_t{kRemovedChild}, "names-of-another");
  std::vector<NameInDirectory> names;
  if (g_nfs.hidden) names.push_back({.directory = kRemovedParent, .name = "h"});
  return names;
}
bool HiddenFiles::MayBeOpenBy(int64_t id, const NameInDirectory &name) const {
  Check(id == g_removal.child && name.directory == g_removal.parent,
        "open-by-another");
  return g_nfs.opened_by_name || Either("may-be-open-by");
}
void HiddenFiles::DropTime(int64_t directory) {
  if (directory == g_removal.parent) g_nfs.parent_time_kept = false;
  if (directory == g_removal.child) g_nfs.child_time_kept = false;
}
void HiddenFiles::Suspect(const AnswerMark &mark, int64_t directory,
                          std::span<const int64_t> files) {
  Check(mark.Names(directory), "not-marked");
  for (int64_t file : files) Check(mark.Names(file), "not-marked");
  Check(directory == g_removal.parent, "suspects-another");
  Check(files.size() == 1 && files[0] == g_removal.child, "suspects-another");
  g_nfs.suspect = true;
  g_removal.parent_suspect = g_removal.child_suspect = true;
}
AnswerMark HiddenFiles::MarkSuspected(ChangeClock &answers,
                                      int64_t directory) const {
  return {answers, directory};
}
std::vector<int64_t> HiddenFiles::EndSuspicion(const AnswerMark &mark,
                                               int64_t directory) {
  Check(mark.Names(directory), "not-marked");
  Check(directory == g_removal.child && g_removal.backing.removed,
        "suspicion-lost");
  g_nfs.suspicion_ended = true;
  g_removal.child_suspect = false;
  return {};
}
// Of the files whose suspicion ended. (Which ones: SuspicionChangeTest.)
// Or of the number of the directory that goes.
Mutation BeginGuardsOnly(Context &ctx, std::span<const InodeId> ids) {
  if (!ids.empty()) {
    Check(ids.size() == 1 &&
              ids.front() == GuardOfNumber(uint64_t{kRemovedChild}),
          "names-another");
    g_removal.number_named = true;
    Mutation mutation(&ctx);
    mutation.ids_.emplace_back(ids.front(), 1);
    return mutation;
  }
  g_nfs.fills_refused = g_nfs.suspicion_ended;
  g_removal.guards_only = true;
  return Mutation(&ctx);
}
// NOLINTEND(readability-convert-member-functions-to-static)

// NOLINTBEGIN(misc-use-internal-linkage): the linker resolves the names that
// are given by `__asm__`.

// Two private members of DirCacheFS: `fs` is its `this`.
//
// The name is gone, or it waits: which one, no caller asks.
void RemoveHiddenName(void *absl_nonnull fs, Request &, HiddenFiles &, const HiddenFiles::HiddenName &hidden) __asm__(
    "_ZN4dcfs10DirCacheFS16RemoveHiddenNameERNS_7RequestERNS_11HiddenFilesER"
    "KNS3_10HiddenNameE");
void RemoveHiddenName(void *absl_nonnull, Request &, HiddenFiles &,
                      const HiddenFiles::HiddenName &hidden) {
  ChangedByDcfs();
  if (hidden.ino == kWaitingIno) {
    Check(!g_removal.backing.asked, "waiting-removed-late");
    g_nfs.waiting_tried = true;
    return;
  }
  Check(!g_removal.open && !g_removal.kept, "needed-file-lost");
  Check(!g_removal.db.child_row, "file-lost-with-a-row");
  g_nfs.hidden = false;
}

// The hidden names of the child, a directory, went or moved to the parent; or
// it has another name, or something failed.
RawBool
EmptyOfHiddenNames(void *absl_nonnull fs, Request &, HiddenFiles &, InodeId parent, const FileLosingName &directory) __asm__(
    "_ZN4dcfs10DirCacheFS18EmptyOfHiddenNamesERNS_7RequestERNS_11HiddenFiles"
    "ElRKNS_14FileLosingNameE");
RawBool EmptyOfHiddenNames(void *absl_nonnull, Request &, HiddenFiles &,
                           InodeId parent, const FileLosingName &directory) {
  Check(g_removal.is_dir && parent == g_removal.parent &&
            directory.id == g_removal.child,
        "emptied-another");
  Check(!g_nfs.emptied && !g_removal.backing.removed, "emptied-in-vain");
  g_nfs.emptying_tried = true;
  if (Fails("empty")) {
    // It lists the one and moves names to the other.
    MayForget(directory.id);
    MayForget(parent);
    return Failed(AnyErrno());
  }
  bool is_other = Either("another-name-in-it");
  if (!g_removal.backing.name || is_other) return Answer(false);
  g_nfs.emptied = true;
  // The removal is asked for again, and may do anything again.
  g_removal.backing.asked = false;
  g_removal.error = 0;
  g_removal.failed = g_removal.failed_before || !g_removal.db.parent_row;
  g_removal.unlink = {
      .not_opened = Either("again-not-opened"),
      .fails = Either("again-unlink"),
      .changes_though_it_fails = Either("again-changed-though-an-error")};
  return Answer(true);
}

// NOLINTEND(misc-use-internal-linkage)

}  // namespace dcfs
