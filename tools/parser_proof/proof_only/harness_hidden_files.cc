// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What dcfs remembers of the hidden names of removed files
// (dcfs/hidden_files.h, as it is, with absl's B-trees), for crux-llvm: one call
// of each kind, after any of what the calls before it can have left of two
// hidden names: the call's, and one that is of the same file in the same
// directory, of the same file in another directory, or of another file in the
// same directory (BESIDE).
//
// Proved, with the numbers in either order, with a model that has four marks
// for each name (known, doubted, waiting, of an earlier run): the call changes
// the marks as it says it does, and every question about the names is answered
// by them, with no name too many. So what the stubs of the other proofs say of
// these calls is right (hidden_step_stubs.cc).
//
// Not covered: three names at once; two files that this run gave a name; a mark
// of a name that is not known; the other name's doubt apart from its wait, and
// the call's own but where the call ends a mark (kFreeDoubt); names of other
// lengths; Open, BeginRun, Note, ForgetDirectories and BeginChange, which add
// nothing to the names; the notes in the database.

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

#include "absl/container/btree_set.h"
#include "dcfs/hidden_files.h"
#include "dcfs/hidden_name_notes.h"
#include "dcfs/silly_renames.h"
#include "tools/parser_proof/cleared.h"
#include "tools/parser_proof/io_ghost.h"
#include "tools/parser_proof/xattr_context.h"

namespace dcfs {
namespace {

enum class Step : uint8_t {
  kMake,
  kAdd,
  kFound,
  kRemove,
  kMove,
  kDoubt,
  kEndDoubt,
  kWait,
  kKeepPrior,
  kEndPrior,
  kForgotten,
};
constexpr Step kStep = Step::STEP;

// The calls that mark a name are of one that is known.
constexpr bool kNeedsName =
    kStep == Step::kDoubt || kStep == Step::kWait || kStep == Step::kKeepPrior;
// Those that end a mark must end it whichever other marks there are.
constexpr bool kFreeDoubt = kStep == Step::kRemove || kStep == Step::kMove ||
                            kStep == Step::kEndDoubt ||
                            kStep == Step::kKeepPrior;

// The other name.
enum class Beside : uint8_t {
  kSameDirectory,
  kOtherDirectory,
  kOtherFile,
};
constexpr Beside kBeside = Beside::BESIDE;
// Which of the two numbers of each pair the call's name has.
constexpr bool kIsLower = IS_LOWER;

struct Marks {
  bool known = false;
  bool doubted = false;
  bool waits = false;
  bool prior = false;
};

// Chosen: the call's name, which is the first, and one beside it.
constexpr size_t kNames = 2;

struct World {
  std::array<HiddenFiles::HiddenName, kNames> names;
  std::array<Marks, kNames> marks;
  int64_t file = 0;
  // Whether this run gave the file a hidden name.
  bool is_given = false;
};

template <typename Range, typename T>
bool Has(const Range &range, const T &wanted) {
  return std::ranges::find(range, wanted) != range.end();
}

// Chosen: the trees only compare the numbers, so with either order of two any
// do. In each pair the first is the lower one.
constexpr std::array<int64_t, 2> kDirectories = {2, 3};
// Chosen: another nodeid than those.
constexpr int64_t kFile = 4;
// Chosen: that of no file.
constexpr int64_t kNoFile = 5;
// Chosen: any two, as the directories.
constexpr std::array<uint64_t, 2> kInos = {6, 7};

World AnyWorld() {
  World world;
  size_t own = kIsLower ? 0 : 1;
  size_t other = 1 - own;
  world.file = kFile;
  bool is_other_file = kBeside == Beside::kOtherFile;
  bool is_elsewhere = kBeside == Beside::kOtherDirectory;
  world.names = {
      {{.ino = kInos[own],
        .name = {.directory = kDirectories[own], .name = "a"}},
       {.ino = kInos[is_other_file ? other : own],
        .name = {.directory = kDirectories[is_elsewhere ? other : own],
                 .name = "b"}}}};
  return world;
}

Marks AnyMarks(size_t i) {
  Marks marks;
  marks.known = (i == 0 && kNeedsName) || Either("known");
  if (!marks.known) return marks;
  marks.waits = Either("waits");
  marks.prior = Either("prior");
  marks.doubted = i == 0 && kFreeDoubt ? Either("doubted") : marks.waits;
  return marks;
}

void MakeFirst(HiddenFiles &files, const World &world) {
  const auto &[ino, name] = world.names[0];
  std::string made = files.Make({.ino = ino, .handle = {}, .directory = {}},
                                world.file, name.directory, 0);
  Check(made == name.name, "name");
}

void Mark(HiddenFiles &files, const HiddenFiles::HiddenName &hidden,
          const Marks &marks) {
  if (marks.doubted) files.Doubt(hidden.ino, hidden.name);
  if (marks.prior) files.KeepPrior(hidden);
  if (marks.waits) files.Wait(hidden.ino, hidden.name);
}

// What the calls before this one left.
void Before(HiddenFiles &files, World &world) {
  for (size_t i = 0; i < kNames; ++i) world.marks[i] = AnyMarks(i);
  const auto &[first, second] = world.marks;
  bool has_name =
      first.known || (second.known && kBeside != Beside::kOtherFile);
  world.is_given = has_name && Either("given");
  if (world.is_given) MakeFirst(files, world);
  for (size_t i = 0; i < kNames; ++i) {
    const auto &[ino, name] = world.names[i];
    if (world.marks[i].known) files.Add(ino, name);
  }
  // (A later name of the file keeps its nodeid.)
  if (world.is_given && !first.known) {
    files.Remove(world.names[0].ino, world.names[0].name);
  }
  for (size_t i = 0; i < kNames; ++i) {
    Mark(files, world.names[i], world.marks[i]);
  }
}

// Whether a program of this run needs the file of the name `i`.
bool IsNeeded(const World &world, size_t i) {
  for (size_t j = 0; j < kNames; ++j) {
    const Marks &marks = world.marks[j];
    if (world.names[j].ino == world.names[i].ino && marks.known &&
        !marks.prior && !marks.waits) {
      return true;
    }
  }
  return false;
}

void EndPrior(HiddenFiles &files, World &world) {
  absl::btree_set<HiddenFiles::HiddenName> ended = files.EndPrior();
  size_t count = 0;
  for (size_t i = 0; i < kNames; ++i) {
    bool is_ended = world.marks[i].prior && !IsNeeded(world, i);
    Check(Has(ended, world.names[i]) == is_ended, "ended");
    if (is_ended) ++count;
  }
  Check(ended.size() == count, "ended");
  for (Marks &marks : world.marks) marks.prior = false;
}

void Forget(HiddenFiles &files, World &world) {
  if (Either("another-file")) {
    files.Forgotten(kNoFile);
    return;
  }
  files.Forgotten(world.file);
  if (!world.is_given) return;
  for (size_t i = 0; i < kNames; ++i) {
    if (world.names[i].ino != world.names[0].ino) continue;
    Marks &marks = world.marks[i];
    marks.waits = marks.waits || (marks.known && !marks.prior);
  }
}

// The calls that find or lose the first name.
void CallOnKnown(HiddenFiles &files, World &world) {
  const auto &[ino, name] = world.names[0];
  Marks &marks = world.marks[0];
  if (kStep == Step::kMake) {
    MakeFirst(files, world);
    world.is_given = true;
  } else if (kStep == Step::kAdd) {
    files.Add(ino, name);
  } else if (kStep == Step::kFound) {
    bool is_new = files.Found(ino, name);
    Check(is_new == !marks.known, "found");
    marks.waits = marks.waits || is_new;
  } else if (kStep == Step::kRemove) {
    files.Remove(ino, name);
  } else {
    files.Move(ino, name, world.names[1].name);
    world.marks[1].prior = world.marks[1].prior || marks.prior;
    world.marks[1].waits = world.marks[1].waits || marks.waits;
  }
  if (kStep == Step::kRemove || kStep == Step::kMove) marks = {};
  marks.known = kStep != Step::kRemove && kStep != Step::kMove;
}

// Those that mark it.
void CallOnMark(HiddenFiles &files, World &world) {
  const auto &[ino, name] = world.names[0];
  Marks &marks = world.marks[0];
  if (kStep == Step::kDoubt) {
    files.Doubt(ino, name);
    marks.doubted = true;
  } else if (kStep == Step::kEndDoubt) {
    files.EndDoubt(ino, name);
    marks.doubted = false;
  } else if (kStep == Step::kWait) {
    files.Wait(ino, name);
    marks.waits = true;
  } else {
    files.KeepPrior(world.names[0]);
    marks.prior = true;
    marks.waits = false;
  }
}

void Call(HiddenFiles &files, World &world) {
  if (kStep == Step::kEndPrior) {
    EndPrior(files, world);
  } else if (kStep == Step::kForgotten) {
    Forget(files, world);
  } else if (kStep <= Step::kMove) {
    CallOnKnown(files, world);
  } else {
    CallOnMark(files, world);
  }
}

// What there is of the file `ino`, and in `directory`.
struct Counts {
  size_t known = 0;
  size_t doubted = 0;
};
Counts OfFile(const World &world, uint64_t ino) {
  Counts counts;
  for (size_t i = 0; i < kNames; ++i) {
    if (world.names[i].ino != ino) continue;
    if (world.marks[i].known) ++counts.known;
    if (world.marks[i].doubted) ++counts.doubted;
  }
  return counts;
}
struct CountsIn {
  size_t known = 0;
  size_t waiting = 0;
};
CountsIn InDirectory(const World &world, int64_t directory) {
  CountsIn counts;
  for (size_t i = 0; i < kNames; ++i) {
    if (world.names[i].name.directory != directory) continue;
    if (world.marks[i].known) ++counts.known;
    if (world.marks[i].waits) ++counts.waiting;
  }
  return counts;
}

void CheckName(const HiddenFiles &files, const World &world, size_t i) {
  const auto &[ino, name] = world.names[i];
  const Marks &marks = world.marks[i];
  std::vector<NameInDirectory> names = files.NamesOf(ino);
  std::vector<NameInDirectory> doubted = files.DoubtedOf(ino);
  std::vector<HiddenFiles::HiddenName> waiting =
      files.WaitingIn(name.directory);
  Check(Has(names, name) == marks.known, "names-of");
  Check(Has(doubted, name) == marks.doubted, "doubted");
  Check(Has(waiting, world.names[i]) == marks.waits, "waits");
  Check(files.IsPrior(world.names[i]) == marks.prior, "prior");
  Counts of_file = OfFile(world, ino);
  Check(names.size() == of_file.known, "names-of");
  Check(files.LinksOf(ino) == of_file.known, "links");
  Check(doubted.size() == of_file.doubted, "doubted");
  Check(waiting.size() == InDirectory(world, name.directory).waiting, "waits");
}

void CheckMarked(const HiddenFiles &files, const World &world) {
  absl::btree_set<int64_t> marked = files.Marked();
  for (int64_t directory : kDirectories) {
    bool is_marked = InDirectory(world, directory).known > 0;
    Check(files.IsMarked(directory) == is_marked, "marked");
    Check(marked.contains(directory) == is_marked, "marked-set");
  }
  bool is_marked =
      world.is_given && OfFile(world, world.names[0].ino).known > 0;
  Check(files.IsMarked(world.file) == is_marked, "marked");
  Check(marked.contains(world.file) == is_marked, "marked-set");
}

void CheckAnswers(const HiddenFiles &files, const World &world) {
  std::vector<HiddenFiles::HiddenName> all = files.Names();
  const auto &[first, second] = world.marks;
  for (size_t i = 0; i < kNames; ++i) {
    CheckName(files, world, i);
    Check(Has(all, world.names[i]) == world.marks[i].known, "names");
  }
  size_t known = (first.known ? 1U : 0U) + (second.known ? 1U : 0U);
  Check(all.size() == known && files.HasNames() == (known > 0), "count");
  Check(files.HasPrior() == (first.prior || second.prior), "has-prior");
  CheckMarked(files, world);
}

void Prove() {
  Storage<HiddenNameNotes> notes;
  Storage<SillyRenames> silly_renames;
  HiddenFiles files(*Cleared(notes.value), "",
                    std::move(*Cleared(silly_renames.value)));
  World world = AnyWorld();
  Before(files, world);
  // The name that another becomes was added.
  Assume(kStep != Step::kMove || world.marks[1].known);
#ifdef VACUITY_ACCEPT
  Check(!world.marks[0].waits, "vacuity-accept");
#endif
#ifdef VACUITY_REFUSE
  Check(world.marks[0].waits, "vacuity-refuse");
#endif
  Call(files, world);
  CheckAnswers(files, world);
}

}  // namespace
}  // namespace dcfs

int main() {
  dcfs::Prove();
  return 0;
}
