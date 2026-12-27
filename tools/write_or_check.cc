// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/write_or_check.h"

#include <span>
#include <string>
#include <string_view>

#include "absl/container/flat_hash_map.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/strip.h"
#include "bedrock/environment.h"
#include "bedrock/status.h"

namespace dcfs {
namespace {

using Environment = absl::flat_hash_map<std::string, std::string>;

}  // namespace

absl::StatusOr<WriteOrCheck> ParseWriteOrCheck(
    std::span<const std::string_view> args) {
  WriteOrCheck parsed;
  bool check = false;
  for (std::string_view arg : args) {
    if (arg == "--write") {
      parsed.write = true;
    } else if (arg == "--check") {
      check = true;
    } else if (absl::ConsumePrefix(&arg, "--root=")) {
      parsed.root = arg;
    } else if (arg.starts_with("--")) {
      return InvalidArgumentErrorBuilder() << "no such option: " << arg;
    } else {
      parsed.arguments.emplace_back(arg);
    }
  }
  if (parsed.write == check) {
    return InvalidArgumentErrorBuilder() << "give --write or --check";
  }
  if (parsed.root.empty()) {
    ASSIGN_OR_RETURN(Environment environment, ReadEnvironment());
    parsed.root = environment["BUILD_WORKSPACE_DIRECTORY"];
  }
  if (parsed.root.empty()) {
    return InvalidArgumentErrorBuilder()
           << "give --root, or run this with `bazel run`";
  }
  return parsed;
}

}  // namespace dcfs
