// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// A fault for trace validation (formal/README.md, "Trace validation"): a
// rename whose phase 3 (the new name linked to the source, the old one
// absent) and Mutation::End run right after its phase 1, before its backing
// renameat2, as if they had been moved there in DirCacheFS::Rename. Linked,
// with -Wl,--wrap of BeginRename (its mangled name, see
// dcfs/BUILD.bazel), only into
// //dcfs:dir_cache_fs_fault_rename_phase3_before_syscall_test, whose trace
// validation must reject the trace.

#include <span>
#include <string_view>

#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "bedrock/testonly/wrapper_calls.h"
#include "dcfs/context.h"
#include "dcfs/metadata_cache.h"
#include "dcfs/rename_plan.h"

namespace dcfs {

// The wrapped functions (external linkage: the linker resolves these names).

absl::StatusOr<Mutation>
RealBeginRename(Context &ctx, InodeId parent, std::string_view name, InodeId newparent, std::string_view newname, const RenamePlan &plan, std::span<const InodeId> crossing) asm(
    "__real__ZN4dcfs11BeginRenameERNS_"
    "7ContextElNSt3__117basic_string_"
    "viewIcNS2_11char_traitsIcEEEElS6_RKNS_"
    "10RenamePlanENS2_4spanIKlLm18446744073709551615EEE");

// NOLINTBEGIN(misc-use-internal-linkage): the linker resolves this name, so it
// must be external
absl::StatusOr<Mutation>
WrapBeginRename(Context &ctx, InodeId parent, std::string_view name, InodeId newparent, std::string_view newname, const RenamePlan &plan, std::span<const InodeId> crossing) asm(
    "__wrap__ZN4dcfs11BeginRenameERNS_"
    "7ContextElNSt3__117basic_string_"
    "viewIcNS2_11char_traitsIcEEEElS6_RKNS_"
    "10RenamePlanENS2_4spanIKlLm18446744073709551615EEE");
// NOLINTEND(misc-use-internal-linkage)
absl::StatusOr<Mutation> WrapBeginRename(Context &ctx, InodeId parent,
                                         std::string_view name,
                                         InodeId newparent,
                                         std::string_view newname,
                                         const RenamePlan &plan,
                                         std::span<const InodeId> crossing) {
  [[gnu::section("dcfs_wrappers"), gnu::used]] static constinit WrapperCalls
      calls asm(
          "__dcfs_wrapper_calls_"
          "_ZN4dcfs11BeginRenameERNS_"
          "7ContextElNSt3__117basic_string_"
          "viewIcNS2_11char_traitsIcEEEElS6_RKNS_"
          "10RenamePlanENS2_4spanIKlLm18446744073709551615EEE"){
          WrapperScope::kScenario, ""};
  calls.Fired();
  ASSIGN_OR_RETURN(LookupResult src, CachedLookup(ctx, parent, name));
  absl::StatusOr<Mutation> mutation =
      RealBeginRename(ctx, parent, name, newparent, newname, plan, crossing);
  if (!mutation.ok()) return mutation;
  // Phase 3 and the end, moved before the syscall. (The caller's own phase
  // 3 then finds it no longer Owns the parents, and its End does nothing.)
  if (mutation->Owns(newparent)) {
    LinkDentry(ctx, newparent, newname, src.id).IgnoreError();
  }
  if (mutation->Owns(parent)) {
    SetNegative(ctx, parent, name).IgnoreError();
  }
  mutation->End();
  return mutation;
}

}  // namespace dcfs
