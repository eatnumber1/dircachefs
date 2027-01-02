// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The retry of refused deletes (dcfs/pending_deletes.cc: PendingDeletes::Retry,
// as it is, with RetryUnread, RetryRefused, IsRowOf and dcfs/held.h), for
// crux-llvm, over the stubs of the statx, of the row and of the guard of
// mutations (retry_stubs.cc).
//
// For an object whose delete was refused, or that nobody could read since a
// name of it went, or both, in any state, and whatever fails. While each read
// waits for the disk, other requests may do any of these, in this order: retry
// the delete too; link the object, whose mutation may still be in flight when
// the read is back, or which gets back the row that is gone; open it; and give
// back the kernel's last lookup of it. Proved:
// - the row is deleted at most once, and only while it is there, is the
//   object's own, no program has the object open, and it has no name;
// - it is deleted if nothing speaks against that;
// - an object with no name keeps its place for another try until its row is
//   deleted, unless a program opened it, or the kernel's last FORGET came
//   before anybody could read it, or nothing says that the row is its own: no
//   descriptor is held, and the row could not be read at the refusal;
// - no descriptor is used after its close or closed during a read, and at the
//   end those are open that the two tables hold, and no other;
// - each read that failed is told.
//
// Assumed: a name that the object gets is given by a request of dcfs's, which
// has a mutation of it in flight then, or the object is held, whose links are
// read: one that is not held has no other sign of a link behind dcfs; `retire`
// calls Drop with no wait before it (DirCacheFS::RetireRemoved).
//
// Not covered: a row that cannot be read, which is taken for the object's own;
// a directory that nobody could read and whose link count is not 0 on its
// filesystem, which is let go; several objects; another id than this one, whose
// hash crux would have to follow; what is logged of a delete that is refused
// again; that each stub is what its function does.

#include <bit>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/fd.h"
#include "dcfs/context.h"
#include "dcfs/metadata_cache.h"
#include "dcfs/open_files.h"
#include "dcfs/pending_deletes.h"
#include "dcfs/testonly/assert_may_wait_for_disk.h"
#include "tools/parser_proof/io_ghost.h"
#include "tools/parser_proof/part.h"
#include "tools/parser_proof/retry_ghost.h"
#include "tools/parser_proof/xattr_context.h"

namespace dcfs {

// NOLINTNEXTLINE(misc-use-internal-linkage): retry_stubs.cc has it.
absl::StatusOr<FileDescriptor> OpenObject() __asm__("proof_open_object");

namespace {

// What the tables have of the object, each a run of its own: its row's delete
// was refused, with a descriptor held on the object or with none, or nobody
// could read it since a name of it went, or both, or another request reads it
// for that now while the delete is tried too.
enum class Left {
  kHeld,
  kNotHeld,
  kUnread,
  kUnreadAndHeld,
  kUnreadAndNotHeld,
  kReadByAnother,
};
constexpr Left kLeft = Left::LEFT;
constexpr bool kRefused = kLeft != Left::kUnread;
constexpr bool kHeld = kLeft == Left::kHeld || kLeft == Left::kUnreadAndHeld ||
                       kLeft == Left::kReadByAnother;
constexpr bool kReadByAnother = kLeft == Left::kReadByAnother;
constexpr bool kUnread = kLeft != Left::kHeld && kLeft != Left::kNotHeld;

// The object as the retry finds it.
struct Object {
  bool directory = false;
  bool named = false;
  bool changing = false;
  bool open = false;
};

struct Found {
  // Whether the row is to be deleted if nothing fails and nobody comes between.
  bool due = false;
  // Whether nothing says which object the refused delete was of: none is held,
  // and the row could not be read then.
  bool unknown = false;
};

Found Note(PendingDeletes &deletes, const Object &object) {
  g_retry.deletes = &deletes;
  g_retry.directory = object.directory;
  g_retry.named = object.named;
  g_retry.changing = object.changing;
  g_retry.open = object.open;
  if (kRefused) {
    deletes.NoteRefused(kRetried, kHeld ? HeldFd(*OpenObject()) : HeldFd());
  }
  bool row_unread = g_retry.row_unread;
  if (kUnread) {
    deletes.NoteUnread(kRetried,
                       kReadByAnother ? FileDescriptor() : *OpenObject());
  }
  g_retry.own_row = kHeld || kUnread || Either("own-row");
  Assume(!g_retry.named || !kRefused || kHeld || g_retry.changing);
  g_retry.row_unread = false;
  return {.due = (kRefused || !g_retry.directory) && g_retry.own_row &&
                 !row_unread && !g_retry.named && !g_retry.changing &&
                 !g_retry.open,
          .unknown = row_unread && !kHeld};
}

void Prove(const Object &object) {
  AssertMayWaitForDisk();
  XattrContext context;
  Storage<PendingDeletes> storage;
  auto *deletes = new (&storage.value) PendingDeletes(context.get());
  Found found = Note(*deletes, object);

  int retires = 0;
  bool deleted = false;
  // Its first call was made: the time of that is not asked for again.
  Request state{.first_backing_call = "first"};
  auto is_open = [](InodeId) { return g_retry.open; };
  auto retire = [&](InodeId id, HeldFd &held) -> absl::Status {
    Check(id == kRetried, "another-object");
    Check(g_retry.row, "deleted-twice");
    Check(g_retry.own_row || g_retry.row_unread, "another-row");
    Check(!g_retry.open, "deleted-while-open");
    Check(!g_retry.named && !g_retry.changing, "deleted-though-named");
    ++retires;
    if (Either("refused-again")) return AnyDatabaseError();
    deleted = true;
    g_retry.row = false;
    held = HeldFd();
    deletes->Drop(id);
    return absl::OkStatus();
  };
  deletes->Retry(state, is_open, PendingDeletes::Retire(retire));

  auto refused = RefusedOf(*deletes).find(kRetried);
  bool waits = refused != RefusedOf(*deletes).end();
  int held = waits && refused->second.held != nullptr ? 1 : 0;
  auto unread = UnreadOf(*deletes).find(kRetried);
  if (unread != UnreadOf(*deletes).end()) {
    bool has_one = unread->second.valid();
    Check(has_one != kReadByAnother, "left-with-no-descriptor");
    waits = true;
    held += has_one ? 1 : 0;
  }
  Check(std::popcount(g_retry.fds) == held, "descriptors");
  Check(retires <= 1, "tried-twice");
  Check(g_retry.told == g_retry.unread, "unread-not-told");
  Check(!deleted || !waits, "deleted-and-tried-again");
  bool alone = !g_retry.met_another && g_retry.unread == 0;
  Check(retires == 1 || !alone || !found.due, "not-tried");
  // (A directory's count says nothing of its names.)
  bool noted = (kRefused && !found.unknown) ||
               (kUnread && !g_retry.directory && !g_retry.forgotten);
  bool keeps = noted && g_retry.row && g_retry.own_row && !g_retry.named &&
               !g_retry.open;
  Check(waits || !keeps, "let-go");
#ifdef VACUITY_ACCEPT
  // (With no descriptor there is no read, in which another comes.)
  if (deleted && (g_retry.met_another || kLeft == Left::kNotHeld)) {
    Check(false, "vacuity-accept");
  }
#endif
#ifdef VACUITY_REFUSE
  if (waits && g_retry.changing) {
    Check(false, "vacuity-refuse");
  }
#endif
}

#ifdef PARTS
// Each object and each first read by itself: with both descriptors, crux cannot
// say in time which of them the tables hold after it, unless it knows this.
void ProveEachCase() {
  constexpr unsigned kCases = 1U << 8U;
  for (unsigned number = 0; number < kCases; ++number) {
    auto has = [number](unsigned bit) { return ((number >> bit) & 1U) != 0; };
    Object object{.directory = has(0),
                  .named = has(1),
                  .changing = has(2),
                  .open = has(3)};
    FirstRead first{
        .fails = has(4), .retries = has(5), .links = has(6), .opens = has(7)};
    bool idle = !object.named && !object.changing && !object.open;
    // (What cannot be, or is another case: retry_stubs.cc asks the same.)
    if (object.directory && (object.named || object.changing || first.links)) {
      continue;
    }
    if ((first.retries && !idle) || (first.opens && object.open)) continue;
    if (!IsOfPart<PART, PARTS>()) continue;
    g_retry = {};
    g_retry.first = first;
    Prove(object);
  }
}
#else
void ProveEachCase() {
  Object object{.directory = Either("directory"), .open = Either("open")};
  object.named = !object.directory && Either("named");
  object.changing = !object.directory && Either("changing");
  Prove(object);
}
#endif

}  // namespace
}  // namespace dcfs

int main() {
  dcfs::ProveEachCase();
  return 0;
}
