// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The kernel's scripts/kconfig/merge_config.sh, as kernel_tree_test's tree has
// it: `merge_config.sh -m -O DIRECTORY FILE...` writes the files, one after the
// other, to DIRECTORY/.config, which may be one of them.
#include <cstddef>
#include <cstdio>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "bedrock/span_of.h"
#include "bedrock/status.h"
#include "tools/script_test.h"

namespace dcfs {
namespace {

absl::Status Merge(std::span<const std::string> arguments) {
  constexpr size_t kFixedArguments = 3;  // -m -O DIRECTORY
  if (arguments.size() <= kFixedArguments) {
    return InvalidArgumentErrorBuilder() << "usage: -m -O DIRECTORY FILE...";
  }
  std::string merged;
  for (std::string_view file : arguments.subspan(kFixedArguments)) {
    ASSIGN_OR_RETURN(std::string text, ScriptReadFile(file));
    absl::StrAppend(&merged, text);
  }
  return ScriptWriteFile(
      absl::StrCat(arguments[kFixedArguments - 1], "/.config"), merged);
}

}  // namespace
}  // namespace dcfs

// The standard library throws only on allocation failure, which this tool does
// not handle (no catch: style 1.2).
// NOLINTNEXTLINE(bugprone-exception-escape): only std::bad_alloc can escape.
int main(int argc, char *absl_nonnull *absl_nonnull argv) {
  // The one place argv gets a length (bedrock/span_of.h).
  std::span<char *absl_nonnull> argv_span =
      dcfs::SpanOf(argv, static_cast<size_t>(argc));
  std::vector<std::string> arguments(argv_span.begin() + 1, argv_span.end());
  absl::Status merged = dcfs::Merge(arguments);
  if (merged.ok()) return 0;
  absl::FPrintF(stderr, "fake_merge_config: %v\n", merged);
  return 1;
}
