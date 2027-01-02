// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What dcfs remembers beside the hidden names themselves (dcfs/hidden_files.h,
// as it is, with absl's B-trees; for the names see harness_hidden_files.cc),
// for crux-llvm: one call of each kind, after any of what the calls before it
// can have left of two things of the kind.
//
// Proved, with the numbers in either order, by a model that every question is
// answered by after the call:
// - The time of a directory: the first that is kept stays until it is dropped,
//   and only that directory's is dropped.
// - The names that a file was opened by: a rename changes the name only of a
//   file that was opened by it. A file that was opened by a name nobody knows
//   may be open by each, until the kernel forgets it.
// - A directory that may have a name of the client's, and its files: they are
//   suspect until the suspicion of each such directory ends, whose files that
//   call gives, and its mark names it and them, and no other.
// - The late objects: an object is late once its nodeid was told with the
//   handle of one of them (NoteHandle), and may get a name there if that one
//   was of the change then. After a refused note nothing is added.
// - The name that is taken: a refused note leaves it as it was.
//
// Not covered: more than two of a kind; two names of the client's in one
// directory, and a second suspect directory with none or both of the files; two
// inode numbers for one directory; Open, BeginRun, Note, ForgetDirectories and
// BeginChange; the notes in the database.

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/container/btree_set.h"
#include "absl/status/status.h"
#include "absl/time/time.h"
#include "bedrock/span_of.h"
#include "bedrock/sqlite.h"
#include "dcfs/change_clock.h"
#include "dcfs/hidden_files.h"
#include "dcfs/hidden_name_notes.h"
#include "dcfs/silly_renames.h"
#include "dcfs/testonly/assert_may_wait_for_disk.h"
#include "tools/parser_proof/cleared.h"
#include "tools/parser_proof/hidden_memory_ghost.h"
#include "tools/parser_proof/io_ghost.h"
#include "tools/parser_proof/xattr_context.h"

namespace dcfs {
namespace {

enum class Step : uint8_t {
  kKeepTime,
  kDropTime,
  kDropTimeOf,
  kOpened,
  kOpenedByAny,
  kRenamed,
  kForgotten,
  kSuspect,
  kFoundClientsName,
  kEndSuspicion,
  kAddLate,
  kNoteHandle,
  kTake,
  kGiveBack,
};
constexpr Step kStep = Step::STEP;

constexpr size_t kTwo = 2;

// (libc++'s find of a number looks at two at a time, which ends crux.)
template <typename Range, typename T>
bool Has(const Range &range, const T &wanted) {
  return std::ranges::any_of(
      range, [&wanted](const auto &each) { return each == wanted; });
}

// Chosen, the nodeids of two things: the trees only compare numbers, so with
// either order of two any do.
constexpr std::array<int64_t, kTwo> kIds = {2, 3};
// Chosen: the sum of a nodeid and its inode number, whose order is the other
// one.
constexpr int64_t kSum = 9;
std::array<int64_t, kTwo> AnyIds() {
  if (Either("lower")) return kIds;
  return {kIds[1], kIds[0]};
}
uint64_t InoOf(int64_t id) { return static_cast<uint64_t>(kSum - id); }

// Each says whether what the call is about was there before.

// --- The time of a directory. ---

// Its seconds. Chosen: none, that of before the call, and the call's.
constexpr int64_t kNone = 0;
constexpr int64_t kBefore = 1;
constexpr int64_t kNow = 2;

void CallOnTime(HiddenFiles &files, int64_t id, int64_t &kept) {
  if constexpr (kStep == Step::kKeepTime) {
    files.KeepTime(InoOf(id), id, absl::FromUnixSeconds(kNow));
    if (kept == kNone) kept = kNow;
    return;
  }
  if constexpr (kStep == Step::kDropTime) {
    files.DropTime(id);
  } else {
    files.DropTimeOf(InoOf(id));
  }
  kept = kNone;
}

bool ProveTimes(HiddenFiles &files) {
  std::array<int64_t, kTwo> ids = AnyIds();
  std::array<int64_t, kTwo> kept = {};
  for (size_t i = 0; i < kTwo; ++i) {
    if (!Either("kept")) continue;
    kept[i] = kBefore;
    files.KeepTime(InoOf(ids[i]), ids[i], absl::FromUnixSeconds(kBefore));
  }
  bool was_kept = kept[0] != kNone;

  CallOnTime(files, ids[0], kept[0]);

  std::vector<int64_t> all = files.DirectoriesWithTimes();
  size_t count = 0;
  for (size_t i = 0; i < kTwo; ++i) {
    std::optional<absl::Time> time = files.KeptTime(InoOf(ids[i]));
    int64_t seconds = time.has_value() ? absl::ToUnixSeconds(*time) : kNone;
    Check(seconds == kept[i], "time");
    Check(Has(all, ids[i]) == (kept[i] != kNone), "with-times");
    if (kept[i] == kNone) continue;
    ++count;
    Check(files.DirectoryOfTime(InoOf(ids[i])) == ids[i], "directory-of-time");
  }
  Check(all.size() == count && std::ranges::is_sorted(all), "with-times");
  return was_kept;
}

// --- The names that a file was opened by. ---

// Chosen: two names, and a third by which nothing was opened before the call.
constexpr size_t kThree = 3;
// Chosen: two directories.
constexpr std::array<int64_t, kThree> kDirectoryOfName = {5, 6, 5};
NameInDirectory NameNumber(size_t i) {
  return {.directory = kDirectoryOfName[i],
          .name = std::string(1, static_cast<char>('a' + i))};
}

struct Opens {
  std::array<bool, kThree> by = {};
  bool any = false;
};

Opens AnyOpens(HiddenFiles &files, int64_t id) {
  Opens opens;
  for (size_t i = 0; i < kTwo; ++i) {
    opens.by[i] = Either("by");
    if (opens.by[i]) files.Opened(id, NameNumber(i));
  }
  opens.any = Either("by-any");
  if (opens.any) files.OpenedByAny(id);
  return opens;
}

void CallOnOpens(HiddenFiles &files, int64_t id, Opens &opens) {
  if constexpr (kStep == Step::kOpened) {
    files.Opened(id, NameNumber(0));
    opens.by[0] = true;
  } else if constexpr (kStep == Step::kOpenedByAny) {
    files.OpenedByAny(id);
    opens.any = true;
  } else if constexpr (kStep == Step::kRenamed) {
    files.Renamed(id, NameNumber(0), NameNumber(2));
    opens.by[2] = opens.by[0];
    opens.by[0] = false;
  } else {
    files.Forgotten(id);
    opens = {};
  }
}

bool ProveOpens(HiddenFiles &files) {
  std::array<int64_t, kTwo> ids = AnyIds();
  std::array<Opens, kTwo> opens = {AnyOpens(files, ids[0]),
                                   AnyOpens(files, ids[1])};
  bool was_open = opens[0].by[0];

  CallOnOpens(files, ids[0], opens[0]);

  for (size_t i = 0; i < kTwo; ++i) {
    for (size_t j = 0; j < kThree; ++j) {
      Check(files.MayBeOpenBy(ids[i], NameNumber(j)) ==
                (opens[i].any || opens[i].by[j]),
            "open-by");
    }
  }
  return was_open;
}

// --- A directory that may have a name of the client's. ---

// Chosen: the nodeids of two files, others than the directories'.
constexpr std::array<int64_t, kTwo> kFiles = {5, 6};
constexpr std::string_view kClientsName = ".nfs1";

struct Suspected {
  bool is = false;
  std::array<bool, kTwo> has = {};
  bool named = false;
};

void Suspect(HiddenFiles &files, const AnswerMark &mark, int64_t directory,
             const Suspected &suspected) {
  if (!suspected.is) return;
  files.Suspect(mark, directory, {});
  for (size_t i = 0; i < kTwo; ++i) {
    if (suspected.has[i]) files.Suspect(mark, directory, {{kFiles[i]}});
  }
  if (suspected.named) files.FoundClientsName(mark, directory, kClientsName);
}

// The second directory has one of the files, and a name with the first: that is
// enough to share one, or none.
std::array<Suspected, kTwo> AnySuspected() {
  std::array<Suspected, kTwo> suspected;
  auto &[first, second] = suspected;
  first.is = Either("suspect");
  if (first.is) {
    first.has = {Either("file"), Either("other-file")};
    first.named = Either("named");
  }
  second.is = Either("other-suspect");
  if (second.is) {
    second.named = Either("shared");
    second.has = {second.named, !second.named};
  }
  return suspected;
}

void CallOnSuspicion(HiddenFiles &files, ChangeClock &answers, int64_t id,
                     Suspected &suspected) {
  if constexpr (kStep == Step::kSuspect) {
    AnswerMark mark(answers, std::to_array({id, kFiles[0]}));
    files.Suspect(mark, id, {{kFiles[0]}});
    suspected.is = suspected.has[0] = true;
  } else if constexpr (kStep == Step::kFoundClientsName) {
    files.FoundClientsName(AnswerMark(answers, id), id, kClientsName);
    suspected.is = suspected.named = true;
  } else {
    AnswerMark mark = files.MarkSuspected(answers, id);
    Check(mark.Names(id), "not-marked");
    for (size_t i = 0; i < kTwo; ++i) {
      Check(mark.Names(kFiles[i]) == suspected.has[i], "not-marked");
    }
    std::vector<int64_t> ended = files.EndSuspicion(mark, id);
    size_t count = 0;
    for (size_t i = 0; i < kTwo; ++i) {
      Check(Has(ended, kFiles[i]) == suspected.has[i], "ended");
      if (suspected.has[i]) ++count;
    }
    Check(ended.size() == count, "ended");
    suspected = {};
  }
}

bool ProveSuspicions(HiddenFiles &files) {
  std::array<int64_t, kTwo> directories = AnyIds();
  std::array<Suspected, kTwo> suspected = AnySuspected();
  ChangeClock answers;
  for (size_t i = 0; i < kTwo; ++i) {
    AnswerMark mark(answers,
                    std::to_array({directories[i], kFiles[0], kFiles[1]}));
    Suspect(files, mark, directories[i], suspected[i]);
  }
  bool was_suspect = suspected[0].is;

  CallOnSuspicion(files, answers, directories[0], suspected[0]);

  absl::btree_set<int64_t> marked = files.Marked();
  for (size_t i = 0; i < kTwo; ++i) {
    const Suspected &each = suspected[i];
    Check(files.MayHaveClientsName(directories[i]) == each.is, "suspect");
    Check(files.IsSuspect(directories[i]) == each.is, "suspect");
    Check(files.IsMarked(directories[i]) == each.is, "marked");
    Check(marked.contains(directories[i]) == each.is, "marked");
    std::vector<std::string> names = files.ClientsNamesIn(directories[i]);
    Check(Has(names, kClientsName) == each.named, "clients-name");
    Check(names.size() == (each.named ? 1U : 0U), "clients-name");
    bool is_of_one = suspected[0].has[i] || suspected[1].has[i];
    Check(files.IsSuspect(kFiles[i]) == is_of_one, "suspect");
    Check(marked.contains(kFiles[i]) == is_of_one, "marked");
  }
  return was_suspect;
}

// --- The late objects. ---

struct Late {
  bool is = false;
  bool changed = false;
  // Its nodeid was told, and what was known then.
  bool told = false;
  bool told_changed = false;
};

absl::Status AddLate(HiddenFiles &files, const LateObject &object) {
  // Only for the note, whose stand-in uses none.
  Storage<sqlite3::Connection> db;
  return files.AddLate(db.value, SpanOf(&object, 1));
}

LateObject ObjectOf(int64_t id) {
  return {.object = {.handle_type = 1, .bytes = {static_cast<uint8_t>(id)}}};
}

void NoteHandle(HiddenFiles &files, int64_t id, const LateObject &object) {
  ChangeClock answers;
  files.NoteHandle(AnswerMark(answers, id), id, object.object);
}

Late AnyLate(HiddenFiles &files, int64_t id) {
  Late late;
  late.is = Either("late");
  if (!late.is) return late;
  LateObject object = ObjectOf(id);
  late.changed = object.changed = Either("changed");
  Check(AddLate(files, object).ok(), "add");
  late.told = Either("told");
  late.told_changed = late.told && late.changed;
  if (late.told) NoteHandle(files, id, object);
  return late;
}

void CallOnLate(HiddenFiles &files, int64_t id, Late &late) {
  LateObject object = ObjectOf(id);
  if constexpr (kStep == Step::kNoteHandle) {
    NoteHandle(files, id, object);
    late.told = late.is;
    late.told_changed = late.changed;
    return;
  }
  object.changed = Either("changed-now");
  g_hidden_memory.refuses = Either("refused");
  bool is_added = AddLate(files, object).ok();
  Check(is_added == !g_hidden_memory.refuses, "add");
  if (!is_added) return;
  late.is = true;
  late.changed = late.changed || object.changed;
}

bool ProveLate(HiddenFiles &files) {
  std::array<int64_t, kTwo> ids = AnyIds();
  std::array<Late, kTwo> late = {AnyLate(files, ids[0]),
                                 AnyLate(files, ids[1])};
  bool was_late = late[0].is;

  CallOnLate(files, ids[0], late[0]);

  Check(files.late().size() == (late[0].is ? 1U : 0U) + (late[1].is ? 1U : 0U),
        "late-count");
  for (size_t i = 0; i < kTwo; ++i) {
    auto found = files.late().find(ObjectOf(ids[i]).object);
    Check((found != files.late().end()) == late[i].is, "late");
    if (late[i].is) {
      Check(found->second.changed == late[i].changed, "late-changed");
    }
    Check(files.IsLate(ids[i]) == late[i].told, "is-late");
    Check(files.IsSuspect(ids[i]) == late[i].told, "is-late");
    Check(files.MayGetLateName(ids[i]) == late[i].told_changed, "late-name");
  }
  return was_late;
}

// --- The name that is taken. ---

bool ProveTaken(HiddenFiles &files) {
  HiddenFiles::Unreturned first = {.name = {.directory = kIds[0], .name = "a"},
                                   .hidden_name = "b"};
  HiddenFiles::Unreturned second = {.name = {.directory = kIds[1], .name = "c"},
                                    .hidden_name = "d"};
  std::optional<HiddenFiles::Unreturned> taken;
  if (Either("taken")) {
    taken = first;
    files.Resume(first);
  }
  bool was_taken = taken.has_value();
  AssertMayWaitForDisk();
  g_hidden_memory.refuses = Either("refused");
  absl::Status noted =
      kStep == Step::kTake ? files.Take(second, {}) : files.GiveBack();
  Check(noted.ok() == !g_hidden_memory.refuses, "note");
  if (noted.ok()) taken.reset();
  if (noted.ok() && kStep == Step::kTake) taken = second;
  Check(files.unreturned() == taken, "taken");
  return was_taken;
}

void Prove() {
  Storage<HiddenNameNotes> notes;
  Storage<SillyRenames> silly_renames;
  HiddenFiles files(*Cleared(notes.value), "",
                    std::move(*Cleared(silly_renames.value)));
  bool was_there = false;
  if (kStep <= Step::kDropTimeOf) {
    was_there = ProveTimes(files);
  } else if (kStep <= Step::kForgotten) {
    was_there = ProveOpens(files);
  } else if (kStep <= Step::kEndSuspicion) {
    was_there = ProveSuspicions(files);
  } else if (kStep <= Step::kNoteHandle) {
    was_there = ProveLate(files);
  } else {
    was_there = ProveTaken(files);
  }
#ifdef VACUITY_ACCEPT
  Check(!was_there, "vacuity-accept");
#elif defined(VACUITY_REFUSE)
  Check(was_there, "vacuity-refuse");
#else
  static_cast<void>(was_there);
#endif
}

}  // namespace
}  // namespace dcfs

int main() {
  dcfs::Prove();
  return 0;
}
