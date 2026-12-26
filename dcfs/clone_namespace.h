// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef DCFS_CLONE_NAMESPACE_H_
#define DCFS_CLONE_NAMESPACE_H_

#include <string>
#include <string_view>

#include "absl/functional/function_ref.h"
#include "absl/status/statusor.h"
#include "bedrock/fd.h"

namespace dcfs {

// Reads the link of the descriptor of the caller's whose number is `name`
// (decimal), through the caller's /proc/thread-self/fd as it was before the
// namespace was entered: the whole target, or an error.
using ReadFdLink =
    absl::FunctionRef<absl::StatusOr<std::string>(std::string_view name)>;

// What runs in the private namespace: it is given the means to read a
// descriptor's link and returns a descriptor.
using InPrivateNamespace =
    absl::FunctionRef<absl::StatusOr<FileDescriptor>(ReadFdLink read_link)>;

// Runs `body` in a mount namespace of its own whose mounts are private, then
// returns the caller to its namespace, root and working directory, or fails:
// never with the caller left in the private one (formal/ident.tla,
// HostMountsKept). `body`'s error is returned before the return's. Every call
// here is on the process's own namespace or /proc: no backing descriptor
// enters, only the number of one, which `body` names to `read_link`. The
// thread unshares its filesystem context too (CLONE_FS, which setns needs).
absl::StatusOr<FileDescriptor> InPrivateMountNamespace(InPrivateNamespace body);

// The /proc/self/mountstats of a private mount namespace, open, whose one mount
// below its opener's root is the one that `clone` makes there.
absl::StatusOr<FileDescriptor> OpenMountStatsOf(InPrivateNamespace clone);

}  // namespace dcfs

#endif  // DCFS_CLONE_NAMESPACE_H_
