// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// A fault for the guests' trace validation of identities (formal/ident.tla,
// test/qemu/BUILD.bazel's TRACE_DAEMON_FAULTS): each lookup that finds a
// name gives the row it found a new generation (inodes.fuse_gen), as if
// LookupOrPopulate rewrote the row, so a later entry reply of the same
// incarnation carries another generation than the first: ident.tla's
// NoBadInode. Linked, with -Wl,--wrap of LookupOrPopulate (its mangled name,
// see dcfs/BUILD.bazel), only into
// //dcfs:main_static_traced_fault_generation_moves, whose identity traces
// ident.tla must reject at that reply.

#include <string_view>

#include "absl/log/check.h"
#include "absl/status/statusor.h"
#include "bedrock/sqlite.h"
#include "dcfs/context.h"
#include "dcfs/metadata_cache.h"

namespace dcfs {

absl::StatusOr<LookupResult>
RealLookupOrPopulate(Context &ctx, Request &request, InodeId parent, std::string_view name) asm(
    "__real__ZN4dcfs16LookupOrPopulateERNS_7ContextERNS_7RequestElNSt3__1"
    "17basic_string_viewIcNS4_11char_traitsIcEEEE");

// NOLINTBEGIN(misc-use-internal-linkage): the linker resolves this name, so it
// must be external
absl::StatusOr<LookupResult>
WrapLookupOrPopulate(Context &ctx, Request &, InodeId parent, std::string_view name) asm(
    "__wrap__ZN4dcfs16LookupOrPopulateERNS_7ContextERNS_7RequestElNSt3__1"
    "17basic_string_viewIcNS4_11char_traitsIcEEEE");
// NOLINTEND(misc-use-internal-linkage)

absl::StatusOr<LookupResult> WrapLookupOrPopulate(Context &ctx,
                                                  Request &request,
                                                  InodeId parent,
                                                  std::string_view name) {
  absl::StatusOr<LookupResult> found =
      RealLookupOrPopulate(ctx, request, parent, name);
  if (!found.ok() || found->kind != LookupResult::Kind::kFound ||
      found->id == kRootInode) {
    return found;
  }
  // A known generation (a nonzero uint32, schema.sql's fuse_gen), and
  // always another than the row's random one: 424242, or 424243 for a row
  // that had 424242 (the control's pattern matches either).
  absl::StatusOr<sqlite3::Statement *> bump = ctx.db.Prepared(
      "UPDATE inodes SET fuse_gen = CASE WHEN fuse_gen = 424242 THEN 424243 "
      "ELSE 424242 END WHERE id = ?");
  CHECK_OK(bump.status());
  CHECK_OK((*bump)->Bind(1, found->id));
  CHECK_OK((*bump)->ExecuteOnce());
  return found;
}

}  // namespace dcfs
