// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// A fault for trace validation (formal/README.md, "Trace validation"; step
// 22.5): an interruption point that sees the request's interrupt (and
// reports it, ProtocolEvents::Interrupted) but whose caller, a listing,
// carries on as if it had not. Linked, with -Wl,--wrap of
// dcfs::CheckInterrupted (its mangled name, see dcfs/BUILD.bazel), only into
// //dcfs:dir_cache_fs_fault_interruption_point_ignored_test, whose trace
// validation must reject the trace there.

#include "absl/status/status.h"
#include "bedrock/testonly/wrapper_calls.h"
#include "dcfs/context.h"
#include "dcfs/interruption_point.h"

namespace dcfs {

// The wrapped function (external linkage: the linker resolves this name).
absl::Status
RealCheckInterrupted(Context &ctx, const Request &request, InterruptionPoint point) asm(
    "__real__ZN4dcfs16CheckInterruptedERNS_7ContextERKNS_7RequestENS_"
    "17InterruptionPointE");

// NOLINTBEGIN(misc-use-internal-linkage): the linker resolves this name, so it
// must be external
absl::Status
WrapCheckInterrupted(Context &ctx, const Request &request, InterruptionPoint point) asm(
    "__wrap__ZN4dcfs16CheckInterruptedERNS_7ContextERKNS_7RequestENS_"
    "17InterruptionPointE");
// NOLINTEND(misc-use-internal-linkage)
absl::Status WrapCheckInterrupted(Context &ctx, const Request &request,
                                  InterruptionPoint point) {
  [[gnu::section("dcfs_wrappers"), gnu::used]] static constinit WrapperCalls
      calls asm(
          "__dcfs_wrapper_calls_"
          "_ZN4dcfs16CheckInterruptedERNS_7ContextERKNS_7RequestENS_"
          "17InterruptionPointE"){WrapperScope::kScenario, ""};
  calls.Fired();
  // The interrupt it saw, which the caller then ignores.
  RealCheckInterrupted(ctx, request, point).IgnoreError();
  return absl::OkStatus();
}

}  // namespace dcfs
