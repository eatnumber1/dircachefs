// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// A fault for trace validation and step 12.6b: the start's first probe of a
// recovered row (BackingNlink, from ProbeRecoveredRows) fails, as
// a crash before that probe would leave it: unprobed and in the dirty set,
// for the next start. Linked, with -Wl,--wrap of BackingNlink (its
// mangled name, see dcfs/BUILD.bazel), only into
// //dcfs:dir_cache_fs_crash_during_recovery_test.

#include <cstdint>
#include <optional>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/testonly/wrapper_calls.h"
#include "dcfs/context.h"
#include "dcfs/metadata_cache.h"

namespace dcfs {

// The wrapped function (external linkage: the linker resolves this name).
absl::StatusOr<std::optional<uint64_t>> RealBackingNlink(
    Context &ctx,
    InodeId id) asm("__real__ZN4dcfs12BackingNlinkERNS_7ContextEl");

// NOLINTBEGIN(misc-use-internal-linkage): the linker resolves this name, so it
// must be external
absl::StatusOr<std::optional<uint64_t>> WrapBackingNlink(
    Context &ctx,
    InodeId id) asm("__wrap__ZN4dcfs12BackingNlinkERNS_7ContextEl");
// NOLINTEND(misc-use-internal-linkage)
absl::StatusOr<std::optional<uint64_t>> WrapBackingNlink(Context &ctx,
                                                         InodeId id) {
  static bool crashed = false;
  if (!crashed) {
    crashed = true;
    [[gnu::section("dcfs_wrappers"), gnu::used]] static constinit WrapperCalls
        calls asm(
            "__dcfs_wrapper_calls_"
            "_ZN4dcfs12BackingNlinkERNS_7ContextEl"){WrapperScope::kScenario,
                                                     ""};
    calls.Fired();
    return absl::UnavailableError("testonly: this probe fails once");
  }
  return RealBackingNlink(ctx, id);
}

}  // namespace dcfs
