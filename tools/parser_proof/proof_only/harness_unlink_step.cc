// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What the proofs of an UNLINK and a RMDIR (harness_remove_child.cc) assume of
// their syscall (the stub UnlinkAt in removal_stubs.cc), against the stand-in
// that is proved against the kernel's own code (KernelUnlinkAt,
// tools/kernel_proof/name_calls.h), for crux-llvm.
//
// Proved, whatever the name holds and however many links and names that has,
// and for any refusal: what the stand-in answers and leaves is a thing that the
// stub may answer and leave. So what those proofs show for all that the stub
// does, they show for what the kernel does.
// - Where the stand-in says that it is done, the stub, told to (UnlinkChoice),
//   does too, the name is then gone in both, a file has the same links, and the
//   stub says that the syscall changed something, which is what dcfs must have
//   marked.
// - Where the stand-in says an error, nothing changed, and the stub, told to
//   fail, changes nothing either. The error is an errno, and the stub may say
//   any.
// harness_remove_child.cc tells the stub each of the choices from any state.
//
// The stub does more, which the stand-in does not: a removal that says an error
// though it was done, as over NFS; and one of a name that holds nothing.
//
// Not covered: what name_calls.h assumes or does not cover; a name that holds
// another object than the one that dcfs looked up; how many links a directory
// has, which is not the same on each file system; that the directory cannot be
// opened for the syscall; and that dcfs's own UnlinkAt (dcfs/backing.cc), in
// whose place the stub is, makes the right syscall, which harness_name_call.cc
// proves.
//
// A run is of an UNLINK, or of a RMDIR.

#include <fcntl.h>

#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <limits>

#include "absl/status/status.h"
#include "bedrock/credentials.h"
#include "dcfs/backing.h"
#include "dcfs/context.h"
#include "dcfs/testonly/assert_may_wait_for_disk.h"
#include "tools/kernel_proof/name_calls.h"
#include "tools/parser_proof/io_ghost.h"
#include "tools/parser_proof/removal_ghost.h"

namespace dcfs {
namespace {

#ifdef RMDIR
constexpr bool kIsDir = true;
#else
constexpr bool kIsDir = false;
#endif
constexpr uint32_t kFlags = kIsDir ? AT_REMOVEDIR : 0;

// The places of the two objects in a NameTree.
constexpr size_t kParent = 1;
constexpr size_t kChild = 2;

// (As in io_stubs.cc, AnyErrno.)
constexpr int32_t kMaxErrno = 4095;

union NoContext {
  NoContext() : none() {}
  NoContext(const NoContext &) = delete;
  NoContext &operator=(const NoContext &) = delete;
  NoContext(NoContext &&) = delete;
  NoContext &operator=(NoContext &&) = delete;
  ~NoContext() {}
  char none;
  Context value;
};

NameTree AnyTree() {
  constexpr uint32_t kFewerThan = std::numeric_limits<int32_t>::max();
  constexpr uint32_t kKinds = 4;
  NameTree tree = {};
  uint32_t kind = Any32("kind");
  Assume(kind < kKinds);
  tree.objects[kParent] = {.kind = NamedKind::kDirectory,
                           .links = Any32("parent-links"),
                           .names = Any32("parent-names")};
  tree.objects[kChild] = {.kind = static_cast<NamedKind>(kind),
                          .links = Any32("links"),
                          .names = Any32("names")};
  Assume(tree.objects[kChild].links > 0 &&
         tree.objects[kChild].links < kFewerThan);
  tree.directory = {kParent, kParent};
  if (Either("holds")) {
    tree.holds[0] = kChild;
    Assume(tree.objects[kParent].names > 0);
  }
  return tree;
}

// g_removal as the tree is, and as phase 1 leaves it.
void SetUp(const NameTree &tree) {
  g_removal.parent = kRemovedParent;
  g_removal.child = kRemovedChild;
  g_removal.is_dir = kIsDir;
  g_removal.in_flight = true;
  g_removal.db.parent_dirty = true;
  g_removal.db.child_dirty = true;
  g_removal.backing.name = tree.holds[0] != kNothing;
  g_removal.backing.links = tree.objects[kChild].links;
  g_removal.db.child_links = tree.objects[kChild].links;
  g_removal.on_disk = g_removal.db;
}

void Prove() {
  AssertMayWaitForDisk();
  Request state;
  NameTree before = AnyTree();
  SetUp(before);
  auto refusal = static_cast<int32_t>(Any32("refusal"));
  Assume(refusal <= 0 && refusal >= -kMaxErrno);
  NameTree after = before;
  int64_t answer = KernelUnlinkAt(after, 0, kFlags, refusal);
  Check(answer <= 0 && answer >= -kMaxErrno, "no-errno");
  bool done = answer == 0;

  g_removal.unlink.fails = !done;
  NoContext ctx;
  Credentials caller = {};
  absl::Status of_the_stub =
      UnlinkAt(ctx.value, state, caller, kRemovedParent, "a", kFlags);
  const Backing &backing = g_removal.backing;

  Check(of_the_stub.ok() == done && backing.removed == done, "answer");
  Check(backing.name == (after.holds[0] != kNothing), "holds");
  if (!kIsDir) Check(backing.links == after.objects[kChild].links, "links");
  Check(backing.changed == done, "not-said-to-change");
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
