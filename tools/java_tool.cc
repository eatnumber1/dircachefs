// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/java_tool.h"

#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/container/btree_map.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "bedrock/status.h"

namespace dcfs {

absl::StatusOr<std::vector<std::string>> JavaToolArgv(
    std::string_view options, std::string_view root, std::string_view tmp,
    std::span<const std::string> args) {
  absl::btree_map<std::string_view, std::string_view> values;
  for (std::string_view line :
       absl::StrSplit(options, '\n', absl::SkipEmpty())) {
    std::pair<std::string_view, std::string_view> option =
        absl::StrSplit(line, absl::MaxSplits('=', 1));
    if (!values.insert(option).second) {
      return InvalidArgumentErrorBuilder() << "repeated key: " << option.first;
    }
  }
  for (std::string_view key : {"java", "tool_jar", "tla_jar", "main_class"}) {
    if (values[key].empty()) {
      return InvalidArgumentErrorBuilder() << "missing key: " << key;
    }
  }
  // One short run per input: the serial collector and the C1 compiler alone
  // take a quarter of the CPU of the default flags (1.1 s against 4.5 s of
  // user time for SANY on formal/MC.tla, 2026-10-23), which matters when
  // hundreds of inputs are dumped side by side.
  std::vector<std::string> argv = {
      absl::StrCat(root, "/", values["java"]),
      "-XX:+UseSerialGC",
      "-XX:TieredStopAtLevel=1",
      "-Xss4m",
      absl::StrCat("-Djava.io.tmpdir=", tmp),
      "-cp",
      absl::StrCat(root, "/", values["tool_jar"], ":", root, "/",
                   values["tla_jar"]),
      std::string(values["main_class"])};
  argv.insert(argv.end(), args.begin(), args.end());
  return argv;
}

}  // namespace dcfs
