// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The edge of dcfs for the proof of a listing's stamp
// (harness_stamp_listing.cc): the table of the opens, and the stamp of a
// directory.
#include <cstdint>

#include "absl/base/nullability.h"
#include "dcfs/context.h"
#include "dcfs/open_files.h"
#include "dcfs/reply_attr.h"
#include "tools/parser_proof/io_ghost.h"
#include "tools/parser_proof/stamp_listing_ghost.h"

namespace dcfs {

StampListingGhost g_stamp;

// It stands for a member.
// NOLINTNEXTLINE(readability-convert-member-functions-to-static)
OpenDirectory *absl_nullable OpenFiles::DirectoryOf(uint64_t handle) {
  Check(handle == g_stamp.handle, "another-handle");
  return g_stamp.open;
}

// (SourceReads, its last parameter, is private.)
// NOLINTBEGIN(misc-use-internal-linkage): the linker resolves the name that is
// given by `__asm__`.
bool Stamp(void *absl_nonnull, Request &, InodeId, int) __asm__(
    "_ZN4dcfs10DirCacheFS10StampAtimeERNS_7RequestElNS0_"
    "11SourceReadsE");
bool Stamp(void *absl_nonnull, Request &request, InodeId id, int reads) {
  Check(&request == g_stamp.request && id == g_stamp.dir, "stamped-another");
  ++g_stamp.stamps;
  g_stamp.reads = reads;
  return g_stamp.source_reads_it;
}
// NOLINTEND(misc-use-internal-linkage)

}  // namespace dcfs
