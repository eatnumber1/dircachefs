// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef DCFS_TOOLS_AGENTS_FOREMAN_BACKENDS_H_
#define DCFS_TOOLS_AGENTS_FOREMAN_BACKENDS_H_

// The backends a launch can name (LaunchSpec.backend): "" runs a role as
// `/bin/sh -c COMMAND`, for the owner's fake workers; "opencode" is
// foreman_opencode.h. Claude and agy follow in their own steps.

#include <memory>

#include "absl/status/statusor.h"
#include "tools/agents/foreman.pb.h"
#include "tools/agents/foreman_backend.h"

namespace dcfs::foreman {

// kInvalidArgument for a name that is none, or for a backend that lacks what
// it runs (opencode's program).
absl::StatusOr<std::unique_ptr<Backend>> MakeBackend(const LaunchSpec &launch);

}  // namespace dcfs::foreman

#endif  // DCFS_TOOLS_AGENTS_FOREMAN_BACKENDS_H_
