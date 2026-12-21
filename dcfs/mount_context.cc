// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/mount_context.h"

#include <optional>
#include <string>
#include <string_view>

#include "absl/status/status.h"
#include "absl/status/statusor.h"

namespace dcfs {

absl::StatusOr<std::string> ContextMountOption(std::string_view) {
  return std::string();
}

SelinuxState SelinuxStateOf(const std::optional<std::string> &) {
  return SelinuxState::kUnknown;
}

absl::Status CheckContextCanApply(SelinuxState) { return absl::OkStatus(); }

absl::Status ExplainContextFailure(absl::Status mount_failure, SelinuxState) {
  return mount_failure;
}

}  // namespace dcfs
