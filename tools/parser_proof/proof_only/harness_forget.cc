// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What a FORGET of a file's inode does (dcfs/dir_cache_fs_opens.cc: Forget, or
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
//   file's again (such a file may also be left with no row, if nobody could
//   read that it has none);
// - each failure is told, once, at its level, with the error and the inode, and
//   so is that the kernel gives back more than dcfs counted, and, with the
//   times, that one is no time; nothing else is. (The numbers in the line of
//   what is given back too often are not compared, and that of a refused delete
//   of the row has no inode);
// - that an inode has a time that is no time can be told again once the kernel
//   has forgotten it, no sooner;
// - the cache's invariant (cache_invariant.h) holds after it, if it did before,
//   for any rows of the file, of the database and of what a power cut leaves of
//   it, and also at each commit what the next start relies on.
//
// Assumed: the invariant; that a file that reads as its last release found it
// was not stored to since, and that its row owed what was stored before
// (harness_release_file.cc); and that a removed object is not a written file
// too (RetiredInMemory, BeginWriting, NoteRowBack).
//
// And on NFS (the runs with NFS), where dcfs keeps a removed file by a hidden
// name: all of that; and at the last FORGET, and no sooner, the hidden names of
// the file wait to be removed, and those of a removed object that has no other
// name go, once no descriptor is left by which the client would keep it
// (hidden_change_of_a_file has their removal).
//
// Assumed there: only dcfs changes the file's links. So not covered is a late
// object (HiddenFiles::IsLate), whose links the last request of a killed run
// may still take away.
//
// Not covered: a commit that fails but is durable; a dead mount's reads
// (Context::files_unseen); LifetimeTable itself (its stub counts); two inodes
// in one ForgetMulti; a batch that gives back less than the kernel has, or that
// names the inode again after its last lookup; a file kept for a dead
// connection (EndWrittenHold then keeps its row); an inode that a failed last
// release left in Context::open_files, which stays there; what else a last
// FORGET lets go (placeholders_, walks_, Context::keeps_atime,
// Context::owner_is_mapped); DESTROY; another id than this one, whose hash crux
// would have to follow; that each stub is what its function does.

#include <array>
#include <cstdint>
#include <optional>

#include "absl/base/nullability.h"
#include "dcfs/change_clock.h"
#include "dcfs/context.h"
#include "dcfs/dir_cache_fs.h"
#include "dcfs/fuse_request.h"
#include "dcfs/testonly/assert_may_wait_for_disk.h"
#include "dcfs/written_files.h"
#include "fusewire/fuse_wire.h"
#include "tools/parser_proof/forget_ghost.h"
#include "tools/parser_proof/io_ghost.h"
#include "tools/parser_proof/log_ghost.h"
#include "tools/parser_proof/open_file_state.h"
#include "tools/parser_proof/open_ghost.h"
#include "tools/parser_proof/written_forgotten.h"
#ifdef NFS
#include "tools/parser_proof/nfs_file_ghost.h"
#endif

namespace dcfs {
namespace {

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
  // That it has a time that is no time was told.
  bool warned = false;
  // What its last release found.
  std::optional<WrittenFiles::StoreFields> released;
};

// What dcfs may keep of any inode, a removed object too: an unread removal, and
// that a name went.
void KeepOfARemoval(World &world, Kept &kept) {
  DirCacheFS &fs = world.fs();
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
    kept.named = by_dcfs || RemovedObjects(fs).identities().Reinstated(kId);
  }
  kept.warned = Either("warned");
  if (kept.warned) BadTimeWarned(fs).insert(kId);
  KeepOfARemoval(world, kept);
  if (before.written) {
    kept.held_open = !kept.lost_a_name && Either("held-since-a-close");
    if (kept.held_open) {
      Check(Written(fs)
                .Hold(AnswerMark(world.ctx().answers, kId), kId,
                      NewDescriptor(world.ctx()))
                .ok(),
            "no-room");
    }
    if (Either("released")) {
      kept.released = WrittenFiles::StoreFields::Of(AnyStatx());
      ReleasedBefore(fs, *kept.released);
    }
  }
  before.kernel = g_open.kernel;
  return kept;
}

// What a FORGET may log.
enum class Line : uint8_t {
  kUndercount,
  kNamedUnread,
  kUnnamed,
  kRowUnread,
  kUnread,
  kUndeleted,
  kUnrecorded,
};
using enum Line;
constexpr auto kLines = std::to_array<NamedLine>({
    {.level = LogLevel::kError, .begins = "FORGET of "},
    {.level = LogLevel::kError, .begins = "could not read whether inode "},
    {.level = LogLevel::kError,
     .begins = "inode ",
     .says = " has a name on the backing filesystem"},
    {.level = LogLevel::kError,
     .begins = "could not read the cached attributes of written "},
    {.level = LogLevel::kWarning,
     .begins = "could not re-read the attributes of written inode "},
    {.level = LogLevel::kError, .begins = ": the backing change happened"},
    {.level = LogLevel::kError,
     .begins = "could not record the attributes of "},
});

// The line is there, once and with what failed, exactly if something did.
void CheckLine(Line line, uintptr_t status, const void *absl_nonnull check) {
  const WrittenLine &written = LineOf(line);
  Check(written.times == (status != 0 ? 1 : 0), check);
  Check(status == 0 || written.status == status, "line-of-another-failure");
}

void CheckLog(const Before &before, const Kept &kept) {
  bool undercount = kGives == Gives::kTooMany || kGives == Gives::kUncounted;
  Check(LineOf(kUndercount).times == (undercount ? 1 : 0),
        "undercount-not-said");
  // A removed object that has a name again has its row looked for, and is then
  // reconciled as a written file, if it has one.
  bool named = before.removed && kept.named;
  CheckLine(kNamedUnread, named ? g_forget.rows_unread[0] : 0,
            "named-unread-not-said");
  CheckLine(kUnnamed, g_forget.unnamed, "unnamed-not-said");
  CheckLine(kRowUnread, g_forget.rows_unread[named ? 1 : 0],
            "row-unread-not-said");
  CheckLine(kUnread, g_open.unread, "unread-not-said");
  CheckLine(kUndeleted, g_forget.undeleted, "undeleted-not-said");
  CheckLine(kUnrecorded, g_open.undone, "unrecorded-not-said");
  for (Line line : {kNamedUnread, kUnnamed, kRowUnread, kUnread}) {
    Check(LineOf(line).times == 0 || LineOf(line).number == kId,
          "line-of-another-inode");
  }
  // How many they are, and the first.
  const WrittenLine &unrecorded = LineOf(kUnrecorded);
  Check(unrecorded.times == 0 ||
            (unrecorded.number == 1 && unrecorded.last_number == kId),
        "unrecorded-of-another");
  Check(g_forget.bad_times_told == g_forget.bad_times, "bad-times-not-said");
  Check(g_log.others == g_open.failed_closes, "another-line");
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
  Check(RefusedDeletes(fs).contains(kId) == before.refused,
        "refused-delete-gone");
  Check(BadTimeWarned(fs).contains(kId) == kept.warned, "warning-gone");
  Check(g_open.kernel.open == before.kernel.open, "closed-too-early");
  Check(g_open.exists == before.exists && g_open.held == before.held &&
            !g_open.recorded.store && !g_open.recorded.attrs,
        "rows-changed-too-early");
}

void CheckForgotten(DirCacheFS &fs, const Before &before, const Kept &kept) {
  Check(LookupCounts(fs).empty(), "lookups-kept");
  Check(!RemovedObjects(fs).Contains(kId), "record-left");
  Check(g_open.kernel.open == 0, "descriptor-left");
  Check(RefusedDeletes(fs).contains(kId) == before.refused,
        "refused-delete-forgotten");
  Check(!Written(fs).LostAName(kId), "lost-name-left");
  Check(!BadTimeWarned(fs).contains(kId), "warned-for-good");
  if (before.written) {
    CheckWrittenForgotten(fs, before, kept.held_open, kept.released);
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

#ifdef NFS
// Whether the hidden names of the file are to go with the last FORGET.
bool PutOnNfs(World &world, const Before &before, const Kept &kept) {
  if (!before.removed) return false;
  RemovedFile &removed = RemovedObjects(world.fs()).Find(kId)->second;
  removed.row.backing_ino = kFileIno;
  g_nfs_file.row_given_back =
      RemovedObjects(world.fs()).identities().Reinstated(kId);
  // Only a link of dcfs's gives a removed object a name, one that a resolve
  // found too, whose answer was lost.
  Assume(kept.named || g_open.links_there == 0);
  return !removed.named;
}

void CheckHiddenNames(bool go) {
  bool last = kGives != Gives::kLess;
  Check(g_nfs_file.forgotten == last, "names-wait");
  go = go && last;
  Check(g_nfs_file.removals == (go ? 1 : 0), "names-of-a-forgotten-file");
}
#endif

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
  AssertMayWaitForDisk();
  Request state;
  World world;
  DirCacheFS &fs = world.fs();
#ifdef NFS
  PutHiddenFiles(world.ctx());
#endif
  Before before = AnyFile(world.ctx(), fs, world.device(), /*others=*/false);
  Kept kept = AnyKept(world, before);
#ifdef NFS
  bool names_go = PutOnNfs(world, before, kept);
#endif
  g_open.failed = false;
  g_open.failed_closes = 0;
  g_open.unread = 0;
  g_open.undone = 0;
  g_log = {.named = kLines};

  Storage<FuseRequest> request;
  uint64_t given = AnyOfThoseGivenBack(kept.lookups);
  // A file is marked exactly when it is in one of the sets.
  // (Not asked where nothing is forgotten: crux 0.9 aborts on it there.)
  bool in_a_set = false;
  if constexpr (kGives != Gives::kLess) {
    in_a_set = Written(fs).Contains(kId) || Written(fs).LostAName(kId) ||
               before.removed;
  }
  uint64_t answers = world.ctx().answers.seq;
  if (kGives == Gives::kTheRestAgain) {
    std::array<ForgetOne, 2> batch = {
        ForgetOne{.nodeid = kId, .nlookup = given},
        ForgetOne{.nodeid = kId, .nlookup = kept.lookups - given}};
    fs.ForgetMulti(state, request.value, batch);
  } else {
    fs.Forget(state, request.value, kId, given);
  }

  Check(g_open.replies == 1, "replies");
  CheckLog(before, kept);
  CheckTheInvariant(fs, before);
#ifdef NFS
  CheckHiddenNames(names_go);
#endif
  if (kGives == Gives::kLess) {
    CheckStillKnown(fs, before, kept, kept.lookups - given);
#ifdef VACUITY_ACCEPT
    Check(!kept.held_open, "vacuity-accept");
#endif
#ifdef VACUITY_REFUSE
    Check(!kept.named, "vacuity-refuse");
#endif
  } else {
    CheckForgotten(fs, before, kept);
    Check(in_a_set || world.ctx().answers.seq == answers, "marked-in-vain");
    Check(!in_a_set || world.ctx().answers.seq != answers, "not-marked");
#ifdef VACUITY_ACCEPT
    bool found_accept =
        before.written && g_open.recorded.attrs && !g_open.recorded.store;
    Check(!found_accept, "vacuity-accept");
#endif
#ifdef VACUITY_REFUSE
    bool found_refuse = kept.held_open && Written(fs).Contains(kId);
    Check(!found_refuse, "vacuity-refuse");
#endif
  }
}

}  // namespace
}  // namespace dcfs

int main() {
  dcfs::Prove();
  return 0;
}
