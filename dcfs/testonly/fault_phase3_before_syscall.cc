// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// A fault for trace validation (formal/README.md, "Trace validation"): an
// unlink whose phase 3 (the name absent) and Mutation::End run right after
// its phase 1, before its backing unlinkat, as if they had been moved there
// in DirCacheFS::RemoveChild. Linked, with -Wl,--wrap of BeginRemove
// (its mangled name, see dcfs/BUILD.bazel), only into
// //dcfs:dir_cache_fs_fault_phase3_before_syscall_test, whose trace
// validation must reject the trace.

#include <string_view>

#include "absl/status/statusor.h"
#include "bedrock/testonly/wrapper_calls.h"
#include "dcfs/context.h"
#include "dcfs/metadata_cache.h"

namespace dcfs {

// The wrapped functions (external linkage: the linker resolves these names).

absl::StatusOr<Mutation>
RealBeginRemove(Context &ctx, InodeId parent, std::string_view name, InodeId child) asm(
    "__real__ZN4dcfs11BeginRemoveERNS_7ContextElNSt3__117basic_string_"
    "viewIcNS2_11char_traitsIcEEEEl");

// NOLINTBEGIN(misc-use-internal-linkage): the linker resolves this name, so it
// must be external
absl::StatusOr<Mutation>
WrapBeginRemove(Context &ctx, InodeId parent, std::string_view name, InodeId child) asm(
    "__wrap__ZN4dcfs11BeginRemoveERNS_7ContextElNSt3__117basic_string_"
    "viewIcNS2_11char_traitsIcEEEEl");
// NOLINTEND(misc-use-internal-linkage)
absl::StatusOr<Mutation> WrapBeginRemove(Context &ctx, InodeId parent,
                                         std::string_view name, InodeId child) {
  [[gnu::section("dcfs_wrappers"), gnu::used]] static constinit WrapperCalls
      calls asm(
          "__dcfs_wrapper_calls_"
          "_ZN4dcfs11BeginRemoveERNS_7ContextElNSt3__117basic_string_"
          "viewIcNS2_11char_traitsIcEEEEl"){WrapperScope::kScenario, ""};
  calls.Fired();
  absl::StatusOr<Mutation> mutation = RealBeginRemove(ctx, parent, name, child);
  if (!mutation.ok()) return mutation;
  // Phase 3 and the end, moved before the syscall. (The caller's own phase
  // 3 then finds it no longer Owns the parent, and its End does nothing.)
  if (mutation->Owns(parent)) {
    SetNegative(ctx, parent, name).IgnoreError();
  }
  mutation->End();
  return mutation;
}

}  // namespace dcfs
