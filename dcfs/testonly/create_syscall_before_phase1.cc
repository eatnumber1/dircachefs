// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// A fault for trace validation (formal/README.md, "Trace validation"): a
// create whose phase-2 syscall is started before its phase 1, as if the
// syscall (with MutationSyscallStarting, which precedes it) had been moved
// above BeginCreate in DirCacheFS::CreateChild. (The syscall itself
// stays where it is: the event is what the recorder judges.) Linked, with
// -Wl,--wrap of BeginCreate (its mangled name, see dcfs/BUILD.bazel), only
// into //dcfs:dir_cache_fs_fault_create_syscall_before_phase1_test, whose
// scenario runs the create inside a readdir's population of the same
// directory: the trace must be rejected although its lines are held there.

#include <string_view>

#include "absl/status/statusor.h"
#include "bedrock/testonly/wrapper_calls.h"
#include "dcfs/context.h"
#include "dcfs/metadata_cache.h"

namespace dcfs {

// The wrapped function (external linkage: the linker resolves this name).
absl::StatusOr<Mutation>
RealBeginCreate(Context &ctx, InodeId parent, std::string_view name) asm(
    "__real__ZN4dcfs11BeginCreateERNS_7ContextElNSt3__117basic_string_"
    "viewIcNS2_11char_traitsIcEEEE");

// NOLINTBEGIN(misc-use-internal-linkage): the linker resolves this name, so it
// must be external
absl::StatusOr<Mutation>
WrapBeginCreate(Context &ctx, InodeId parent, std::string_view name) asm(
    "__wrap__ZN4dcfs11BeginCreateERNS_7ContextElNSt3__117basic_string_"
    "viewIcNS2_11char_traitsIcEEEE");
// NOLINTEND(misc-use-internal-linkage)
absl::StatusOr<Mutation> WrapBeginCreate(Context &ctx, InodeId parent,
                                         std::string_view name) {
  [[gnu::section("dcfs_wrappers"), gnu::used]] static constinit WrapperCalls
      calls asm(
          "__dcfs_wrapper_calls_"
          "_ZN4dcfs11BeginCreateERNS_7ContextElNSt3__117basic_string_"
          "viewIcNS2_11char_traitsIcEEEE"){WrapperScope::kScenario, ""};
  calls.Fired();
  ctx.events->MutationSyscallStarting(ctx);
  return RealBeginCreate(ctx, parent, name);
}

}  // namespace dcfs
