// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// @bedrock//tools/coverage:unchanged_lines with dcfs's namespace.
#include <cstddef>
#include <iterator>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/base/nullability.h"
#include "bedrock/span_of.h"
#include "tools/coverage/unchanged_lines_command.h"

namespace {

constexpr std::string_view kOptions[] = {
    "--namespace=dcfs",
};

}  // namespace

// NOLINTNEXTLINE(bugprone-exception-escape): only std::bad_alloc can escape.
int main(int argc, char *absl_nonnull *absl_nonnull argv) {
  std::vector<std::string> arguments(std::begin(kOptions), std::end(kOptions));
  std::span<char *absl_nonnull> words =
      dcfs::SpanOf(argv, static_cast<size_t>(argc)).subspan(1);
  arguments.insert(arguments.end(), words.begin(), words.end());
  return bedrock::UnchangedLinesCommand(arguments);
}
