// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What a FORGET of a file's inode does (dcfs/dir_cache_fs.cc: Forget, or
// ForgetMulti with two entries of the one inode, as they are, with DropLookups,
// ForgetRecord, RecordNamedRow, ReconcileWritten and WrittenFiles), for
// crux-llvm, over the stubs of the count of lookups, of the descriptors and of
// the metadata cache (open_stubs.cc, forget_stubs.cc).
//
// Proved, whatever fails, for any count of lookups and any count that the
// kernel gives back, of a file that no program has open:
// - while the kernel still has a lookup of the inode nothing goes: neither a
//   removed object's record nor a written file's entry nor the descriptor of
//   either, nor that of a file whose row's delete was refused or that nobody
//   could read since a name of it went, and no row changes;
// - at the last one every descriptor is closed, and the record goes, but a
//   refused delete stays for another try;
// - that a written file's name went where that renames a held file
//   (WrittenFiles::LoseName) is known until then, and no longer;
// - a written file's hold ends then, in one transaction with the rest, and the
//   file is a written one no more, unless something failed: then the file stays
//   one and its rows are as they were;
// - with it the row is marked as one that the kernel may have stored to unseen,
//   unless the file has the mode, size, blocks and times that its last release
//   found, and no capability;
// - dcfs asks to record attributes only of a statx through the file's own
//   descriptor, by a snapshot taken after the inode's guard advanced, whose
//   times are times (whether they are recorded, FillAttrsFromStatx decides);
// - the row is deleted only if that statx says that the file has no link;
// - a removed object that a link gave a name, one of dcfs's or one behind it
//   that a resolve found, gets its row back, or has the hold of the one it has
//   ended, unless something failed: then a hold that is left is a written
//   file's again. (Such a file may also be left with no row, if nobody could
//   read that it has none.)
//
// Assumed, by reading dcfs: a written file with a row has its hold's row; a
// removed object that has a row was named by a link (LinkRemoved) or is noted
// as one whose row a resolve gave back (ReinstateInode, SettleReinstated); and
// a removed object is not a written file too (RetiredInMemory, BeginWriting,
// NoteRowBack).
//
// Not covered: a file on NFS whose last name became one of the client's own
// (Context::hidden_files); LifetimeTable itself (its stub counts); two inodes
// in one ForgetMulti; a batch that gives back less than the kernel has, or that
// names the inode again after its last lookup; a file kept for a dead
// connection (EndWrittenHold then keeps its row); an inode that a failed last
// release left in Context::open_files, which stays there; what else a last
// FORGET lets go (placeholders_, walks_, bad_time_warned_,
// Context::keeps_atime, Context::owner_is_mapped); DESTROY; another id than
// this one, whose hash crux would have to follow; that each stub is what its
// function does.

#include <linux/stat.h>

#include <array>
#include <cstdint>
#include <optional>
#include <utility>

#include "bedrock/fd.h"
#include "dcfs/dir_cache_fs.h"
#include "dcfs/written_files.h"
#include "fusewire/fuse_request.h"
#include "fusewire/fuse_wire.h"
#include "tools/parser_proof/forget_ghost.h"
#include "tools/parser_proof/io_ghost.h"
#include "tools/parser_proof/open_file_state.h"
#include "tools/parser_proof/open_ghost.h"

namespace dcfs {
namespace {

using StoreFields = WrittenFiles::StoreFields;

// What a FORGET gives back: less than the kernel has, the last, more than dcfs
// counted, any of an inode that has no count, or the last by a second entry of
// a batch. Each is a run of its own, so that the effects of each step of
// LifetimeTable are known (forget_stubs.cc).
enum class Gives { kLess, kAll, kTooMany, kUncounted, kTheRestAgain };
constexpr Gives kGives = Gives::GIVES;

// What the harness adds to the state of the file.
struct Kept {
  uint64_t lookups = 0;
  // A removed object that has a name again: a link of dcfs's gave it one, or
  // a resolve found it and gave the row back, which is not settled yet.
  bool named = false;
  bool held_open = false;
  bool lost_a_name = false;
  // The delete of its row was refused.
  bool refused = false;
  // What its last release found.
  std::optional<StoreFields> released;
};

// What dcfs may keep of any inode, a removed object too: a delete that was
// refused, an unread removal, and that a name went.
void KeepOfARemoval(World &world, Kept &kept) {
  DirCacheFS &fs = world.fs();
  kept.refused = Either("refused-delete");
  if (kept.refused) {
    std::optional<FileDescriptor> object;
    if (Either("refused-held")) object = NewDescriptor(world.ctx());
    RefusedDeletes(fs).emplace(kId, std::move(object));
  }
  if (Either("unread-removal")) {
    UnreadRemovals(fs).emplace(kId, NewDescriptor(world.ctx()));
  }
  kept.lost_a_name = Either("lost-a-name");
  if (kept.lost_a_name) Written(fs).LoseName(kId);
}

Kept AnyKept(World &world, Before &before) {
  DirCacheFS &fs = world.fs();
  Kept kept;
  if (kGives != Gives::kUncounted) {
    kept.lookups = Any64("lookups");
    Assume(kept.lookups != 0);
    LookupCounts(fs).emplace(kId, kept.lookups);
  }
  if (before.removed) {
    bool by_dcfs = Either("named");
    RemovedObjects(fs).Find(kId)->second.named = by_dcfs;
    bool row_given_back = Either("row-given-back");
    if (row_given_back) RemovedObjects(fs).identities().NoteReinstated(kId);
    kept.named = by_dcfs || row_given_back;
    Assume(kept.named || !before.exists);
  }
  KeepOfARemoval(world, kept);
  if (before.written) {
    if (before.exists) Assume(before.held);
    kept.held_open = !kept.lost_a_name && Either("held-since-a-close");
    if (kept.held_open) {
      Check(Written(fs).Hold(kId, NewDescriptor(world.ctx())).ok(), "no-room");
    }
    if (Either("released")) {
      kept.released = StoreFields::Of(AnyStatx());
      Written(fs).NoteReleased(kId, *kept.released);
    }
  }
  before.kernel = g_open.kernel;
  return kept;
}

bool SameTime(const struct statx_timestamp &a,
              const struct statx_timestamp &b) {
  return a.tv_sec == b.tv_sec && a.tv_nsec == b.tv_nsec;
}
bool SameFields(const StoreFields &was, const struct statx &now) {
  return was.mode == now.stx_mode && was.size == now.stx_size &&
         was.blocks == now.stx_blocks && SameTime(was.atime, now.stx_atime) &&
         SameTime(was.mtime, now.stx_mtime) &&
         SameTime(was.ctime, now.stx_ctime);
}

void CheckStillKnown(DirCacheFS &fs, const Before &before, const Kept &kept,
                     uint64_t left) {
  auto counted = LookupCounts(fs).find(kId);
  Check(counted != LookupCounts(fs).end() && counted->second == left,
        "lookups-left");
  Check(RemovedObjects(fs).Contains(kId) == before.removed, "record-gone");
  Check(Written(fs).Contains(kId) == before.written, "written-gone");
  Check(Written(fs).Holds(kId) == kept.held_open, "held-gone");
  Check(Written(fs).LostAName(kId) == kept.lost_a_name, "lost-name-gone");
  Check(RefusedDeletes(fs).contains(kId) == kept.refused,
        "refused-delete-gone");
  Check(g_open.kernel.open == before.kernel.open, "closed-too-early");
  Check(g_open.exists == before.exists && g_open.held == before.held &&
            !g_open.recorded.store && !g_open.recorded.attrs,
        "rows-changed-too-early");
}

void CheckWrittenForgotten(DirCacheFS &fs, const Before &before,
                           const Kept &kept) {
  bool stays = Written(fs).Contains(kId);
  Check(!stays || g_open.failed, "written-left");
  Check(g_forget.guard_advanced, "guard-not-advanced");
  if (!before.exists) return;
  if (g_forget.deleted) {
    Check(!stays, "deleted-yet-written");
    return;
  }
  Check(g_open.exists, "row-lost");
  Check(g_open.held == stays, "hold-as-the-entry");
  if (stays) {
    Check(!g_open.recorded.store && !g_open.recorded.attrs, "half-a-record");
    return;
  }
  Check(!g_open.recorded.attrs || kept.held_open, "recorded-unread");
  Check(g_open.recorded.store ||
            (kept.released.has_value() && g_open.recorded.attrs &&
             SameFields(*kept.released, g_open.stx) && g_forget.no_capability),
        "store-not-marked");
}

void CheckForgotten(DirCacheFS &fs, const Before &before, const Kept &kept) {
  Check(LookupCounts(fs).empty(), "lookups-kept");
  Check(!RemovedObjects(fs).Contains(kId), "record-left");
  Check(g_open.kernel.open == 0, "descriptor-left");
  Check(RefusedDeletes(fs).contains(kId) == kept.refused,
        "refused-delete-forgotten");
  Check(!Written(fs).LostAName(kId), "lost-name-left");
  if (before.written) {
    CheckWrittenForgotten(fs, before, kept);
    return;
  }
  bool written = Written(fs).Contains(kId);
  Check(!written || (kept.named && g_open.failed), "not-a-written-file");
  Check(!g_forget.deleted, "named-objects-row-deleted");
  if (kept.named) {
    Check(g_open.exists || g_open.failed, "named-without-a-row");
    if (before.exists) {
      Check(!g_open.held || g_open.failed, "named-objects-hold-left");
      Check(g_open.held == written, "named-objects-hold-without-an-owner");
      Check(g_open.held || (g_open.recorded.store && g_forget.guard_advanced),
            "named-objects-store-not-marked");
    }
    return;
  }
  Check(g_open.exists == before.exists && g_open.held == before.held &&
            !g_open.recorded.store && !g_open.recorded.attrs,
        "rows-of-another-file");
}

// How many the FORGET gives back.
uint64_t AnyOfThoseGivenBack(uint64_t lookups) {
  uint64_t given = Any64("nlookup");
  switch (kGives) {
    case Gives::kLess:
    case Gives::kTheRestAgain:
      Assume(given < lookups);
      break;
    case Gives::kAll:
      Assume(given == lookups);
      break;
    case Gives::kTooMany:
      Assume(given > lookups);
      break;
    case Gives::kUncounted:
      break;
  }
  return given;
}

void Prove() {
  World world;
  DirCacheFS &fs = world.fs();
  Before before = AnyFile(world.ctx(), fs, world.device(), /*others=*/false);
  Kept kept = AnyKept(world, before);
  g_open.failed = false;

  Storage<FuseRequest> request;
  uint64_t given = AnyOfThoseGivenBack(kept.lookups);
  if (kGives == Gives::kTheRestAgain) {
    std::array<ForgetOne, 2> batch = {
        ForgetOne{.nodeid = kId, .nlookup = given},
        ForgetOne{.nodeid = kId, .nlookup = kept.lookups - given}};
    fs.ForgetMulti(request.value, batch);
  } else {
    fs.Forget(request.value, kId, given);
  }

  Check(g_open.replies == 1, "replies");
  if (kGives == Gives::kLess) {
    CheckStillKnown(fs, before, kept, kept.lookups - given);
#ifdef VACUITY_ACCEPT
    if (kept.held_open) Check(false, "vacuity-accept");
#endif
#ifdef VACUITY_REFUSE
    if (kept.named) Check(false, "vacuity-refuse");
#endif
  } else {
    CheckForgotten(fs, before, kept);
#ifdef VACUITY_ACCEPT
    if (before.written && g_open.recorded.attrs && !g_open.recorded.store) {
      Check(false, "vacuity-accept");
    }
#endif
#ifdef VACUITY_REFUSE
    if (kept.held_open && Written(fs).Contains(kId)) {
      Check(false, "vacuity-refuse");
    }
#endif
  }
}

}  // namespace
}  // namespace dcfs

int main() {
  dcfs::Prove();
  return 0;
}
