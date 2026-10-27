// SPDX-License-Identifier: MIT
#include "tools/agents/foreman_backend.h"

#include <memory>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "tools/agents/foreman.pb.h"

namespace dcfs::foreman {

absl::StatusOr<std::unique_ptr<Backend>> MakeBackend(
    const LaunchSpec & /*launch*/) {
  return absl::UnimplementedError("MakeBackend");
}

}  // namespace dcfs::foreman
