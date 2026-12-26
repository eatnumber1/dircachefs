// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// A crash for trace validation (formal/README.md, "Trace validation"): the
// first start's recovery (RecoverDirty) fails before it writes
// anything, as if the daemon had died there, so that the test starts
// again: a crash during recovery (formal/dcfs.tla's CrashRecovering, step
// 12.6). Linked, with -Wl,--wrap of RecoverDirty (its mangled name, see
// dcfs/BUILD.bazel), only into
// //dcfs:dir_cache_fs_crash_during_recovery_test, whose traces must be
// valid.

#include <cstdint>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/testonly/wrapper_calls.h"
#include "dcfs/context.h"

namespace dcfs {

// The wrapped function (external linkage: the linker resolves this name).
absl::StatusOr<int64_t> RealRecoverDirty(Context &ctx, bool dead_open) asm(
    "__real__ZN4dcfs12RecoverDirtyERNS_7ContextEb");

// NOLINTBEGIN(misc-use-internal-linkage): the linker resolves this name, so it
// must be external
absl::StatusOr<int64_t> WrapRecoverDirty(Context &ctx, bool dead_open) asm(
    "__wrap__ZN4dcfs12RecoverDirtyERNS_7ContextEb");
// NOLINTEND(misc-use-internal-linkage)
absl::StatusOr<int64_t> WrapRecoverDirty(Context &ctx, bool dead_open) {
  static bool crashed = false;
  if (!crashed) {
    crashed = true;
    [[gnu::section("dcfs_wrappers"), gnu::used]] static constinit WrapperCalls
        calls asm(
            "__dcfs_wrapper_calls_"
            "_ZN4dcfs12RecoverDirtyERNS_7ContextEb"){WrapperScope::kScenario,
                                                     ""};
    calls.Fired();
    return absl::AbortedError("testonly: the daemon died during recovery");
  }
  return RealRecoverDirty(ctx, dead_open);
}

}  // namespace dcfs
