// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// This process's own environment for the tools of //tools: read from
// /proc/self/environ, not getenv(3), which the style checks refuse
// (char_pointer_string and concurrency-mt-unsafe).
#ifndef DCFS_BEDROCK_ENVIRONMENT_H_
#define DCFS_BEDROCK_ENVIRONMENT_H_

#include <string>
#include <string_view>

#include "absl/container/flat_hash_map.h"
#include "absl/status/statusor.h"

namespace dcfs {

// Every variable of this process's environment (those of the program's start).
absl::StatusOr<absl::flat_hash_map<std::string, std::string>> ReadEnvironment();

}  // namespace dcfs

namespace bedrock = ::dcfs;

#endif  // DCFS_BEDROCK_ENVIRONMENT_H_
