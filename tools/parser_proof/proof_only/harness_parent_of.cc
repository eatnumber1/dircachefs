// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The parent of a directory (dcfs/backing.cc, ParentOf, as it is), for
// crux-llvm, over the stubs of the opens, the backing filesystem's calls and
// the statements (parent_stubs.cc, which says what is taken for true).
//
// Proved for any inode numbers and generation, whatever the cache has, and
// whatever fails:
// - the parent that the cache has is the answer, and nothing else is asked;
// - with none there, the answer is the row of the directory that ".." opens,
//   by that directory's own handle, inode number and generation: the root's row
//   if it is the root, and never another row for the root;
// - an inode number that is reserved for a subvolume's stub is refused, and so
//   is a directory above, other than the root, whose names cannot be kept
//   (WhyNamesCannotBeKept), as far as the backing filesystem tells: one whose
//   flags cannot be read may be;
// - the row and what goes with it are written in one transaction, a new one
//   marked dirty; a request that fails or is interrupted writes no row of the
//   directory above;
// - the attributes are current only if they were read after the snapshot, no
//   other change overlapped, the kernel stores nothing unseen, and their times
//   are times; and the model is told what was written.
//
// Not covered: the root as the directory that is asked about, whose parent is
// itself by the first line of CachedParentOf; SubvolumeParent, which finds the
// directory above by another way and calls the same code; the statements of
// CachedParentOf and UpsertInode; what an open does to the row of the directory
// that is asked about, which it may forget, or mark unknown
// (harness_open_node.cc); descriptors left open.

#include <cstdint>
#include <optional>
#include <type_traits>

#include "absl/random/random.h"
#include "absl/status/statusor.h"
#include "bedrock/sqlite.h"
#include "dcfs/backing.h"
#include "dcfs/context.h"
#include "dcfs/handle_identity.h"
#include "dcfs/interruption_point.h"
#include "dcfs/metadata_cache.h"
#include "dcfs/protocol_events.h"
#include "dcfs/subvolume.h"
#include "dcfs/testonly/assert_may_wait_for_disk.h"
#include "tools/parser_proof/cleared.h"
#include "tools/parser_proof/io_ghost.h"
#include "tools/parser_proof/parent_ghost.h"

namespace dcfs {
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

class Events final : public ProtocolEvents {
 public:
  void ParentRecorded(Context &, Ino dir, Ino parent, uint64_t snapshot,
                      bool filled) override {
    Check(dir == kAsked && parent == kFoundRow, "told-another");
    Check(snapshot == g_parent.snapshot, "told-another-snapshot");
    Check(!g_parent.in_transaction && g_parent.row.written, "told-early");
    Check(filled == g_parent.row.known, "told-other-attributes");
    g_parent.told = true;
  }
};

void AnyWorld() {
  g_parent.root_ino = Any64("root-ino");
  g_parent.ino = Any64("ino");
  g_parent.derived = Either("derived");
  g_parent.has_generations = Either("has-generations");
  // A handle that holds it has 32 bits of it (HandleIdentity), as Linux does.
  uint64_t gen = g_parent.derived ? Any32("gen-in-handle") : Any64("gen");
  g_parent.gen = g_parent.has_generations ? gen : 0;
  g_parent.is_the_root = g_parent.ino == g_parent.root_ino;
  g_parent.attributes = Any64("attributes");
  g_parent.flags = static_cast<int>(Any32("inode-flags"));
  g_parent.has_casefold_directories = Either("has-casefold-directories");
  g_parent.has_row = Either("has-row");
  g_parent.named = Either("named");
  g_parent.overlapped = Either("overlapped");
  g_parent.unseen = Either("unseen");
  g_parent.times_are_times = Either("times-are-times");
}

void CheckFound(InodeId parent) {
  Check(g_parent.has_row, "parent-of-no-row");
  if (g_parent.named) {
    Check(parent == kCachedParent, "not-the-cached-parent");
    Check(!g_parent.asked, "asked-though-cached");
    return;
  }
  Check(g_parent.ino <
            (g_parent.derived ? kDerivedNodeidBase : kSubvolumeNodeidBase),
        "reserved-number");
  if (g_parent.is_the_root) {
    Check(parent == kRootInode && !g_parent.row.written, "not-the-root");
    return;
  }
  Check(parent == kFoundRow && g_parent.row.written, "not-the-found-row");
  Check(!g_parent.ToldOfUnkeptNames(), "a-row-of-unkept-names");
  Check(g_parent.told, "not-told");
}

void Prove() {
  AssertMayWaitForDisk();
  // Its first call was made: the time of that is not asked for again.
  Request state{.first_backing_call = "first"};
  AnyWorld();
  Storage<sqlite3::Connection> db;
  Storage<std::remove_reference_t<decltype(Context::mounts)>> mounts;
  Storage<absl::BitGen> numbers;
  Storage<Context> ctx;
  Events events;
  new (Cleared(ctx.value))
      Context{.db = db.value, .mounts = mounts.value, .rng = numbers.value};
  ctx.value.events = &events;
  if (g_parent.derived) {
    ctx.value.filesystem.handle_format = HandleFormat::kXfs;
  }
  ctx.value.filesystem.has_generations = g_parent.has_generations;
  ctx.value.filesystem.has_casefold_directories =
      g_parent.has_casefold_directories;

  std::optional<InterruptionPoint> point;
  if (Either("interruptible")) {
    point = InterruptionPoint("a directory's parent");
  }
  absl::StatusOr<InodeId> parent = ParentOf(ctx.value, state, kAsked, point);

  if (parent.ok()) {
    CheckFound(*parent);
    Check(!g_parent.interrupted, "found-though-interrupted");
#ifdef VACUITY_ACCEPT
    if (g_parent.row.made) Check(false, "vacuity-accept");
#endif
  } else {
    Check(!g_parent.row.written && !g_parent.told, "written-though-refused");
#ifdef VACUITY_REFUSE
    if (g_parent.asked) Check(false, "vacuity-refuse");
#endif
  }
}

}  // namespace
}  // namespace dcfs

int main() {
  dcfs::Prove();
  return 0;
}
