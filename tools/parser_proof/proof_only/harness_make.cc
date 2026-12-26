// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The whole requests MKDIR, MKNOD, SYMLINK and CREATE (dcfs/dir_cache_fs.cc, as
// they are, with CreateChild, RecordNewChild and the entry that is replied),
// for crux-llvm, over the stubs of the database, the backing filesystem and the
// reply (names_stubs.cc, entry_stubs.cc, making_stubs.cc,
// opening_stubs.cc).

// Proved, whatever fails: the database never says other than the backing
// filesystem has, at each commit and when the syscall is made; no row of the
// new object is committed but with its mark in the dirty set, and it is known
// to be there only if this request inserted the row; an entry is replied only
// of an object that was made, and the kernel keeps its attributes only if they
// were read after it was made and nothing changes them unseen; an object that
// the syscall says was made and that has no entry is answered EEXIST, on which
// the kernel forgets that the name is absent, or ENOENT if the name is gone
// again; the kernel's attributes of the directory are dropped after any change;
// each entry that is sent is counted as a lookup. Where no statement fails and
// an entry is replied, all that is known is recorded: the name if no other
// change overlaps the directory, and the attributes of the directory and of the
// object if none overlaps it and it was read. Of a CREATE too: the file is open
// and held, for writes if it may be written, when the reply says so, with the
// handle and the number of its passthrough; and a CREATE that is not replied
// leaves no open.

// A run is of one kind of object (MKDIR, SYMLINK, CREATE, or none for a
// MKNOD), which is made, or not (FAILS), though it is there (BUT_CHANGES) or
// not, or whose directory cannot be opened for it (NOT_OPENED).

// Not covered: a stub, a commit that fails but is durable, an object with
// xattrs, and the statements of BeginCreate and UpsertInode, for which there
// are stubs; a MKNOD of a FIFO, a socket or a device; a CREATE that opens a
// file that was there, or that dcfs has open or holds already; one that is
// write-only; a statx of the new object's descriptor that says ENOENT; and, of
// an object that was made though the syscall failed, the mark of the row that
// the second lookup gives it (dcfs/backing.cc, RecordChild).
// Nor what is answered to a request whose syscall failed though it made the
// name (row F3227), as on a soft NFS mount whose server's answer is lost: dcfs
// replies the error, and the kernel goes on having the name as absent.
#include <fcntl.h>
#include <sys/stat.h>

#include <cstddef>

#include "absl/status/status.h"
#include "dcfs/dir_cache_fs.h"
#include "dcfs/metadata_cache.h"
#include "fusewire/fuse_request.h"
#include "tools/parser_proof/io_ghost.h"
#include "tools/parser_proof/names_ghost.h"
#include "tools/parser_proof/proof_only/names_harness.h"

namespace dcfs {
namespace {

#ifdef CREATE
constexpr bool kIsOpened = true;
#else
constexpr bool kIsOpened = false;
#endif
#ifdef FAILS
constexpr bool kFails = true;
#else
constexpr bool kFails = false;
#endif
#ifdef BUT_CHANGES
constexpr bool kButChanges = true;
#else
constexpr bool kButChanges = false;
#endif
#ifdef NOT_OPENED
constexpr bool kNotOpened = true;
#else
constexpr bool kNotOpened = false;
#endif

// The rarest that a run is for: the object recorded and replied; a change
// behind an error.
[[maybe_unused]] bool Rarest(bool success) {
  if (kNotOpened) return g_names.open_refused;
  if (kFails) {
    return g_names.asked &&
           (g_names.objects[kDestination].links != 0) == kButChanges;
  }
  return success && g_names.db.dentries[0].kind == LookupResult::Kind::kFound &&
         g_names.db.rows[kDestination].known != kIsOpened;
}

absl::Status Request(DirCacheFS &fs, FuseRequest &request) {
  InodeId parent = kIds[kOldDirectory];
#if defined(CREATE)
  return fs.Create(request, parent,
                   {.name = "a", .flags = g_names.flags, .mode = 0});
#elif defined(MKDIR)
  return fs.Mkdir(request, parent, "a", 0);
#elif defined(SYMLINK)
  return fs.Symlink(request, "t", parent, "a");
#else
  return fs.Mknod(request, parent, "a", S_IFREG, 0);
#endif
}

void Prove() {
  g_names.one_name = true;
  g_names.gives_a_name = true;
  g_names.makes_an_object = true;
  g_names.fails = kFails;
  g_names.changes_though_it_fails = kButChanges;
  g_names.not_opened = kNotOpened;
  g_names.failing_probe = static_cast<Probe>(Any32("failing-probe"));
  Assume(g_names.failing_probe <= Probe::kXattrs);
#ifdef VACUITY_ACCEPT
  // (Enough to find one, and found sooner.)
  Assume(g_names.failing_probe == Probe::kNone);
#endif
  if ((kNotOpened || (kFails && !kButChanges)) && Either("name-taken")) {
    g_names.holds[0] = kUnseen;
  }
  g_names.objects[kOldDirectory].is_dir = true;
  g_names.objects[kOldDirectory].unreadable = Either("unreadable");
  AnyKnowledge(kOldDirectory);
  MayBeForgotten(kOldDirectory);
  // The object is not there yet, nor is its row, of which nothing follows.
  Object &made = g_names.objects[kDestination];
#ifdef MKDIR
  made.is_dir = true;
#endif
#ifdef SYMLINK
  made.is_symlink = true;
#endif
  made.links = 0;
  made.forgotten = true;
  made.unseen = !made.is_dir && Either("may-be-stored-to-unseen");
  made.written = made.unseen && Either("may-be-written");
  AnyKnowledge(kDestination);
#ifdef CREATE
  g_names.flags = O_CREAT | (Either("writable") ? O_RDWR : O_RDONLY);
#endif
  g_names.db.rows[kDestination] = {.present = false};
  MayKnowTheName(0);

  absl::Status answer = Serve(Request);

  [[maybe_unused]] bool success = CheckAfterMaking(answer);
  Check(!g_names.known_dirty || NotedNeeds() == NeedsOfTheMade(),
        "noted-needs");
  // The open is there exactly if it was replied.
  bool opened = success && kIsOpened;
  Check(made.open == opened && made.held == opened, "open-left");
#ifdef VACUITY_ACCEPT
  Check(!Rarest(success), "vacuity-accept");
#endif
#ifdef VACUITY_REFUSE
  Check(answer.ok() || !(kNotOpened ? g_names.open_refused : g_names.asked),
        "vacuity-refuse");
#endif
}

}  // namespace
}  // namespace dcfs

int main() {
  dcfs::Prove();
  return 0;
}
