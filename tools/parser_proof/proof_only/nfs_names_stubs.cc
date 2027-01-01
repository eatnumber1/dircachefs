// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The edge of dcfs for the proofs of the requests that change names, where
// SOURCE is on NFS, beside names_stubs.cc: what only such a source needs. Each
// step's own proof is hidden_step_* or hidden_change_*.
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string_view>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/status/status.h"
#include "absl/time/time.h"
#include "dcfs/backing.h"
#include "dcfs/context.h"
#include "dcfs/hidden_files.h"
#include "dcfs/metadata_cache.h"
#include "tools/parser_proof/cache_invariant.h"
#include "tools/parser_proof/io_ghost.h"
#include "tools/parser_proof/names_ghost.h"
#include "tools/parser_proof/nfs_names_ghost.h"
#include "tools/parser_proof/proof_only/raw_answer.h"

namespace dcfs {

NfsNamesGhost g_nfs_names;

namespace {

// The inode number of a file whose hidden name waits. Chosen: any other than
// those of kIds.
constexpr uint64_t kWaitingIno = 20;

NfsDirectory &DirectoryOf(InodeId id) {
  size_t at = PlaceOf(id);
  // (A rename may replace the last.)
  Check(at == kOldDirectory || at == kNewDirectory ||
            (at == kDestination && !g_names.one_name &&
             g_names.objects[at].is_dir),
        "other-directory");
  return g_nfs_names.directories[at];
}

void CheckIsBefore() {
  Check(!g_names.asked && !g_names.in_flight && g_names.transactions == 0,
        "prepared-late");
}

// The client may have made a name of its own of the object, or in it.
void Suspect(size_t at) {
  Object &object = g_names.objects[at];
  object.suspect = object.unseen = true;
  // (What was known of a late one is not any more.)
  object.known_though_late = false;
}

// What the cache says of the attributes is unknown from here on, as dcfs
// changes them by itself.
void MadeUnknown(size_t at) {
  g_names.db.rows[at].known = false;
  g_names.db.dirty_rows[at] = {.dirty = true};
}
void Changed(size_t at, bool made_a_name) {
  g_names.objects[at].change_unsynced = true;
  if (made_a_name) Suspect(at);
}

}  // namespace

bool ChangedByDcfs(InodeId directory, std::optional<size_t> file) {
  size_t at = PlaceOf(directory);
  bool of_a_row = file.has_value() && g_names.db.rows[*file].present;
  bool fails = Fails("hidden-name-stays");
  Assume(fails || g_names.db.rows[at].present);
  // Of what is durably dirty already the mark needs no sync.
  bool on_disk = g_names.on_disk.dirty_rows[at].dirty &&
                 (!of_a_row || g_names.on_disk.dirty_rows[*file].dirty);
  NamesDatabase before = g_names.db;
  MadeUnknown(at);
  if (of_a_row) MadeUnknown(*file);
  if (fails && Either("not-begun")) {
    // (It may be on the disk all the same.)
    FailedCommit(before);
    MayForget(directory);
    return false;
  }
  Committed(!on_disk);
  bool made_a_name = Either("client-made-a-name");
  Changed(at, made_a_name);
  if (of_a_row) Changed(*file, made_a_name);
  // (After the request's own change the time that is kept is of that.)
  if (!g_names.asked && (!fails || Either("time-kept-in-vain"))) {
    g_nfs_names.directories[at].time_kept = true;
  }
  if (fails) MayForget(directory);
  CheckTheNamesAreTrue();
  return !fails;
}

namespace {

// The rename that gives a name back moves the times of the directory and the
// file's time of change.
void MovesTimes(size_t at) {
  const Row &row = g_names.db.rows[at];
  Check(!row.present || !row.known, "old-times-known");
  g_names.objects[at].change_unsynced = true;
}

}  // namespace

void EachClauseOfTheReady(size_t name, ClauseSink says) {
  const NfsDirectory &directory =
      g_nfs_names.directories[g_names.directory[name]];
  says(directory.settled, "taken-name-lost");
  says(Any(!directory.waits, directory.waiting_tried), "still-waits");
  says(g_nfs_names.way_given[name], "hidden-name-in-the-way");
}
void CheckNameWasPrepared(size_t name) {
  EachClauseOfTheReady(name, [](bool holds, std::string_view clause) {
    Check(holds, clause.data());
  });
}
void CheckTimeIsTheServers(size_t name) {
  size_t at = g_names.directory[name];
  Check(!g_names.objects[at].changed || !g_nfs_names.directories[at].time_kept,
        "old-time-kept");
}

bool IsNeverRecorded(const Context &, InodeId id) {
  return g_nfs_names.late[PlaceOf(id)];
}

absl::Status SettleNamesIn(Context &, Request &, InodeId dir) {
  CheckIsBefore();
  NfsDirectory &directory = DirectoryOf(dir);
  if (directory.taken) {
    MovesTimes(PlaceOf(dir));
    if (directory.taken_from_the_object) MovesTimes(kDestination);
  }
  if (Fails("settle")) {
    MayForget(dir);
    return Told(AnyErrno());
  }
  directory.settled = true;
  return absl::OkStatus();
}

// A new object is noted with its row; it is late then too, if any name in the
// directory may be of the client's.
absl::Status NoteNamedInLateDirectory(Context &, InodeId dir, InodeId id) {
  static_cast<void>(DirectoryOf(dir));
  if (g_names.makes_an_object) {
    Check(g_names.transactions > 0 && PlaceOf(id) == kDestination,
          "noted-early");
    if (Fails("note-made")) return FailedStatement();
    bool late = All(g_nfs_names.late[PlaceOf(dir)], Either("may-get-a-name"));
    Object &made = g_names.objects[kDestination];
    made.suspect = late;
    made.unseen = Any(made.unseen, late);
    made.owned = All(made.owned, !late);
    g_nfs_names.late[kDestination] = late;
    g_nfs_names.late_noted[kDestination] = true;
    return absl::OkStatus();
  }
  CheckIsBefore();
  if (Fails("note-late")) return Told(AnyDatabaseError());
  size_t at = PlaceOf(id);
  g_nfs_names.late_noted[at] = true;
  if (g_nfs_names.late[PlaceOf(dir)] && Either("may-get-a-name")) {
    // Its row may be known, and is until phase 1.
    Object &object = g_names.objects[at];
    bool is_known = g_names.db.rows[at].present && g_names.db.rows[at].known;
    object.known_though_late =
        Any(object.known_though_late, !object.suspect && is_known);
    object.unseen = Any(object.unseen, !object.known_though_late);
    object.suspect = g_nfs_names.late[at] = true;
    object.owned = false;
  }
  return absl::OkStatus();
}

// NOLINTBEGIN(readability-convert-member-functions-to-static): the class is
// dcfs's own, which has them as members.
std::vector<HiddenFiles::HiddenName> HiddenFiles::WaitingIn(
    int64_t directory) const {
  std::vector<HiddenName> names;
  const NfsDirectory &waits_in = DirectoryOf(directory);
  if (waits_in.waits) {
    names.push_back({.ino = waits_in.waits_for_the_object
                                ? uint64_t{kIds[kDestination]}
                                : kWaitingIno,
                     .name = {.directory = directory, .name = "h"}});
  }
  return names;
}
bool HiddenFiles::IsSuspect(int64_t id) const {
  return g_names.objects[PlaceOf(id)].suspect;
}
// (Asked of a new object alone, which has no hidden name, nor a time that is
// not its own.)
uint64_t HiddenFiles::LinksOf(uint64_t ino) const {
  Check(ino == uint64_t{kIds[kDestination]}, "links-of-another");
  return 0;
}
std::vector<NameInDirectory> HiddenFiles::DoubtedOf(uint64_t ino) const {
  Check(ino == uint64_t{kIds[kDestination]}, "doubts-of-another");
  return {};
}
std::optional<absl::Time> HiddenFiles::KeptTime(uint64_t ino) const {
  Check(ino == uint64_t{kIds[kDestination]}, "time-of-another");
  return std::nullopt;
}
void HiddenFiles::DropTime(int64_t directory) {
  // (A rename may have replaced nothing.)
  if (directory == 0) return;
  g_nfs_names.directories[PlaceOf(directory)].time_kept = false;
}
// NOLINTEND(readability-convert-member-functions-to-static)

// NOLINTBEGIN(misc-use-internal-linkage): the linker resolves the names that
// are given by `__asm__`.

// What the server has, whatever the client remembers.
Raw<bool> HasName(Context &, Request &, InodeId dir, std::string_view) __asm__(
    "_ZN4dcfs13ServerHasNameERNS_7ContextERNS_7RequestElNSt3__117basic_st"
    "ring_viewIcNS4_11char_traitsIcEEEE");
Raw<bool> HasName(Context &, Request &, InodeId dir, std::string_view) {
  // (Of a rename it is asked at once.)
  Check(g_names.asked && g_names.in_flight != g_names.gives_a_name,
        "asked-early");
  Check(dir == kIds[g_names.directory[0]], "asked-of-another");
  if (Fails("ask-of-the-name")) {
    MayForget(dir);
    return {Inlined(AnyErrno()), false};
  }
  g_nfs_names.is_there = g_names.holds[0] != 0;
  // The server did the rename, though the client was told that it failed.
  if (!g_names.gives_a_name && !g_nfs_names.is_there) g_names.done = true;
  return {Inlined(0), g_nfs_names.is_there};
}

// Two private members of DirCacheFS: `fs` is its `this`.
//
// The name is gone, or it waits: which one, no caller asks.
void RemoveHiddenName(void *absl_nonnull fs, Request &, HiddenFiles &, const HiddenFiles::HiddenName &hidden) __asm__(
    "_ZN4dcfs10DirCacheFS16RemoveHiddenNameERNS_7RequestERNS_11HiddenFilesER"
    "KNS3_10HiddenNameE");
void RemoveHiddenName(void *absl_nonnull, Request &, HiddenFiles &,
                      const HiddenFiles::HiddenName &hidden) {
  CheckIsBefore();
  NfsDirectory &directory = DirectoryOf(hidden.name.directory);
  bool of_the_object = directory.waits_for_the_object;
  Check(hidden.ino ==
            (of_the_object ? uint64_t{kIds[kDestination]} : kWaitingIno),
        "needed-file-lost");
  directory.waiting_tried = true;
  static_cast<void>(ChangedByDcfs(
      hidden.name.directory,
      of_the_object ? std::optional<size_t>(kDestination) : std::nullopt));
}

// (NameToChange is private too: this is what it holds.)
struct NameInTheWay {
  InodeId directory;
  std::string_view name;
};
namespace {

// ... of any file: another than those of the request, or one.
bool AnyIsChangedByDcfs(InodeId directory) {
  if (Either("of-the-object")) return ChangedByDcfs(directory, kDestination);
  if (!g_names.one_name && Either("of-the-moved")) {
    return ChangedByDcfs(directory, kSource);
  }
  return ChangedByDcfs(directory, std::nullopt);
}

}  // namespace

// A hidden name that a program is to make moves, if there is one. It may be the
// request's own object's, or of any other file.
absl::Status
GiveWay(void *absl_nonnull fs, Request &, HiddenFiles &, const NameInTheWay &name) __asm__(
    "_ZN4dcfs10DirCacheFS7GiveWayERNS_7RequestERNS_11HiddenFilesERKNS0_12Nam"
    "eToChangeE");
absl::Status GiveWay(void *absl_nonnull, Request &, HiddenFiles &,
                     const NameInTheWay &name) {
  CheckIsBefore();
  if (!DirectoryOf(name.directory).quiet &&
      Either("a-hidden-name-in-the-way") &&
      !AnyIsChangedByDcfs(name.directory)) {
    return Told(AnyErrno());
  }
  g_nfs_names.way_given[name.name == "a" ? 0 : 1] = true;
  return absl::OkStatus();
}

// NOLINTEND(misc-use-internal-linkage)

}  // namespace dcfs
