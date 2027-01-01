// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// A fault for trace validation (formal/README.md, "Trace validation"): an
// unlink whose backing unlinkat runs before its phase 1, as if the syscall
// (and its protocol event, which follows it) had been moved above
// BeginRemove in DirCacheFS::RemoveChild. Linked, with
// -Wl,--wrap of BeginRemove and UnlinkAt (their mangled names, see
// dcfs/BUILD.bazel), only into
// //dcfs:dir_cache_fs_fault_syscall_before_phase1_test, whose trace validation
// must reject the trace at that syscall.

#include <string_view>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/credentials.h"
#include "bedrock/testonly/wrapper_calls.h"
#include "dcfs/context.h"
#include "dcfs/metadata_cache.h"

namespace dcfs {

// The wrapped functions (external linkage: the linker resolves these names).

absl::StatusOr<Mutation>
RealBeginRemove(Context &ctx, InodeId parent, std::string_view name, InodeId child) asm(
    "__real__ZN4dcfs11BeginRemoveERNS_7ContextElNSt3__117basic_string_"
    "viewIcNS2_11char_traitsIcEEEEl");
absl::Status
RealUnlinkAt(Context &ctx, Request &request, const Mutation &mutation, const Credentials &caller, InodeId parent, std::string_view name, int flags) asm(
    "__real__ZN4dcfs8UnlinkAtERNS_7ContextERNS_7RequestERKNS_8MutationE"
    "RKN7bedrock11CredentialsElNSt3__117basic_string_viewIcNSB_11char_"
    "traitsIcEEEEi");

// The unlinkat, moved before phase 1 with its event; then phase 1.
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
  ctx.events->MutationSyscallStarting(ctx);
  Request request;
  Mutation none = BeginGuardsOnly(ctx, {});
  const absl::Status unlinked = RealUnlinkAt(
      ctx, request, none,
      Credentials{.uid = 0, .gid = 0, .groups = {}, .capabilities = {}}, parent,
      name, 0);
  none.End();
  ctx.events->MutationSyscall(ctx, unlinked);
  return RealBeginRemove(ctx, parent, name, child);
}

// Where the syscall used to be: nothing left to do.
// NOLINTBEGIN(misc-use-internal-linkage): the linker resolves this name, so it
// must be external
absl::Status
WrapUnlinkAt(Context &ctx, Request &request, const Mutation &mutation, const Credentials &caller, InodeId parent, std::string_view name, int flags) asm(
    "__wrap__ZN4dcfs8UnlinkAtERNS_7ContextERNS_7RequestERKNS_8MutationE"
    "RKN7bedrock11CredentialsElNSt3__117basic_string_viewIcNSB_11char_"
    "traitsIcEEEEi");
// NOLINTEND(misc-use-internal-linkage)
absl::Status WrapUnlinkAt(Context & /*ctx*/, Request & /*request*/,
                          const Mutation & /*mutation*/,
                          const Credentials & /*caller*/, InodeId /*parent*/,
                          std::string_view /*name*/, int /*flags*/) {
  [[gnu::section("dcfs_wrappers"), gnu::used]] static constinit WrapperCalls
      calls asm(
          "__dcfs_wrapper_calls_"
          "_ZN4dcfs8UnlinkAtERNS_7ContextERNS_7RequestERKNS_8MutationE"
          "RKN7bedrock11CredentialsElNSt3__117basic_string_viewIcNSB_11"
          "char_traitsIcEEEEi"){WrapperScope::kScenario, ""};
  calls.Fired();
  return absl::OkStatus();
}

}  // namespace dcfs
