// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// A child process that is the root of a user namespace of its own, for the
// guest tests of what a capability held there counts for.
#ifndef TEST_QEMU_GUEST_USER_NAMESPACE_H_
#define TEST_QEMU_GUEST_USER_NAMESPACE_H_

#include <string>
#include <string_view>

#include "absl/functional/function_ref.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"

namespace dcfs {

// The uid_map of a user namespace that has uid 0 alone, as itself.
inline constexpr std::string_view kRootAlone = "0 0 1";

// What `fn` returns, run in a child that is the root of a user namespace of
// its own, mapping the ids of `uid_map` and `gid_map`, with no supplementary
// groups. It holds every capability in that namespace and none
// outside it. A map of more than the creator's own ids takes a writer with
// CAP_SETUID and CAP_SETGID over the parent namespace (user_namespaces(7)),
// so a thread of this process writes the maps once the child has unshared,
// and then runs `once_mapped` before the child goes on: the last thing done
// with this process's /proc/<child pid>.
absl::StatusOr<std::string> InUserNamespace(
    std::string_view uid_map, std::string_view gid_map,
    absl::FunctionRef<absl::StatusOr<std::string>()> fn,
    absl::FunctionRef<absl::Status()> once_mapped);
// The same with the uid_map kRootAlone and nothing to run once mapped.
absl::StatusOr<std::string> InUserNamespace(
    std::string_view gid_map,
    absl::FunctionRef<absl::StatusOr<std::string>()> fn);

}  // namespace dcfs

#endif  // TEST_QEMU_GUEST_USER_NAMESPACE_H_
