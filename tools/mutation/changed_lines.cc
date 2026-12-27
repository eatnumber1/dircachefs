// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/mutation/changed_lines.h"

#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

#include "absl/base/no_destructor.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "bedrock/status.h"
#include "re2/re2.h"
#include "tools/mutation/mutant.h"
#include "weakens/command_runner.h"

namespace dcfs {

std::vector<LineRange> ParseHunks(std::string_view diff) {
  static const absl::NoDestructor<RE2> kHunk(
      R"((?m)^@@ -\d+(?:,\d+)? \+(\d+)(?:,(\d+))? @@)");
  std::vector<LineRange> ranges;
  int first = 0;
  std::string count_text;
  while (RE2::FindAndConsume(&diff, *kHunk, &first, &count_text)) {
    int count = 1;
    if (!count_text.empty() && !absl::SimpleAtoi(count_text, &count)) continue;
    int last = count == 0 ? first + 1 : first + count - 1;
    ranges.push_back({.first = first, .last = last});
  }
  return ranges;
}

absl::StatusOr<KnownRange> KnownRangeOf(CommandRunner &git,
                                        std::string_view workspace,
                                        std::string_view range) {
  size_t dots = range.find("..");
  if (dots == std::string_view::npos || dots + 2 == range.size()) {
    return KnownRange{.range = std::string(range), .note = ""};
  }
  std::string_view base = range.substr(0, dots);
  std::string_view tip = range.substr(dots + 2);
  std::vector<std::string> argv = {
      "git",      "-C",      std::string(workspace),         "rev-parse",
      "--verify", "--quiet", absl::StrCat(base, "^{commit}")};
  ASSIGN_OR_RETURN(CommandResult known, git.Run(argv));
  if (known.exit_code == 0) {
    return KnownRange{.range = std::string(range), .note = ""};
  }
  return KnownRange{
      .range = absl::StrCat(tip, "~1..", tip),
      .note = absl::StrCat("base ", base,
                           " is not in this checkout; mutating the tip "
                           "against its parent")};
}

absl::StatusOr<std::vector<LineRange>> ChangedLines(CommandRunner &git,
                                                    std::string_view workspace,
                                                    std::string_view range,
                                                    std::string_view file) {
  std::vector<std::string> argv = {"git",
                                   "-C",
                                   std::string(workspace),
                                   "diff",
                                   "-U0",
                                   "--no-color",
                                   "--no-ext-diff",
                                   std::string(range),
                                   "--",
                                   std::string(file)};
  ASSIGN_OR_RETURN(CommandResult diff, git.Run(argv));
  if (diff.exit_code != 0) {
    return InternalErrorBuilder() << "git diff " << range << " exited "
                                  << diff.exit_code << ": " << diff.output;
  }
  return ParseHunks(diff.output);
}

}  // namespace dcfs
