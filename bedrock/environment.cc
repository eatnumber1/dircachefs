// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "bedrock/environment.h"

#include <fcntl.h>

#include <cstddef>
#include <string>
#include <string_view>
#include <utility>

#include "absl/container/flat_hash_map.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_split.h"
#include "bedrock/fd.h"
#include "bedrock/subprocess.h"
#include "bedrock/syscalls.h"

namespace bedrock {

absl::StatusOr<absl::flat_hash_map<std::string, std::string>>
ReadEnvironment() {
  ASSIGN_OR_RETURN(FileDescriptor fd,
                   syscalls::open("/proc/self/environ", O_RDONLY));
  ASSIGN_OR_RETURN(std::string text, ReadAll(fd));
  absl::StatusOr<absl::flat_hash_map<std::string, std::string>> environment(
      std::in_place);
  for (std::string_view entry : absl::StrSplit(text, '\0', absl::SkipEmpty())) {
    size_t equals = entry.find('=');
    if (equals == std::string_view::npos) continue;
    environment->emplace(entry.substr(0, equals), entry.substr(equals + 1));
  }
  return environment;
}

}  // namespace bedrock
