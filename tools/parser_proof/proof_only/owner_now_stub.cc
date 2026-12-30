// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// DirCacheFS::OwnerNow for the proofs of the requests on an xattr
// (harness_xattr_request.cc): whose the object is, whatever its row says, or
// the error of the read that is made where the row does not say it.
// harness_setattr.cc runs the real one, which leaves the attributes of a file
// that nobody has open known, as that shows.
#include <cstdint>

#include "absl/base/nullability.h"
#include "dcfs/context.h"
#include "dcfs/metadata_cache.h"
#include "tools/parser_proof/io_ghost.h"
#include "tools/parser_proof/proof_only/raw_answer.h"
#include "tools/parser_proof/xattr_request_ghost.h"

namespace dcfs {

// NOLINTBEGIN(misc-use-internal-linkage): the linker resolves the name that is
// given by `__asm__`.

// absl::StatusOr<StatFields> as it lies in memory.
struct RawFields {
  uintptr_t status;
  StatFields value;
};
RawFields
OwnerNow(const void *absl_nonnull, Request &, InodeId id, const CachedAttr &row) __asm__(
    "_ZN4dcfs10DirCacheFS8OwnerNowERNS_7RequestElRKNS_10CachedAttrE");
RawFields OwnerNow(const void *absl_nonnull, Request &, InodeId id,
                   const CachedAttr &row) {
  RawFields raw = {.status = Inlined(0), .value = row.st};
  if (row.valid) return raw;
  CheckMayRun(id);
  Check(!g_request.in_flight && !g_request.asked && !g_request.failed,
        "owner-read-late");
  Check(g_request.name == kAccessAcl && !g_request.remove,
        "owner-read-for-nothing");
  raw.value.st_mode = g_request.mode;
  raw.value.st_uid = g_request.owner;
  raw.value.st_gid = g_request.group;
  if (Fails(Step::kReadOwner)) raw.status = Inlined(TheError());
  return raw;
}
// NOLINTEND(misc-use-internal-linkage)

}  // namespace dcfs
