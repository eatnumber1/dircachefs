// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The whole request TMPFILE (dcfs/dir_cache_fs_opens.cc, as it is, with
// RecordTmpfile and the entry that is replied), for crux-llvm, over the stubs
// of the database, the backing filesystem and the reply (names_stubs.cc,
// entry_stubs.cc, making_stubs.cc, opening_stubs.cc, tmpfile_stubs.cc).

// Proved, whatever fails:
// - The file is made as the caller (its uid), with the flags and the mode that
//   it asks for.
// - No row of the file is committed but with its mark in the dirty set, as of a
//   file that is written, and with its attributes unknown.
// - Before the reply the file is held for writes and among those that have no
//   name. The reply gives the kernel no attributes to keep, and the handle and
//   the number of the passthrough that the open has.
// - The entry that is sent is counted as a lookup.
// - A request that is not replied is answered with the errno of what ended it:
//   ENOTSUP in a directory on the boundary (ON_THE_BOUNDARY), ESTALE in one
//   that has no row, and that of the statement, of the open or the syscall, or
//   of the read of the file that failed. No failure to undo it is told.
// - A request that is not replied leaves no row, unless the statements that
//   delete it fail. They come after the file is closed.

// Not covered: what else a request that is not replied undoes, of the open and
// of what dcfs has of it in memory, which is for the proof of the open that a
// TMPFILE makes; a stub; a directory's name in mountpoints=; an object with
// xattrs; dcfs without its device (CheckDevice); a reply that is not sent,
// after which the connection has ended; and what BeginWriting, EndWrites,
// PassthroughRegistrar::Register and UpsertInode do, for which there are stubs.

#include <fcntl.h>
#include <sys/stat.h>

#include <cerrno>

#include "absl/status/status.h"
#include "bedrock/fd.h"
#include "dcfs/context.h"
#include "dcfs/dir_cache_fs.h"
#include "dcfs/fuse_request.h"
#include "dcfs/metadata_cache.h"
#include "dcfs/testonly/assert_may_wait_for_disk.h"
#include "tools/parser_proof/io_ghost.h"
#include "tools/parser_proof/names_ghost.h"
#include "tools/parser_proof/proof_only/names_harness.h"

namespace dcfs {
namespace {

absl::Status AskIt(DirCacheFS &fs, FuseRequest &request) {
  AssertMayWaitForDisk();
  Request state;
  FileDescriptor device;
  fs.set_device(device);
  InodeId parent = kIds[kOldDirectory];
#ifdef ON_THE_BOUNDARY
  parent = kBoundary;
  g_names.error = ENOTSUP;
#endif
  return fs.Tmpfile(state, request, parent,
                    {.flags = g_names.flags, .mode = S_IFREG | g_names.mode});
}

void Prove() {
  g_names.one_name = true;
  g_names.makes_an_object = true;
  g_names.unnamed = true;
  g_names.caller = Any32("caller");
  g_names.mode = Any32("mode");
  Assume((g_names.mode & S_IFMT) == 0);
  g_names.not_opened = Either("directory-not-opened");
  g_names.owner_may_change = Either("owner-may-change");
  g_names.failing_probe = static_cast<Probe>(Any32("failing-probe"));
  Assume(g_names.failing_probe <= Probe::kXattrs &&
         g_names.failing_probe != Probe::kGoneAgain);
  g_names.flags = O_TMPFILE | (Either("write-only") ? O_WRONLY : O_RDWR) |
                  (Either("exclusive") ? O_EXCL : 0);
  g_names.objects[kOldDirectory].is_dir = true;
  AnyKnowledge(kOldDirectory);
  MayBeForgotten(kOldDirectory);
  // The file is not there yet, nor is its row, of which nothing follows.
  Object &made = g_names.objects[kDestination];
  const Row &row = g_names.db.rows[kDestination];
  made.links = 0;
  made.forgotten = true;
  AnyKnowledge(kDestination);
  g_names.db.rows[kDestination] = {.present = false};
  AnyRest();

  absl::Status answer = Serve(
      [](DirCacheFS &fs, FuseRequest &request) { return AskIt(fs, request); });

  CheckIsOver(answer);
  bool success = g_names.entry_replied;
  Check(success || ToldErrno(answer) == g_names.error, "another-errno");
  Check(g_names.entry_sent == g_names.lookup_counted, "lookup-not-counted");
  Check(!success || !row.present ||
            (g_names.db.dirty_rows[kDestination].dirty && !row.known),
        "row-not-as-written");
  Check(success || !row.present || (g_names.undoing && g_names.failed),
        "row-left");
#ifdef ON_THE_BOUNDARY
#ifdef VACUITY_ACCEPT
  Check(!g_names.replied, "vacuity-accept");
#endif
#ifdef VACUITY_REFUSE
  Check(answer.ok() && g_names.errnum == 0, "vacuity-refuse");
#endif
#else
#ifdef VACUITY_ACCEPT
  Check(!success || !g_names.passthrough || !row.present, "vacuity-accept");
#endif
#ifdef VACUITY_REFUSE
  Check(success || !g_names.ever_held || row.present, "vacuity-refuse");
#endif
#endif
}

}  // namespace
}  // namespace dcfs

int main() {
  dcfs::Prove();
  return 0;
}
