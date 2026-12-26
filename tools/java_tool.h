// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The command of a tla_java_tool (third_party/tlaplus/tlc.bzl), which
// tools/java_tool_main.cc becomes.
#ifndef DCFS_TOOLS_JAVA_TOOL_H_
#define DCFS_TOOLS_JAVA_TOOL_H_

#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/statusor.h"

namespace dcfs {

// The command `options` describes: `key=value` lines, each key once, with the
// runfiles paths `java`, `tool_jar` and `tla_jar` and the class `main_class`.
// `root` is the runfiles' main repository, `tmp` where Java keeps temporary
// files, and `args` what the tool was called with.
absl::StatusOr<std::vector<std::string>> JavaToolArgv(
    std::string_view options, std::string_view root, std::string_view tmp,
    std::span<const std::string> args);

}  // namespace dcfs

#endif  // DCFS_TOOLS_JAVA_TOOL_H_
