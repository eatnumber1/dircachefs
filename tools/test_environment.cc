// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/test_environment.h"

#include <optional>
#include <string>
#include <string_view>

#include "absl/container/flat_hash_map.h"
#include "absl/log/log.h"
#include "absl/status/statusor.h"
#include "tools/environment.h"

namespace dcfs::tools {

std::optional<std::string> TestVariable(std::string_view name) {
  absl::StatusOr<absl::flat_hash_map<std::string, std::string>> environment =
      ReadEnvironment();
  if (!environment.ok()) {
    LOG(ERROR) << "cannot read the environment: " << environment.status();
    return std::nullopt;
  }
  auto found = environment->find(name);
  if (found == environment->end()) return std::nullopt;
  return found->second;
}

}  // namespace dcfs::tools
