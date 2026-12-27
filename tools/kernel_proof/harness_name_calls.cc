// SPDX-License-Identifier: GPL-2.0-only OR PolyForm-Noncommercial-1.0.0
// The stand-ins for the calls on names (name_calls.cc) against the kernel's own
// code of them and of its ramfs (name_glue.c), for crux-llvm.
//
// Proved, for renameat2 and unlinkat with any flags, linkat with AT_EMPTY_PATH,
// mknodat of a regular file and of a FIFO, mkdirat and symlinkat, and openat
// with O_CREAT, any mode but S_ISGID and any flags but O_PATH, whatever the two
// names hold (Holds), and every way for the kernel's allocations to fail,
// in the layouts of their directories (Layout) that names.bzl has for the call:
// - where none failed, the kernel answers just what the stand-in does without a
//   refusal, and leaves the same: which object each name holds, and of each
//   object its kind, its links and how many names it has in it; a descriptor
//   that openat answers is open on the object that the name holds then;
// - where one failed, that, or it answers ENOMEM or ENOSPC and all is as it
// was.
//
// Not covered:
// - another file system than ramfs. What is proved is above all the code that
//   all of them share (fs/namei.c, fs/dcache.c); a disk's own code may refuse
//   more, and has its own order of doing things, which a crash shows;
// - RENAME_WHITEOUT that is done: ramfs has none, and says EINVAL;
// - the refusals that name_calls.h assumes away, and those of the rights of a
//   caller who is not root; link counts that overflow;
// - what the stand-in does not show: times, owners and permissions, a symlink's
//   target, the device of a node;
// - a socket or device that mknodat makes, and the other flags of linkat;
// - an openat that follows a symlink, or finds a FIFO, socket or device; what
//   O_TRUNC does to the file; and with which rights and flags it is open;
// - other threads, and that the kernel frees what it allocates.
//
// A run is of one CALL and one LAYOUT, and of one SOURCE_HOLDS if that is
// defined (names.bzl): in one run crux would take an hour. NEVER_REFUSED is for
// planted breaks alone, TARGET_HOLDS for what is only to be reached (VACUITY),
// and FLAGS, those of an openat, for both: one input shows it, so it need not
// be looked for among them all.

#include <fcntl.h>
#include <sys/stat.h>

#include <array>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <utility>

#include "tools/kernel_proof/name_calls.h"
#include "tools/kernel_proof/name_glue.h"

// The calls crux-llvm gives a program (bedrock/proof/crucible.h has them
// too, which is not GPL code).
extern "C" {
void crucible_assume(uint8_t condition, const void *_Nonnull file, int line);
void crucible_assert(uint8_t condition, const void *_Nonnull what, int line);
int32_t crucible_int32_t(const void *_Nonnull name);
}

namespace dcfs {
namespace {

enum class Call : uint32_t { kRename, kLink, kMake, kCreate, kUnlink };

enum class Layout : uint32_t {
  kOneDirectory,
  kTwoDirectories,
  // The second name is in the directory that the first one holds.
  kSecondInFirst,
  kFirstInSecond,
  // As kTwoDirectories, but the second name's is removed, though still open.
  kSecondRemoved,
  // As kSecondRemoved, but the first name's is.
  kFirstRemoved,
  // As kOneDirectory, but the first name's object is removed, though still
  // open: for a link.
  kObjectRemoved,
  // The call is given the first name twice, and the second holds nothing.
  kOneName,
};

enum class Holds : uint32_t {
  kNothing,
  kFile,
  kSymlink,
  kEmptyDirectory,
  kFullDirectory,
  // The other name's object, which has two names then.
  kTheOther,
};
[[maybe_unused]] constexpr uint32_t kHoldsOfOne =
    static_cast<uint32_t>(Holds::kTheOther);

constexpr Call kCall = Call::CALL;
constexpr Layout kLayout = Layout::LAYOUT;

// The places of the objects in a NameTree. In kOneDirectory the first
// directory is both names'.
constexpr size_t kFirstDirectory = 1;
constexpr size_t kSecondDirectory = 2;
constexpr size_t kFirstObject = 3;
constexpr size_t kSecondObject = 4;

constexpr size_t kFirst = 0;
constexpr size_t kSecond = 1;
constexpr std::array<const void *_Nonnull, kTreeNames> kNames = {"a", "b"};

constexpr int64_t kFileMode = 0644;
constexpr int64_t kDirectoryMode = 0755;

void Assume(bool condition) {
  crucible_assume(static_cast<uint8_t>(condition), __FILE__, 0);
}
void Check(bool condition, const void *_Nonnull what) {
  crucible_assert(static_cast<uint8_t>(condition), what, 0);
}
uint32_t Any32(const void *_Nonnull name) {
  return static_cast<uint32_t>(crucible_int32_t(name));
}
// A number below `count` that crux knows on each path.
uint32_t AnyBelow(uint32_t count, const void *_Nonnull name) {
  uint32_t number = 0;
  while (number + 1 < count && (Any32(name) & 1) != 0) ++number;
  return number;
}

// The stand-ins' state, and of each of its objects the kernel's, and of each
// name the descriptor of its directory.
struct World {
  NameTree tree;
  std::array<uint64_t, kNamedObjects> objects;
  std::array<int64_t, kTreeNames> descriptors;
  // In kObjectRemoved, one on the removed object.
  int64_t removed;
};

int64_t MustDo(int64_t answer) {
  Check(answer >= 0, "set-up");
  return answer;
}

int64_t Open(int64_t directory, const void *_Nonnull path) {
  return MustDo(kernel_proof_openat(directory, path, O_PATH | O_NOFOLLOW, 0));
}

int64_t Make(int64_t directory, const void *_Nonnull path, NamedKind kind) {
  switch (kind) {
    case NamedKind::kFile:
      return kernel_proof_mknodat(directory, path, S_IFREG | kFileMode, 0);
    case NamedKind::kDirectory:
      return kernel_proof_mkdirat(directory, path, kDirectoryMode);
    case NamedKind::kSymlink:
      return kernel_proof_symlinkat("t", directory, path);
    case NamedKind::kWhiteout:
      break;
  }
  __builtin_unreachable();
}

bool IsDirectory(Holds holds) {
  return holds == Holds::kEmptyDirectory || holds == Holds::kFullDirectory;
}

NamedKind KindOf(Holds holds) {
  if (IsDirectory(holds)) return NamedKind::kDirectory;
  return holds == Holds::kSymlink ? NamedKind::kSymlink : NamedKind::kFile;
}

// Makes what the name holds, in the kernel and in the tree, at `place`.
void Fill(World &world, size_t name, size_t place, Holds holds) {
  if (holds == Holds::kNothing) return;
  NameTree &tree = world.tree;
  int64_t directory = world.descriptors[name];
  const void *_Nonnull text = kNames[name];
  NamedObject &object = tree.objects[place];
  NamedObject &parent = tree.objects[tree.directory[name]];
  if (holds == Holds::kTheOther) {
    size_t other = tree.holds[kFirst];
    int64_t file = Open(world.descriptors[kFirst], kNames[kFirst]);
    MustDo(kernel_proof_linkat(file, "", directory, text, AT_EMPTY_PATH));
    ++tree.objects[other].links;
    ++parent.names;
    tree.holds[name] = other;
    return;
  }
  MustDo(Make(directory, text, KindOf(holds)));
  object = {.kind = KindOf(holds), .links = 1, .names = 0};
  if (IsDirectory(holds)) {
    ++object.links;
    ++parent.links;
  }
  ++parent.names;
  tree.holds[name] = place;
  world.objects[place] =
      kernel_proof_object_in(world.objects[tree.directory[name]], text);
  if (holds == Holds::kFullDirectory) {
    MustDo(Make(Open(directory, text), "x", NamedKind::kFile));
    object.names = 1;
  }
}

// Makes a directory at the root, at `place`.
void MakeDirectory(World &world, size_t place, const void *_Nonnull name) {
  MustDo(Make(AT_FDCWD, name, NamedKind::kDirectory));
  world.tree.objects[place] = {
      .kind = NamedKind::kDirectory, .links = 2, .names = 0};
  world.objects[place] = kernel_proof_object_in(kernel_proof_root(), name);
}

void PutIn(World &world, size_t name, size_t place, int64_t descriptor) {
  world.tree.directory[name] = place;
  world.descriptors[name] = descriptor;
}

Holds AnyFirst() {
#ifdef SOURCE_HOLDS
  return Holds::SOURCE_HOLDS;
#else
  return static_cast<Holds>(AnyBelow(kHoldsOfOne, "first-holds"));
#endif
}

// What the second name may hold, beside the first one's: another name of the
// same object too, if it is one that can have two.
Holds AnySecond([[maybe_unused]] Holds first) {
#ifdef TARGET_HOLDS
  return Holds::TARGET_HOLDS;
#else
  bool linkable = first != Holds::kNothing && !IsDirectory(first);
  return static_cast<Holds>(
      AnyBelow(linkable ? kHoldsOfOne + 1 : kHoldsOfOne, "second-holds"));
#endif
}

// The first name's object goes, and stays open.
void RemoveObject(World &world, Holds holds) {
  Assume(holds != Holds::kNothing && holds != Holds::kFullDirectory);
  NameTree &tree = world.tree;
  world.removed = Open(world.descriptors[kFirst], kNames[kFirst]);
  MustDo(kernel_proof_unlinkat(world.descriptors[kFirst], kNames[kFirst],
                               IsDirectory(holds) ? AT_REMOVEDIR : 0));
  tree.holds[kFirst] = kNothing;
  tree.objects[kFirstObject].links = 0;
  --tree.objects[kFirstDirectory].names;
  if (IsDirectory(holds)) --tree.objects[kFirstDirectory].links;
}

// (One path for each: a value of Layout is all that tells them apart.)
World AnyWorld() {
  World world = {};
  world.tree.full_target_errno = ENOTEMPTY;
  MakeDirectory(world, kFirstDirectory, "p");
  int64_t first = Open(AT_FDCWD, "p");
  PutIn(world, kFirst, kFirstDirectory, first);
  PutIn(world, kSecond, kFirstDirectory, first);
  switch (kLayout) {
    case Layout::kOneName:
      Fill(world, kFirst, kFirstObject, AnyFirst());
      break;
    case Layout::kOneDirectory: {
      Holds holds = AnyFirst();
      Fill(world, kFirst, kFirstObject, holds);
      Fill(world, kSecond, kSecondObject, AnySecond(holds));
      break;
    }
    case Layout::kTwoDirectories: {
      MakeDirectory(world, kSecondDirectory, "q");
      PutIn(world, kSecond, kSecondDirectory, Open(AT_FDCWD, "q"));
      Holds holds = AnyFirst();
      Fill(world, kFirst, kFirstObject, holds);
      Fill(world, kSecond, kSecondObject, AnySecond(holds));
      break;
    }
    case Layout::kSecondInFirst:
      Fill(world, kFirst, kFirstObject, Holds::kEmptyDirectory);
      PutIn(world, kSecond, kFirstObject, Open(first, kNames[kFirst]));
      Fill(world, kSecond, kSecondObject, AnySecond(Holds::kEmptyDirectory));
      break;
    case Layout::kFirstInSecond:
      Fill(world, kSecond, kSecondObject, Holds::kEmptyDirectory);
      PutIn(world, kFirst, kSecondObject, Open(first, kNames[kSecond]));
      Fill(world, kFirst, kFirstObject, AnyFirst());
      break;
    case Layout::kSecondRemoved:
      MakeDirectory(world, kSecondDirectory, "q");
      PutIn(world, kSecond, kSecondDirectory, Open(AT_FDCWD, "q"));
      MustDo(kernel_proof_unlinkat(AT_FDCWD, "q", AT_REMOVEDIR));
      world.tree.objects[kSecondDirectory].links = 0;
      Fill(world, kFirst, kFirstObject, AnyFirst());
      break;
    case Layout::kFirstRemoved:
      MakeDirectory(world, kSecondDirectory, "q");
      PutIn(world, kSecond, kSecondDirectory, Open(AT_FDCWD, "q"));
      MustDo(kernel_proof_unlinkat(AT_FDCWD, "p", AT_REMOVEDIR));
      world.tree.objects[kFirstDirectory].links = 0;
      Fill(world, kSecond, kSecondObject, AnySecond(Holds::kNothing));
      break;
    case Layout::kObjectRemoved: {
      Holds holds = AnyFirst();
      Fill(world, kFirst, kFirstObject, holds);
      RemoveObject(world, holds);
      Fill(world, kSecond, kSecondObject, AnySecond(Holds::kNothing));
      break;
    }
  }
  return world;
}

bool IsOfKind(uint32_t mode, NamedKind kind) {
  switch (kind) {
    case NamedKind::kFile:
      return S_ISREG(mode) || S_ISFIFO(mode);
    case NamedKind::kDirectory:
      return S_ISDIR(mode);
    case NamedKind::kSymlink:
      return S_ISLNK(mode);
    case NamedKind::kWhiteout:
      return S_ISCHR(mode);
  }
  __builtin_unreachable();
}

bool Same(uint64_t object, const NamedObject &as) {
  return IsOfKind(kernel_proof_mode(object), as.kind) &&
         kernel_proof_links(object) == as.links &&
         kernel_proof_names_in(object) == as.names;
}

// Whether the kernel has at a name what `tree` has there.
bool SameAt(const World &world, const NameTree &tree, size_t name) {
  uint64_t object =
      kernel_proof_object_in(world.objects[tree.directory[name]], kNames[name]);
  size_t place = tree.holds[name];
  if (place != kMadeObject) return object == world.objects[place];
  // It is a new one.
  for (uint64_t old : world.objects) {
    if (object == old) return false;
  }
  return Same(object, tree.objects[place]);
}

// Whether what the kernel has now of the objects in `world` is `tree`.
bool KernelHas(const World &world, const NameTree &tree) {
  for (size_t place = kNothing + 1; place < kMadeObject; ++place) {
    uint64_t object = world.objects[place];
    if (object != 0 && !Same(object, tree.objects[place])) return false;
  }
  for (size_t name = 0; name < kTreeNames; ++name) {
    if (!SameAt(world, tree, name)) return false;
  }
  return true;
}

// The arguments of the calls. `file` is a descriptor on the first name's
// object, for a link.
struct Arguments {
  uint32_t flags;
  NamedKind kind;
  // Whether what mknod makes is a FIFO, and not a regular file.
  bool fifo;
  size_t to;
  int64_t file;
  // Of a file that openat makes.
  uint32_t mode;
};

Arguments AnyArguments(const World &world) {
  constexpr uint32_t kKindsThatAreMade = 3;
  Arguments any = {.flags = 0,
                   .kind = NamedKind::kFile,
                   .fifo = false,
                   .to = kLayout == Layout::kOneName ? kFirst : kSecond,
                   .file = 0,
                   .mode = 0};
  if (kCall == Call::kRename || kCall == Call::kUnlink) {
    any.flags = Any32("flags");
  }
  if (kCall == Call::kMake) {
    any.kind = static_cast<NamedKind>(AnyBelow(kKindsThatAreMade, "kind"));
    any.fifo = any.kind == NamedKind::kFile && AnyBelow(2, "fifo") == 1;
  }
  if (kCall == Call::kCreate) {
#ifdef FLAGS
    any.flags = O_CREAT | FLAGS;
#else
    any.flags = O_CREAT | Any32("flags");
#endif
    any.mode = Any32("mode") & ~uint32_t{S_ISGID};
    Assume((any.flags & O_PATH) == 0);
    size_t held = world.tree.holds[any.to];
    if (held != kNothing &&
        world.tree.objects[held].kind == NamedKind::kSymlink) {
      Assume((any.flags & (O_EXCL | O_NOFOLLOW)) != 0);
    }
  }
  if (kLayout == Layout::kObjectRemoved) {
    any.file = world.removed;
  } else if (kCall == Call::kLink) {
    Assume(world.tree.holds[kFirst] != kNothing);
    any.file = Open(world.descriptors[kFirst], kNames[kFirst]);
  }
  return any;
}

int64_t OfTheKernel(const World &world, const Arguments &with) {
  int64_t to = world.descriptors[with.to];
  const void *_Nonnull name = kNames[with.to];
  switch (kCall) {
    case Call::kRename:
      return kernel_proof_renameat2(world.descriptors[kFirst], kNames[kFirst],
                                    to, name, with.flags);
    case Call::kLink:
      return kernel_proof_linkat(with.file, "", to, name, AT_EMPTY_PATH);
    case Call::kMake:
      return with.fifo ? kernel_proof_mknodat(to, name, S_IFIFO | kFileMode, 0)
                       : Make(to, name, with.kind);
    case Call::kCreate:
      return kernel_proof_openat(to, name, with.flags, with.mode);
    case Call::kUnlink:
      return kernel_proof_unlinkat(to, name, with.flags);
  }
  __builtin_unreachable();
}

int64_t OfTheStandIn(NameTree &tree, const Arguments &with, int64_t refusal) {
  switch (kCall) {
    case Call::kRename:
      return KernelRenameAt(tree, kFirst, with.to, with.flags, refusal);
    case Call::kLink:
      return KernelLinkAt(tree, kFirstObject, with.to, refusal);
    case Call::kMake:
      return KernelMakeAt(tree, with.to, with.kind, refusal);
    case Call::kCreate:
      return KernelCreateAt(tree, with.to, with.flags, refusal);
    case Call::kUnlink:
      return KernelUnlinkAt(tree, with.to, with.flags, refusal);
  }
  __builtin_unreachable();
}

// Whether the kernel's answer is the stand-in's, `as`, which left `tree`. For a
// descriptor that is: it is open on what the name holds now.
bool SameAnswer(const World &world, const NameTree &tree, const Arguments &with,
                int64_t answer, int64_t as) {
  if (kCall != Call::kCreate || answer < 0 || as < 0) return answer == as;
  uint64_t held = kernel_proof_object_in(world.objects[tree.directory[with.to]],
                                         kNames[with.to]);
  return std::cmp_equal(as, tree.holds[with.to]) &&
         kernel_proof_opened(answer) == held;
}

// One call of the stand-in from the same start, compared with the kernel's.
bool StandInDoes(const World &world, const Arguments &with, int64_t refusal,
                 int64_t answer) {
  NameTree tree = world.tree;
  int64_t of_the_stand_in = OfTheStandIn(tree, with, refusal);
  return SameAnswer(world, tree, with, answer, of_the_stand_in) &&
         KernelHas(world, tree);
}

void Prove() {
  kernel_proof_boot();
  World world = AnyWorld();
  Check(KernelHas(world, world.tree), "as-set-up");
  Arguments with = AnyArguments(world);
  // An object that is removed may be one that is open.
  if ((kCall == Call::kRename || kCall == Call::kUnlink) &&
      world.tree.holds[with.to] != kNothing && AnyBelow(2, "open") == 1) {
    Open(world.descriptors[with.to], kNames[with.to]);
  }

#ifndef NEVER_REFUSED
  kernel_proof_may_refuse();
#endif
  int64_t answer = OfTheKernel(world, with);
  bool refused = kernel_proof_refused() != 0;
  bool as_done = StandInDoes(world, with, 0, answer);
  if (!refused) {
    Check(as_done, "as-the-stand-in");
  } else {
    Check(as_done || StandInDoes(world, with, -ENOMEM, answer) ||
              StandInDoes(world, with, -ENOSPC, answer),
          "as-the-stand-in-refused");
  }
#ifdef VACUITY
  // A run that finds each of these reaches the end of a call that was done, or
  // refused for each reason.
  if (answer >= 0) Check(false, "vacuity-done");
  if (refused && answer < 0) Check(false, "vacuity-refused");
#endif
}

}  // namespace
}  // namespace dcfs

int main() {
  dcfs::Prove();
  return 0;
}
