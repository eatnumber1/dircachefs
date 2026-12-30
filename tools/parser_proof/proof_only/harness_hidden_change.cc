// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What dcfs does around a change of a hidden name (dcfs/dir_cache_fs.cc:
// RemoveHiddenName, RemoveHiddenNames, GiveWay, EmptyOfHiddenNames,
// EndPriorHiddenNames and LeaveHiddenNames, as they are, with
// ChangeHiddenName and AskForNameOfClient), for crux-llvm, over two hidden
// names in one directory (hidden_change_stubs.cc). The steps on the server are
// hidden_step_*'s.
//
// Proved, whatever fails:
// - Before the server is asked for a change of a hidden name: a name that dcfs
//   took from a file is that file's again, so that its only name does not go;
//   the change is noted in the database, of the file and of the directory; the
//   kernel has dropped the attributes of both; the directory's modification
//   time is kept, and of the one that the name moves to; and HiddenFiles knows
//   that dcfs changes something.
// - After each such call dcfs asks whether the client made a name of its own.
//   If it may have, then before the change ends the directory and the file are
//   suspect, the listing is to be read again, a reading that was interrupted is
//   dropped, and the kernel has dropped the attributes of both again.
// - Only a hidden name that waits is removed: a file that a program needs is
//   only moved.
// - RemoveHiddenName: the name is gone, or it waits.
// - RemoveHiddenNames, of one file: so is each of its names but those that a
//   run before this one made. No other file's is touched.
// - EndPriorHiddenNames, once no program of an earlier run is left: a name of
//   those runs is gone, or it waits. It goes only if the server says that the
//   file has no name that programs are told of.
// - LeaveHiddenNames, at the stop: if the mount is gone, each name but those
//   of earlier runs is gone or waits, and dcfs has closed what it had open
//   before; else none is touched. Then the directory gets its modification
//   time back, and the notes of the names go if none is left, and only then.
// - GiveWay: if OK, no hidden name is in the way of the one to be made: it is
//   another one in the same directory. No other is touched.
// - EmptyOfHiddenNames: true if every name is gone from the directory, those of
//   needed files to the one that it is removed from; false if a program's name
//   is there, and then nothing is touched. The names that wait go before any
//   other moves, so that a move that fails leaves none of them.
// - Each change ends, in the database's eyes and in HiddenFiles'.
//
// Assumed, as RemoveChild has it (remove_dir_on_nfs): EmptyOfHiddenNames runs
// within the mutation of the directory's removal, which has marked both
// directories already.
//
// Not covered: BeginHiddenNameChange's own statements, which are SQLite's;
// OnlyHiddenNamesIn; more names than two; two names of one file; and a name
// that waits in GiveWay and waits still where it moved to
// (hidden_files_move_*).
//
// A run is of one STEP and of names in one state each, FIRST and SECOND.
//
// The first runs of this proof found that dcfs did not ask for a name of the
// client's after a change in EmptyOfHiddenNames that failed.

#include <cstdint>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>

#include "absl/random/random.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/time/time.h"
#include "bedrock/sqlite.h"
#include "dcfs/backing.h"
#include "dcfs/context.h"
#include "dcfs/dir_cache_fs.h"
#include "dcfs/hidden_files.h"
#include "dcfs/hidden_name_notes.h"
#include "dcfs/metadata_cache.h"
#include "dcfs/silly_renames.h"
#include "fusewire/kernel_cache.h"
#include "tools/parser_proof/cleared.h"
#include "tools/parser_proof/hidden_change_ghost.h"
#include "tools/parser_proof/io_ghost.h"

namespace dcfs {

// Six private members of DirCacheFS: `fs` is its `this`. (NameToChange is
// private too: this is what it holds.)
// NOLINTNEXTLINE(misc-use-internal-linkage): GiveWay, below, has a linkage.
struct Name {
  InodeId directory;
  std::string_view name;
};
void RemoveHiddenNames(DirCacheFS &fs, Request &, uint64_t ino) __asm__(
    "_ZN4dcfs10DirCacheFS17RemoveHiddenNamesERNS_7RequestEm");
void EndPriorHiddenNames(DirCacheFS &fs, Request &) __asm__(
    "_ZN4dcfs10DirCacheFS19EndPriorHiddenNamesERNS_7RequestE");
void LeaveHiddenNames(DirCacheFS &fs, Request &) __asm__(
    "_ZN4dcfs10DirCacheFS16LeaveHiddenNamesERNS_7RequestE");
void RemoveHiddenName(DirCacheFS &fs, Request &, HiddenFiles &hidden_files, const HiddenFiles::HiddenName &hidden) __asm__(
    "_ZN4dcfs10DirCacheFS16RemoveHiddenNameERNS_7RequestERNS_11HiddenFilesER"
    "KNS3_10HiddenNameE");
absl::Status
GiveWay(DirCacheFS &fs, Request &, HiddenFiles &hidden_files, const Name &name) __asm__(
    "_ZN4dcfs10DirCacheFS7GiveWayERNS_7RequestERNS_11HiddenFilesERKNS0_12Nam"
    "eToChangeE");
absl::StatusOr<bool>
EmptyOfHiddenNames(DirCacheFS &fs, Request &, HiddenFiles &hidden_files, InodeId parent, const FileLosingName &directory) __asm__(
    "_ZN4dcfs10DirCacheFS18EmptyOfHiddenNamesERNS_7RequestERNS_11HiddenFiles"
    "ElRKNS_14FileLosingNameE");

namespace {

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

class Kernel final : public KernelCache {
 public:
  absl::Status DropAttributes(uint64_t ino) override {
    InodeId id = static_cast<InodeId>(ino);
    if (id == kNamesDirectory) {
      g_change.dropped_directory = true;
    } else if (id == kOtherDirectory) {
      g_change.dropped_other = true;
    } else {
      Check(g_change.changing != 0 && id == HiddenOf(g_change.changing).file,
            "drop-of-another");
      g_change.dropped_file = true;
    }
    if (Either("drop")) return AnyErrno();
    return absl::OkStatus();
  }
};

// What is known of a name, in one run: how many names dcfs is told of depends
// on it, and crux follows a list of a known length only.
enum class One : uint8_t { kNone, kThere, kWaits };

void Put(HiddenOne &hidden, One one) {
  hidden.known = one != One::kNone;
  hidden.waits = one == One::kWaits;
  hidden.needed = one == One::kThere && Either("needed");
  hidden.has_row = Either("file-row");
}

enum class Step : uint8_t {
  kRemove,
  kGiveWay,
  kEmpty,
  kOfAFile,
  kEndPrior,
  kLeave,         // at a stop whose mount is there still
  kLeaveNoMount,  // at one whose mount has gone
};
constexpr Step kStep = Step::STEP;

bool IsTouched(const HiddenOne &hidden) {
  return hidden.removed || hidden.moved;
}

// Whether the answer is one of the two that a run shows there to be.
bool Remove(DirCacheFS &fs, HiddenFiles &hidden_files) {
  Request state;
  HiddenOne &hidden = g_change.names[0];
  // Its caller knows that no program needs the file.
  hidden.needed = false;
  HiddenFiles::HiddenName name = {
      .ino = hidden.ino,
      .name = {.directory = kNamesDirectory, .name = std::string(kFirstName)}};

  RemoveHiddenName(fs, state, hidden_files, name);

  Check(hidden.removed != (hidden.known && hidden.waits), "answer");
  Check(hidden.removed || g_change.failed, "error-in-vain");
  return hidden.removed;
}

bool MakeWay(DirCacheFS &fs, HiddenFiles &hidden_files) {
  Request state;
  bool is_there = Either("the-name-of-a-hidden-one");
  bool elsewhere = Either("elsewhere");
  Name made = {
      .directory = elsewhere ? kOtherDirectory : kNamesDirectory,
      .name = is_there ? kFirstName : "a-name-that-no-hidden-file-has"};
  auto &[hidden, other] = g_change.names;
  bool in_the_way = hidden.known && is_there && !elsewhere;

  absl::Status made_way = GiveWay(fs, state, hidden_files, made);

  Check(!other.moved && !other.removed && !hidden.removed, "another-touched");
  Check(!hidden.moved || in_the_way, "another-touched");
  Check(made_way.ok() ? hidden.moved == in_the_way : g_change.failed, "answer");
  return made_way.ok();
}

bool Empty(DirCacheFS &fs, HiddenFiles &hidden_files) {
  Request state;
  FileLosingName directory;
  directory.id = kNamesDirectory;
  directory.before.backing_ino = static_cast<uint64_t>(kNamesDirectory);
  directory.directory.backing_ino = static_cast<uint64_t>(kOtherDirectory);
  g_change.has_other_name = Either("a-programs-name");
  g_change.empties = true;
  g_change.moves_to = kOtherDirectory;

  absl::StatusOr<bool> emptied =
      EmptyOfHiddenNames(fs, state, hidden_files, kOtherDirectory, directory);

  Check(emptied.ok() || g_change.failed, "error-in-vain");
  bool is_emptied = emptied.ok() && *emptied;
  Check(!emptied.ok() || is_emptied != g_change.has_other_name, "answer");
  const auto &[one, other] = g_change.names;
  if (is_emptied) {
    Check(!one.known && !other.known, "not-emptied");
  } else if (g_change.has_other_name) {
    Check(!IsTouched(one) && !IsTouched(other), "touched-in-vain");
  }
  return is_emptied;
}

// Whether nothing is left to do of a name that may go.
bool IsGoneOrWaits(const HiddenOne &hidden) {
  return hidden.removed || hidden.waits;
}

bool RemoveOfAFile(DirCacheFS &fs) {
  Request state;
  auto &[hidden, other] = g_change.names;
  // The kernel has forgotten the file. A program of an earlier run may have it.
  hidden.needed = hidden.prior = Either("prior");

  RemoveHiddenNames(fs, state, hidden.ino);

  Check(!IsTouched(other), "another-touched");
  Check(hidden.prior ? !IsTouched(hidden) : IsGoneOrWaits(hidden), "answer");
  Check(hidden.prior || hidden.removed || g_change.failed, "error-in-vain");
  return hidden.removed;
}

bool EndPrior(DirCacheFS &fs) {
  Request state;
  for (HiddenOne &hidden : g_change.names) hidden.prior = true;

  EndPriorHiddenNames(fs, state);

  bool all_removed = true;
  for (const HiddenOne &hidden : g_change.names) {
    bool was_known = hidden.known || hidden.removed;
    Check(!was_known || hidden.looked_up, "not-looked-up");
    Check(!was_known || IsGoneOrWaits(hidden), "answer");
    all_removed = all_removed && !hidden.known;
  }
  return all_removed;
}

bool Leave(DirCacheFS &fs, bool is_gone) {
  Request state;
  g_change.stops = true;
  for (HiddenOne &hidden : g_change.names) {
    hidden.needed = hidden.prior = Either("prior");
  }
  if (is_gone) fs.NoteMountGone();

  LeaveHiddenNames(fs, state);

  bool is_left = false;
  for (const HiddenOne &hidden : g_change.names) {
    bool goes = is_gone && !hidden.prior && (hidden.known || hidden.removed);
    Check(goes ? IsGoneOrWaits(hidden) : !IsTouched(hidden), "answer");
    is_left = is_left || hidden.known;
  }
  Check(g_change.time_given_back, "time-not-given-back");
  Check(g_change.notes_forgotten == !is_left, "notes-of-names");
  // (Every name is left at a mount that is there still.)
  return is_gone ? !is_left : !g_change.failed;
}

bool Do(DirCacheFS &fs, HiddenFiles &hidden_files) {
  switch (kStep) {
    case Step::kRemove:
      return Remove(fs, hidden_files);
    case Step::kGiveWay:
      return MakeWay(fs, hidden_files);
    case Step::kEmpty:
      return Empty(fs, hidden_files);
    case Step::kOfAFile:
      return RemoveOfAFile(fs);
    case Step::kEndPrior:
      return EndPrior(fs);
    case Step::kLeave:
      return Leave(fs, /*is_gone=*/false);
    case Step::kLeaveNoMount:
      return Leave(fs, /*is_gone=*/true);
  }
  __builtin_unreachable();
}

void CheckAnyhow(const HiddenFiles &hidden_files) {
  Check(g_change.changing == 0, "change-left-open");
  Check(!hidden_files.Changing(), "change-not-ended");
}

void Prove() {
  Put(g_change.names[0], One::FIRST);
  Put(g_change.names[1], One::SECOND);
  Storage<sqlite3::Connection> db;
  Storage<std::remove_reference_t<decltype(Context::mounts)>> mounts;
  Storage<absl::BitGen> numbers;
  Storage<Context> ctx;
  Kernel kernel;
  new (Cleared(ctx.value))
      Context{.db = db.value, .mounts = mounts.value, .rng = numbers.value};
  ctx.value.kernel_cache = &kernel;
  Storage<HiddenNameNotes> notes;
  Storage<SillyRenames> silly_renames;
  HiddenFiles &hidden_files = ctx.value.hidden_files.emplace(
      *Cleared(notes.value), "", std::move(*Cleared(silly_renames.value)));
  Storage<DirCacheFS> fs;
  Storage<DirCacheFS::Options> options;
  new (&options.value) DirCacheFS::Options();
  options.value.max_held_fds = 1;
  new (&fs.value) DirCacheFS(ctx.value, options.value, absl::UnixEpoch());

  [[maybe_unused]] bool done = Do(fs.value, hidden_files);

  CheckAnyhow(hidden_files);
#ifdef VACUITY_ACCEPT
  Check(!done || !g_change.ever_asked, "vacuity-accept");
#endif
#ifdef VACUITY_REFUSE
  Check(done || !g_change.ever_asked, "vacuity-refuse");
#endif
}

}  // namespace
}  // namespace dcfs

int main() {
  dcfs::Prove();
  return 0;
}
