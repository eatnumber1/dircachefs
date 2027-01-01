// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// A fault for trace validation (formal/README.md, "Trace validation"): an
// unlink whose unlinkat reports an error the model does not have (EBUSY),
// which the code then ignores, carrying on as if the syscall had succeeded
// and replying OK. (The real unlinkat runs and succeeds; the fault is the
// error it reported and the request swallowed.) Linked, with -Wl,--wrap of
// UnlinkAt (its mangled name, see dcfs/BUILD.bazel), only into
// //dcfs:dir_cache_fs_fault_swallow_syscall_error_test, whose trace
// validation must reject the trace.

#include <cerrno>
#include <string_view>

#include "absl/status/status.h"
#include "bedrock/credentials.h"
#include "bedrock/status.h"
#include "bedrock/testonly/wrapper_calls.h"
#include "dcfs/context.h"
#include "dcfs/metadata_cache.h"

namespace dcfs {

// The wrapped function (external linkage: the linker resolves this name).
absl::Status
RealUnlinkAt(Context &ctx, Request &request, const Mutation &mutation, const Credentials &caller, InodeId parent, std::string_view name, int flags) asm(
    "__real__ZN4dcfs8UnlinkAtERNS_7ContextERNS_7RequestERKNS_8MutationE"
    "RKN7bedrock11CredentialsElNSt3__117basic_string_viewIcNSB_11char_"
    "traitsIcEEEEi");

// NOLINTBEGIN(misc-use-internal-linkage): the linker resolves this name, so it
// must be external
absl::Status
WrapUnlinkAt(Context &ctx, Request &request, const Mutation &mutation, const Credentials &caller, InodeId parent, std::string_view name, int flags) asm(
    "__wrap__ZN4dcfs8UnlinkAtERNS_7ContextERNS_7RequestERKNS_8MutationE"
    "RKN7bedrock11CredentialsElNSt3__117basic_string_viewIcNSB_11char_"
    "traitsIcEEEEi");
// NOLINTEND(misc-use-internal-linkage)
absl::Status WrapUnlinkAt(Context &ctx, Request &request,
                          const Mutation &mutation, const Credentials &caller,
                          InodeId parent, std::string_view name, int flags) {
  [[gnu::section("dcfs_wrappers"), gnu::used]] static constinit WrapperCalls
      calls asm(
          "__dcfs_wrapper_calls_"
          "_ZN4dcfs8UnlinkAtERNS_7ContextERNS_7RequestERKNS_8MutationE"
          "RKN7bedrock11CredentialsElNSt3__117basic_string_viewIcNSB_11"
          "char_traitsIcEEEEi"){WrapperScope::kScenario, ""};
  calls.Fired();
  absl::Status status =
      RealUnlinkAt(ctx, request, mutation, caller, parent, name, flags);
  // The error the syscall reported, which the request then ignores.
  ctx.events->MutationSyscall(ctx, ErrnoToStatus(EBUSY, "unlinkat"));
  return status;
}

}  // namespace dcfs
