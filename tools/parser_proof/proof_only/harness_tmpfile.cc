// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The whole request TMPFILE (dcfs/dir_cache_fs.cc, as it is, with RecordTmpfile
// and the entry that is replied), for crux-llvm, over the stubs of the
// database, the backing filesystem and the reply (names_stubs.cc,
// entry_stubs.cc, making_stubs.cc, opening_stubs.cc, tmpfile_stubs.cc).

// Proved, whatever fails: no row of the file is committed but with its mark in
// the dirty set and with its attributes unknown; the file is held for writes,
// open and known to have no name before the reply, which gives the kernel no
// attributes to keep, and the handle and the registration that the open has;
// the entry that is sent is counted as a lookup. A request that fails leaves
// nothing: no open, no registration, no hold, no member of a set of dcfs, and
// no row unless its deletion fails, which comes after the file is closed.

// Not covered: a stub, a commit that fails but is durable, xattrs of the new
// file, how BeginWriting and EndWriting count, and dcfs without its device.
#include <fcntl.h>
#include <sys/stat.h>

#include <cstddef>

#include "absl/status/status.h"
#include "bedrock/fd.h"
#include "dcfs/dir_cache_fs.h"
#include "dcfs/metadata_cache.h"
#include "fusewire/fuse_request.h"
#include "tools/parser_proof/io_ghost.h"
#include "tools/parser_proof/names_ghost.h"
#include "tools/parser_proof/proof_only/names_harness.h"

namespace dcfs {
namespace {

absl::Status Request(DirCacheFS &fs, FuseRequest &request) {
  FileDescriptor device;
  fs.set_device(device);
  return fs.Tmpfile(request, kIds[kOldDirectory],
                    {.flags = g_names.flags, .mode = 0});
}

// Whether all that dcfs has of the file in memory is there, or none of it.
void CheckIsKept(const Object &made, bool kept) {
  Check(made.open == kept && made.held == kept, "open-left");
  Check((g_names.put_into[0] != nullptr) == kept &&
            (g_names.put_into[1] != nullptr) == kept,
        "member-left");
  Check(kept || !g_names.passthrough, "registration-left");
}

void Prove() {
  g_names.one_name = true;
  g_names.makes_an_object = true;
  g_names.unnamed = true;
  g_names.not_opened = Either("directory-not-opened");
  g_names.failing_probe = static_cast<Probe>(Any32("failing-probe"));
  Assume(g_names.failing_probe <= Probe::kXattrs &&
         g_names.failing_probe != Probe::kGoneAgain);
  g_names.flags = O_TMPFILE | (Either("write-only") ? O_WRONLY : O_RDWR);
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

  absl::Status answer = Serve(Request);

  CheckIsOver(answer);
  bool success = g_names.entry_replied;
  CheckIsKept(made, success);
  Check(g_names.entry_sent == g_names.lookup_counted, "lookup-not-counted");
  Check(!success || (row.marked && !row.known) || made.forgotten,
        "row-not-as-written");
  Check(success || !row.present || g_names.failed, "row-left");
  // Known as written, it would be held for the kernel, which has not seen it.
  Check(success || !g_names.ever_held || g_names.written_taken, "written-left");
#ifdef VACUITY_ACCEPT
  Check(!success || !g_names.passthrough || !row.present, "vacuity-accept");
#endif
#ifdef VACUITY_REFUSE
  Check(success || !g_names.ever_held || row.present, "vacuity-refuse");
#endif
}

}  // namespace
}  // namespace dcfs

int main() {
  dcfs::Prove();
  return 0;
}
