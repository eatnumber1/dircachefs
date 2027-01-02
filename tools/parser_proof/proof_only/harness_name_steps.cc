// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What the proofs of a RENAME, a LINK, a MKDIR, a MKNOD, a SYMLINK and a CREATE
// assume of their syscalls (the stubs RenameAt and LinkAt in names_stubs.cc,
// MakeObject in making_stubs.cc, CreateAt in opening_stubs.cc), against the
// stand-ins that are proved against the kernel's own code
// (tools/kernel_proof/name_calls.h), for crux-llvm.
//
// Proved, from any state of the two names and of what they hold, for any flags
// and any refusal: what the stand-in answers and leaves is a thing that the
// stub may answer and leave. So what those proofs show for all that the stub
// does, they show for what the kernel does.
// - Where the stand-in says that it is done, the stub does too, each name then
//   holds the same, each file has the same links, and an object is removed
//   exactly if it is in the other.
// - Of all whose links or names changed, or that a name got or lost, the stub
//   says that the syscall changed it, which is what dcfs must have marked.
// - Where the stand-in says an error, nothing changed, and the stub, told to
//   fail, changes nothing either. The error is an errno, and the stub may say
//   any. Only a create may have made its file then (with O_DIRECT, where the
//   file system has none), and so does the stub, told to (BUT_CHANGES).
// - The descriptor that a create answers is of the file that it made.
//
// The stub does more, which no stand-in does: any of these calls that says an
// error though it was done, as over NFS, or as a create whose file a disk's own
// file system made and then does not open; and a RENAME_NOREPLACE, or a file in
// a directory's place, that is done.
//
// Not covered: what name_calls.h assumes or does not cover; a rename of one of
// the two directories, or onto one, which the harness of a rename does not
// cover either; how many links a directory has, which is not the same on each
// file system; a link of a file made by O_TMPFILE that has no name yet; a
// TMPFILE, which gives no name; a create that opens a file that was there,
// which it does on NFS alone; one with O_PATH or the sign bit in its flags;
// that a directory cannot be opened for the syscall (NOT_OPENED); and that
// dcfs's own RenameAt, LinkAt, MkdirAt, MknodAt, SymlinkAt and CreateAt
// (dcfs/backing.cc), in whose place the stubs are, make the right syscall with
// the directories, names and flags that they are given, which
// harness_name_call.cc proves.
//
// A run is of one CALL; of a rename, in two directories or in one
// (ONE_DIRECTORY).

#include <fcntl.h>
#include <sys/stat.h>

#include <array>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <utility>

#include "absl/status/status.h"
#include "bedrock/credentials.h"
#include "bedrock/fd.h"
#include "dcfs/backing.h"
#include "dcfs/context.h"
#include "dcfs/metadata_cache.h"
#include "dcfs/testonly/assert_may_wait_for_disk.h"
#include "tools/kernel_proof/name_calls.h"
#include "tools/parser_proof/io_ghost.h"
#include "tools/parser_proof/names_ghost.h"
#include "tools/parser_proof/proof_only/names_harness.h"

namespace dcfs {
namespace {

enum class Call : uint8_t { kRename, kLink, kMake, kCreate };
constexpr Call kCall = Call::CALL;
constexpr bool kMakes = kCall == Call::kMake || kCall == Call::kCreate;
#ifdef ONE_DIRECTORY
constexpr bool kOneDirectory = true;
#else
constexpr bool kOneDirectory = false;
#endif

// The place in a NameTree of the object that is at `at` in g_names.
constexpr size_t InTree(size_t at) { return at + 1; }
static_assert(InTree(kObjects) == kMadeObject);

// What a name of g_names holds, by what it holds in the tree: of a link and a
// make, any object but the request's is one that nobody has looked at.
InodeId IdOf(size_t place) {
  if (place == kNothing) return 0;
  if (kMakes) {
    return place == kMadeObject ? kIds[kDestination] : kUnseen;
  }
  if (place == InTree(kDestination)) return kIds[kDestination];
  if (kCall == Call::kRename && place == InTree(kSource)) return kIds[kSource];
  return kUnseen;
}

NamedKind AnyKind(uint32_t kinds) {
  uint32_t kind = Any32("kind");
  Assume(kind < kinds);
  return static_cast<NamedKind>(kind);
}
constexpr uint32_t kKinds = 4;
constexpr uint32_t kKindsThatAreMade = 3;

// An object's links are what they can be: fewer than there may be at most, and
// of a directory none, if it is removed and holds nothing, or two and one more
// for each directory in it.
void AssumeLinks(const NameTree &tree, size_t place) {
  constexpr uint32_t kFewerThan = std::numeric_limits<int32_t>::max();
  const NamedObject &object = tree.objects[place];
  Assume(object.links < kFewerThan);
  if (object.kind != NamedKind::kDirectory) return;
  uint32_t least = 2;
  bool holds = false;
  for (size_t name = 0; name < kNames; ++name) {
    if (tree.directory[name] != place || tree.holds[name] == kNothing) continue;
    holds = true;
    if (tree.objects[tree.holds[name]].kind == NamedKind::kDirectory) ++least;
  }
  Assume(object.links >= least || (object.links == 0 && !holds));
}

// What each name holds, which has a link then.
void AnyHolds(NameTree &tree) {
  if (Either("first-holds")) {
    tree.holds[0] = InTree(kSource);
    if (kCall == Call::kLink && Either("its-own")) {
      tree.holds[0] = InTree(kDestination);
    }
    Assume(tree.objects[tree.holds[0]].links != 0);
  }
  if (kCall == Call::kRename && Either("second-holds")) {
    tree.holds[1] =
        tree.holds[0] != kNothing && Either("the-same") &&
                tree.objects[InTree(kSource)].kind != NamedKind::kDirectory
            ? InTree(kSource)
            : InTree(kDestination);
    Assume(tree.objects[tree.holds[1]].links != 0);
  }
}

NameTree AnyTree() {
  NameTree tree = {};
  for (size_t at = 0; at < kObjects; ++at) {
    bool directory = at == kOldDirectory || at == kNewDirectory;
    tree.objects[InTree(at)] = {
        .kind = directory ? NamedKind::kDirectory : AnyKind(kKinds),
        .links = Any32("links"),
        .names = Any32("names")};
  }
  tree.directory = {InTree(kOldDirectory),
                    InTree(kOneDirectory ? kOldDirectory : kNewDirectory)};
  AnyHolds(tree);
  for (size_t at = 0; at < kObjects; ++at) AssumeLinks(tree, InTree(at));
  tree.makes_whiteouts = Either("makes-whiteouts");
  tree.full_target_errno = Either("as-xfs") ? EEXIST : ENOTEMPTY;
  tree.opens_direct = Either("opens-direct");
  return tree;
}

// g_names as the tree is, and as phase 1 leaves it.
void SetUp(const NameTree &tree, NamedKind made) {
  g_names.in_flight = true;
  g_names.one_name = kCall != Call::kRename;
  if (kOneDirectory) g_names.directory[1] = kOldDirectory;
  for (size_t name = 0; name < kNames; ++name) {
    g_names.holds[name] = IdOf(tree.holds[name]);
  }
  for (size_t at = 0; at < kObjects; ++at) {
    const NamedObject &from = tree.objects[InTree(at)];
    g_names.objects[at].is_dir = from.kind == NamedKind::kDirectory;
    g_names.objects[at].is_symlink = from.kind == NamedKind::kSymlink;
    g_names.objects[at].links = from.links;
    g_names.objects[at].dirty = true;
    // (A link's row counts it before it is made.)
    g_names.db.rows[at] = {.links = uint64_t{from.links} + 1};
    g_names.db.dirty_rows[at] = {.dirty = true};
  }
  g_names.on_disk = g_names.db;
  if (!kMakes) return;
  Object &object = g_names.objects[kDestination];
  object.is_dir = made == NamedKind::kDirectory;
  object.is_symlink = made == NamedKind::kSymlink;
  object.links = 0;
}

// (As in io_stubs.cc, AnyErrno.)
constexpr int32_t kMaxErrno = 4095;

// The flags that dcfs's CreateAt adds. (It leaves out O_APPEND beside O_DIRECT,
// which KernelCreateAt does not read.)
uint32_t AddedTo(bool exclusive) {
  if (exclusive) return O_EXCL;
  if ((g_names.flags & O_EXCL) != 0) return O_DIRECT;
  return O_NOFOLLOW | O_NONBLOCK;
}

int64_t OfTheStandIn(NameTree &tree, NamedKind made, bool exclusive) {
  auto refusal = static_cast<int32_t>(Any32("refusal"));
  Assume(refusal <= 0 && refusal >= -kMaxErrno);
  switch (kCall) {
    case Call::kRename:
      return KernelRenameAt(tree, 0, 1, g_names.flags, refusal);
    case Call::kLink:
      return KernelLinkAt(tree, InTree(kDestination), 0, refusal);
    case Call::kMake:
      return KernelMakeAt(tree, 0, made, refusal);
    case Call::kCreate:
      return KernelCreateAt(tree, 0, g_names.flags | AddedTo(exclusive),
                            refusal);
  }
  __builtin_unreachable();
}

absl::Status OfTheStub() {
  AssertMayWaitForDisk();
  Request state;
  Storage<Context> ctx;
  Storage<Mutation> mutation;
  Credentials caller = {};
  caller.uid = g_names.caller;
  InodeId first = kIds[kOldDirectory];
  switch (kCall) {
    case Call::kRename:
      return RenameAt(ctx.value, state, mutation.value, caller, first, "a",
                      kIds[g_names.directory[1]], "b", g_names.flags);
    case Call::kLink:
      return LinkAt(ctx.value, state, mutation.value, caller,
                    kIds[kDestination], first, "a");
    case Call::kMake:
      return MakeObject(mutation.value, caller, "a");
    case Call::kCreate:
      return CreateAt(ctx.value, state, mutation.value, caller,
                      FileDescriptor(), "a", static_cast<int>(g_names.flags),
                      S_IFREG | g_names.mode)
          .status();
  }
  __builtin_unreachable();
}

bool SameLinks(const NamedObject &object, const Object &as) {
  if (object.kind == NamedKind::kDirectory) {
    return (object.links == 0) == (as.links == 0);
  }
  return object.links == as.links;
}

// What the syscall did to the object at `at`: its links, its names, or a name
// that got it or lost it.
bool IsTouched(const NameTree &before, const NameTree &after, size_t at) {
  size_t place = InTree(at);
  const NamedObject &old = before.objects[place];
  const NamedObject &now = after.objects[place];
  if (old.links != now.links || old.names != now.names) return true;
  for (size_t name = 0; name < kNames; ++name) {
    if ((before.holds[name] == place) != (after.holds[name] == place)) {
      return true;
    }
  }
  return false;
}

// The flags of a create: any that are covered.
void AnyCreateFlags() {
  g_names.flags |= O_CREAT;
  Assume((g_names.flags & O_PATH) == 0);
  Assume(std::in_range<int>(g_names.flags));
}

// Whether the stand-in says that the call is done: a create's answer is then
// the object that it opened.
bool IsDone(int64_t answer, const NameTree &before, bool exclusive) {
  if (kCall != Call::kCreate || answer <= 0) return answer == 0;
  // (It may open a file that was there, which is not covered.)
  Assume(exclusive || before.holds[0] == kNothing);
  Check(answer == int64_t{kMadeObject}, "opened-another");
  return true;
}

void Prove() {
  g_names.flags = Any32("flags");
  g_names.caller = Any32("caller");
  NameTree before = AnyTree();
  NamedKind made = NamedKind::kFile;
  if (kCall == Call::kMake) made = AnyKind(kKindsThatAreMade);
  if (kCall == Call::kCreate) AnyCreateFlags();
  SetUp(before, made);
  NameTree after = before;
  bool exclusive = Either("exclusive");
  int64_t answer = OfTheStandIn(after, made, exclusive);

  bool done = IsDone(answer, before, exclusive);
  Check(done || (answer < 0 && answer >= -kMaxErrno), "no-errno");
  bool made_it = kMakes && after.holds[0] == kMadeObject;
  // Where the stubs are done they assume that a name which is given held
  // nothing.
  Check(!done || kCall == Call::kRename || g_names.holds[0] == 0,
        "given-though-taken");
  g_names.fails = !done;
  g_names.changes_though_it_fails = kCall == Call::kCreate && !done && made_it;
  absl::Status of_the_stub = OfTheStub();

  Check(of_the_stub.ok() == done && g_names.done == done, "answer");
  for (size_t name = 0; name < kNames; ++name) {
    Check(g_names.holds[name] == IdOf(after.holds[name]), "holds");
  }
  for (size_t at = 0; at < kObjects; ++at) {
    bool touched = IsTouched(before, after, at);
    // (A make's is in another place of the tree.)
    if (kMakes && at == kDestination) continue;
    const Object &object = g_names.objects[at];
    Check(SameLinks(after.objects[InTree(at)], object), "links");
    Check(!touched || object.changed, "not-said-to-change");
  }
  if (made_it) {
    Check(SameLinks(after.objects[kMadeObject], g_names.objects[kDestination]),
          "links");
  }
#ifdef VACUITY_ACCEPT
  Check(!done, "vacuity-accept");
#endif
#ifdef VACUITY_REFUSE
  Check(done, "vacuity-refuse");
#endif
}

}  // namespace
}  // namespace dcfs

int main() {
  dcfs::Prove();
  return 0;
}
